#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "bsp_gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 运行时 TrueType 字体渲染（基于 stb_truetype）
 *
 * 字体文件放 SD 卡，运行时按需光栅化成 1bpp 并缓存。
 * 优点：任意字体 / 任意字号 / 不占 Flash；换字体只需换文件。
 *
 * 用法：
 *   bsp_ttf_init();                 // 自动扫描 <storage>/fonts 目录下的 .ttf
 *   bsp_ttf_draw_text(...);         // 有 TTF 就用 TTF，没有则返回 0 交给点阵字库
 */

#define BSP_TTF_DIR       "fonts"
#define BSP_TTF_MAX_SIZE  (6 * 1024 * 1024)   /* 字体文件上限 6MB（PSRAM） */

/* 尝试加载 SD 卡上的 TTF，成功返回 true */
bool bsp_ttf_init(void);

/* 是否已加载 TTF */
bool bsp_ttf_ready(void);

/* 已加载字体的名字（文件名），未加载返回 "" */
const char *bsp_ttf_name(void);

/* 渲染一行文本，返回绘制宽度 */
int bsp_ttf_draw_text(int x, int y, const char *utf8, int px, gfx_color_t fg);

/* 段落排版（自动换行），返回行数；out_next 为下一页起点（NULL 表示已到末尾） */
int bsp_ttf_draw_paragraph(int x, int y, int max_w, int max_h, int line_gap,
                           const char *utf8, int px, gfx_color_t fg,
                           const char **out_next);

/* 测量一行文本宽度 */
int bsp_ttf_measure_text(const char *utf8, int px);

/* 单个码点是否有字形（用于缺失判定） */
bool bsp_ttf_has_glyph(uint32_t cp);

#ifdef __cplusplus
}
#endif

int bsp_ttf_line_height(int px, int gap);
