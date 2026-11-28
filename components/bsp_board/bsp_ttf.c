#include "bsp_ttf.h"
#include "bsp_board.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_heap_caps.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

static const char *TAG = "BSP_TTF";

/* ---- 字形缓存 ---- */
#define CACHE_SLOTS     384
#define GLYPH_MAX_PX    48          /* 单字形最大 48x48 */
#define GLYPH_BYTES     (((GLYPH_MAX_PX + 7) / 8) * GLYPH_MAX_PX)

typedef struct {
    uint32_t cp;
    int16_t  px;
    int16_t  w, h;              /* 实际位图尺寸 */
    int16_t  xoff, yoff;        /* 相对基线/原点的偏移 */
    int16_t  advance;           /* 步进 */
    uint32_t last_used;
    bool     valid;
    uint8_t  bmp[GLYPH_BYTES];  /* 1bpp，行宽 (w+7)/8 */
} glyph_slot_t;

static uint8_t       *s_font_buf = NULL;
static stbtt_fontinfo s_font;
static bool           s_ready = false;
static char           s_name[64] = "";
static glyph_slot_t  *s_cache = NULL;
static uint32_t       s_tick = 0;

static void *ttf_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = malloc(n);
    return p;
}

bool bsp_ttf_ready(void) { return s_ready; }
const char *bsp_ttf_name(void) { return s_name; }

/* 在 <storage>/fonts/ 下找第一个 .ttf / .otf 并加载 */
static bool try_load(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;

    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > BSP_TTF_MAX_SIZE) {
        ESP_LOGW(TAG, "%s 大小不合适: %ld", path, sz);
        fclose(fp);
        return false;
    }

    s_font_buf = (uint8_t *)ttf_alloc((size_t)sz);
    if (!s_font_buf) { fclose(fp); return false; }
    size_t got = fread(s_font_buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) {
        heap_caps_free(s_font_buf);
        s_font_buf = NULL;
        return false;
    }

    int off = stbtt_GetFontOffsetForIndex(s_font_buf, 0);
    if (off < 0 || !stbtt_InitFont(&s_font, s_font_buf, off)) {
        ESP_LOGW(TAG, "字体解析失败: %s", path);
        heap_caps_free(s_font_buf);
        s_font_buf = NULL;
        return false;
    }

    const char *base = strrchr(path, '/');
    snprintf(s_name, sizeof(s_name), "%s", base ? base + 1 : path);
    ESP_LOGI(TAG, "TTF 已加载: %s (%ld 字节)", s_name, sz);
    return true;
}

bool bsp_ttf_init(void)
{
    if (s_ready) return true;

    if (!s_cache) {
        s_cache = (glyph_slot_t *)ttf_alloc(sizeof(glyph_slot_t) * CACHE_SLOTS);
        if (!s_cache) return false;
        memset(s_cache, 0, sizeof(glyph_slot_t) * CACHE_SLOTS);
    }

    if (!bsp_sdcard_is_mounted()) bsp_sdcard_try_mount();

    char dir[96];
    snprintf(dir, sizeof(dir), "%s/%s", bsp_storage_get_root(), BSP_TTF_DIR);

    /* 先确保目录存在（不做递归创建，失败就算了） */
    DIR *d = opendir(dir);
    if (!d) {
        ESP_LOGW(TAG, "没有 %s 目录", dir);
        return false;
    }

    struct dirent *e;
    char found[160] = {0};
    while ((e = readdir(d)) != NULL) {
        size_t len = strlen(e->d_name);
        if (len > 4 &&
            (strcasecmp(e->d_name + len - 4, ".ttf") == 0 ||
             strcasecmp(e->d_name + len - 4, ".otf") == 0)) {
            snprintf(found, sizeof(found), "%s/%s", dir, e->d_name);
            break;
        }
    }
    closedir(d);

    if (!found[0]) {
        ESP_LOGW(TAG, "%s 下没有 .ttf", dir);
        return false;
    }

    if (!try_load(found)) return false;
    s_ready = true;
    return true;
}

/* ---- 缓存 ---- */

static glyph_slot_t *cache_find(uint32_t cp, int px)
{
    for (int i = 0; i < CACHE_SLOTS; i++) {
        if (s_cache[i].valid && s_cache[i].cp == cp && s_cache[i].px == px) {
            s_cache[i].last_used = ++s_tick;
            return &s_cache[i];
        }
    }
    return NULL;
}

