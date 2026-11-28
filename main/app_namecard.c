/**
 * 名片待机页 —— 基于 ink-sprout 的 app_enter_sleep_clock() 改造
 *
 * 左侧插画卡改成浏览器处理后上传的本地位图，右侧放名片文字 + 时间。
 * 按任意键回到主菜单（复用原逻辑，KEY_PREV/NEXT/OK/BACK/PWR_SHORT 任一）。
 *
 * 位图约定（与 namecard 容器一致）：
 *   226 x 384，每行 29 字节，MSB 在左，bit=1 = 黑（着墨）
 *   总大小 11136 字节
 */
#include "app_common.h"
#include "app_visual.h"
#include "app_namecard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "esp_sleep.h"
#include "nvs.h"
#include "cJSON.h"

static const char *TAG = "NAMECARD";

#define NC_NVS_NS       "namecard"
#define NC_IMG_W        226
#define NC_IMG_H        384
#define NC_STRIDE       ((NC_IMG_W + 7) / 8)          /* 29 */
#define NC_IMG_BYTES    (NC_STRIDE * NC_IMG_H)        /* 11136 */

/* Legacy field retained only for migrating existing NVS layout. No NAS API. */
#define NC_DEFAULT_URL  ""

typedef struct {
    char     base_url[96];
    char     headline[40];
    char     subline[40];
    char     line0[48];
    char     line1[48];
    char     caption[48];
    char     qr[128];                 /* 空 = 不画二维码 */
    int      tz_offset_min;
    uint32_t version;
} nc_cfg_t;

static nc_cfg_t s_cfg;
static bool     s_loaded = false;
static char     s_diag[160] = "";   /* 调试信息，画到待机页上便于无串口排查 */

/* ------------------------------------------------------------------ NVS */

static void nc_set_defaults(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    snprintf(s_cfg.base_url, sizeof(s_cfg.base_url), "%s", NC_DEFAULT_URL);
    s_cfg.tz_offset_min = 480;
}

