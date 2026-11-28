#include "app_common.h"
#include "app_visual.h"
#include "app_reader.h"
#include "bsp_ttf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "nvs.h"
#include "esp_heap_caps.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"

static const char *TAG = "READER";

#define READER_MAX_FILES    64
#define READER_MAX_BYTES    (4 * 1024 * 1024)   /* 最多读 4MB 进 PSRAM */
#define READER_MAX_PAGES    2048

/* GBK -> Unicode 映射表（tools/gen_gbk_table.py 生成） */
extern const uint8_t gbk_table_bin_start[] asm("_binary_gbk_table_bin_start");
extern const uint8_t gbk_table_bin_end[]   asm("_binary_gbk_table_bin_end");

static char s_read_title[96] = "阅读";
static char s_enc_name[24] = "UTF-8";

static char s_files[READER_MAX_FILES][96];
static int  s_file_count = 0;
static long s_file_sizes[READER_MAX_FILES];   /* 各文件大小（字节） */

/* 阅读状态 */
static char       *s_book = NULL;
static size_t      s_book_cap = 0;
static const char *s_page_ptr[READER_MAX_PAGES];
static int         s_cur_page = 0;
static int         s_page_count = 0;

typedef struct { uint32_t version,hash,offset,page; char path[96]; } reader_mark_t;
static int s_last_pages[READER_MAX_FILES];
static int s_current_file=-1, s_saved_page=-1;
static uint32_t s_content_hash;
static uint32_t reader_hash(const char *text) {
    uint32_t hash=2166136261u;
    for(const unsigned char *p=(const unsigned char *)text;*p;p++)hash=(hash^*p)*16777619u;
    return hash;
}
static bool reader_mark_load(const char *path,reader_mark_t *mark) {
    nvs_handle_t h; if(nvs_open("reader",NVS_READONLY,&h)!=ESP_OK)return false;
    char key[16];snprintf(key,sizeof(key),"b%08lx",(unsigned long)reader_hash(path));
    size_t len=sizeof(*mark); esp_err_t err=nvs_get_blob(h,key,mark,&len);nvs_close(h);
    return err==ESP_OK && len==sizeof(*mark) && mark->version==1 && memchr(mark->path,0,sizeof(mark->path)) && !strcmp(mark->path,path) && mark->page<READER_MAX_PAGES;
}
static void reader_mark_save(void) {
    if(!s_book || s_current_file<0 || s_saved_page==s_cur_page)return;
    reader_mark_t mark={.version=1,.hash=s_content_hash,.offset=(uint32_t)(s_page_ptr[s_cur_page]-s_book),.page=s_cur_page};
    snprintf(mark.path,sizeof(mark.path),"%s",s_files[s_current_file]);
    nvs_handle_t h; if(nvs_open("reader",NVS_READWRITE,&h)!=ESP_OK)return;
    char key[16];snprintf(key,sizeof(key),"b%08lx",(unsigned long)reader_hash(mark.path));
    esp_err_t err=nvs_set_blob(h,key,&mark,sizeof(mark)); if(err==ESP_OK)err=nvs_commit(h); nvs_close(h);
    if(err==ESP_OK){s_saved_page=s_cur_page;s_last_pages[s_current_file]=s_cur_page+1;}
    else ESP_LOGW(TAG,"reading progress save failed: %s",esp_err_to_name(err));
}

/* ---------------- 文件列表 ---------------- */

