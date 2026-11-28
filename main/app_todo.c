#include "app_common.h"
#include "app_visual.h"
#include "app_todo.h"
#include "app_xiaozhi.h"
#include "app_net.h"
#include "app_namecard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "cJSON.h"

static const char *TAG = "TODO";

#define TODO_MAX_SECTIONS 8
#define TODO_MAX_ITEMS    64

typedef struct {
    char key[96];
    char text[160];
    bool done;
} todo_item_t;

typedef struct {
    char name[64];
    int  count;
    todo_item_t items[TODO_MAX_ITEMS];
} todo_section_t;

typedef struct {
    bool available;
    char title[64];
    int  total, done, open;
    int  section_count;
    todo_section_t sections[TODO_MAX_SECTIONS];
} todo_doc_t;

static todo_doc_t *s_doc_ptr;
#define s_doc (*s_doc_ptr)

/* Append-only SD journal. A complete newline commits each record. */
bool app_todo_add_local(const char *key, const char *text)
{
    if (!bsp_sdcard_is_mounted() || !key || !text || !text[0] || strlen(text) > 150) return false;
    char path[192]; snprintf(path, sizeof(path), "%s/voice-todos.jsonl", bsp_storage_get_root());
    FILE *f = fopen(path, "a+"); if (!f) return false;
    rewind(f); char line[768];
    while (fgets(line, sizeof(line), f)) {
        if (!strchr(line, '\n')) continue;
        cJSON *row = cJSON_Parse(line);
        cJSON *id = cJSON_GetObjectItem(row, "request_id");
        if (cJSON_IsString(id) && !strcmp(id->valuestring, key)) {
            cJSON *tx = cJSON_GetObjectItem(row, "text");
            bool same = cJSON_IsString(tx) && !strcmp(tx->valuestring, text);
            cJSON_Delete(row); fclose(f); return same;
        }
        cJSON_Delete(row);
    }
    cJSON *row = cJSON_CreateObject();
    cJSON_AddStringToObject(row, "request_id", key);
    cJSON_AddStringToObject(row, "text", text);
    cJSON_AddBoolToObject(row, "done", false);
    char *encoded = cJSON_PrintUnformatted(row); cJSON_Delete(row);
    bool ok = encoded && fprintf(f, "\n%s\n", encoded) > 0 && fflush(f) == 0 && fsync(fileno(f)) == 0;
    free(encoded); if (fclose(f) != 0) ok = false;
    return ok;
}
static bool todo_local_done(const char *key,bool initial)
{
    if(!key)return initial;
    char path[192];snprintf(path,sizeof(path),"%s/voice-todo-status.jsonl",bsp_storage_get_root());
    FILE *f=fopen(path,"r");if(!f)return initial;
    char line[384];bool done=initial;
    while(fgets(line,sizeof(line),f)) {
        if(!strchr(line,'\n'))continue;
        cJSON *row=cJSON_Parse(line),*id=cJSON_GetObjectItem(row,"id"),*value=cJSON_GetObjectItem(row,"done");
        if(cJSON_IsString(id) && !strcmp(id->valuestring,key) && cJSON_IsBool(value))done=cJSON_IsTrue(value);
        cJSON_Delete(row);
    }
    fclose(f);return done;
}
static bool todo_local_deleted(const char *key,bool initial)
{
    if(!key)return initial;
    char path[192];snprintf(path,sizeof(path),"%s/voice-todo-status.jsonl",bsp_storage_get_root());
    FILE *f=fopen(path,"r");if(!f)return initial;
    char line[384];bool done=initial;
    while(fgets(line,sizeof(line),f)) {
        if(!strchr(line,'\n'))continue;
        cJSON *row=cJSON_Parse(line),*id=cJSON_GetObjectItem(row,"id"),*value=cJSON_GetObjectItem(row,"deleted");
        if(cJSON_IsString(id) && !strcmp(id->valuestring,key) && cJSON_IsBool(value))done=cJSON_IsTrue(value);
        cJSON_Delete(row);
    }
    fclose(f);return done;
}
static bool todo_update_local(const char *key,bool done,bool deleting,char *out,size_t cap)
{
    if(!bsp_sdcard_is_mounted()){snprintf(out,cap,"SD卡不可用，本地状态未修改");return false;}
    char path[192];snprintf(path,sizeof(path),"%s/voice-todos.jsonl",bsp_storage_get_root());
    FILE *f=fopen(path,"r");bool found=false;char line[768];
    if(f) {
        while(fgets(line,sizeof(line),f)) {
            if(!strchr(line,'\n'))continue;
            cJSON *row=cJSON_Parse(line),*id=cJSON_GetObjectItem(row,"request_id");
            if(cJSON_IsString(id) && !strcmp(id->valuestring,key))found=true;
            cJSON_Delete(row);if(found)break;
        }
        fclose(f);
    }
    if(!found){snprintf(out,cap,"本地ID不存在。请先调用self.todo.list_local取得本地ID，不要改用云端工具标记本地条目");return false;}
    if(!deleting && todo_local_deleted(key,false)){snprintf(out,cap,"该本地待办已删除，不能标记完成");return false;}
    cJSON *row=cJSON_CreateObject();cJSON_AddStringToObject(row,"id",key);cJSON_AddBoolToObject(row,deleting?"deleted":"done",done);
    char *data=cJSON_PrintUnformatted(row);cJSON_Delete(row);
    snprintf(path,sizeof(path),"%s/voice-todo-status.jsonl",bsp_storage_get_root());f=fopen(path,"a");
    bool ok=f && data && fprintf(f,"\n%s\n",data)>0 && fflush(f)==0 && fsync(fileno(f))==0;
    if(f && fclose(f)!=0)ok=false;
    free(data);
    snprintf(out,cap,"%s",ok?(deleting?"本地待办已删除，删除标记已保存到SD卡":(done?"本地待办已标记完成，已保存到SD卡":"本地待办已恢复未完成，已保存到SD卡")):"SD卡写入失败，本地状态未确认保存");
    return ok;
}

