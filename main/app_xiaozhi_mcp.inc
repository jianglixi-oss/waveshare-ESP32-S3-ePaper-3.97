/* No automatic retry: the server deduplicates an explicit request_id. */
static bool xs_nas_todo(xz_session_t *s, const cJSON *id, const char *text, char *out, size_t cap)
{
    char key[96];
    char *id_text = cJSON_PrintUnformatted(id);
    uint32_t hash = 2166136261u;
    const char *parts[] = {s->work->session_id, id_text ? id_text : ""};
    for (int i = 0; i < 2; ++i) for (const unsigned char *p = (const unsigned char *)parts[i]; *p; ++p) hash = (hash ^ *p) * 16777619u;
    free(id_text);
    snprintf(key, sizeof(key), "esp-%s-%08lx", s->work->mac_str, (unsigned long)hash);
    /* MAC punctuation is not needed for the server's idempotency key. */
    for (char *p = key; *p; ++p) if (*p == ':') *p = '-';
    bool saved = app_todo_add_local(key, text);
    snprintf(out, cap, "%s", saved ? "待办已保存到外置SD卡，配置兼容云端后进入待办页同步" : "SD卡待办保存失败，请检查外置SD卡；未添加成功");
    return saved;
}

/* Legacy MCP 2024-11-05 over the existing XiaoZhi WSS connection. */
static void xs_mcp(xz_session_t *s, const cJSON *request)
{
    if (!cJSON_IsObject(request)) return;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(request, "id");
    const cJSON *method = cJSON_GetObjectItemCaseSensitive(request, "method");
    if (!id || !cJSON_IsString(method)) return; /* notifications have no response */
    if (!cJSON_IsString(id) && !cJSON_IsNumber(id)) return;
    cJSON *outer = cJSON_CreateObject(), *rpc = cJSON_CreateObject();
    cJSON_AddStringToObject(outer, "type", "mcp");
    cJSON_AddStringToObject(outer, "session_id", s->work->session_id);
    cJSON_AddItemToObject(outer, "payload", rpc);
    cJSON_AddStringToObject(rpc, "jsonrpc", "2.0");
    cJSON_AddItemToObject(rpc, "id", cJSON_Duplicate(id, true));
    cJSON *result = NULL;
    int error = 0;
    const char *error_text = "Unknown method";
    ESP_LOGI(TAG, "MCP method=%s", method->valuestring);
    if (!strcmp(method->valuestring, "initialize")) {
        result = cJSON_Parse("{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"inksprout\",\"version\":\"1.0\"}}");
    } else if (!strcmp(method->valuestring, "tools/list")) {
        result = cJSON_Parse("{\"tools\":["
            "{\"name\":\"self.todo.delete_local\",\"description\":\"删除本机外置SD卡的本地待办。用户明确要求删除本地待办时优先使用本工具，先list_local获取准确本地ID；不得调用云端删除替代。只在本地持久化成功后回复删除成功。\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\",\"description\":\"list_local返回的本地id\"}},\"required\":[\"id\"]}},"
            "{\"name\":\"self.todo.set_local_done\",\"description\":\"优先处理本机/本地/设备待办的完成或恢复未完成操作。先调用self.todo.list_local获取本地ID，再调用本工具；未明确要求云端时优先核查本地，不得用云端工具修改本地条目。成功后才宣告完成。\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\",\"description\":\"list_local返回的本地id\"},\"done\":{\"type\":\"boolean\",\"description\":\"true完成，false恢复未完成\"}},\"required\":[\"id\",\"done\"]}},"
            "{\"name\":\"self.todo.list_local\",\"description\":\"优先查询设备外置SD卡的本地待办，返回本地ID和完成状态；标记本地完成使用self.todo.set_local_done。查询外置SD卡实际保存的本地待办；每次最多8项，更多内容用返回的offset继续查询，不需要打开待办页\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"offset\":{\"type\":\"integer\",\"minimum\":0,\"default\":0}}}},"
            "{\"name\":\"self.todo.add\",\"description\":\"将用户明确要求记录的待办先保存到设备外置SD卡；不要自动编造任务\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"待办内容，最多150个UTF-8字节约50个汉字\"}},\"required\":[\"text\"]}},"
            "{\"name\":\"self.reader.list_books\",\"description\":\"查询设备存储中的本地小说、书籍列表\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
            "{\"name\":\"self.reader.open\",\"description\":\"打开本地阅读书架供用户选择小说；结束语音并切换到阅读页面，不代表朗读\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
            "{\"name\":\"self.todo.open\",\"description\":\"打开待办查看页面；结束语音并切换页面，不能新增待办\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
            "{\"name\":\"self.audio_speaker.set_volume\",\"description\":\"设置设备扬声器音量0到100，受设备最大音量限制\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"volume\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100}},\"required\":[\"volume\"]}}]}");
    } else if (!strcmp(method->valuestring, "tools/call")) {
        const cJSON *params = cJSON_GetObjectItemCaseSensitive(request, "params");
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(params, "name");
        const cJSON *args = cJSON_GetObjectItemCaseSensitive(params, "arguments");
        char text[2048] = {0};
        bool tool_failed = false;
        if (!cJSON_IsString(name)) { error = -32602; error_text = "Missing tool name"; }
        else if(!strcmp(name->valuestring,"self.todo.delete_local")) {
            const cJSON *id=cJSON_GetObjectItemCaseSensitive(args,"id");
            if(!cJSON_IsString(id) || !id->valuestring[0] || strlen(id->valuestring)>=96){error=-32602;error_text="Local id is required";}
            else tool_failed=!app_todo_delete_local(id->valuestring,text,sizeof(text));
        }
        else if(!strcmp(name->valuestring,"self.todo.set_local_done")) {
            const cJSON *id=cJSON_GetObjectItemCaseSensitive(args,"id"),*done=cJSON_GetObjectItemCaseSensitive(args,"done");
            if(!cJSON_IsString(id) || !id->valuestring[0] || strlen(id->valuestring)>=96 || !cJSON_IsBool(done)) {error=-32602;error_text="Local id and boolean done are required";}
            else tool_failed=!app_todo_set_local_done(id->valuestring,cJSON_IsTrue(done),text,sizeof(text));
        }
        else if(!strcmp(name->valuestring,"self.todo.list_local")) {
            const cJSON *offset=cJSON_GetObjectItemCaseSensitive(args,"offset");
            if(offset && (!cJSON_IsNumber(offset) || offset->valuedouble!=offset->valueint || offset->valueint<0)) {error=-32602;error_text="offset must be a nonnegative integer";}
            else tool_failed=!app_todo_describe_local(offset?offset->valueint:0,text,sizeof(text));
        }
        else if (!strcmp(name->valuestring, "self.todo.add")) {
            const cJSON *tx = cJSON_GetObjectItemCaseSensitive(args, "text");
            if (!cJSON_IsString(tx) || !tx->valuestring[0] || strlen(tx->valuestring) > 150) {
                error = -32602; error_text = "text must be 1-150 UTF-8 bytes";
            } else tool_failed = !xs_nas_todo(s, id, tx->valuestring, text, sizeof(text));
        }
        else if (!strcmp(name->valuestring, "self.reader.list_books")) app_reader_describe_books(text, sizeof(text));
        else if (!strcmp(name->valuestring, "self.reader.open") || !strcmp(name->valuestring, "self.todo.open")) {
            xSemaphoreTake(s->ui_lock, portMAX_DELAY);
            if (!s->pending_app) {
                s->pending_app = !strcmp(name->valuestring, "self.reader.open") ? 1 : 2;
                s->pending_at = esp_timer_get_time();
                xEventGroupClearBits(s->events, XS_DRAINED);
                snprintf(text, sizeof(text), "页面切换已排队，语音回复结束后打开；尚未执行完毕");
            } else snprintf(text, sizeof(text), "已有页面切换等待执行");
            xSemaphoreGive(s->ui_lock);
        } else if (!strcmp(name->valuestring, "self.audio_speaker.set_volume")) {
            const cJSON *vol = cJSON_GetObjectItemCaseSensitive(args, "volume");
            if (!cJSON_IsNumber(vol) || vol->valuedouble != vol->valueint || vol->valueint < 0 || vol->valueint > 100) {
                error = -32602; error_text = "volume must be an integer from 0 to 100";
            } else {
                bsp_audio_set_volume(vol->valueint);
                xEventGroupSetBits(s->events,XS_SAVE_PROFILE); /* NVS writes require the UI internal stack. */
                snprintf(text, sizeof(text), "音量已设置为%d，最大音量限制%d", bsp_audio_get_volume(), bsp_audio_get_max_volume());
            }
        } else { error = -32602; error_text = "Unknown tool"; }
        if (!error) {
            result = cJSON_CreateObject();
            cJSON *content = cJSON_AddArrayToObject(result, "content"), *item = cJSON_CreateObject();
            cJSON_AddItemToArray(content, item);
            cJSON_AddStringToObject(item, "type", "text");
            cJSON_AddStringToObject(item, "text", text);
            cJSON_AddBoolToObject(result, "isError", tool_failed);
        }
    } else { error = -32601; }
    if (error) {
        cJSON *e = cJSON_AddObjectToObject(rpc, "error");
        cJSON_AddNumberToObject(e, "code", error);
        cJSON_AddStringToObject(e, "message", error_text);
    } else cJSON_AddItemToObject(rpc, "result", result);
    char *json = cJSON_PrintUnformatted(outer);
    if (!json || ws_send_text_ram(s->ws, json) != (int)strlen(json)) xs_fail(s, "MCP回复发送失败，中键重连");
    free(json); cJSON_Delete(outer);
}