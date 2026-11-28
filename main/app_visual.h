#pragma once
#include "app_common.h"
static inline void ui_dash(int x,int y,int w) { for(int i=0;i<w;i+=10) gfx_hline(x+i,y,w-i<5?w-i:5,GFX_BLACK); }
static inline void ui_footer(const char *hint) { gfx_hline(32,GFX_H-44,GFX_W-64,GFX_BLACK); gfx_draw_text(32,GFX_H-32,hint,FONT_16,GFX_BLACK); }

static inline void ui_scroll(int first,int visible,int total,int top,int height) {
 if(total<=visible || total<=0)return;
 gfx_vline(GFX_W-17,top,height,GFX_BLACK);
 int h=height*visible/total;if(h<12)h=12;
 int y=top+(height-h)*first/(total-visible);
 gfx_fill_rect(GFX_W-20,y,7,h,GFX_BLACK);
}