/* 递归扫描目录（深度限制），收集 .txt 文件 */
static void reader_scan_dir(const char *dir, int depth)
{
    if (depth > 3 || s_file_count >= READER_MAX_FILES) return;

    DIR *d = opendir(dir);
    if (!d) return;

    struct dirent *e;
    while ((e = readdir(d)) != NULL && s_file_count < READER_MAX_FILES) {
        if (e->d_name[0] == '.') continue;

        char full[160];
        snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);

        struct stat st;
        if (stat(full, &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            reader_scan_dir(full, depth + 1);       /* 子目录继续找 */
            continue;
        }

        size_t len = strlen(e->d_name);
        if (len > 4 && strcasecmp(e->d_name + len - 4, ".txt") == 0) {
            snprintf(s_files[s_file_count], sizeof(s_files[s_file_count]),
                     "%s", full);
            s_file_sizes[s_file_count] = (long)st.st_size;
            reader_mark_t mark; s_last_pages[s_file_count]=reader_mark_load(full,&mark)?(int)mark.page+1:0;
            s_file_count++;
        }
    }
    closedir(d);
}

static void reader_list(void)
{
    s_file_count = 0;
    reader_scan_dir(bsp_storage_get_root(), 0);
}

static void reader_draw_list(int sel)
{
    gfx_clear(GFX_WHITE);
    app_draw_status_bar("阅读");

    if (s_file_count == 0) {
        gfx_draw_text_center(GFX_W / 2, 120, "没有找到 txt 文件", FONT_24, GFX_BLACK);

        char info[200];
        snprintf(info, sizeof(info), "存储：%s", bsp_storage_get_medium_label());
        gfx_draw_text_center(GFX_W / 2, 158, info, FONT_16, GFX_BLACK);
        snprintf(info, sizeof(info), "扫描：%s", bsp_storage_get_root());
        gfx_draw_text_center(GFX_W / 2, 182, info, FONT_16, GFX_BLACK);

        /* SD 挂载诊断 */
        const char *diag = bsp_storage_get_diag();
        gfx_draw_text_center(GFX_W / 2, 220, "SD探测:", FONT_16, GFX_BLACK);
        gfx_draw_paragraph(24, 246, GFX_W - 48, 120, 4,
                           (diag && diag[0]) ? diag : "未探测", FONT_16, GFX_BLACK, NULL);

        /* 根目录内容 */
        gfx_draw_text_center(GFX_W / 2, 360, "根目录内容：", FONT_16, GFX_BLACK);
        DIR *d = opendir(bsp_storage_get_root());
        if (d) {
            int shown = 0;
            struct dirent *e;
            while ((e = readdir(d)) != NULL && shown < 3) {
                if (e->d_name[0] == '.') continue;
                char line[120];
                snprintf(line, sizeof(line), "%s", e->d_name);
                gfx_draw_text_center(GFX_W / 2, 384 + shown * 24, line, FONT_16, GFX_BLACK);
                shown++;
            }
            if (shown == 0) gfx_draw_text_center(GFX_W / 2, 384, "(空)", FONT_16, GFX_BLACK);
            closedir(d);
        } else {
            gfx_draw_text_center(GFX_W / 2, 384, "(打不开)", FONT_16, GFX_BLACK);
        }
    } else {
        /* 图书列表：与主菜单一致的风格 —— 无底色，选中用粗下划线强调，横向细线分隔 */
        const int row_h = 70;
        const int top = 66;
        int start=sel>=5?sel-4:0;
        ui_scroll(start,5,s_file_count,66,350);
        for (int row = 0; row < 5; row++) {
            int i=start+row;
            if (i >= s_file_count) break;
            int y = top + row * row_h;
            bool focus = (i == sel);
            const char *name = strrchr(s_files[i], '/');
            name = name ? name + 1 : s_files[i];

            gfx_draw_text(48, y + (row_h - 12 - 28) / 2, name, FONT_24, GFX_BLACK);

            /* 文件名最右侧：文件大小（MB） */
            char szbuf[48];
            long bytes = s_file_sizes[i];
            if (bytes >= 1024 * 1024) {
                snprintf(szbuf, sizeof(szbuf), "%.1fMB", (float)bytes / (1024.0f * 1024.0f));
            } else if (bytes >= 1024) {
                snprintf(szbuf, sizeof(szbuf), "%.0fKB", (float)bytes / 1024.0f);
            } else {
                snprintf(szbuf, sizeof(szbuf), "%ldB", bytes);
            }
            if(s_last_pages[i])snprintf(szbuf,sizeof(szbuf),"上次第%d页",s_last_pages[i]);
            int sw = gfx_measure_text(szbuf, FONT_16);
            gfx_draw_text(GFX_W - 48 - sw, y + (row_h - 12 - 28) / 2 + 4, szbuf, FONT_16, GFX_BLACK);

            if (focus) {
                gfx_fill_rect(40,y+row_h-16,GFX_W-80,3,GFX_BLACK);  /* 粗线 = 选中 */
            } else {
                ui_dash(40, y + row_h - 16, GFX_W - 80);         /* 细线 = 分隔 */
            }
        }
    }

    gfx_hline(0, GFX_H - 44, GFX_W, GFX_BLACK);
    gfx_draw_text(24, GFX_H - 34, "中键打开 · 拨轮选择 · BOOT返回", FONT_16, GFX_BLACK);
}

