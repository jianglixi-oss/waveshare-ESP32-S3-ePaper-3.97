#include "app_common.h"
#include "app_visual.h"
#include "app_xiaozhi.h"
#include "app_reader.h"
#include "app_todo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_transport.h"
#include "esp_transport_tcp.h"
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_task_wdt.h"
#include "driver/gpio.h"
#include "cJSON.h"
#include "opus.h"

static const char *TAG = "XIAOZHI";

/* Keep clock and battery; use the centre of the top bar for voice state. */
static void xz_draw_status_bar(const char *status)
{
    app_draw_status_bar(NULL);
    gfx_draw_text_center(GFX_W / 2, 10, status, FONT_24, GFX_BLACK);
}


/* 本地操作关键字：从小智返回的文字里识别 */
#define LOCAL_CMD_READ   "读小说"
#define LOCAL_CMD_TODO   "写待办"

/* 对话文本缓冲上限 */
#define XZ_TEXT_CAP      8192

typedef struct {
    char     mac_str[18];
    char     ws_url[160];
    char     ws_token[256];
    char     host[96];
    char     path[96];
    char     hdrs[256];
    char     auth_hdr[300];
    char     session_id[64];
    esp_transport_list_handle_t tlist;   /* 保存 transport 链，销毁用 */
} xz_work_t;

/* === HTTP 收集器 === */
typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
} http_mem_t;

static esp_err_t http_mem_ev_cb(esp_http_client_event_t *evt)
{
    http_mem_t *m = (http_mem_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && m && m->buf && evt->data_len > 0) {
        size_t avail = (m->len + 1 < m->cap) ? (m->cap - 1 - m->len) : 0;
        size_t cp = ((size_t)evt->data_len < avail) ? (size_t)evt->data_len : avail;
        if (cp > 0) {
            memcpy(m->buf + m->len, evt->data, cp);
            m->len += cp;
            m->buf[m->len] = '\0';
        }
    }
    return ESP_OK;
}

/* === WSS URL 解析 === */
static bool parse_ws_url(const char *url, bool *is_ssl, char *host, size_t host_sz,
                         int *port, char *path, size_t path_sz)
{
    *is_ssl = true;
    *port = 443;
    const char *p = url;
    if (strncmp(url, "wss://", 6) == 0) {
        *is_ssl = true; *port = 443; p = url + 6;
    } else if (strncmp(url, "ws://", 5) == 0) {
        *is_ssl = false; *port = 80; p = url + 5;
    }
    const char *slash = strchr(p, '/');
    size_t hlen = slash ? (size_t)(slash - p) : strlen(p);
    char hostport[128] = {0};
    if (hlen >= sizeof(hostport)) hlen = sizeof(hostport) - 1;
    memcpy(hostport, p, hlen);

    char *colon = strchr(hostport, ':');
    if (colon) {
        *colon = '\0';
        *port = atoi(colon + 1);
    }
    strncpy(host, hostport, host_sz - 1);
    strncpy(path, slash ? slash : "/xiaozhi/v1/", path_sz - 1);
    return host[0] != '\0';
}

/* WSS 文本发送：必须拷贝到 RAM（esp_transport_ws_send_raw 会原地 XOR mask） */
static int ws_send_text_ram(esp_transport_handle_t ws, const char *txt)
{
    if (!ws || !txt) return -1;
    size_t len = strlen(txt);
    char *ram = (char *)malloc(len + 1);
    if (!ram) return -1;
    memcpy(ram, txt, len + 1);
    int r = esp_transport_ws_send_raw(ws, WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN,
                                      ram, (int)len, 5000);
    free(ram);
    return r;
}

/* 激活卡：显示 6 位码 + xiaozhi.me 二维码 */
static bool show_xiaozhi_activation_card(const char *code6, const char *mac_str)
{
    bsp_audio_sfx(SFX_CONFIRM);
    gfx_clear(GFX_WHITE);
    app_draw_status_bar("小智绑定");

    gfx_draw_qrcode(120, 80, 5, "https://xiaozhi.me");
    gfx_draw_text_center(GFX_W / 2, 300, "手机打开 xiaozhi.me 绑定", FONT_16, GFX_BLACK);

    char mline[48];
    snprintf(mline, sizeof(mline), "设备MAC：%s", mac_str);
    gfx_draw_text_center(GFX_W / 2, 330, mline, FONT_16, GFX_BLACK);

    char spaced[32] = {0};
    size_t sp = 0;
    for (size_t i = 0; code6[i] && sp + 3 < sizeof(spaced); i++) {
        spaced[sp++] = code6[i];
        if (code6[i + 1]) spaced[sp++] = ' ';
    }
    gfx_draw_text_center(GFX_W / 2, 200, spaced, FONT_32, GFX_BLACK);

    gfx_hline(0, GFX_H - 44, GFX_W, GFX_BLACK);
    gfx_draw_text_center(GFX_W / 2, GFX_H - 34, "绑好后按中键继续 · BOOT 返回", FONT_16, GFX_BLACK);
    bsp_epd_smart_present(gfx_get_fb(), true);

    while (1) {
        bsp_key_t k = bsp_input_wait(30000);
        if (k == KEY_BACK) return false;
        if (k == KEY_OK) return true;
    }
}

