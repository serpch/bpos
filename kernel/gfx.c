// ============================================
// BpOS — графика: Bochs/QEMU BGA (VBE DISPI) + примитивы рисования
// Режим 1024x768x32 включается через порты 0x1CE/0x1CF.
// Framebuffer — BAR0 устройства PCI 1234:1111 (QEMU std-vga).
// Рисуем в back buffer (куча), на экран — gfx_flip().
// Смешивание с прозрачностью — целочисленное (SSE и плавающая точка
// в ядре выключены): c = (src * a + dst * (256 - a)) >> 8.
// Сглаженные края скруглений — по 4x4 точкам на пиксель.
// Шрифт 8x16 BIOS скопирован загрузчиком в 0x1000; сглаженные шрифты
// рабочего стола — из FONTS.BIN (tools/mkassets.py), их загружает gui.c.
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

u32* gfx_buffer(void) {
    return back;
}

void gfx_fill(int x, int y, int w, int h, u32 color) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > GFX_W) w = GFX_W - x;
    if (y + h > GFX_H) h = GFX_H - y;
    for (int j = 0; j < h; j++) {
        u32* row = back + (y + j) * GFX_W + x;
        for (int i = 0; i < w; i++)
            row[i] = color;
    }
}

void gfx_blit(int x, int y, int w, int h, const u32* src) {
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= GFX_H)
            continue;
        for (int i = 0; i < w; i++) {
            int px = x + i;
            if (px >= 0 && px < GFX_W)
                back[py * GFX_W + px] = src[j * w + i];
        }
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

void gfx_flip(void) {
    // по 8 байт: SSE выключен, библиотечного memcpy нет
    volatile u64* dst = (volatile u64*)fb;
    const u64* src = (const u64*)back;
    for (u32 i = 0; i < GFX_W * GFX_H / 2; i++)
        dst[i] = src[i];
}

// --- смешивание ---

static inline u32 mix(u32 dst, u32 src, u32 a) {
    if (a >= 255)
        return src;
    if (a == 0)
        return dst;
    a += a >> 7;                        // 0..256
    u32 rb = ((src & 0xFF00FF) * a + (dst & 0xFF00FF) * (256 - a)) >> 8;
    u32 g = ((src & 0x00FF00) * a + (dst & 0x00FF00) * (256 - a)) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

static inline void put(int x, int y, u32 c, u32 a) {
    if (x >= 0 && y >= 0 && x < GFX_W && y < GFX_H)
        back[y * GFX_W + x] = mix(back[y * GFX_W + x], c, a);
}

void gfx_blend_rect(int x, int y, int w, int h, u32 color, u32 alpha) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > GFX_W) w = GFX_W - x;
    if (y + h > GFX_H) h = GFX_H - y;
    for (int j = 0; j < h; j++) {
        u32* row = back + (y + j) * GFX_W + x;
        for (int i = 0; i < w; i++)
            row[i] = mix(row[i], color, alpha);
    }
}

void gfx_gradient(int x, int y, int w, int h, u32 top, u32 bottom, u32 alpha) {
    for (int j = 0; j < h; j++) {
        u32 k = h > 1 ? (u32)(j * 255 / (h - 1)) : 0;
        gfx_blend_rect(x, y + j, w, 1, mix(top, bottom, k), alpha);
    }
}

// доля пикселя (0..16), попавшая в круг радиуса r с центром (cx, cy); всё в пикселях
static int coverage(int px, int py, int cx, int cy, int r) {
    int n = 0, r8 = r * 8;
    for (int sy = 0; sy < 4; sy++)
        for (int sx = 0; sx < 4; sx++) {
            int dx = (px * 8 + sx * 2 + 1) - cx * 8;
            int dy = (py * 8 + sy * 2 + 1) - cy * 8;
            if (dx * dx + dy * dy <= r8 * r8)
                n++;
        }
    return n;
}