/* ---------------- 编码转换：GBK -> UTF-8 ---------------- */

/* O(1) 查找表：65536 个 uint16，索引 = GBK 双字节码，值 = Unicode 码点（0=无）。
 * 一次性从 gbk_table.bin 建成，避免每次转码都做二分查找（大文件转码慢的主因）。 */
static uint16_t *s_gbk_fast = NULL;

static void gbk_fast_init(void)
{
    if (s_gbk_fast) return;
    const uint8_t *p = gbk_table_bin_start;
    if (memcmp(p, "GBKT", 4) != 0) return;
    uint32_t count;
    memcpy(&count, p + 4, 4);
    const uint16_t *codes = (const uint16_t *)(p + 8);
    const uint16_t *unis  = (const uint16_t *)(p + 8 + count * 2);

    s_gbk_fast = (uint16_t *)heap_caps_calloc(65536, sizeof(uint16_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_gbk_fast) return;   /* 分配失败则回退二分查找 */

    for (uint32_t i = 0; i < count; i++) {
        s_gbk_fast[codes[i]] = unis[i];
    }
}

/* 查找 GBK 双字节码对应的 Unicode 码点，找不到返回 0 */
static uint16_t gbk_lookup(uint16_t code)
{
    if (s_gbk_fast) return s_gbk_fast[code];
    /* 回退：二分查找（首次调用前未建表时） */
    const uint8_t *p = gbk_table_bin_start;
    if (memcmp(p, "GBKT", 4) != 0) return 0;
    uint32_t count;
    memcpy(&count, p + 4, 4);
    const uint16_t *codes = (const uint16_t *)(p + 8);
    const uint16_t *unis  = (const uint16_t *)(p + 8 + count * 2);
    uint32_t lo = 0, hi = count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (codes[mid] == code) return unis[mid];
        if (codes[mid] < code) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

/* 判断是否是合法 UTF-8 */
static bool utf8_is_valid(const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        if (c < 0x80) { i++; continue; }
        size_t need;
        if ((c & 0xE0) == 0xC0) need = 1;
        else if ((c & 0xF0) == 0xE0) need = 2;
        else if ((c & 0xF8) == 0xF0) need = 3;
        else return false;
        if (i + need >= n) return false;
        for (size_t k = 1; k <= need; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return false;
        }
        i += need + 1;
    }
    return true;
}

/* GBK 原地转 UTF-8。src 是 s_book（已预留 1.5 倍空间），转码后内容覆盖回 s_book。
 * 返回转码后长度，失败返回 0。不额外分配 buffer（避免 PSRAM 峰值超限）。 */
static size_t gbk_to_utf8_inplace(char *src, size_t n)
{
    gbk_fast_init();

    /* 从后往前转码，输出写到缓冲区末尾（UTF-8 比 GBK 长，后往前不覆盖未处理的输入） */
    size_t in = n;          /* 输入游标（从末尾） */
    size_t out = s_book_cap; /* 输出游标（从缓冲区末尾） */

    while (in > 0) {
        if (((n - in) & 0x1FFF) == 0) esp_task_wdt_reset();

        /* 取上一个字符 */
        uint8_t c = (uint8_t)src[in - 1];
        size_t cbytes;
        uint32_t uni;

        if (c < 0x80) {
            uni = c;
            cbytes = 1;
        } else if (in >= 2) {
            uint16_t code = (uint16_t)(((uint8_t)src[in - 2] << 8) | c);
            uint16_t u = gbk_lookup(code);
            if (u) {
                uni = u;
                cbytes = 2;
            } else {
                uni = '?';
                cbytes = 1;
            }
        } else {
            uni = '?';
            cbytes = 1;
        }

        /* 写出 UTF-8（从 out 往前） */
        if (uni < 0x80) {
            out -= 1;
            src[out] = (char)uni;
        } else if (uni < 0x800) {
            out -= 2;
            src[out]     = (char)(0xC0 | (uni >> 6));
            src[out + 1] = (char)(0x80 | (uni & 0x3F));
        } else {
            out -= 3;
            src[out]     = (char)(0xE0 | (uni >> 12));
            src[out + 1] = (char)(0x80 | ((uni >> 6) & 0x3F));
            src[out + 2] = (char)(0x80 | (uni & 0x3F));
        }

        in -= cbytes;
        if (out < in) {
            /* 空间不足（理论不会发生，1.5 倍预留足够）；返回失败 */
            return 0;
        }
    }

    /* 把结果 memmove 到开头 */
    size_t total = s_book_cap - out;
    if (out != 0) {
        memmove(src, src + out, total);
    }
    src[total] = '\0';
    return total;
}

/* UTF-16 -> UTF-8 转换（le=1 小端 / le=0 大端），返回新缓冲区 */
static char *utf16_to_utf8(const uint8_t *src, size_t n, int le, size_t *out_len)
{
    size_t units = n / 2;
    char *out = (char *)heap_caps_malloc(units * 3 + 16, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) return NULL;

    size_t o = 0;
    for (size_t i = 0; i < units; i++) {
        if ((i & 0xFFF) == 0) esp_task_wdt_reset();
        uint16_t u = le ? (uint16_t)(src[2 * i] | (src[2 * i + 1] << 8))
                        : (uint16_t)((src[2 * i] << 8) | src[2 * i + 1]);
        if (u == 0) continue;                       /* UTF-16 的 0x0000 跳过 */
        if (u >= 0xD800 && u < 0xDC00 && i + 1 < units) {
            /* 高代理 + 低代理 -> 增补平面 */
            uint16_t lo = le ? (uint16_t)(src[2 * (i + 1)] | (src[2 * (i + 1) + 1] << 8))
                             : (uint16_t)((src[2 * (i + 1)] << 8) | src[2 * (i + 1) + 1]);
            if (lo >= 0xDC00 && lo < 0xE000) {
                uint32_t cp = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                out[o++] = (char)(0xF0 | (cp >> 18));
                out[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                out[o++] = (char)(0x80 | (cp & 0x3F));
                i++;
                continue;
            }
        }
        if (u < 0x80) {
            out[o++] = (char)u;
        } else if (u < 0x800) {
            out[o++] = (char)(0xC0 | (u >> 6));
            out[o++] = (char)(0x80 | (u & 0x3F));
        } else {
            out[o++] = (char)(0xE0 | (u >> 12));
            out[o++] = (char)(0x80 | ((u >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (u & 0x3F));
        }
    }
    out[o] = '\0';
    if (out_len) *out_len = o;
    return out;
}

/* ---------------- 打开书籍 ---------------- */

/* 在图书列表页的选中书名下方画进度条（细线 + 填充表示进度） */
static void reader_draw_loading_in_list(const char *name, int sel, int pct)
{
    gfx_clear(GFX_WHITE);
    app_draw_status_bar("阅读");

    const int row_h = 70;
    const int top = 66;

    for (int i = 0; i < 5; i++) {
        if (i >= s_file_count) break;
        int y = top + i * row_h;
        bool focus = (i == sel);
        const char *n = strrchr(s_files[i], '/');
        n = n ? n + 1 : s_files[i];

        gfx_draw_text(48, y + (row_h - 12 - 28) / 2, n, FONT_24, GFX_BLACK);

        const int bx = 40;
        if (focus) {
            /* 选中行：下方用填充线显示加载进度（0% 只画细线，>0% 按比例填充黑条） */
            const int bw = GFX_W - 80, bh = 6, by = y + row_h - 18;
            gfx_hline(bx, by, bw, GFX_BLACK);   /* 底部细线 */
            if (pct > 0) {
                int fill_w = bw * pct / 100;
                if (fill_w > 0) gfx_fill_rect(bx, by - 2, fill_w, bh, GFX_BLACK);
            }
            char pctbuf[16];
            snprintf(pctbuf, sizeof(pctbuf), "%d%%", pct);
            gfx_draw_text(GFX_W - 100, y + 6, pctbuf, FONT_16, GFX_BLACK);
        } else {
            gfx_hline(bx, y + row_h - 16, GFX_W - 80, GFX_BLACK);  /* 细线 = 分隔 */
        }
    }

    gfx_hline(0, GFX_H - 44, GFX_W, GFX_BLACK);
    gfx_draw_text(24, GFX_H - 34, "加载中 · 请稍候", FONT_16, GFX_BLACK);

    /* 局部刷新（无黑闪） */
    bsp_epd_smart_present(gfx_get_fb(), false);
}

static bool reader_open(int idx)
{
    if (idx < 0 || idx >= s_file_count) return false;

    FILE *fp = fopen(s_files[idx], "rb");
    if (!fp) return false;

    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > READER_MAX_BYTES) { fclose(fp); return false; }

    /* 预留 1.5 倍空间：GBK→UTF8 原地转码需要膨胀空间（避免第二块 buffer 导致 PSRAM 峰值超限） */
    size_t cap = (size_t)sz + (size_t)sz / 2 + 32;
    s_book = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_book) { fclose(fp); return false; }
    s_book_cap = cap;

    /* 分块读 + 进度条 + 喂狗：慢速 SD 卡（降频档）读大文件可能阻塞几十秒 */
    const char *base_name = strrchr(s_files[idx], '/');
    base_name = base_name ? base_name + 1 : s_files[idx];
    snprintf(s_read_title,sizeof(s_read_title),"%s",base_name);

    /* 先画一版 0%（full 刷新，干净），之后按时间节流局部刷新进度条 */
    reader_draw_loading_in_list(base_name, idx, 0);
    bsp_epd_smart_present(gfx_get_fb(), true);

    size_t got = 0;
    int last_pct = -1;
    int64_t last_refresh_us = esp_timer_get_time();
    while (got < (size_t)sz) {
        size_t n = ((size_t)sz - got > 32768) ? 32768 : ((size_t)sz - got);
        size_t r = fread(s_book + got, 1, n, fp);
        if (r == 0) break;
        got += r;
        esp_task_wdt_reset();
        int pct = (int)((uint64_t)got * 100ULL / (uint64_t)sz);
        /* 时间节流：最短 1 秒刷一次，且百分比至少 +5，大幅减少刷新次数 */
        int64_t now_us = esp_timer_get_time();
        if ((pct >= last_pct + 5 || pct == 100) && (now_us - last_refresh_us >= 1000000)) {
            reader_draw_loading_in_list(base_name, idx, pct);
            last_pct = pct;
            last_refresh_us = now_us;
        }
    }
    fclose(fp);
    s_book[got] = '\0';

    /* 编码检测：UTF-16 BOM 最优先（不会被误判），其次 UTF-8 校验，最后按 GBK */
    snprintf(s_enc_name, sizeof(s_enc_name), "UTF-8");
    bool has_bom = (got >= 3 && (uint8_t)s_book[0] == 0xEF &&
                    (uint8_t)s_book[1] == 0xBB && (uint8_t)s_book[2] == 0xBF);

    bool utf8_ok = utf8_is_valid((const uint8_t *)s_book + (has_bom ? 3 : 0),
                                 got - (has_bom ? 3 : 0));

    /* UTF-16 检测：BOM，或前 32 字节里 0x00 占比很高（CJK 文本高字节模式） */
    bool le = false;
    bool is_utf16 = false;
    if (got >= 2) {
        if ((uint8_t)s_book[0] == 0xFF && (uint8_t)s_book[1] == 0xFE) { is_utf16 = true; le = true; }
        else if ((uint8_t)s_book[0] == 0xFE && (uint8_t)s_book[1] == 0xFF) { is_utf16 = true; le = false; }
        else {
            /* 无 BOM 的启发式：前 64 字节中 0x00 比例 > 30% 则视为 UTF-16BE（中文常见） */
            int zeros = 0;
            int probe = got < 64 ? (int)got : 64;
            for (int k = 1; k < probe; k += 2) {
                if (s_book[k] == 0x00) zeros++;
            }
            if (probe >= 16 && zeros > (probe / 2) * 3 / 10) { is_utf16 = true; le = false; }
        }
    }

    if (is_utf16) {
        size_t body = 0;                    /* BOM 占 2 字节 */
        size_t newlen = 0;
        char *conv = utf16_to_utf8((const uint8_t *)s_book + body + 2, got - 2, le, &newlen);
        if (conv) {
            heap_caps_free(s_book);
            s_book = conv;
            snprintf(s_enc_name, sizeof(s_enc_name), le ? "UTF16LE" : "UTF16BE");
            ESP_LOGI(TAG, "UTF-16%s 编码，已转换 (%u 字元)", le ? "LE" : "BE", (unsigned)newlen);
        }
    } else if (!utf8_ok) {
        size_t newlen = gbk_to_utf8_inplace(s_book, got);
        if (newlen > 0) {
            snprintf(s_enc_name, sizeof(s_enc_name), "GBK→UTF8");
            ESP_LOGI(TAG, "检测到 GBK 编码，已原地转换 (%u -> %u 字节)",
                     (unsigned)got, (unsigned)newlen);
        }
    } else if (has_bom) {
        memmove(s_book, s_book + 3, got - 2);
        snprintf(s_enc_name, sizeof(s_enc_name), "UTF-8(BOM)");
    }

    memset(s_page_ptr, 0, sizeof(s_page_ptr));
    s_page_ptr[0] = s_book;
    s_cur_page = 0;
    s_page_count = 1;
    s_current_file=idx;s_saved_page=-1;s_content_hash=reader_hash(s_book);
    reader_mark_t mark;
    if(reader_mark_load(s_files[idx],&mark) && mark.hash==s_content_hash && mark.offset<strlen(s_book)) {
        for(uint32_t page=0;page<mark.page;page++) {
            const char *next=NULL;
            gfx_draw_paragraph(32,62,GFX_W-64,GFX_H-118,8,s_page_ptr[page],FONT_24,GFX_BLACK,&next);
            if(!next || next<=s_page_ptr[page] || !*next)break;
            s_page_ptr[page+1]=next;s_cur_page=page+1;s_page_count=s_cur_page+1;
            esp_task_wdt_reset();
        }
        ESP_LOGI(TAG,"restored reading page=%d",s_cur_page+1);
    }
    return true;
}

static void reader_close(void)
{
    reader_mark_save();
    s_current_file=-1;
    if (s_book) { heap_caps_free(s_book); s_book = NULL; }
    s_page_count = 0;
    s_cur_page = 0;
}

static void reader_draw_page(void)
{
    gfx_clear(GFX_WHITE);   /* 先清屏，否则列表/进度条画面残留叠加 */

    /* 标题栏显示字体来源 + 编码 */
    char hdr[96];
    snprintf(hdr,sizeof(hdr),"%s",s_read_title);
    app_draw_status_bar(hdr);
    reader_mark_save();
    const char *cur = s_page_ptr[s_cur_page];
    const char *next = NULL;
    int lines=gfx_draw_paragraph(32,62,GFX_W-64,GFX_H-118,8,cur,FONT_24,GFX_BLACK,&next);
    int step=bsp_ttf_line_height(24,8);
    for(int i=0;i<lines && 62+(i+1)*step-3<GFX_H-44;i++) ui_dash(32,62+(i+1)*step-3,GFX_W-64);

    /* 记录下一页指针（懒加载） */
    if (next && s_cur_page + 1 < READER_MAX_PAGES) {
        if (s_page_ptr[s_cur_page + 1] == NULL || s_cur_page + 1 >= s_page_count) {
            s_page_ptr[s_cur_page + 1] = next;
            s_page_count = s_cur_page + 2;
        }
    }

    gfx_hline(0, GFX_H - 44, GFX_W, GFX_BLACK);
    char progress[64]; snprintf(progress,sizeof(progress),"第 %d 页",s_cur_page+1);
    gfx_draw_text(32,GFX_H-32,progress,FONT_16,GFX_BLACK);
    gfx_draw_text(GFX_W-290,GFX_H-32,"拨轮翻页 · BOOT书架",FONT_16,GFX_BLACK);
}

void app_reader_run(void)
{
    if (!bsp_sdcard_is_mounted()) {
        bsp_sdcard_try_mount();      /* 进来先确保存储已挂载 */
    }
    reader_list();

    int sel = 0;
    bool first = true;
    bool reading = false;

    while (1) {
        if (!reading) {
            reader_draw_list(sel);
            bsp_epd_smart_present(gfx_get_fb(), true);
            first = false;

            bsp_key_t k = bsp_input_wait(30000);
            if (k == KEY_BACK) {
                break;
            } else if (k == KEY_PREV) {
                if (sel > 0) sel--;
                bsp_audio_sfx(SFX_WHEEL_TICK);
            } else if (k == KEY_NEXT) {
                if (sel < s_file_count - 1) sel++;
                bsp_audio_sfx(SFX_WHEEL_TICK);
            } else if (k == KEY_OK) {
                if (reader_open(sel)) {
                    reading = true;
                    first = true;
                } else {
                    bsp_audio_sfx(SFX_WRONG);
                }
            }
        } else {
            reader_draw_page();
            bsp_epd_smart_present(gfx_get_fb(), true);
            first = false;

            bsp_key_t k = bsp_input_wait(30000);
            if (k == KEY_BACK) {
                reader_close();
                reading = false;
                first = true;
            } else if (k == KEY_PREV) {
                if (s_cur_page > 0) { s_cur_page--; first = true; }
                bsp_audio_sfx(SFX_PAGE_TURN);
            } else if (k == KEY_NEXT) {
                if (s_cur_page + 1 < s_page_count) {
                    s_cur_page++;
                    first = true;
                    bsp_audio_sfx(SFX_PAGE_TURN);
                }
            }
        }
    }
    reader_close();
}

void app_reader_describe_books(char *out, size_t cap)
{
    if (!out || !cap) return;
    reader_list();
    size_t used = 0;
    out[0] = 0;
    for (int i = 0; i < s_file_count; ++i) {
        const char *name = strrchr(s_files[i], '/');
        int n = snprintf(out + used, cap - used, "%s\n", name ? name + 1 : s_files[i]);
        if (n < 0 || (size_t)n >= cap - used) break;
        used += n;
    }
    if (!s_file_count) snprintf(out, cap, "没有找到本地 txt 书籍");
}
