#include "app_common.h"
#include "app_visual.h"
#include "app_recorder.h"
#include "app_namecard.h"
#include <time.h>

#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>

#include "esp_log.h"

static const char *TAG = "RECORDER";

#define REC_DIR         "rec"
#define REC_MAX_FILES   40
#define REC_MAX_SEC     14400   /* 单条最长 4 小时 */

static char s_files[REC_MAX_FILES][96];
static int  s_file_count = 0;
static int s_play_file=-1;
static char s_labels[REC_MAX_FILES][40];
static char s_order[REC_MAX_FILES][24];
static long s_sizes[REC_MAX_FILES];

static void rec_dir(void)
{
    static char dir[64];
    snprintf(dir, sizeof(dir), "%s/%s", bsp_storage_get_root(), REC_DIR);
    mkdir(dir, 0777);
}

static void rec_list(void)
{
    s_file_count = 0;
    static char dir[64];
    snprintf(dir, sizeof(dir), "%s/%s", bsp_storage_get_root(), REC_DIR);

    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if(e->d_name[0]=='.') continue;
        size_t len=strlen(e->d_name);
        if(len<=4 || strcasecmp(e->d_name+len-4,".wav"))continue;
        char full[192],order[24],label[40]; struct stat st;
        snprintf(full,sizeof(full),"%s/%s",dir,e->d_name);
        if(stat(full,&st)!=0 || !S_ISREG(st.st_mode))continue;
        unsigned yr,mo,day,hh,mm,ss;
        if(sscanf(e->d_name,"%4u%2u%2u_%2u%2u%2u.wav",&yr,&mo,&day,&hh,&mm,&ss)==6) {
            snprintf(order,sizeof(order),"%04u%02u%02u%02u%02u%02u",yr,mo,day,hh,mm,ss);
            snprintf(label,sizeof(label),"%04u-%02u-%02u %02u:%02u:%02u",yr,mo,day,hh,mm,ss);
        } else {
            struct tm tm; time_t stamp=st.st_mtime+app_namecard_get_tz_offset()*60;
            localtime_r(&stamp,&tm);
            strftime(order,sizeof(order),"%Y%m%d%H%M%S",&tm);
            strftime(label,sizeof(label),"%Y-%m-%d %H:%M:%S",&tm);
        }
        int pos=0; while(pos<s_file_count && strcmp(s_order[pos],order)>=0)pos++;
        if(pos>=REC_MAX_FILES)continue;
        int last=s_file_count<REC_MAX_FILES?s_file_count:REC_MAX_FILES-1;
        for(int j=last;j>pos;j--) {
            memcpy(s_files[j],s_files[j-1],sizeof(s_files[j]));
            memcpy(s_labels[j],s_labels[j-1],sizeof(s_labels[j]));
            memcpy(s_order[j],s_order[j-1],sizeof(s_order[j])); s_sizes[j]=s_sizes[j-1];
        }
        snprintf(s_files[pos],sizeof(s_files[pos]),"%s",full);
        snprintf(s_labels[pos],sizeof(s_labels[pos]),"%s",label);
        snprintf(s_order[pos],sizeof(s_order[pos]),"%s",order); s_sizes[pos]=st.st_size;
        if(s_file_count<REC_MAX_FILES)s_file_count++;
    }
    closedir(d);
}

static void rec_draw(int sel)
{
    gfx_clear(GFX_WHITE);
    app_draw_status_bar("录音");

    char count[40]; snprintf(count,sizeof(count),"共 %d 段录音",s_file_count);

    gfx_draw_text(56,98,"开始录音",FONT_24,GFX_BLACK);
    if(sel==0) gfx_fill_rect(32,136,GFX_W-64,3,GFX_BLACK);
    ui_dash(32,136,GFX_W-64);
    int start = sel > 5 ? sel-5 : 0;
    for(int row=0;row<5 && start+row<s_file_count;row++) {
        int i=start+row,y=150+row*54;
        const char *name=strrchr(s_files[i],'/'); name=name?name+1:s_files[i];
        if(i==sel-1) gfx_fill_rect(32,y+40,GFX_W-64,3,GFX_BLACK);
        gfx_draw_text(56,y,s_labels[i],FONT_24,GFX_BLACK);
        char size[32];
        if(s_sizes[i]>=1024*1024)snprintf(size,sizeof(size),"%.1f MB",s_sizes[i]/1048576.0);
        else snprintf(size,sizeof(size),"%.1f KB",s_sizes[i]/1024.0);
        int sw=gfx_measure_text(size,FONT_16);
        gfx_draw_text(GFX_W-80-sw,y+4,size,FONT_16,GFX_BLACK);
        ui_dash(32,y+40,GFX_W-64);
        if(i==s_play_file && bsp_audio_is_playing()) {
            int progress=bsp_audio_get_wav_progress_permille();
            gfx_fill_rect(32,y+40,(GFX_W-64)*progress/1000,3,GFX_BLACK);
            int x=GFX_W-52;
            if(bsp_audio_is_paused()) { gfx_fill_rect(x,y+4,4,16,GFX_BLACK); gfx_fill_rect(x+8,y+4,4,16,GFX_BLACK); }
            else { for(int d=0;d<12;d++) gfx_vline(x+d,y+2+d/2,20-d,GFX_BLACK); }
        }
    }
    ui_scroll(start,5,s_file_count,150,270);
    ui_footer("拨轮选择 · 中键确认 · BOOT返回");
    gfx_draw_text(GFX_W-32-gfx_measure_text(count,FONT_24),GFX_H-34,count,FONT_24,GFX_BLACK);
}

