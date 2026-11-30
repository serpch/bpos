// ============================================
// BpOS — графика: Bochs/QEMU BGA (VBE DISPI) + примитивы рисования
// Режим 800x600x32 включается через порты 0x1CE/0x1CF.
// Framebuffer — BAR0 устройства PCI 1234:1111 (QEMU std-vga).
// Рисуем в back buffer (куча), на экран — gfx_flip().
// Шрифт 8x16 скопирован загрузчиком из VGA BIOS в 0x1000.
// ============================================

#include "gfx.h"
#include "io.h"
#include "pci.h"
#include "mem.h"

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

void gfx_fill(int x, int y, int w, int h, u32 color) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > GFX_W) w = GFX_W - x;
    if (y + h > GFX_H) h = GFX_H - y;
    if (w <= 0 || h <= 0)
        return;
    for (int j = 0; j < h; j++) {
        u32* row = back + (y + j) * GFX_W + x;
        for (int i = 0; i < w; i++)
            row[i] = color;
    }
}

// скопировать картинку w x h (32 бита на точку) с обрезкой по экрану
void gfx_blit(int x, int y, int w, int h, const u32* src) {
    int sx = 0, sy = 0, cw = w, ch = h;
    if (x < 0) { sx = -x; cw += x; x = 0; }
    if (y < 0) { sy = -y; ch += y; y = 0; }
    if (x + cw > GFX_W) cw = GFX_W - x;
    if (y + ch > GFX_H) ch = GFX_H - y;
    if (cw <= 0 || ch <= 0)
        return;
    for (int j = 0; j < ch; j++) {
        const u32* s = src + (sy + j) * w + sx;
        u32* d = back + (y + j) * GFX_W + x;
        for (int i = 0; i < cw; i++)
            d[i] = s[i];
    }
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

// стрелка: 'X' — контур (чёрный), '.' — заливка (белый)
static const char* const cursor_img[19] = {
    "X           ",
    "XX          ",
    "X.X         ",
    "X..X        ",
    "X...X       ",
    "X....X      ",
    "X.....X     ",
    "X......X    ",
    "X.......X   ",
    "X........X  ",
    "X.........X ",
    "X......XXXXX",
    "X...X..X    ",
    "X..XX..X    ",
    "X.X  X..X   ",
    "XX   X..X   ",
    "X     X..X  ",
    "      X..X  ",
    "       XX   ",
};

void gfx_cursor(int x, int y) {
    for (int j = 0; j < 19; j++) {
        if (y + j < 0 || y + j >= GFX_H)
            continue;
        for (int i = 0; i < 12; i++) {
            char p = cursor_img[j][i];
            if (p == ' ' || x + i < 0 || x + i >= GFX_W)
                continue;
            back[(y + j) * GFX_W + x + i] = (p == 'X') ? RGB(0, 0, 0) : RGB(255, 255, 255);
        }
    }
}

void gfx_flip(void) {
    // по 8 байт: SSE выключен, библиотечного memcpy нет
    volatile u64* dst = (volatile u64*)fb;
    const u64* src = (const u64*)back;
    for (u32 i = 0; i < GFX_W * GFX_H / 2; i++)
        dst[i] = src[i];
}
