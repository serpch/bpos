#ifndef BPOS_GFX_H
#define BPOS_GFX_H

#include "types.h"

#define GFX_W 1024
#define GFX_H 768
#define GFX_TRANSPARENT 0xFF000000u     // «цвет фона» для текста без фона

#define RGB(r, g, b) (((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))

// картинка с альфой: пиксели 0xAARRGGBB (прямая альфа)
struct gfx_img {
    int w, h, hot_x, hot_y;
    const u32* px;
};

// шрифты рабочего стола (fsroot/SYS/FONTS.BIN)
enum { FONT_UI = 0, FONT_BOLD = 1, FONT_MONO = 2, FONT_BIG = 3 };

int  gfx_init(void);            // 0 — BGA найден, back buffer выделен
int  gfx_enter(void);           // включить 1024x768x32
void gfx_leave(void);           // вернуть текстовый режим VGA
u32* gfx_buffer(void);          // back buffer (GFX_W * GFX_H)

void gfx_fill(int x, int y, int w, int h, u32 color);
void gfx_frame(int x, int y, int w, int h, u32 color);   // контур 1 px
void gfx_blit(int x, int y, int w, int h, const u32* src);   // картинка с обрезкой
void gfx_char(int x, int y, char c, u32 fg, u32 bg);    // 8x16, шрифт BIOS
void gfx_text(int x, int y, const char* s, u32 fg, u32 bg);
void gfx_flip(void);            // back buffer -> экран

// с прозрачностью (alpha 0..255)
void gfx_blend_rect(int x, int y, int w, int h, u32 color, u32 alpha);
void gfx_round_rect(int x, int y, int w, int h, int r, u32 color, u32 alpha);  // сглаженные углы
void gfx_circle(int cx, int cy, int r, u32 color, u32 alpha);
void gfx_shadow(int x, int y, int w, int h, int size, u32 alpha);   // мягкая тень вокруг прямоугольника
void gfx_image(int x, int y, const struct gfx_img* img, u32 alpha);
void gfx_image_scaled(int x, int y, int dw, int dh, const struct gfx_img* img);   // билинейно
void gfx_gradient(int x, int y, int w, int h, u32 top, u32 bottom, u32 alpha);    // вертикальный

// сглаженный шрифт (если не загружен — шрифт BIOS)
int  gfx_set_fonts(const u8* data, u32 size);   // 0 — FONTS.BIN разобран
int  gfx_fonts_ok(void);
int  gfx_text_ui(int x, int y, const char* s, u32 color, int font);   // y — верх строки; -> ширина
int  gfx_text_width(const char* s, int font);
int  gfx_font_height(int font);
void gfx_mono_char(int x, int y, char c, u32 fg, u32 bg);    // клетка 8x16 (терминал)

#endif