/* === OTA 激活：POST /xiaozhi/ota/ 获取 websocket url + token + 激活码 === */
static bool xz_ota_activate(xz_work_t *w, bool background)
{
    const char *ota_url = g_net_cfg.ai_url[0] ? g_net_cfg.ai_url : "https://api.tenclass.net/xiaozhi/ota/";

    for (int attempt = 0; attempt < (background ? 1 : 4); attempt++) {
        cJSON *ota_req = cJSON_CreateObject();
        cJSON_AddNumberToObject(ota_req, "version", 2);
        cJSON_AddStringToObject(ota_req, "language", "zh-CN");
        cJSON_AddNumberToObject(ota_req, "flash_size", 16777216);
        cJSON_AddStringToObject(ota_req, "mac_address", w->mac_str);
        cJSON_AddStringToObject(ota_req, "uuid", g_net_cfg.xiaozhi_uuid);
        cJSON *app_o = cJSON_AddObjectToObject(ota_req, "application");
        cJSON_AddStringToObject(app_o, "name", "xiaozhi");
        cJSON_AddStringToObject(app_o, "version", "1.6.0");
        cJSON *brd_o = cJSON_AddObjectToObject(ota_req, "board");
        cJSON_AddStringToObject(brd_o, "type", "waveshare-s3-epaper-397");
        cJSON_AddStringToObject(brd_o, "name", "waveshare-s3-epaper-397");
        cJSON_AddStringToObject(brd_o, "ssid", g_net_cfg.wifi_ssid);
        char *ota_body = cJSON_PrintUnformatted(ota_req);
        cJSON_Delete(ota_req);

        http_mem_t rx = { .cap = 8192, .len = 0, .buf = (char *)calloc(1, 8192) };
        esp_http_client_config_t hcfg = {
            .url = ota_url,
            .method = HTTP_METHOD_POST,
            .timeout_ms = 12000,
            .event_handler = http_mem_ev_cb,
            .user_data = &rx,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .buffer_size = 2048,
            .buffer_size_tx = 2048,
        };
        esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
        esp_http_client_set_header(cli, "Content-Type", "application/json");
        esp_http_client_set_header(cli, "Device-Id", w->mac_str);
        esp_http_client_set_header(cli, "Client-Id", g_net_cfg.xiaozhi_uuid);
        esp_http_client_set_header(cli, "Activation-Version", "1");
        esp_http_client_set_header(cli, "Accept-Language", "zh-CN");
        esp_http_client_set_header(cli, "User-Agent", "waveshare-s3-epaper-397/1.6.0");
        esp_http_client_set_post_field(cli, ota_body, (int)strlen(ota_body));
        esp_err_t err = esp_http_client_perform(cli);
        int status = esp_http_client_get_status_code(cli);
        esp_http_client_cleanup(cli);
        free(ota_body);

        if (err != ESP_OK) {
            ESP_LOGW(TAG, "OTA 请求失败: %s", esp_err_to_name(err));
            free(rx.buf);
            continue;
        }
        ESP_LOGI(TAG, "OTA HTTP=%d", status);

        cJSON *resp = cJSON_Parse(rx.buf);
        free(rx.buf);
        if (!resp) {
            continue;
        }

        cJSON *ws_o = cJSON_GetObjectItem(resp, "websocket");
        if (ws_o) {
            cJSON *u = cJSON_GetObjectItem(ws_o, "url");
            cJSON *t = cJSON_GetObjectItem(ws_o, "token");
            if (cJSON_IsString(u) && u->valuestring[0]) strncpy(w->ws_url, u->valuestring, sizeof(w->ws_url) - 1);
            if (cJSON_IsString(t) && t->valuestring[0]) strncpy(w->ws_token, t->valuestring, sizeof(w->ws_token) - 1);
        }

        cJSON *act_o = cJSON_GetObjectItem(resp, "activation");
        cJSON *code_o = act_o ? cJSON_GetObjectItem(act_o, "code") : NULL;
        if (cJSON_IsString(code_o) && code_o->valuestring[0]) {
            if (background) { cJSON_Delete(resp); return false; }
            char code6[16] = {0};
            strncpy(code6, code_o->valuestring, sizeof(code6) - 1);
            cJSON_Delete(resp);
            if (!show_xiaozhi_activation_card(code6, w->mac_str)) {
                return false;
            }
            continue;  /* 绑定后重新请求 */
        }
        cJSON_Delete(resp);
        return true;
    }
    return false;
}