void gfx_round_rect(int x, int y, int w, int h, int r, u32 color, u32 alpha) {
    if (w <= 0 || h <= 0)
        return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= GFX_H)
            continue;
        int corner = j < r || j >= h - r;
        if (!corner) {
            gfx_blend_rect(x, py, w, 1, color, alpha);
            continue;
        }
        int cy = j < r ? y + r : y + h - r;
        for (int i = 0; i < w; i++) {
            int px = x + i;
            if (i >= r && i < w - r) {
                put(px, py, color, alpha);
                continue;
            }
            int cx = i < r ? x + r : x + w - r;
            int c = coverage(px, py, cx, cy, r);
            if (c)
                put(px, py, color, alpha * (u32)c / 16);
        }
    }
}

void gfx_circle(int cx, int cy, int r, u32 color, u32 alpha) {
    gfx_round_rect(cx - r, cy - r, 2 * r, 2 * r, r, color, alpha);
}

// мягкая тень: вокруг прямоугольника (чуть сдвинутого вниз) полоса size пикселей,
// прозрачность падает квадратично с расстоянием; внутри не рисуем — там окно
void gfx_shadow(int x, int y, int w, int h, int size, u32 alpha) {
    int y0 = y + size / 3;
    for (int j = -size; j < h + size; j++) {
        int py = y0 + j;
        if (py < 0 || py >= GFX_H)
            continue;
        int dy = j < 0 ? -j : (j >= h ? j - h + 1 : 0);
        // внутри тени рисуем только у нижнего края: выше её закроет само окно
        // (тень сдвинута вниз), а там, где окно скруглено, она должна быть видна
        int bottom_band = j >= h - size / 3 - 12;
        for (int i = -size; i < w + size; i++) {
            int dx = i < 0 ? -i : (i >= w ? i - w + 1 : 0);
            if (!dx && !dy && !bottom_band)
                continue;
            int d = dx > dy ? dx + dy / 2 : dy + dx / 2;      // примерно евклидово
            if (d >= size)
                continue;
            int k = size - d;
            put(x + i, py, 0, alpha * (u32)(k * k) / (u32)(size * size));
        }
    }
}

void gfx_image(int x, int y, const struct gfx_img* img, u32 alpha) {
    if (!img || !img->px)
        return;
    for (int j = 0; j < img->h; j++)
        for (int i = 0; i < img->w; i++) {
            u32 p = img->px[j * img->w + i];
            u32 a = (p >> 24) * alpha / 255;
            if (a)
                put(x + i, y + j, p & 0xFFFFFF, a);
        }
}

// билинейное масштабирование; цвет усредняется с весом альфы, чтобы края не темнели
void gfx_image_scaled(int x, int y, int dw, int dh, const struct gfx_img* img) {
    if (!img || !img->px || dw <= 0 || dh <= 0)
        return;
    if (dw == img->w && dh == img->h) {
        gfx_image(x, y, img, 255);
        return;
    }
    for (int j = 0; j < dh; j++) {
        int sy = ((j * 2 + 1) * img->h * 128) / dh - 128;     // 1/256 пикселя, от центра
        if (sy < 0) sy = 0;
        int y0 = sy >> 8, fy = sy & 255, y1 = y0 + 1 < img->h ? y0 + 1 : y0;
        for (int i = 0; i < dw; i++) {
            int sx = ((i * 2 + 1) * img->w * 128) / dw - 128;
            if (sx < 0) sx = 0;
            int x0 = sx >> 8, fx = sx & 255, x1 = x0 + 1 < img->w ? x0 + 1 : x0;
            u32 p[4] = { img->px[y0 * img->w + x0], img->px[y0 * img->w + x1],
                         img->px[y1 * img->w + x0], img->px[y1 * img->w + x1] };
            u32 wgt[4] = { (u32)((256 - fx) * (256 - fy)), (u32)(fx * (256 - fy)),
                           (u32)((256 - fx) * fy), (u32)(fx * fy) };
            u32 aa = 0, rr = 0, gg = 0, bb = 0;
            for (int k = 0; k < 4; k++) {
                u32 a = (p[k] >> 24) * wgt[k];
                aa += a;
                rr += ((p[k] >> 16) & 255) * (a >> 8);
                gg += ((p[k] >> 8) & 255) * (a >> 8);
                bb += (p[k] & 255) * (a >> 8);
            }
            if (aa < 256)
                continue;
            u32 a8 = aa >> 8;
            u32 c = RGB(rr / a8, gg / a8, bb / a8);
            put(x + i, y + j, c, aa >> 16);
        }
    }
}