static void rec_do_record(void)
{
    /* 阻塞式录音，先画提示 */
    gfx_clear(GFX_WHITE);
    app_draw_status_bar("录音");
    gfx_fill_circle(GFX_W/2-85,170,6,GFX_BLACK);
    gfx_draw_text_center(GFX_W/2,195,"正在录音",FONT_36,GFX_BLACK);
    gfx_draw_text_center(GFX_W/2,270,"录音文件保存到当前存储",FONT_16,GFX_BLACK);
    ui_footer("中键或 BOOT 停止录音");
    bsp_epd_present(gfx_get_fb(), EPD_REFRESH_FAST);

    bsp_rtc_time_t t;
    bsp_rtc_get_time(&t);
    struct tm tm={.tm_year=(int)t.year-1900,.tm_mon=(int)t.month-1,.tm_mday=t.day,.tm_hour=t.hour,.tm_min=t.minute,.tm_sec=t.second};
    time_t stamp=mktime(&tm)+app_namecard_get_tz_offset()*60;
    localtime_r(&stamp,&tm);
    char name[64]; strftime(name,sizeof(name),"%Y%m%d_%H%M%S.wav",&tm);
    char full[128]; snprintf(full,sizeof(full),"%s/%s/%s",bsp_storage_get_root(),REC_DIR,name);
    struct stat exists;
    for(int suffix=1;stat(full,&exists)==0 && suffix<1000;suffix++) {
        char base[40];strftime(base,sizeof(base),"%Y%m%d_%H%M%S",&tm);
        snprintf(full,sizeof(full),"%s/%s/%s_%d.wav",bsp_storage_get_root(),REC_DIR,base,suffix);
    }

    bool saved=bsp_audio_record_to_file(full,REC_MAX_SEC);
    rec_list();
    if(saved) bsp_audio_sfx(SFX_SUCCESS);
    else {
        gfx_clear(GFX_WHITE); app_draw_status_bar("录音失败");
        gfx_draw_text(32,180,"录音未成功，请检查存储或音频设备",FONT_24,GFX_BLACK);
        ui_footer("中键或 BOOT 返回"); bsp_epd_smart_present(gfx_get_fb(),true);
        bsp_key_t key; do {key=bsp_input_wait(1000);} while(key!=KEY_OK && key!=KEY_BACK);
    }
}

void app_recorder_run(void)
{
    s_play_file=-1;
    rec_dir();
    rec_list();

    int sel = 0;
    bool first = true;

    while (1) {
        rec_draw(sel);
        bsp_epd_smart_present(gfx_get_fb(), first);
        first = false;
        first = false;

        bsp_key_t k = bsp_input_wait(s_play_file>=0?2000:30000);
        if (k == KEY_BACK) {
            break;
        } else if (k == KEY_PREV) {
            if (sel > 0) sel--;
            bsp_audio_sfx(SFX_WHEEL_TICK);
        } else if (k == KEY_NEXT) {
            if (sel < s_file_count) sel++;
            bsp_audio_sfx(SFX_WHEEL_TICK);
        } else if (k == KEY_OK) {
            if (sel == 0) {
                rec_do_record();
                first = true;
            } else {
                int fi = sel - 1;
                if (fi < s_file_count) {
                    if(s_play_file==fi && bsp_audio_is_playing()) bsp_audio_toggle_pause();
                    else { s_play_file=fi; if(!bsp_audio_play_wav(s_files[fi])) s_play_file=-1; }
                }
            }
        }
    }
    bsp_audio_stop_all();
}