/* === 打开 WSS 连接 === */
static esp_transport_handle_t xz_open_ws(xz_work_t *w)
{
    bool is_ssl = true;
    int port = 443;
    if (!parse_ws_url(w->ws_url, &is_ssl, w->host, sizeof(w->host), &port, w->path, sizeof(w->path))) {
        ESP_LOGE(TAG, "WSS URL invalid");
        return NULL;
    }

    esp_transport_list_handle_t tlist = esp_transport_list_init();
    esp_transport_handle_t parent = is_ssl ? esp_transport_ssl_init() : esp_transport_tcp_init();
    if (is_ssl) {
        esp_transport_ssl_crt_bundle_attach(parent, esp_crt_bundle_attach);
    }
    esp_transport_list_add(tlist, parent, is_ssl ? "ssl" : "tcp");

    snprintf(w->hdrs, sizeof(w->hdrs),
             "Protocol-Version: 1\r\nDevice-Id: %s\r\nClient-Id: %s\r\n",
             w->mac_str, g_net_cfg.xiaozhi_uuid);
    snprintf(w->auth_hdr, sizeof(w->auth_hdr), "Bearer %s", w->ws_token);

    esp_transport_handle_t ws = esp_transport_ws_init(parent);
    esp_transport_ws_config_t wscfg = {
        .ws_path = w->path,
        .user_agent = "waveshare-s3-epaper-397/1.6.0",
        .headers = w->hdrs,
        .auth = w->ws_token[0] ? w->auth_hdr : NULL,
        .propagate_control_frames = false,
    };
    esp_transport_ws_set_config(ws, &wscfg);
    esp_transport_list_add(tlist, ws, "ws");

    if (esp_transport_connect(ws, w->host, port, 12000) < 0) {
        ESP_LOGE(TAG, "WSS connect failed host=%s port=%d", w->host, port);
        esp_transport_list_destroy(tlist);
        return NULL;
    }
    w->tlist = tlist;   /* 保存，销毁时用 esp_transport_list_destroy */
    ESP_LOGI(TAG, "WSS connected %s:%d%s", w->host, port, w->path);
    return ws;
}

/* Network is the sole WebSocket owner. UI never runs on an audio task. */
#define XS_STOP BIT0
#define XS_LISTEN BIT1
#define XS_PLAY BIT2
#define XS_MIC_DONE BIT3
#define XS_PLAYER_DONE BIT4
#define XS_NET_DONE BIT5
#define XS_ERROR BIT6
#define XS_DRAINED BIT7
#define XS_SAVE_PROFILE BIT8
typedef struct { int len; unsigned char data[512]; } xz_packet_t;
typedef struct { int samples; int16_t data[1920]; } xz_pcm_t;
typedef struct {
    esp_transport_handle_t ws;
    xz_work_t *work;
    QueueHandle_t commands, uplink, playback;
    EventGroupHandle_t events;
    SemaphoreHandle_t ui_lock;
    int pending_app;
    int64_t pending_at;
    unsigned revision;
    char status[80], user[256], reply[8192];
} xz_session_t;

static void xs_status(xz_session_t *s, const char *status)
{
    xSemaphoreTake(s->ui_lock, portMAX_DELAY);
    snprintf(s->status, sizeof(s->status), "%s", status);
    ++s->revision;
    xSemaphoreGive(s->ui_lock);
}
static void xs_fail(xz_session_t *s, const char *status)
{
    if(xEventGroupGetBits(s->events)&XS_ERROR)return;
    xs_status(s, status);
    ESP_LOGE(TAG, "%s", status);
    xEventGroupClearBits(s->events, XS_LISTEN);
    xEventGroupSetBits(s->events, XS_STOP | XS_ERROR);
}
static bool xs_control(xz_session_t *s, const char *type, const char *state)
{
    char msg[256];
    snprintf(msg, sizeof(msg), "{\"session_id\":\"%s\",\"type\":\"%s\",\"state\":\"%s\",\"mode\":\"auto\"}",
             s->work->session_id, type, state);
    return ws_send_text_ram(s->ws, msg) == (int)strlen(msg);
}
static int s_next_app;
#include "app_xiaozhi_mcp.inc"