bool app_todo_set_local_done(const char *key,bool done,char *out,size_t cap) {return todo_update_local(key,done,false,out,cap);}
bool app_todo_delete_local(const char *key,char *out,size_t cap) {return todo_update_local(key,true,true,out,cap);}

static void todo_merge_local(void)
{
    if (!bsp_sdcard_is_mounted() || s_doc.section_count >= TODO_MAX_SECTIONS) return;
    char path[192]; snprintf(path, sizeof(path), "%s/voice-todos.jsonl", bsp_storage_get_root());
    FILE *f = fopen(path, "r"); if (!f) return;
    todo_section_t *sec = &s_doc.sections[s_doc.section_count]; memset(sec, 0, sizeof(*sec));
    snprintf(sec->name, sizeof(sec->name), "SD卡语音待办");
    char line[768];
    while (fgets(line, sizeof(line), f) && sec->count < TODO_MAX_ITEMS) {
        if (!strchr(line, '\n')) continue;
        cJSON *row = cJSON_Parse(line), *tx = cJSON_GetObjectItem(row, "text");
        cJSON *id = cJSON_GetObjectItem(row, "request_id");
        bool duplicate = false;
        if (cJSON_IsString(id)) for (int a=0; a<s_doc.section_count; a++) for (int b=0; b<s_doc.sections[a].count; b++)
            if (!strcmp(s_doc.sections[a].items[b].key, id->valuestring)) duplicate = true;
        if (cJSON_IsString(tx) && !duplicate && !todo_local_deleted(cJSON_IsString(id)?id->valuestring:NULL,false)) {
            todo_item_t *item=&sec->items[sec->count++];
            snprintf(item->text,sizeof(item->text),"%s",tx->valuestring);
            if(cJSON_IsString(id))snprintf(item->key,sizeof(item->key),"%s",id->valuestring);
            item->done=todo_local_done(cJSON_IsString(id)?id->valuestring:NULL,cJSON_IsTrue(cJSON_GetObjectItem(row,"done")));
            s_doc.total++;if(item->done)s_doc.done++;else s_doc.open++;
        }
        cJSON_Delete(row);
    }
    fclose(f);
    if (sec->count) { s_doc.section_count++; s_doc.available = true; }
}