static glyph_slot_t *cache_alloc_slot(void)
{
    /* 先找空位，再淘汰最久未用 */
    glyph_slot_t *lru = &s_cache[0];
    for (int i = 0; i < CACHE_SLOTS; i++) {
        if (!s_cache[i].valid) return &s_cache[i];
        if (s_cache[i].last_used < lru->last_used) lru = &s_cache[i];
    }
    lru->valid = false;
    return lru;
}

/* 光栅化一个字形到缓存 */
static glyph_slot_t *render_glyph(uint32_t cp, int px)
{
    glyph_slot_t *hit = cache_find(cp, px);
    if (hit) return hit;

    int gi = stbtt_FindGlyphIndex(&s_font, (int)cp);
    if (gi == 0) return NULL;

    float scale = stbtt_ScaleForMappingEmToPixels(&s_font, (float)px);

    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&s_font, gi, &adv, &lsb);

    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphBitmapBox(&s_font, gi, scale, scale, &x0, &y0, &x1, &y1);

    int w = x1 - x0;
    int h = y1 - y0;
    if (w <= 0 || h <= 0 || w > GLYPH_MAX_PX || h > GLYPH_MAX_PX) {
        /* 空白字形（空格）也返回一个占位，advance 有效 */
        glyph_slot_t *slot = cache_alloc_slot();
        memset(slot, 0, sizeof(*slot));
        slot->cp = cp; slot->px = (int16_t)px;
        slot->advance = (int16_t)(adv * scale + 0.5f);
        slot->valid = true;
        slot->last_used = ++s_tick;
        return slot;
    }

    unsigned char *bitmap = (unsigned char *)malloc((size_t)w * h);
    if (!bitmap) return NULL;
    stbtt_MakeGlyphBitmap(&s_font, bitmap, w, h, w, scale, scale, gi);

    glyph_slot_t *slot = cache_alloc_slot();
    memset(slot, 0, sizeof(*slot));
    slot->cp = cp;
    slot->px = (int16_t)px;
    slot->w = (int16_t)w;
    slot->h = (int16_t)h;
    slot->xoff = (int16_t)x0;
    slot->yoff = (int16_t)y0;
    slot->advance = (int16_t)(adv * scale + 0.5f);

    /* 灰度 → 1bpp 二值化（阈值 128，墨水屏黑点） */
    int row_bytes = (w + 7) / 8;
    for (int ry = 0; ry < h; ry++) {
        for (int rx = 0; rx < w; rx++) {
            if (bitmap[ry * w + rx] >= 100) {
                slot->bmp[ry * row_bytes + (rx >> 3)] |= (uint8_t)(0x80 >> (rx & 7));
            }
        }
    }
    free(bitmap);
    slot->valid = true;
    slot->last_used = ++s_tick;
    return slot;
}

bool bsp_ttf_has_glyph(uint32_t cp)
{
    if (!s_ready) return false;
    return stbtt_FindGlyphIndex(&s_font, (int)cp) != 0;
}

/* 从文本里取下一个 UTF-8 码点 */
static uint32_t next_cp(const char **p)
{
    const uint8_t *s = (const uint8_t *)*p;
    uint32_t cp;
    if (!s[0]) return 0;
    if (s[0] < 0x80) { cp = s[0]; *p += 1; }
    else if ((s[0] & 0xE0) == 0xC0) {
        cp = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        *p += 2;
    } else if ((s[0] & 0xF0) == 0xE0) {
        cp = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        *p += 3;
    } else {
        cp = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
             ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        *p += 4;
    }
    return cp;
}

/* 基线位置：让 ascent 对齐到 y */
static int baseline_offset(int y, int px)
{
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&s_font, &asc, &desc, &gap);
    float scale = stbtt_ScaleForMappingEmToPixels(&s_font, (float)px);
    return y + (int)(asc * scale + 0.5f);
}