static void nc_load(void)
{
    if (s_loaded) return;
    nc_set_defaults();

    nvs_handle_t h;
    if (nvs_open(NC_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t sz;
        sz = sizeof(s_cfg.base_url);
        nvs_get_str(h, "url", s_cfg.base_url, &sz);
        sz = sizeof(s_cfg.headline);
        nvs_get_str(h, "hl", s_cfg.headline, &sz);
        sz = sizeof(s_cfg.subline);
        nvs_get_str(h, "sl", s_cfg.subline, &sz);
        sz = sizeof(s_cfg.line0);
        nvs_get_str(h, "l0", s_cfg.line0, &sz);
        sz = sizeof(s_cfg.line1);
        nvs_get_str(h, "l1", s_cfg.line1, &sz);
        sz = sizeof(s_cfg.caption);
        nvs_get_str(h, "cap", s_cfg.caption, &sz);
        sz = sizeof(s_cfg.qr);
        nvs_get_str(h, "qr", s_cfg.qr, &sz);
        nvs_get_i32(h, "tz", (int32_t *)&s_cfg.tz_offset_min);
        nvs_get_u32(h, "ver", &s_cfg.version);
        size_t local_size=sizeof(s_cfg);
        nc_cfg_t local;
        if(nvs_get_blob(h,"local_v1",&local,&local_size)==ESP_OK && local_size==sizeof(local)) s_cfg=local;
        nvs_close(h);
    }
    s_loaded = true;
}

int app_namecard_get_tz_offset(void)
{
    nc_load();
    return s_cfg.tz_offset_min;
}

char *app_namecard_web_get(void)
{
    nc_load();cJSON *j=cJSON_CreateObject();
    cJSON_AddStringToObject(j,"name",s_cfg.headline);cJSON_AddStringToObject(j,"company",s_cfg.line0);
    cJSON_AddStringToObject(j,"position",s_cfg.subline);cJSON_AddStringToObject(j,"contact",s_cfg.line1);
    cJSON_AddStringToObject(j,"caption",s_cfg.caption);cJSON_AddStringToObject(j,"qr_text",s_cfg.qr);
    cJSON_AddNumberToObject(j,"timezone",s_cfg.tz_offset_min);
    char *json=cJSON_PrintUnformatted(j);cJSON_Delete(j);return json;
}
bool app_namecard_web_save(const char *json)
{
    nc_load();cJSON *j=cJSON_Parse(json);if(!cJSON_IsObject(j)){cJSON_Delete(j);return false;}
    nc_cfg_t next=s_cfg;
    struct {const char *key;char *out;size_t cap;} fields[]={
        {"name",next.headline,sizeof(next.headline)},{"company",next.line0,sizeof(next.line0)},
        {"position",next.subline,sizeof(next.subline)},{"contact",next.line1,sizeof(next.line1)},
        {"caption",next.caption,sizeof(next.caption)},{"qr_text",next.qr,sizeof(next.qr)}};
    for(unsigned i=0;i<sizeof(fields)/sizeof(fields[0]);i++){
        cJSON *v=cJSON_GetObjectItemCaseSensitive(j,fields[i].key);if(!v)continue;
        if(!cJSON_IsString(v) || strlen(v->valuestring)>=fields[i].cap){cJSON_Delete(j);return false;}
        snprintf(fields[i].out,fields[i].cap,"%s",v->valuestring);
    }
    cJSON *tz=cJSON_GetObjectItemCaseSensitive(j,"timezone");
    if(tz){if(!cJSON_IsNumber(tz)||tz->valuedouble!=tz->valueint||tz->valueint< -720||tz->valueint>840){cJSON_Delete(j);return false;}next.tz_offset_min=tz->valueint;}
    next.base_url[0]=0; /* Local configuration does not depend on a NAS. */
    cJSON_Delete(j);nvs_handle_t h;if(nvs_open(NC_NVS_NS,NVS_READWRITE,&h)!=ESP_OK)return false;
    esp_err_t err=nvs_set_blob(h,"local_v1",&next,sizeof(next));if(err==ESP_OK)err=nvs_commit(h);nvs_close(h);
    if(err==ESP_OK){s_cfg=next;return true;}return false;
}

static const char *nc_img_path(void)
{
    static char path[96];snprintf(path,sizeof(path),"%s/namecard.bin",bsp_storage_get_root());return path;
}

static void nc_blit_thumb(int x, int y, const uint8_t *buf, int scale)
{
    for (int row = 0; row < NC_IMG_H / scale; row++) {
        for (int col = 0; col < NC_IMG_W / scale; col++) {
            bool black = false;
            for (int sy = 0; sy < scale && !black; sy++) {
                const uint8_t *line = buf + (row * scale + sy) * NC_STRIDE;
                for (int sx = 0; sx < scale && !black; sx++) {
                    int c = col * scale + sx;
                    if (line[c >> 3] & (0x80 >> (c & 7))) black = true;
                }
            }
            if (black) gfx_pixel(x + col, y + row, GFX_BLACK);
        }
    }
}

static void nc_draw(void)
{
    gfx_clear(GFX_WHITE);

    /* 统一状态栏（与功能页一致：时间 + 标题 + 电量 + 细线） */
    app_draw_status_bar("名片");

    /* ---- 左侧：头像/图片卡（无边框，2:1 缩略） ---- */
    const int thumb_x = 44, thumb_y = 70, thumb_w = 113, thumb_h = 192;
    FILE *fp = fopen(nc_img_path(), "rb");
    if (fp) {
        uint8_t *buf = malloc(NC_IMG_BYTES);
        if (buf) {
            if (fread(buf, 1, NC_IMG_BYTES, fp) == NC_IMG_BYTES) {
                nc_blit_thumb(thumb_x, thumb_y, buf, 2);
            }
            free(buf);
        }
        fclose(fp);
    }

    /* Existing fields: headline=name, line0=company, subline=position, line1=contact. */
    int tx=210;
    if(s_cfg.headline[0]) gfx_draw_text(tx,80,s_cfg.headline,FONT_36,GFX_BLACK);
    if(s_cfg.line0[0]) gfx_draw_paragraph(tx,138,350,52,4,s_cfg.line0,FONT_24,GFX_BLACK,NULL);
    if(s_cfg.subline[0]) gfx_draw_text(tx,198,s_cfg.subline,FONT_24,GFX_BLACK);
    ui_dash(tx,242,350);
    if(s_cfg.line1[0]) gfx_draw_paragraph(tx,262,350,70,6,s_cfg.line1,FONT_24,GFX_BLACK,NULL);
    char qrpath[96];snprintf(qrpath,sizeof(qrpath),"%s/namecard-qr.bin",bsp_storage_get_root());
    FILE *qf=fopen(qrpath,"rb");bool image_qr=false;
    if(qf){uint8_t bits[2048];if(fread(bits,1,sizeof(bits),qf)==sizeof(bits)){
        for(int y=0;y<128;y++)for(int x=0;x<128;x++)if(bits[y*16+x/8]&(0x80>>(x%8)))gfx_pixel(600+x,205+y,GFX_BLACK);
        gfx_draw_text_center(664,340,"微信",FONT_16,GFX_BLACK);image_qr=true;
    }fclose(qf);}
    if(!image_qr && s_cfg.qr[0]) {
        gfx_draw_qrcode(610,210,3,s_cfg.qr);
        gfx_draw_text_center(660,335,"微信",FONT_16,GFX_BLACK);
    }
    if(s_cfg.caption[0]) gfx_draw_paragraph(32,380,GFX_W-64,36,4,s_cfg.caption,FONT_16,GFX_BLACK,NULL);
    ui_footer("按任意键进入功能菜单");
}

void app_namecard_standby(void)
{
    nc_load();
    bsp_audio_stop_all();

    /* 待机页不联网同步（联网会阻塞主线程 13 秒，是「进待机就假死」的根源）。
     * 名片内容走 SD 卡缓存 /sdcard/namecard.bin，断网照常显示。 */

    app_web_close();
    app_wifi_shutdown(); /* Finish local Web requests before reading shared card settings. */
    /* 绘制名片（full refresh 保证清晰） */
    nc_draw();
    bsp_epd_smart_present(gfx_get_fb(), true);
    bsp_epd_sleep();

    /* 确保 WiFi / 音频都关了 */
    app_wifi_shutdown();
    bsp_audio_shutdown();

    /* 待机：等待任意键才回主菜单。
     * USB 供电时不深睡（否则串口断开无法烧录），改用轮询等待按键；
     * 电池供电时深睡，唤醒后重启进主菜单。 */
    bsp_status_t st;
    bsp_board_read_status(&st);
    if (st.usb_online) {
        /* USB 供电：不深睡，循环等待任意键才返回（bsp_input_wait(0) 会立即返回，不能用） */
        ESP_LOGI(TAG, "USB 供电中，待机等待按键（不深睡）");
        bsp_input_flush();          /* 清掉进入待机前残留的按键事件 */
        while (1) {
            bsp_key_t k = bsp_input_wait(1000);   /* 每次等 1 秒，检查按键 */
            if (k != KEY_NONE) break;             /* 任意键返回主菜单 */
        }
        return;
    }

    /* 电池供电：深睡，拨轮键唤醒后重启进主菜单 */
    esp_sleep_enable_ext1_wakeup(
        BIT64(BSP_KEY_WHEEL_UP_PIN) | BIT64(BSP_KEY_WHEEL_OK_PIN) | BIT64(BSP_KEY_WHEEL_DOWN_PIN),
        ESP_EXT1_WAKEUP_ANY_LOW);

    ESP_LOGI(TAG, "进入深睡，拨轮键唤醒");
    esp_deep_sleep_start();   /* 不返回；唤醒后整个系统重启进主菜单 */
}

/* 待机页入口：直接进名片待机（原床头钟已移除） */
void app_enter_sleep_clock(void)
{
    app_namecard_standby();
}
