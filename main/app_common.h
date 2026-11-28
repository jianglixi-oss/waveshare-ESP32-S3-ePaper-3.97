#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "bsp_board.h"
#include "bsp_epd.h"
#include "bsp_gfx.h"
#include "bsp_audio.h"
#include "bsp_input.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SCORE_SAFARI_MATCH  = 0,
    SCORE_SUBMARINE     = 1,
    SCORE_MATH_TOWER    = 2,
    SCORE_MEMORY_FLIP   = 3,
    SCORE_BREAKOUT      = 4,
    SCORE_CODEBREAKER   = 5,
    SCORE_GAME_COUNT    = 6,
    SCORE_XYLOPHONE     = 6,
    SCORE_HEDGEHOG      = 7,
    SCORE_PATTERN_TRAIN = 8,
    SCORE_PANDA_STACK   = 9,
    SCORE_CONNECT4      = 10,
    SCORE_IDIOM_WHEEL   = 11,
    SCORE_ORBIT_DEFEND  = 12,
    SCORE_SLIDE_PUZZLE  = 13,
    SCORE_GAME_TOTAL    = 14
} app_score_id_t;

typedef struct {
    int32_t  stars;
    int32_t  stories_read;
    int32_t  high_scores[SCORE_GAME_COUNT];
    int32_t  volume;          /* 0..100 */
    int32_t  max_volume;      /* 40..100 */
    int32_t  eye_limit_min;   /* 0=off */
    uint8_t  flip_180;
    uint8_t  story_bookmarks[16];
    int32_t  extra_scores[12];
} app_profile_t;

typedef enum {
    AI_PROV_XIAOZHI   = 0,
    AI_PROV_DEEPSEEK  = 1,
    AI_PROV_QWEN      = 2,
    AI_PROV_DOUBAO    = 3,
    AI_PROV_SILICON   = 4,
    AI_PROV_CUSTOM    = 5,
} app_ai_provider_t;

typedef struct {
    uint32_t magic;
    char     wifi_ssid[33];
    char     wifi_pass[65];
    char     child_name[28];
    uint8_t  age_mode;
    uint8_t  ai_provider;
    char     ai_url[144];
    char     ai_key[144];
    char     ai_model[64];
    uint8_t  tts_enabled;
    char     tts_url[144];
    char     tts_key[144];
    char     tts_model[64];
    char     tts_voice[64];
    char     xiaozhi_uuid[40];
    uint32_t ai_story_seq;
} app_net_cfg_t;

extern app_profile_t g_prof;
extern app_net_cfg_t g_net_cfg;

void app_profile_load(void);
void app_profile_save(void);
void app_net_cfg_load(void);
void app_net_cfg_save(void);
void app_get_device_mac_str(char *out18);
const char *app_ai_provider_label(uint8_t prov);

/* WiFi STA 生命周期 */
bool app_wifi_has_credentials(void);
bool app_wifi_connect_sta(int timeout_ms, char *ip_out, int ip_out_len);
void app_wifi_shutdown(void);

int  app_eye_mins_left(void);
void app_eye_reset_session(void);

/* 配网 + 待机页 */
void app_wifi_provision_run(bool focus_ai_tab);
void app_enter_sleep_clock(void);

/* 功能入口 */
void app_todo_run(void);
void app_recorder_run(void);
void app_reader_run(void);
void app_xiaozhi_run(void);

/* 统一状态栏（时间 / 标题 / 电量 + 细线），各页面共用 */
void app_draw_status_bar(const char *title);

#ifdef __cplusplus
}
#endif

/* Active authenticated Web session defers automatic sleep; manual sleep closes it. */
bool app_web_is_active(void);
void app_web_close(void);