int bsp_ttf_measure_text(const char *utf8, int px)
{
    if (!s_ready || !utf8) return 0;
    float scale = stbtt_ScaleForMappingEmToPixels(&s_font, (float)px);
    int total = 0;
    const char *p = utf8;
    while (1) {
        uint32_t cp = next_cp(&p);
        if (!cp) break;
        int gi = stbtt_FindGlyphIndex(&s_font, (int)cp);
        int adv = 0, lsb = 0;
        if (gi) stbtt_GetGlyphHMetrics(&s_font, gi, &adv, &lsb);
        else adv = (int)(px * 0.5f);
        total += (int)(adv * scale + 0.5f);
    }
    return total;
}

int bsp_ttf_draw_text(int x, int y, const char *utf8, int px, gfx_color_t fg)
{
    if (!s_ready || !utf8) return 0;

    int base = baseline_offset(y, px);
    int cx = x;
    const char *p = utf8;

    while (1) {
        uint32_t cp = next_cp(&p);
        if (!cp) break;
        if (cp == ' ') {
            cx += px / 4 + 2;
            continue;
        }

        glyph_slot_t *g = render_glyph(cp, px);
        if (!g) continue;          /* 无字形：跳过（上层可回退点阵库） */

        int row_bytes = (g->w + 7) / 8;
        for (int ry = 0; ry < g->h; ry++) {
            for (int rx = 0; rx < g->w; rx++) {
                if (g->bmp[ry * row_bytes + (rx >> 3)] & (0x80 >> (rx & 7))) {
                    gfx_pixel(cx + g->xoff + rx, base + g->yoff + ry, fg);
                }
            }
        }
        cx += g->advance;
    }
    return cx - x;
}

/* 段落排版（TTF 版）：自动换行，支持 \n。返回行数，out_next 指向下一页起点 */
int bsp_ttf_draw_paragraph(int x, int y, int max_w, int max_h, int line_gap,
                           const char *utf8, int px, gfx_color_t fg,
                           const char **out_next)
{
    if (!s_ready || !utf8) {
        if (out_next) *out_next = NULL;
        return 0;
    }

    float scale = stbtt_ScaleForMappingEmToPixels(&s_font, (float)px);
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&s_font, &asc, &desc, &gap);
    int line_h = (int)((asc - desc) * scale + 0.5f) + line_gap;
    int base_y = y + (int)(asc * scale + 0.5f);

    int cx = x, cy = base_y, lines = 1;
    const char *p = utf8;

    while (1) {
        const char *before = p;
        uint32_t cp = next_cp(&p);
        if (!cp) break;

        if (cp == '\r') continue;
        if (cp == '\n') {
            cx = x;
            cy += line_h;
            lines++;
            if (cy - (int)(asc * scale) + line_h > y + max_h) {
                if (out_next) *out_next = p;
                return lines;
            }
            continue;
        }

        int gi = stbtt_FindGlyphIndex(&s_font, (int)cp);
        int adv = 0, lsb = 0;
        if (gi) stbtt_GetGlyphHMetrics(&s_font, gi, &adv, &lsb);
        else adv = (int)(px * 0.5f);
        int cw = (int)(adv * scale + 0.5f);

        /* 换行 */
        if (cx + cw > x + max_w && cx > x) {
            cx = x;
            cy += line_h;
            lines++;
            if (cy - (int)(asc * scale) + line_h > y + max_h) {
                if (out_next) *out_next = before;
                return lines;
            }
        }

        if (gi && cp != ' ') {
            glyph_slot_t *g = render_glyph(cp, px);
            if (g) {
                int row_bytes = (g->w + 7) / 8;
                for (int ry = 0; ry < g->h; ry++) {
                    for (int rx = 0; rx < g->w; rx++) {
                        if (g->bmp[ry * row_bytes + (rx >> 3)] & (0x80 >> (rx & 7))) {
                            gfx_pixel(cx + g->xoff + rx, cy + g->yoff + ry, fg);
                        }
                    }
                }
            }
        }
        cx += cw;
    }

    if (out_next) *out_next = NULL;
    return lines;
}

int bsp_ttf_line_height(int px, int gap)
{
    if (!s_ready) return px + gap;
    int asc, desc, leading; stbtt_GetFontVMetrics(&s_font,&asc,&desc,&leading);
    float scale=stbtt_ScaleForMappingEmToPixels(&s_font,(float)px);
    return (int)((asc-desc)*scale+0.5f)+gap;
}