// --- сглаженные шрифты (FONTS.BIN) ---

struct glyph {
    u8 w, h, adv;
    signed char left, top;
    u8 pad[3];
    u32 off;
} __attribute__((packed));

struct font {
    u16 line_h, ascent, first, count;
    u32 glyphs;
} __attribute__((packed));

static const u8* fdata;
static u32 fsize;
static u32 nfonts;

int gfx_set_fonts(const u8* data, u32 size) {
    fdata = 0;
    if (!data || size < 8 || data[0] != 'B' || data[1] != 'F' || data[2] != 'N' || data[3] != 'T')
        return -1;
    nfonts = *(const u32*)(data + 4);
    if (nfonts == 0 || nfonts > 8 || 8 + nfonts * sizeof(struct font) > size)
        return -1;
    fdata = data;
    fsize = size;
    return 0;
}

int gfx_fonts_ok(void) {
    return fdata != 0;
}

static const struct font* get_font(int f) {
    if (!fdata || f < 0 || (u32)f >= nfonts)
        return 0;
    return (const struct font*)(fdata + 8) + f;
}

static const struct glyph* get_glyph(const struct font* fn, char c) {
    u32 code = (u8)c;
    if (code < fn->first || code >= (u32)fn->first + fn->count)
        code = '?';
    const struct glyph* g = (const struct glyph*)(fdata + fn->glyphs) + (code - fn->first);
    if ((const u8*)(g + 1) > fdata + fsize || g->off + (u32)g->w * g->h > fsize)
        return 0;
    return g;
}

static void draw_glyph(int x, int y, const struct glyph* g, u32 color) {
    const u8* a = fdata + g->off;
    for (int j = 0; j < g->h; j++)
        for (int i = 0; i < g->w; i++)
            if (a[j * g->w + i])
                put(x + g->left + i, y + g->top + j, color, a[j * g->w + i]);
}

int gfx_text_ui(int x, int y, const char* s, u32 color, int font) {
    const struct font* fn = get_font(font);
    int x0 = x;
    if (!fn) {                          // запасной шрифт BIOS
        gfx_text(x, y, s, color, GFX_TRANSPARENT);
        int n = 0;
        while (s[n]) n++;
        return n * 8;
    }
    for (; *s; s++) {
        const struct glyph* g = get_glyph(fn, *s);
        if (!g)
            continue;
        draw_glyph(x, y, g, color);
        x += g->adv;
    }
    return x - x0;
}

int gfx_text_width(const char* s, int font) {
    const struct font* fn = get_font(font);
    int w = 0;
    for (; *s; s++) {
        const struct glyph* g = fn ? get_glyph(fn, *s) : 0;
        w += g ? g->adv : 8;
    }
    return w;
}

int gfx_font_height(int font) {
    const struct font* fn = get_font(font);
    return fn ? fn->line_h : 16;
}

void gfx_mono_char(int x, int y, char c, u32 fg, u32 bg) {
    const struct font* fn = get_font(FONT_MONO);
    if (!fn) {
        gfx_char(x, y, c, fg, bg);
        return;
    }
    if (bg != GFX_TRANSPARENT)
        gfx_fill(x, y, 8, 16, bg);
    if (c != ' ' && c) {
        const struct glyph* g = get_glyph(fn, c);
        if (g)
            draw_glyph(x, y, g, fg);
    }
}
