#include "app_common.h"
#include "app_todo.h"
#include "app_recorder.h"
#include "app_reader.h"
#include "app_namecard.h"
#include "app_xiaozhi.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_log.h"
#include "esp_task_wdt.h"

static const char *TAG = "DESK";

app_profile_t g_prof;
static int64_t s_eye_session_start_us = 0;

void app_profile_load(void)
{
    memset(&g_prof, 0, sizeof(g_prof));
    g_prof.volume = 70;
    g_prof.max_volume = 100;

    nvs_handle_t h;
    if (nvs_open("inksprout", NVS_READONLY, &h) == ESP_OK) {
        size_t sz = 0;
        if (nvs_get_blob(h, "prof_v1", NULL, &sz) == ESP_OK && sz > 0 && sz <= sizeof(g_prof)) {
            nvs_get_blob(h, "prof_v1", &g_prof, &sz);
        }
        nvs_close(h);
    }
    g_prof.max_volume = 100; /* Product volume range is 0..100; preserve current level. */
    if (g_prof.volume < 0 || g_prof.volume > g_prof.max_volume) g_prof.volume = 70;
    bsp_audio_set_max_volume(g_prof.max_volume);
    bsp_audio_set_volume(g_prof.volume);
    ESP_LOGI(TAG,"volume loaded=%d max=%d",bsp_audio_get_volume(),bsp_audio_get_max_volume());
    gfx_set_flipped(g_prof.flip_180 != 0);
    bsp_input_set_invert_wheel(g_prof.flip_180 == 0);
}

void app_profile_save(void)
{
    g_prof.max_volume=100;
    g_prof.volume=bsp_audio_get_volume();
    nvs_handle_t h;
    if (nvs_open("inksprout", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "prof_v1", &g_prof, sizeof(g_prof));
        nvs_commit(h);
        nvs_close(h);
    }
}

void app_eye_reset_session(void)
{
    s_eye_session_start_us = esp_timer_get_time();
}

int app_eye_mins_left(void)
{
    return 0;   /* 护眼功能已移除，恒为 0 */
}

/* ---------------- 主菜单 ---------------- */

/* ---------------- 图标（纯线条绘制） ---------------- */

static void icon_mic(int x, int y, int s, gfx_color_t c)
{
    /* 话筒：圆角矩形头 + 支架 + 底座 */
    int w = s * 2 / 5;
    int cx = x + s / 2;
    gfx_round_rect(cx - w / 2, y + s / 6, w, s * 2 / 3, w / 2, 2, c);
    gfx_line(cx - s / 3, y + s * 2 / 3, cx + s / 3, y + s * 2 / 3, 2, c);
    gfx_line(cx, y + s * 2 / 3, cx, y + s - s / 8, 2, c);
    gfx_line(cx - s / 5, y + s - s / 8, cx + s / 5, y + s - s / 8, 2, c);
}

static void icon_checklist(int x, int y, int s, gfx_color_t c)
{
    /* 清单：左列 3 个小方块 + 右侧横线 */
    int bx = x + s / 8, bw = s / 4;
    for (int i = 0; i < 3; i++) {
        int by = y + s / 6 + i * (s / 3);
        gfx_rect(bx, by, bw, bw, 2, c);
        gfx_hline(bx + bw + s / 8, by + bw / 2, s / 2, c);
    }
}

static void icon_book(int x, int y, int s, gfx_color_t c)
{
    /* 书：两页 + 中缝 */
    int m = s / 6;
    gfx_rect(x + m, y + m, s - 2 * m, s - 2 * m, 2, c);
    gfx_vline(x + s / 2, y + m, s - 2 * m, c);
    gfx_hline(x + m, y + m + (s - 2 * m) / 3, s - 2 * m, c);
}