/* 解析 todo.json：只认 title / counts / sections[].name / items[].text / items[].done */
static bool todo_parse(const char *json)
{
    memset(&s_doc, 0, sizeof(s_doc));

    cJSON *root = cJSON_Parse(json);
    if (!root) return false;

    cJSON *av = cJSON_GetObjectItem(root, "available");
    s_doc.available = cJSON_IsTrue(av) || (cJSON_IsNumber(av) && av->valueint != 0);
    if (!s_doc.available) { cJSON_Delete(root); return false; }

    cJSON *title = cJSON_GetObjectItem(root, "title");
    if (cJSON_IsString(title)) snprintf(s_doc.title, sizeof(s_doc.title), "%s", title->valuestring);

    cJSON *counts = cJSON_GetObjectItem(root, "counts");
    if (counts) {
        cJSON *t = cJSON_GetObjectItem(counts, "total");
        cJSON *d = cJSON_GetObjectItem(counts, "done");
        cJSON *o = cJSON_GetObjectItem(counts, "open");
        if (cJSON_IsNumber(t)) s_doc.total = t->valueint;
        if (cJSON_IsNumber(d)) s_doc.done = d->valueint;
        if (cJSON_IsNumber(o)) s_doc.open = o->valueint;
    }

    cJSON *secs = cJSON_GetObjectItem(root, "sections");
    if (cJSON_IsArray(secs)) {
        cJSON *sec;
        int si = 0;
        cJSON_ArrayForEach(sec, secs) {
            if (si >= TODO_MAX_SECTIONS) break;
            todo_section_t *dst = &s_doc.sections[si];
            cJSON *name = cJSON_GetObjectItem(sec, "name");
            if (cJSON_IsString(name)) snprintf(dst->name, sizeof(dst->name), "%s", name->valuestring);
            else snprintf(dst->name, sizeof(dst->name), "未分组");

            cJSON *items = cJSON_GetObjectItem(sec, "items");
            if (cJSON_IsArray(items)) {
                cJSON *it;
                cJSON_ArrayForEach(it, items) {
                    if (dst->count >= TODO_MAX_ITEMS) break;
                    todo_item_t *di = &dst->items[dst->count];
                    cJSON *tx = cJSON_GetObjectItem(it, "text");
                    cJSON *id = cJSON_GetObjectItem(it, "request_id");
                    if (cJSON_IsString(id)) snprintf(di->key, sizeof(di->key), "%s", id->valuestring);
                    cJSON *dn = cJSON_GetObjectItem(it, "done");
                    if (cJSON_IsString(tx)) snprintf(di->text, sizeof(di->text), "%s", tx->valuestring);
                    di->done = cJSON_IsTrue(dn) || (cJSON_IsNumber(dn) && dn->valueint != 0);
                    dst->count++;
                }
            }
            si++;
        }
        s_doc.section_count = si;
    }
    cJSON_Delete(root);
    return true;
}

static bool todo_fetch(void) { return false; } /* Standard product has no NAS adapter. */
static void todo_load_cache(void)
{
    memset(&s_doc,0,sizeof(s_doc));
    snprintf(s_doc.title,sizeof(s_doc.title),"待办");
    if (!bsp_sdcard_is_mounted()) return;
    char path[192]; snprintf(path,sizeof(path),"%s/cloud-todos-cache.json",bsp_storage_get_root());
    FILE *f=fopen(path,"r"); if(!f)return;
    char *buf=calloc(1,16384); if(buf){ size_t n=fread(buf,1,16383,f); buf[n]=0; todo_parse(buf); free(buf); } fclose(f);
}

/* 线性展开：每个 section = 1 个标题行 + count 个条目行 */
static int todo_line_count(void)
{
    int lines = 0;
    for (int i = 0; i < s_doc.section_count; i++) {
        lines += 1 + s_doc.sections[i].count;
    }
    return lines;
}

/* 把线性行号映射到（section, item）。item=-1 表示 section 标题行 */
static void todo_line_at(int line,int *sec_idx,int *item_idx)
{
    *sec_idx=-1;*item_idx=-1;
    int local=-1;
    for(int i=0;i<s_doc.section_count;i++)if(!strcmp(s_doc.sections[i].name,"SD卡语音待办"))local=i;
    for(int order=0;order<s_doc.section_count;order++) {
        int section=order;
        if(local>=0) { if(order==0)section=local; else {section=order-1;if(section>=local)section++;} }
        if(line==0){*sec_idx=section;return;}
        line--;
        if(line<s_doc.sections[section].count){*sec_idx=section;*item_idx=line;return;}
        line-=s_doc.sections[section].count;
    }
}
bool app_todo_describe_local(int offset,char *out,size_t cap)
{
    if(!bsp_sdcard_is_mounted()){snprintf(out,cap,"外置SD卡不可用，无法查询本地待办");return false;}
    char path[192];snprintf(path,sizeof(path),"%s/voice-todos.jsonl",bsp_storage_get_root());
    FILE *f=fopen(path,"r");if(!f){snprintf(out,cap,"本地待办文件不存在或暂不可读");return false;}
    size_t used=0;int total=0,shown=0;char line[768];out[0]=0;
    while(fgets(line,sizeof(line),f)) {
        if(!strchr(line,'\n'))continue;
        cJSON *row=cJSON_Parse(line),*tx=cJSON_GetObjectItem(row,"text");
        cJSON *local_id=cJSON_GetObjectItem(row,"request_id");
        if(cJSON_IsString(tx) && !todo_local_deleted(cJSON_IsString(local_id)?local_id->valuestring:NULL,false)) {
            if(total>=offset && shown<8 && cap-used>350) {
                cJSON *id=cJSON_GetObjectItem(row,"request_id");
                const char *key=cJSON_IsString(id)?id->valuestring:"";
                bool done=todo_local_done(key,cJSON_IsTrue(cJSON_GetObjectItem(row,"done")));
                int n=snprintf(out+used,cap-used,"%d. [%s] %s (本地id=%s)\n",total+1,done?"已完成":"未完成",tx->valuestring,key);
                if(n>0 && (size_t)n<cap-used){used+=n;shown++;}
            }
            total++;
        }
        cJSON_Delete(row);
    }
    fclose(f);
    snprintf(out+used,cap-used,"本地共%d项；本次显示%d项；%s；下一次offset=%d",total,shown,total>offset+shown?"还有后续内容":"已到末尾",offset+shown);
    return true;
}