static void xs_capture(void *arg)
{
    xz_session_t *s = arg;
    int err;
    OpusEncoder *enc = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &err);
    if (!enc) xs_fail(s, "语音编码器初始化失败");
    else {
        opus_encoder_ctl(enc, OPUS_SET_BITRATE(16000));
        opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(2));
    }
    int16_t mic[960];
    int failures = 0;
    xz_packet_t packet;
    while (enc && !(xEventGroupGetBits(s->events) & XS_STOP)) {
        if (!(xEventGroupGetBits(s->events) & XS_LISTEN)) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        int n = bsp_audio_read_mic(mic, 960);
        if (n != 960) {
            if (++failures >= 3) xs_fail(s, "麦克风读取失败，中键重连");
            vTaskDelay(pdMS_TO_TICKS(20)); continue;
        }
        failures = 0;
        if (!(xEventGroupGetBits(s->events) & XS_LISTEN)) continue;
        ESP_LOGD(TAG, "capture stack free=%u", (unsigned)uxTaskGetStackHighWaterMark(NULL));
        packet.len = opus_encode(enc, mic, 960, packet.data, sizeof(packet.data));
        if (packet.len <= 0) { xs_fail(s, "语音编码失败"); break; }
        if (xQueueSend(s->uplink, &packet, pdMS_TO_TICKS(200)) != pdTRUE) xs_fail(s, "上行网络拥塞，中键重连");
    }
    if (enc) opus_encoder_destroy(enc);
    xEventGroupSetBits(s->events, XS_MIC_DONE);
    vTaskDeleteWithCaps(NULL);
}
static void xs_player(void *arg)
{
    xz_session_t *s = arg;
    xz_pcm_t *pcm = malloc(sizeof(*pcm));
    if (!pcm) xs_fail(s, "播放缓冲分配失败");
    while (pcm && !(xEventGroupGetBits(s->events) & XS_STOP)) {
        if (xQueueReceive(s->playback, pcm, pdMS_TO_TICKS(30)) != pdTRUE) continue;
        xEventGroupSetBits(s->events, XS_PLAY);
        if (pcm->samples == 0) xEventGroupSetBits(s->events, XS_DRAINED);
        else if (bsp_audio_write_speaker(pcm->data, pcm->samples) != pcm->samples)
            xs_fail(s, "扬声器写入失败，中键重连");
        xEventGroupClearBits(s->events, XS_PLAY);
    }
    free(pcm);
    xEventGroupSetBits(s->events, XS_PLAYER_DONE);
    vTaskDelete(NULL);
}
static void xs_network(void *arg)
{
    xz_session_t *s = arg;
    int err;
    /* Opus supports 16kHz output independently of server's encoded rate. */
    OpusDecoder *dec = opus_decoder_create(16000, 1, &err);
    char *rx = malloc(8192);
    xz_pcm_t *pcm = malloc(sizeof(*pcm));
    bool ready = false, active = false, draining = false;
    int64_t opened = esp_timer_get_time(), last_rx = opened;
    size_t used = 0;
    int message_op = 0;
    if (!dec || !rx || !pcm) xs_fail(s, "会话内存不足");
    else if (ws_send_text_ram(s->ws,
        "{\"type\":\"hello\",\"version\":1,\"transport\":\"websocket\","
        "\"audio_params\":{\"format\":\"opus\",\"sample_rate\":16000,\"channels\":1,\"frame_duration\":60},"
        "\"features\":{\"mcp\":true,\"aec\":false}}") <= 0) xs_fail(s, "握手发送失败");
    xz_packet_t packet;
    while (!(xEventGroupGetBits(s->events) & XS_STOP)) {
        int command;
        if (xQueueReceive(s->commands, &command, 0) == pdTRUE) {
            ESP_LOGI(TAG, "dialog command: ready=%d active=%d stack_free=%u", ready, active, (unsigned)uxTaskGetStackHighWaterMark(NULL));
            if (!ready) { xs_status(s, "正在握手，请稍候"); }
            else if (!active) {
                xQueueReset(s->uplink);
                if (!xs_control(s, "listen", "start")) { xs_fail(s, "开始监听失败"); break; }
                active = true;
                xEventGroupSetBits(s->events, XS_LISTEN);
                xs_status(s, "正在聆听，说完自动回复");
            } else {
                active = false; draining = false;
                xEventGroupClearBits(s->events, XS_LISTEN);
                xQueueReset(s->uplink);
                xQueueReset(s->playback);
                char abort[192];
                snprintf(abort, sizeof(abort), "{\"session_id\":\"%s\",\"type\":\"abort\"}", s->work->session_id);
                if (ws_send_text_ram(s->ws, abort) <= 0 || !xs_control(s, "listen", "stop")) {
                    xs_fail(s, "中止发送失败"); break;
                }
                xs_status(s, "已暂停，中键继续，BOOT返回");
            }
        }
        if (draining && (xEventGroupGetBits(s->events) & XS_DRAINED)) {
            draining = false;
            if (active) {
                if (!xs_control(s, "listen", "start")) { xs_fail(s, "恢复监听失败"); break; }
                xEventGroupSetBits(s->events, XS_LISTEN);
                xs_status(s, "正在聆听，说完自动回复");
            }
        }
        if ((xEventGroupGetBits(s->events) & XS_LISTEN) && esp_transport_poll_write(s->ws,5)>0 && xQueueReceive(s->uplink, &packet, 0) == pdTRUE) {
            int sent = esp_transport_ws_send_raw(s->ws, WS_TRANSPORT_OPCODES_BINARY | WS_TRANSPORT_OPCODES_FIN,
                         (char *)packet.data, packet.len, 3000);
            if (sent != packet.len) { wifi_ap_record_t ap; int rssi=esp_wifi_sta_get_ap_info(&ap)==ESP_OK?ap.rssi:0; ESP_LOGE(TAG,"uplink send=%d expected=%d pending=%u RSSI=%d",sent,packet.len,(unsigned)uxQueueMessagesWaiting(s->uplink),rssi); xs_fail(s, "音频发送失败，中键重连"); break; }
        }
        int polled = esp_transport_poll_read(s->ws, 5);
        if (polled < 0) { xs_fail(s, "网络连接断开，中键重连"); break; }
        if (polled > 0) {
            int n = esp_transport_read(s->ws, rx + used, 8191 - used, 1000);
            int op = esp_transport_ws_get_read_opcode(s->ws);
            if (op == WS_TRANSPORT_OPCODES_CLOSE || n < 0) { xs_fail(s, "服务器已断开，中键重连"); break; }
            if (n == 0) continue;
            last_rx = esp_timer_get_time();
            if (!used && op != WS_TRANSPORT_OPCODES_CONT) message_op = op;
            used += n;
            int frame_size = esp_transport_ws_get_read_payload_len(s->ws);
            if ((size_t)n < (size_t)frame_size) {
                /* Complete a payload before parsing; bounded by receive capacity. */
                int remaining = frame_size - n;
                while (remaining > 0 && used < 8191) {
                    int m = esp_transport_read(s->ws, rx + used, (remaining < 8191-(int)used) ? remaining : 8191-(int)used, 1000);
                    if (m <= 0) { xs_fail(s, "回复数据不完整"); break; }
                    used += m; remaining -= m;
                }
                if (remaining > 0) { xs_fail(s, "回复数据过长或中断"); break; }
            }
            if (!esp_transport_ws_get_fin_flag(s->ws)) {
                if (used >= 8191) { xs_fail(s, "回复消息过长"); break; }
                continue;
            }
            if (message_op == WS_TRANSPORT_OPCODES_TEXT) {
                rx[used] = 0;
                cJSON *j = cJSON_Parse(rx);
                cJSON *tp = j ? cJSON_GetObjectItem(j, "type") : NULL;
                if (cJSON_IsString(tp)) {
                    ESP_LOGI(TAG, "RX type=%s bytes=%u", tp->valuestring, (unsigned)used);
                    if (!strcmp(tp->valuestring, "mcp")) {
                        xs_mcp(s, cJSON_GetObjectItem(j, "payload"));
                    } else if (!strcmp(tp->valuestring, "hello")) {
                        cJSON *sid = cJSON_GetObjectItem(j, "session_id");
                        if (cJSON_IsString(sid) && sid->valuestring[0]) {
                            snprintf(s->work->session_id, sizeof(s->work->session_id), "%s", sid->valuestring);
                            ready = true; xs_status(s, "已连接，中键开始连续对话");
                        } else xs_fail(s, "服务器握手缺少会话编号");
                    } else if (!strcmp(tp->valuestring, "stt")) {
                        cJSON *tx = cJSON_GetObjectItem(j, "text");
                        if (cJSON_IsString(tx)) {
                            xSemaphoreTake(s->ui_lock, portMAX_DELAY);
                            snprintf(s->user, sizeof(s->user), "%s", tx->valuestring);
                            s->reply[0] = 0; ++s->revision;
                            xSemaphoreGive(s->ui_lock);
                        }
                    } else if (!strcmp(tp->valuestring, "tts")) {
                        cJSON *st = cJSON_GetObjectItem(j, "state");
                        if (cJSON_IsString(st) && active) {
                            if (!strcmp(st->valuestring, "start")) {
                                xEventGroupClearBits(s->events, XS_DRAINED);
                                xEventGroupClearBits(s->events, XS_LISTEN);
                                xQueueReset(s->uplink);
                                xs_status(s, "小智正在回复");
                            } else if (!strcmp(st->valuestring, "sentence_start")) {
                                cJSON *tx = cJSON_GetObjectItem(j, "text");
                                if (cJSON_IsString(tx)) {
                                    xSemaphoreTake(s->ui_lock, portMAX_DELAY);
                                    size_t len = strlen(s->reply);
                                    if (len + strlen(tx->valuestring) + 2 < sizeof(s->reply)) {
                                        strcat(s->reply, tx->valuestring); strcat(s->reply, "\n");
                                    }
                                    ++s->revision;
                                    xSemaphoreGive(s->ui_lock);
                                }
                            } else if (!strcmp(st->valuestring, "stop")) {
                                pcm->samples = 0;
                                if (xQueueSend(s->playback, pcm, pdMS_TO_TICKS(500)) != pdTRUE)
                                    xs_fail(s, "播放结束标记入队失败");
                                draining = true;
                            }
                        }
                    }
                }
                cJSON_Delete(j);
            } else if (message_op == WS_TRANSPORT_OPCODES_BINARY && active) {
                pcm->samples = opus_decode(dec, (unsigned char *)rx, used, pcm->data, 1920, 0);
                if (pcm->samples <= 0) { xs_fail(s, "语音解码失败"); break; }
                if (xQueueSend(s->playback, pcm, pdMS_TO_TICKS(500)) != pdTRUE) { xs_fail(s, "播放队列拥塞"); break; }
            }
            used = 0;
        }
        int64_t now = esp_timer_get_time();
        if (!ready && now - opened > 10000000LL) { xs_fail(s, "服务器握手超时，中键重连"); break; }
        if (now - last_rx > 120000000LL) { xs_fail(s, "连接闲置超时，中键重连"); break; }
    }
    xEventGroupClearBits(s->events, XS_LISTEN);
    xEventGroupSetBits(s->events, XS_STOP);
    if (dec) opus_decoder_destroy(dec);
    free(rx); free(pcm);
    xEventGroupSetBits(s->events, XS_NET_DONE);
    vTaskDeleteWithCaps(NULL);
}