static void icon_gear(int x, int y, int s, gfx_color_t c)
{
    /* 齿轮：圆 + 4 向短齿 */
    int cx = x + s / 2, cy = y + s / 2;
    int r = s / 3;
    gfx_circle(cx, cy, r, 2, c);
    gfx_circle(cx, cy, r / 3, 2, c);
    for (int i = 0; i < 4; i++) {
        int dx = (i == 0) ? 1 : (i == 1 ? -1 : 0);
        int dy = (i == 2) ? 1 : (i == 3 ? -1 : 0);
        gfx_line(cx + dx * r, cy + dy * r, cx + dx * (r + s / 8), cy + dy * (r + s / 8), 3, c);
    }
}

static void icon_ai(int x, int y, int s, gfx_color_t c)
{
    /* AI：对话气泡 + 两个点 */
    int m = s / 8;
    gfx_round_rect(x + m, y + m, s - 2 * m, s - 2 * m, s / 4, 2, c);
    int cx = x + s / 2, cy = y + s / 2;
    gfx_fill_circle(cx - s / 6, cy, s / 16, c);
    gfx_fill_circle(cx + s / 6, cy, s / 16, c);
}

static void icon_battery(int x, int y, int w, int h, int pct)
{
    gfx_rect(x, y, w, h, 2, GFX_BLACK);
    gfx_fill_rect(x + w, y + h / 3, 2, h / 3, GFX_BLACK);   /* 正极凸起 */
    int inner = (w - 8) * (pct < 0 ? 0 : (pct > 100 ? 100 : pct)) / 100;
    if (inner > 0) gfx_fill_rect(x + 4, y + 4, inner, h - 8, GFX_BLACK);
}

/* ---------------- 状态栏（细线，不用黑条） ---------------- */

void app_draw_status_bar(const char *title)
{
    bsp_rtc_time_t tm;
    bsp_rtc_get_time(&tm);
    bsp_status_t st;
    bsp_board_read_status(&st);

    /* 时间（左上），应用名片时区偏移（RTC 存 UTC） */
    int total_min = (int)tm.hour * 60 + (int)tm.minute + app_namecard_get_tz_offset();
    total_min = ((total_min % 1440) + 1440) % 1440;
    int hh = total_min / 60, mm = total_min % 60;

    char tbuf[24];
    snprintf(tbuf, sizeof(tbuf), "%02d:%02d", hh, mm);
    /* Date and time share a single text origin and baseline. */

    /* Reserve the title first; optional environment information yields to it. */
    int title_w = title ? gfx_measure_text(title,FONT_24) : 0;
    int title_left = (GFX_W-title_w)/2;
    if (title && title[0]) gfx_draw_text_center(GFX_W/2,10,title,FONT_24,GFX_BLACK);
    char date[24]; snprintf(date,sizeof(date),"%02u/%02u",tm.month,tm.day);
    char clock[48]; snprintf(clock,sizeof(clock),"%s  %s",date,tbuf);
    if(title_left>gfx_measure_text(clock,FONT_24)+44) gfx_draw_text(32,10,clock,FONT_24,GFX_BLACK);
    else gfx_draw_text(32,10,tbuf,FONT_24,GFX_BLACK);
    if (st.env_valid && title_w < 230) {
        char temp[24], humidity[24];
        snprintf(temp,sizeof(temp),"%.0f",st.temp_c); snprintf(humidity,sizeof(humidity),"%.0f%%",st.humi_rh);
        int tw=gfx_measure_text(temp,FONT_24), hw=gfx_measure_text(humidity,FONT_24);
        int x=GFX_W-150-(tw+hw+64);
        if(x>(GFX_W+title_w)/2+12) {
            gfx_round_rect(x,11,7,18,3,1,GFX_BLACK); gfx_circle(x+3,32,5,1,GFX_BLACK);
            gfx_draw_text(x+18,10,temp,FONT_24,GFX_BLACK);
            int dx=x+18+tw+20;
            gfx_line(dx,11,dx-4,22,1,GFX_BLACK); gfx_line(dx,11,dx+4,22,1,GFX_BLACK); gfx_circle(dx,25,5,1,GFX_BLACK);
            gfx_draw_text(dx+13,10,humidity,FONT_24,GFX_BLACK);
        }
    }

    /* 电量（右上） */
    char pbuf[16];
    snprintf(pbuf, sizeof(pbuf), "%d%%", st.battery_percent);
    int tw = gfx_measure_text(pbuf, FONT_24);
    gfx_draw_text(GFX_W - 70 - tw, 10, pbuf, FONT_24, GFX_BLACK);
    icon_battery(GFX_W - 62, 12, 38, 20, st.battery_percent);

    /* 细分隔线，不用实心黑条 */
    gfx_hline(32, 46, GFX_W-64, GFX_BLACK);
}
static void draw_status_bar(const char *title) { app_draw_status_bar(title); }

