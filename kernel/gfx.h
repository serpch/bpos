#ifndef BPOS_GFX_H
#define BPOS_GFX_H

#include "types.h"

#define GFX_W 800
#define GFX_H 600
#define GFX_TRANSPARENT 0xFF000000u     // «цвет фона» для текста без фона

#define RGB(r, g, b) (((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))

int  gfx_init(void);            // 0 — BGA найден, back buffer выделен
int  gfx_enter(void);           // включить 800x600x32
void gfx_leave(void);           // вернуть текстовый режим VGA

void gfx_fill(int x, int y, int w, int h, u32 color);
void gfx_frame(int x, int y, int w, int h, u32 color);   // контур 1 px
void gfx_blit(int x, int y, int w, int h, const u32* src);   // картинка с обрезкой
void gfx_char(int x, int y, char c, u32 fg, u32 bg);    // 8x16, шрифт BIOS
void gfx_text(int x, int y, const char* s, u32 fg, u32 bg);
void gfx_cursor(int x, int y);  // стрелка мыши
void gfx_flip(void);            // back buffer -> экран

#endif