static bool xz_session_run(esp_transport_handle_t ws, xz_work_t *work)
{
    xz_session_t *s = calloc(1, sizeof(*s));
    if (!s) { ESP_LOGE(TAG, "session allocation failed"); return false; }
    bool retry = false;
    s->ws = ws; s->work = work;
    s->events = xEventGroupCreate();
    s->ui_lock = xSemaphoreCreateMutex();
    s->commands = xQueueCreate(4, sizeof(int));
    s->uplink = xQueueCreateWithCaps(64, sizeof(xz_packet_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s->playback = xQueueCreateWithCaps(24, sizeof(xz_pcm_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    wifi_ps_type_t previous_ps=WIFI_PS_MIN_MODEM;
    bool restore_ps=esp_wifi_get_ps(&previous_ps)==ESP_OK;
    esp_wifi_set_ps(WIFI_PS_NONE);
    bool owned = false;
    const char *startup_error = NULL;
    if (!s->events || !s->ui_lock || !s->commands || !s->uplink || !s->playback) { startup_error = "语音资源不足，中键重连"; goto cleanup; }
    if (!(owned = bsp_audio_voice_begin())) { startup_error = "音频初始化失败，中键重连"; goto cleanup; }
    xs_status(s, "正在完成语音握手");
    EventBits_t expected = 0;
    if (xTaskCreateWithCaps(xs_capture, "xz_capture", 32768, s, 4, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) expected |= XS_MIC_DONE; else ESP_LOGE(TAG, "capture task allocation failed");
    if (xTaskCreate(xs_player, "xz_player", 8192, s, 4, NULL) == pdPASS) expected |= XS_PLAYER_DONE; else ESP_LOGE(TAG, "player task allocation failed");
    if (xTaskCreateWithCaps(xs_network, "xz_network", 32768, s, 5, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) expected |= XS_NET_DONE; else ESP_LOGE(TAG, "network task allocation failed: free=%u largest=%u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (expected != (XS_MIC_DONE | XS_PLAYER_DONE | XS_NET_DONE)) xs_fail(s, "语音任务启动失败");
    bsp_input_flush();
    unsigned drawn = 0;
    bool exiting = false;
    size_t reply_offset=0, reply_next=0;
    int reply_page=0;
    bool page_dirty=false;
    size_t shown_reply_length=0;
    size_t reply_pages[128]={0};int reply_pages_count=1;bool follow_reply=true,advance_reply=false;
    char shown_user[256]={0};
    while (!exiting) {
        bsp_key_t key = bsp_input_wait(30);
        EventBits_t bits = xEventGroupGetBits(s->events);
        if(bits & XS_SAVE_PROFILE) {
            xEventGroupClearBits(s->events,XS_SAVE_PROFILE);
            app_profile_save();
            ESP_LOGI(TAG,"volume persisted on UI task: %d",bsp_audio_get_volume());
        }
        xSemaphoreTake(s->ui_lock, portMAX_DELAY);
        if (s->pending_app && ((bits & XS_DRAINED) || esp_timer_get_time() - s->pending_at > 15000000LL)) {
            s_next_app = s->pending_app;
            exiting = true;
        }
        xSemaphoreGive(s->ui_lock);
        if (key == KEY_BACK) { s_next_app = 0; exiting = true; }
        else if (key == KEY_OK) {
            if (bits & XS_ERROR) { retry = true; exiting = true; }
            else { int cmd = 1; xQueueSend(s->commands, &cmd, 0); }
        }
        xSemaphoreTake(s->ui_lock, portMAX_DELAY);
        unsigned rev = s->revision;
        char status[80], user[256], reply[8192];
        snprintf(status, sizeof(status), "%s", s->status);
        snprintf(user, sizeof(user), "%s", s->user);
        snprintf(reply, sizeof(reply), "%s", s->reply);
        xSemaphoreGive(s->ui_lock);
        if (strcmp(shown_user,user)) { snprintf(shown_user,sizeof(shown_user),"%s",user); reply_offset=reply_next=0; reply_page=0; shown_reply_length=0; reply_pages_count=1;reply_pages[0]=0;follow_reply=true;advance_reply=false; }
        if (!reply[0]) { reply_offset=reply_next=0; reply_page=0; shown_reply_length=0; reply_pages_count=1;reply_pages[0]=0;follow_reply=true;advance_reply=false; }
        if (reply_offset>strlen(reply)) {reply_offset=0;reply_page=0;}
        size_t current_length=strlen(reply);
        if(advance_reply && key==KEY_NONE && follow_reply && reply_next>reply_offset && reply_next<current_length && reply_page<127) {
            reply_offset=reply_next;reply_page++;reply_pages[reply_page]=reply_offset;
            if(reply_pages_count<=reply_page)reply_pages_count=reply_page+1;
            page_dirty=true;
        }
        advance_reply=false;
        if(key==KEY_PREV && reply_page>0){reply_page--;reply_offset=reply_pages[reply_page];follow_reply=false;page_dirty=true;}
        else if(key==KEY_NEXT && reply_next>reply_offset && reply_next<current_length && reply_page<127){
            reply_offset=reply_next;reply_page++;reply_pages[reply_page]=reply_offset;
            if(reply_pages_count<=reply_page)reply_pages_count=reply_page+1;
            follow_reply=reply_page==reply_pages_count-1;page_dirty=true;
        }
        if (rev != drawn || page_dirty) {
            gfx_clear(GFX_WHITE);
            xz_draw_status_bar(status);
            gfx_draw_text(32,68,"我说",FONT_24,GFX_BLACK);
            gfx_draw_paragraph(32, 100, GFX_W-64, 70, 6, user, FONT_24, GFX_BLACK, NULL);
            ui_dash(32,182,GFX_W-64);
            gfx_draw_text(32,198,"小智",FONT_24,GFX_BLACK);
            const char *next_reply=NULL;
            gfx_draw_paragraph(32,230,GFX_W-64,185,8,reply+reply_offset,FONT_24,GFX_BLACK,&next_reply);
            reply_next=next_reply?(size_t)(next_reply-reply):0;
            if(reply_page || reply_next) { char page[64]; snprintf(page,sizeof(page),"回复第%d页 · 拨轮回看",reply_page+1); gfx_draw_text(32,416,page,FONT_16,GFX_BLACK); }
            shown_reply_length=current_length;
            page_dirty=false;
            gfx_hline(0, GFX_H-44, GFX_W, GFX_BLACK);
            gfx_draw_text(24, GFX_H-34, "中键 开始/中止 · BOOT 返回", FONT_16, GFX_BLACK);
            bsp_epd_smart_present(gfx_get_fb(), drawn == 0);
            drawn = rev;
            if(follow_reply && reply_next>reply_offset && reply_next<current_length && reply_page<127){
                ESP_LOGI(TAG,"reply page displayed=%d offset=%u next=%u",reply_page+1,(unsigned)reply_offset,(unsigned)reply_next);
                reply_offset=reply_next;reply_page++;reply_pages[reply_page]=reply_offset;
                if(reply_pages_count<=reply_page)reply_pages_count=reply_page+1;
                page_dirty=true;
            }
        }
    }
    xEventGroupSetBits(s->events, XS_STOP);
    /* Cooperative shutdown: never free buffers still in use by tasks. */
    while ((xEventGroupWaitBits(s->events, expected, pdFALSE, pdTRUE, pdMS_TO_TICKS(100)) & expected) != expected)
        bsp_input_wait(1);
cleanup:
    if(s->events && (xEventGroupGetBits(s->events)&XS_SAVE_PROFILE))app_profile_save();
    if (startup_error) {
        ESP_LOGE(TAG, "startup failed: %s; internal free=%u largest=%u", startup_error, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        gfx_clear(GFX_WHITE); xz_draw_status_bar(startup_error);
        bsp_epd_smart_present(gfx_get_fb(), true);
        bsp_input_flush();
        bsp_key_t key; do { key = bsp_input_wait(100); } while (key != KEY_OK && key != KEY_BACK);
        retry = key == KEY_OK;
    }
    if (owned) bsp_audio_end_mic();
    if(restore_ps)esp_wifi_set_ps(previous_ps);
    if (s->commands) vQueueDelete(s->commands);
    if (s->uplink) vQueueDeleteWithCaps(s->uplink);
    if (s->playback) vQueueDeleteWithCaps(s->playback);
    if (s->ui_lock) vSemaphoreDelete(s->ui_lock);
    if (s->events) vEventGroupDelete(s->events);
    free(s);
    return retry;
}

/* Only the home UI starts/joins this worker. Completion semaphore publishes ownership. */
static SemaphoreHandle_t s_pre_done;
static bool s_pre_running;
static xz_work_t *s_pre_work;
static esp_transport_handle_t s_pre_ws;
static int64_t s_pre_time;
static void xz_pre_worker(void *arg)
{
    (void)arg;
    char ip[32];
    xz_work_t *w = calloc(1, sizeof(*w));
    esp_transport_handle_t ws = NULL;
    if (w && app_wifi_connect_sta(10000, ip, sizeof(ip))) {
        app_get_device_mac_str(w->mac_str);
        strcpy(w->ws_url, "wss://api.tenclass.net/xiaozhi/v1/");
        strcpy(w->ws_token, "test-token");
        if (xz_ota_activate(w, true)) ws = xz_open_ws(w);
    }
    if (!ws) { free(w); w = NULL; }
    s_pre_work = w; s_pre_ws = ws; s_pre_time = esp_timer_get_time();
    ESP_LOGI(TAG, "background preconnect %s", ws ? "ready" : "unavailable");
    xSemaphoreGive(s_pre_done);
    vTaskDeleteWithCaps(NULL);
}
void app_xiaozhi_preconnect_start(void)
{
    if (s_pre_running || !app_wifi_has_credentials()) return;
    if (!s_pre_done) s_pre_done = xSemaphoreCreateBinary();
    if (!s_pre_done) return;
    s_pre_running = true;
    if (xTaskCreateWithCaps(xz_pre_worker, "xz_preconnect", 16384, NULL, 2, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_pre_running = false;
        ESP_LOGW(TAG, "preconnect task allocation failed");
    }
}
static void xz_pre_join(void)
{
    if (!s_pre_running) return;
    while (xSemaphoreTake(s_pre_done, pdMS_TO_TICKS(100)) != pdTRUE)
        esp_task_wdt_reset();
    s_pre_running = false;
}
void app_xiaozhi_preconnect_stop(void)
{
    xz_pre_join();
    if (s_pre_work) {
        if (s_pre_work->tlist) esp_transport_list_destroy(s_pre_work->tlist);
        free(s_pre_work);
    }
    s_pre_work = NULL; s_pre_ws = NULL;
}

/* === 主入口：语音助手 === */
static void xz_run(void)
{
reconnect:;
    gfx_clear(GFX_WHITE); xz_draw_status_bar("正在准备小智连接...");
    bsp_epd_smart_present(gfx_get_fb(), true);
    xz_pre_join();
    if (s_pre_ws) {
        xz_work_t *cached = s_pre_work;
        esp_transport_handle_t cached_ws = s_pre_ws;
        s_pre_work = NULL; s_pre_ws = NULL;
        if (esp_timer_get_time() - s_pre_time >= 8000000LL ||
            esp_transport_poll_read(cached_ws, 0) != 0) {
            ESP_LOGI(TAG, "refreshing idle WSS; reuse background OTA config");
            esp_transport_list_destroy(cached->tlist); cached->tlist = NULL;
            cached_ws = xz_open_ws(cached);
        }
        if (cached_ws) {
            ESP_LOGI(TAG, "using background connection config");
            bool again = xz_session_run(cached_ws, cached);
            esp_transport_list_destroy(cached->tlist); free(cached);
            if (again) goto reconnect;
            return;
        }
        free(cached);
    }
    app_xiaozhi_preconnect_stop();
    ESP_LOGI(TAG, "start xiaozhi assistant");

    if (!app_wifi_has_credentials()) {
        gfx_clear(GFX_WHITE);
        xz_draw_status_bar("未配置 WiFi，请先配网");
        bsp_epd_smart_present(gfx_get_fb(), true);
        bsp_input_wait(2000);
        return;
    }

    char ip[32] = {0};
    gfx_clear(GFX_WHITE);
    xz_draw_status_bar("正在连接 WiFi...");
    bsp_epd_smart_present(gfx_get_fb(), true);

    if (!app_wifi_connect_sta(10000, ip, sizeof(ip))) {
        gfx_clear(GFX_WHITE);
        xz_draw_status_bar("WiFi 连接失败");
        bsp_epd_smart_present(gfx_get_fb(), true);
        bsp_input_wait(2000);
        return;
    }

    xz_work_t *w = (xz_work_t *)calloc(1, sizeof(xz_work_t));
    if (!w) { app_wifi_shutdown(); return; }

    app_get_device_mac_str(w->mac_str);
    strcpy(w->ws_url, "wss://api.tenclass.net/xiaozhi/v1/");
    strcpy(w->ws_token, "test-token");

    gfx_clear(GFX_WHITE);
    xz_draw_status_bar("正在连接小智服务器...");
    bsp_epd_smart_present(gfx_get_fb(), true);

    if (!xz_ota_activate(w, false)) {
        gfx_clear(GFX_WHITE);
        xz_draw_status_bar("激活失败，请检查网络");
        bsp_epd_smart_present(gfx_get_fb(), true);
        bsp_input_wait(2000);
        free(w);
        app_wifi_shutdown();
        return;
    }

    esp_transport_handle_t ws = xz_open_ws(w);
    if (!ws) {
        gfx_clear(GFX_WHITE);
        xz_draw_status_bar("连接语音通道失败");
        bsp_epd_smart_present(gfx_get_fb(), true);
        bsp_input_wait(2000);
        free(w);
        app_wifi_shutdown();
        return;
    }

    bool retry = xz_session_run(ws, w);
    if (w->tlist) esp_transport_list_destroy(w->tlist);
    free(w);
    /* Keep codecs usable by recorder and UI; standby owns power-down. */
    ESP_LOGI(TAG, "session closed");
    if (retry) goto reconnect;
}

void app_xiaozhi_run(void)
{
    s_next_app = 0;
    xz_run();
    int next = s_next_app; s_next_app = 0;
    if (next == 1) app_reader_run();
    else if (next == 2) app_todo_run();
}