/* ---------------- 主菜单（图标 + 文字列表） ---------------- */

typedef struct {
    const char *title;
    void (*icon)(int, int, int, gfx_color_t);
} home_card_t;

static const home_card_t k_cards[5] = {
    { "录音", icon_mic },
    { "待办", icon_checklist },
    { "阅读", icon_book },
    { "小智", icon_ai },
    { "设置", icon_gear },
};

static void draw_home(int sel)
{
    gfx_clear(GFX_WHITE);
    draw_status_bar("桌面");

    const int row_h = 76;
    const int top = 56;

    for (int i = 0; i < 5; i++) {
        int y = top + i * row_h;
        bool focus = (i == sel);

        /* 无底色，选中只用粗下划线强调（改动像素少 → 局部刷新快） */
        k_cards[i].icon(88, y + (row_h - 12 - 40) / 2, 40, GFX_BLACK);
        gfx_draw_text(170, y + (row_h - 12 - 28) / 2, k_cards[i].title, FONT_24, GFX_BLACK);

        if (focus) {
            gfx_fill_rect(88, y + row_h - 14, 640, 4, GFX_BLACK);   /* 粗线 = 选中 */
        } else {
            gfx_hline(88, y + row_h - 13, 640, GFX_BLACK);          /* 细线 = 分隔 */
        }
    }

    gfx_draw_text_center(GFX_W / 2, GFX_H - 30, "拨轮选择 · 中键进入 · PWR 待机", FONT_24, GFX_BLACK);
}

/* ---------------- 设置 ---------------- */

static void draw_settings(int sel, int vol)
{
    gfx_clear(GFX_WHITE);
    draw_status_bar("设置");

    char rows[3][64];
    snprintf(rows[0], sizeof(rows[0]), "Web 配置 / 配网");
    snprintf(rows[1], sizeof(rows[1]), "进入待机页");
    snprintf(rows[2], sizeof(rows[2]), "音量    %d%%", vol);

    const int row_h = 92;
    const int top = 66;

    for (int i = 0; i < 3; i++) {
        int y = top + i * row_h;
        bool focus = (i == sel);
        gfx_draw_text(88, y + (row_h - 12 - 28) / 2, rows[i], FONT_24, GFX_BLACK);
        if (focus) gfx_fill_rect(88, y + row_h - 18, 640, 4, GFX_BLACK);
        else       gfx_hline(88, y + row_h - 16, 640, GFX_BLACK);
    }

    gfx_draw_text_center(GFX_W / 2, GFX_H - 30, "中键进入 · BOOT 返回", FONT_24, GFX_BLACK);
}

