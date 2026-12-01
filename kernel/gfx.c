// ============================================
// BpOS — графика: Bochs/QEMU BGA (VBE DISPI) + примитивы рисования
// Режим 1024x768x32 включается через порты 0x1CE/0x1CF.
// Framebuffer — BAR0 устройства PCI 1234:1111 (QEMU std-vga).
// Рисуем в back buffer (куча), на экран — gfx_flip().
// Рисование с прозрачностью, скругления, тени, картинки и сглаженный
// шрифт — общий код common/draw.c (он же в libgui у программ); здесь —
// холст back buffer и обёртки gfx_*. Шрифт 8x16 BIOS скопирован
// загрузчиком в 0x1000 — запасной, если нет /SYS/FONTS.BIN.
// ============================================

#include "gfx.h"
#include "io.h"
#include "pci.h"
#include "mem.h"
#define DRAW_KERNEL
#include "../common/draw.h"

#define BGA_INDEX 0x1CE
#define BGA_DATA  0x1CF
#define BGA_ID     0
#define BGA_XRES   1
#define BGA_YRES   2
#define BGA_BPP    3
#define BGA_ENABLE 4
#define BGA_ENABLED     0x01
#define BGA_LFB_ENABLED 0x40

#define FB_DEFAULT 0xFD000000u
#define FONT ((const u8*)0x1000)

static volatile u32* fb = 0;
static u32* back = 0;
static struct canvas scr = { 0, GFX_W, GFX_H };

static void bga_write(u16 index, u16 value) {
    outw(BGA_INDEX, index);
    outw(BGA_DATA, value);
}

static u16 bga_read(u16 index) {
    outw(BGA_INDEX, index);
    return inw(BGA_DATA);
}

int gfx_init(void) {
    u16 id = bga_read(BGA_ID);
    if (id < 0xB0C0 || id > 0xB0CF)
        return -1;                      // нет BGA (не QEMU/Bochs/VirtualBox)
    u32 bar = pci_find_bar0(0x1234, 0x1111);
    fb = (volatile u32*)(uptr)(bar ? bar : FB_DEFAULT);
    if (!back)
        back = (u32*)kmalloc(GFX_W * GFX_H * 4);
    scr.px = back;
    return back ? 0 : -1;
}

int gfx_enter(void) {
    if (!back && gfx_init() != 0)
        return -1;
    bga_write(BGA_ENABLE, 0);
    bga_write(BGA_XRES, GFX_W);
    bga_write(BGA_YRES, GFX_H);
    bga_write(BGA_BPP, 32);
    bga_write(BGA_ENABLE, BGA_ENABLED | BGA_LFB_ENABLED);
    return 0;
}

void gfx_leave(void) {
    bga_write(BGA_ENABLE, 0);           // std-vga возвращается к регистрам VGA (текст 80x25)
}

u32* gfx_buffer(void) {
    return back;
}

void gfx_fill(int x, int y, int w, int h, u32 color) {
    dr_fill(&scr, x, y, w, h, color);
}

void gfx_blit(int x, int y, int w, int h, const u32* src) {
    dr_blit(&scr, x, y, w, h, src);
}

void gfx_frame(int x, int y, int w, int h, u32 color) {
    gfx_fill(x, y, w, 1, color);
    gfx_fill(x, y + h - 1, w, 1, color);
    gfx_fill(x, y, 1, h, color);
    gfx_fill(x + w - 1, y, 1, h, color);
}

void gfx_char(int x, int y, char c, u32 fg, u32 bg) {
    const u8* glyph = FONT + (u8)c * 16;
    for (int j = 0; j < 16; j++) {
        int py = y + j;
        if (py < 0 || py >= GFX_H)
            continue;
        u8 bits = glyph[j];
        u32* row = back + py * GFX_W;
        for (int i = 0; i < 8; i++) {
            int px = x + i;
            if (px < 0 || px >= GFX_W)
                continue;
            if (bits & (0x80 >> i))
                row[px] = fg;
            else if (bg != GFX_TRANSPARENT)
                row[px] = bg;
        }
    }
}

void gfx_text(int x, int y, const char* s, u32 fg, u32 bg) {
    for (; *s; s++, x += 8)
        gfx_char(x, y, *s, fg, bg);
}

void gfx_flip(void) {
    // по 8 байт: SSE выключен, библиотечного memcpy нет
    volatile u64* dst = (volatile u64*)fb;
    const u64* src = (const u64*)back;
    for (u32 i = 0; i < GFX_W * GFX_H / 2; i++)
        dst[i] = src[i];
}

// --- обёртки над common/draw.c ---

void gfx_blend_rect(int x, int y, int w, int h, u32 color, u32 alpha) {
    dr_blend_rect(&scr, x, y, w, h, color, alpha);
}

void gfx_gradient(int x, int y, int w, int h, u32 top, u32 bottom, u32 alpha) {
    dr_gradient(&scr, x, y, w, h, top, bottom, alpha);
}

void gfx_round_rect(int x, int y, int w, int h, int r, u32 color, u32 alpha) {
    dr_round_rect(&scr, x, y, w, h, r, color, alpha);
}

void gfx_circle(int cx, int cy, int r, u32 color, u32 alpha) {
    dr_circle(&scr, cx, cy, r, color, alpha);
}

void gfx_shadow(int x, int y, int w, int h, int size, u32 alpha) {
    dr_shadow(&scr, x, y, w, h, size, alpha);
}

void gfx_image(int x, int y, const struct gfx_img* img, u32 alpha) {
    dr_image(&scr, x, y, (const struct dr_img*)img, alpha);
}

void gfx_image_scaled(int x, int y, int dw, int dh, const struct gfx_img* img) {
    dr_image_scaled(&scr, x, y, dw, dh, (const struct dr_img*)img);
}

int gfx_set_fonts(const u8* data, u32 size) {
    return dr_set_fonts(data, size);
}

int gfx_fonts_ok(void) {
    return dr_fonts_ok();
}

int gfx_text_ui(int x, int y, const char* s, u32 color, int font) {
    if (!dr_fonts_ok()) {               // запасной шрифт BIOS
        gfx_text(x, y, s, color, GFX_TRANSPARENT);
        int n = 0;
        while (s[n]) n++;
        return n * 8;
    }
    return dr_text(&scr, x, y, s, color, font);
}

int gfx_text_width(const char* s, int font) {
    return dr_text_width(s, font);
}

int gfx_font_height(int font) {
    return dr_font_height(font);
}

void gfx_mono_char(int x, int y, char c, u32 fg, u32 bg) {
    if (!dr_mono_char(&scr, x, y, c, fg, bg))
        gfx_char(x, y, c, fg, bg);
}