static int s_visible_rows=1;
static void todo_draw(int scroll)
{
    gfx_clear(GFX_WHITE);
    app_draw_status_bar("待办");
    int total=todo_line_count(), y=66, visible=0;
    for(int line=scroll;line<total;line++) {
        int si,ii; todo_line_at(line,&si,&ii);
        int height=ii<0?42:70;
        if(y+height>424) break;
        if(ii<0 && s_doc.sections[si].count && y+height+70>424)break;
        if(ii<0) {
            gfx_draw_text(48,y+4,s_doc.sections[si].name,FONT_24,GFX_BLACK);
        } else {
            todo_item_t *item=&s_doc.sections[si].items[ii];
            if(visible==0 && line>0) {
                /* Keep source identifiable when scrolled past a group heading. */
            }
            gfx_rect(48,y+8,22,22,2,GFX_BLACK);
            if(item->done) {
                gfx_line(53,y+18,58,y+24,2,GFX_BLACK);
                gfx_line(58,y+24,66,y+12,2,GFX_BLACK);
            }
            gfx_draw_paragraph(84,y+2,GFX_W-132,58,2,item->text,FONT_24,GFX_BLACK,NULL);
            ui_dash(40,y+height-6,GFX_W-80);
        }
        y+=height;visible++;
    }
    s_visible_rows=visible>0?visible:1;
    if(!s_doc.total) {
        gfx_draw_text_center(GFX_W/2,185,"暂无待办",FONT_32,GFX_BLACK);
        gfx_draw_text_center(GFX_W/2,240,"可以让小智帮你记录",FONT_24,GFX_BLACK);
    }
    ui_scroll(scroll,s_visible_rows,total,66,350);
    gfx_hline(32,GFX_H-44,GFX_W-64,GFX_BLACK);
    gfx_draw_text(32,GFX_H-34,"拨轮浏览 · 中键刷新 · BOOT返回",FONT_16,GFX_BLACK);
    char overview[64];snprintf(overview,sizeof(overview),"待完成 %d / 共 %d",s_doc.open,s_doc.total);
    gfx_draw_text(GFX_W-32-gfx_measure_text(overview,FONT_24),GFX_H-34,overview,FONT_24,GFX_BLACK);
}

void app_todo_run(void)
{
    if (!s_doc_ptr) s_doc_ptr = heap_caps_calloc(1, sizeof(*s_doc_ptr), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_doc_ptr) return;
    bool first = true;
    todo_load_cache();

    /* Open from SD cache immediately. Network sync is explicit on KEY_OK. */
    todo_merge_local();
    int scroll = 0;
    int total_lines = todo_line_count();

    while (1) {
        todo_draw(scroll);
        bsp_epd_smart_present(gfx_get_fb(), first);
        first = false;

        bsp_key_t k = bsp_input_wait(30000);
        if (k == KEY_BACK) {
            app_xiaozhi_preconnect_stop();
            break;
        } else if (k == KEY_OK) {
            app_xiaozhi_preconnect_stop();
            todo_load_cache();
            /* 中键 = 重新拉取 */
            if (app_wifi_has_credentials()) {
                char ip[32] = {0};
                if (app_wifi_connect_sta(5000, ip, sizeof(ip))) {
                    todo_fetch();
                    app_wifi_shutdown();
                }
            }
            todo_merge_local();
            scroll = 0;
            total_lines = todo_line_count();
            first = true;
        } else if (k == KEY_PREV) {
            if (scroll > 0) { scroll--; }
            bsp_audio_sfx(SFX_WHEEL_TICK);
        } else if (k == KEY_NEXT) {
            if (scroll+s_visible_rows < total_lines) { scroll++; }
            bsp_audio_sfx(SFX_WHEEL_TICK);
        }
    }
}
