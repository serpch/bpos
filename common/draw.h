#ifndef BPOS_DRAW_H
#define BPOS_DRAW_H

// Общий код рисования BpOS: собирается и в ядро (рабочий стол, kernel/gfx.c),
// и в libgui (окна программ). Холст — массив пикселей 0x00RRGGBB.
// Всё целочисленное: SSE и плавающая точка выключены и там, и там.

#ifdef DRAW_KERNEL
#include "types.h"
#else
#include "libbp.h"
#endif

#ifndef RGB
#define RGB(r, g, b) (((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))
#endif

struct canvas {
    u32* px;
    int w, h;
};

// картинка с альфой: пиксели 0xAARRGGBB (прямая альфа)
struct dr_img {
    int w, h, hot_x, hot_y;
    const u32* px;
};

// шрифты из /SYS/FONTS.BIN (tools/mkassets.py)
enum { DR_FONT_UI = 0, DR_FONT_BOLD = 1, DR_FONT_MONO = 2, DR_FONT_BIG = 3 };

u32  dr_mix(u32 dst, u32 src, u32 alpha);       // alpha 0..255
void dr_fill(struct canvas* c, int x, int y, int w, int h, u32 color);
void dr_blend_rect(struct canvas* c, int x, int y, int w, int h, u32 color, u32 alpha);
void dr_gradient(struct canvas* c, int x, int y, int w, int h, u32 top, u32 bottom, u32 alpha);
void dr_round_rect(struct canvas* c, int x, int y, int w, int h, int r, u32 color, u32 alpha);
void dr_circle(struct canvas* c, int cx, int cy, int r, u32 color, u32 alpha);
void dr_shadow(struct canvas* c, int x, int y, int w, int h, int size, u32 alpha);
void dr_line(struct canvas* c, int x0, int y0, int x1, int y1, int width, u32 color, u32 alpha);  // сглаженная
void dr_image(struct canvas* c, int x, int y, const struct dr_img* img, u32 alpha);
void dr_image_scaled(struct canvas* c, int x, int y, int dw, int dh, const struct dr_img* img);
void dr_blit(struct canvas* c, int x, int y, int w, int h, const u32* src);

int  dr_set_fonts(const u8* data, u32 size);    // 0 — FONTS.BIN разобран
int  dr_fonts_ok(void);
int  dr_text(struct canvas* c, int x, int y, const char* s, u32 color, int font);   // y — верх строки
int  dr_text_n(struct canvas* c, int x, int y, const char* s, int n, u32 color, int font);
int  dr_text_width(const char* s, int font);
int  dr_text_width_n(const char* s, int n, int font);
int  dr_font_height(int font);
int  dr_mono_char(struct canvas* c, int x, int y, char ch, u32 fg, u32 bg);   // 0 — шрифта нет

#endif