static void app_settings_run(void)
{
    int sel = 0;
    bool first = true;
    while (1) {
        draw_settings(sel,bsp_audio_get_volume());
        bsp_epd_smart_present(gfx_get_fb(), first);
        first = false;

        bsp_key_t k = bsp_input_wait(30000);
        if (k == KEY_BACK) {
            app_profile_save();
            break;
        } else if (k == KEY_PREV) {
            sel = (sel + 2) % 3;
            bsp_audio_sfx(SFX_WHEEL_TICK);
        } else if (k == KEY_NEXT) {
            sel = (sel + 1) % 3;
            bsp_audio_sfx(SFX_WHEEL_TICK);
        } else if (k == KEY_OK) {
            if (sel == 0) {
                app_wifi_provision_run(true);
                first = true;
            } else if (sel == 1) {
                app_profile_save();
                app_xiaozhi_preconnect_stop();
            app_enter_sleep_clock();
                first = true;
            } else if (sel == 2) {
                int saved=bsp_audio_get_volume();
                int volume=saved; bool done=false,initial=true;
                while(!done) {
                    gfx_clear(GFX_WHITE); app_draw_status_bar("音量");
                    char label[40]; snprintf(label,sizeof(label),"%d%%",volume);
                    gfx_draw_text_center(GFX_W/2,160,label,FONT_36,GFX_BLACK);
                    gfx_rect(160,240,480,14,1,GFX_BLACK);
                    gfx_fill_rect(162,242,476*volume/100,10,GFX_BLACK);
                    gfx_hline(32,GFX_H-44,GFX_W-64,GFX_BLACK);
                    gfx_draw_text(32,GFX_H-32,"拨轮调节 · 中键保存 · BOOT取消",FONT_16,GFX_BLACK);
                    bsp_epd_smart_present(gfx_get_fb(),initial); initial=false;
                    bsp_key_t vk=bsp_input_wait(30000);
                    if(vk==KEY_PREV || vk==KEY_NEXT) {
                        volume += vk==KEY_NEXT?5:-5;
                        if(volume<0) { volume=0; }
                        if(volume>g_prof.max_volume) { volume=g_prof.max_volume; }
                        bsp_audio_set_volume(volume); bsp_audio_sfx(SFX_WHEEL_TICK);
                    } else if(vk==KEY_OK) {
                        g_prof.volume=volume; app_profile_save(); done=true;
                    } else if(vk==KEY_BACK) { bsp_audio_set_volume(saved); done=true; }
                }
                first=true;
            }
        }
    }
}

/* ---------------- 主入口 ---------------- */

void app_main(void)
{
    ESP_LOGI(TAG, "Booting ePaper Desk (todo/recorder/reader)...");
    srand((unsigned)esp_random());

    /* 订阅主任务看门狗：必须在 bsp_board_init() 之前，
     * 否则 SD 卡多档重试的忙等喂狗不生效（那是启动阶段最耗时的阻塞）。 */
    esp_task_wdt_add(NULL);

    bsp_board_init();
    gfx_init();
    app_profile_load();
    app_net_cfg_load();
    app_eye_reset_session();

    bsp_audio_sfx(SFX_CONFIRM);

    int sel = 0;
    bool need_clean = true;

    while (1) {
        esp_task_wdt_reset();   /* 喂狗：主循环正常轮转时持续续命 */
        app_xiaozhi_preconnect_start();
        draw_home(sel);
        /* need_clean=true 走整屏刷新（慢但干净）；false 走局部刷新（~300ms，翻动快） */
        bsp_epd_smart_present(gfx_get_fb(), need_clean);
        need_clean = false;

        bsp_key_t k = bsp_input_wait(60000);
        if (k == KEY_NONE) {
            if(app_web_is_active())continue;
            /* 60 秒无操作进待机（名片） */
            app_xiaozhi_preconnect_stop();
            app_enter_sleep_clock();
            need_clean = true;
            continue;
        }

        if (k == KEY_PREV) {
            sel = (sel + 4) % 5;
            bsp_audio_sfx(SFX_WHEEL_TICK);
        } else if (k == KEY_NEXT) {
            sel = (sel + 1) % 5;
            bsp_audio_sfx(SFX_WHEEL_TICK);
        } else if (k == KEY_PWR_SHORT) {
            app_xiaozhi_preconnect_stop();
            app_enter_sleep_clock();
            need_clean = true;
        } else if (k == KEY_OK) {
            bsp_audio_sfx(SFX_CONFIRM);
            if (sel != 3 && sel != 1) app_xiaozhi_preconnect_stop();
            switch (sel) {
            case 0: app_recorder_run(); break;
            case 1: app_todo_run();      break;
            case 2: app_reader_run();    break;
            case 3: app_xiaozhi_run();   break;
            case 4: app_settings_run();  break;
            }
            need_clean = true;
        }
    }
}
