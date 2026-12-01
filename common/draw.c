// ============================================
// BpOS — общий код рисования (ядро и libgui)
// Смешивание: c = (src * a + dst * (256 - a)) >> 8 по каналам.
// Сглаженные края — доля покрытия пикселя по 4x4 точкам.
// Шрифт — глифы с 8-битной альфой из FONTS.BIN.
// ============================================

#include "draw.h"

u32 dr_mix(u32 dst, u32 src, u32 a) {
    if (a >= 255)
        return src;
    if (a == 0)
        return dst;
    a += a >> 7;                        // 0..256
    u32 rb = ((src & 0xFF00FF) * a + (dst & 0xFF00FF) * (256 - a)) >> 8;
    u32 g = ((src & 0x00FF00) * a + (dst & 0x00FF00) * (256 - a)) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

static inline void put(struct canvas* c, int x, int y, u32 color, u32 a) {
    if (x >= 0 && y >= 0 && x < c->w && y < c->h)
        c->px[y * c->w + x] = dr_mix(c->px[y * c->w + x], color, a);
}

void dr_fill(struct canvas* c, int x, int y, int w, int h, u32 color) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > c->w) w = c->w - x;
    if (y + h > c->h) h = c->h - y;
    for (int j = 0; j < h; j++) {
        u32* row = c->px + (y + j) * c->w + x;
        for (int i = 0; i < w; i++)
            row[i] = color;
    }
}

void dr_blend_rect(struct canvas* c, int x, int y, int w, int h, u32 color, u32 alpha) {
    if (alpha >= 255) {
        dr_fill(c, x, y, w, h, color);
        return;
    }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > c->w) w = c->w - x;
    if (y + h > c->h) h = c->h - y;
    for (int j = 0; j < h; j++) {
        u32* row = c->px + (y + j) * c->w + x;
        for (int i = 0; i < w; i++)
            row[i] = dr_mix(row[i], color, alpha);
    }
}

void dr_gradient(struct canvas* c, int x, int y, int w, int h, u32 top, u32 bottom, u32 alpha) {
    for (int j = 0; j < h; j++) {
        u32 k = h > 1 ? (u32)(j * 255 / (h - 1)) : 0;
        dr_blend_rect(c, x, y + j, w, 1, dr_mix(top, bottom, k), alpha);
    }
}

void dr_blit(struct canvas* c, int x, int y, int w, int h, const u32* src) {
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= c->h)
            continue;
        for (int i = 0; i < w; i++) {
            int px = x + i;
            if (px >= 0 && px < c->w)
                c->px[py * c->w + px] = src[j * w + i];
        }
    }
}

// доля пикселя (0..16), попавшая в круг радиуса r с центром (cx, cy)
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

void dr_round_rect(struct canvas* c, int x, int y, int w, int h, int r, u32 color, u32 alpha) {
    if (w <= 0 || h <= 0)
        return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= c->h)
            continue;
        if (j >= r && j < h - r) {
            dr_blend_rect(c, x, py, w, 1, color, alpha);
            continue;
        }
        int cy = j < r ? y + r : y + h - r;
        for (int i = 0; i < w; i++) {
            int px = x + i;
            if (i >= r && i < w - r) {
                put(c, px, py, color, alpha);
                continue;
            }
            int cx = i < r ? x + r : x + w - r;
            int cov = coverage(px, py, cx, cy, r);
            if (cov)
                put(c, px, py, color, alpha * (u32)cov / 16);
        }
    }
}

void dr_circle(struct canvas* c, int cx, int cy, int r, u32 color, u32 alpha) {
    dr_round_rect(c, cx - r, cy - r, 2 * r, 2 * r, r, color, alpha);
}

// мягкая тень: полоса size пикселей вокруг прямоугольника (сдвинутого вниз),
// прозрачность падает квадратично; внутри — только у нижнего края
void dr_shadow(struct canvas* c, int x, int y, int w, int h, int size, u32 alpha) {
    int y0 = y + size / 3;
    for (int j = -size; j < h + size; j++) {
        int py = y0 + j;
        if (py < 0 || py >= c->h)
            continue;
        int dy = j < 0 ? -j : (j >= h ? j - h + 1 : 0);
        int bottom_band = j >= h - size / 3 - 12;
        for (int i = -size; i < w + size; i++) {
            int dx = i < 0 ? -i : (i >= w ? i - w + 1 : 0);
            if (!dx && !dy && !bottom_band)
                continue;
            int d = dx > dy ? dx + dy / 2 : dy + dx / 2;
            if (d >= size)
                continue;
            int k = size - d;
            put(c, x + i, py, 0, alpha * (u32)(k * k) / (u32)(size * size));
        }
    }
}

static int isqrt(u32 v) {
    u32 r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return (int)r;
}

// сглаженная линия толщиной width: покрытие по расстоянию до отрезка (в 1/16 px)
void dr_line(struct canvas* c, int x0, int y0, int x1, int y1, int width, u32 color, u32 alpha) {
    int minx = (x0 < x1 ? x0 : x1) - width - 1, maxx = (x0 > x1 ? x0 : x1) + width + 1;
    int miny = (y0 < y1 ? y0 : y1) - width - 1, maxy = (y0 > y1 ? y0 : y1) + width + 1;
    int dx = (x1 - x0) * 16, dy = (y1 - y0) * 16;
    int len2 = dx * dx + dy * dy;
    int half = width * 8;               // половина толщины в 1/16
    for (int y = miny; y <= maxy; y++)
        for (int x = minx; x <= maxx; x++) {
            int px = (x - x0) * 16 + 8, py = (y - y0) * 16 + 8;
            int t = len2 ? (px * dx + py * dy) : 0;
            int ex, ey;
            if (t <= 0 || !len2) {
                ex = px; ey = py;
            } else if (t >= len2) {
                ex = px - dx; ey = py - dy;
            } else {
                long long k = (long long)t * 1024 / len2;
                ex = px - (int)(dx * k / 1024);
                ey = py - (int)(dy * k / 1024);
            }
            int d = isqrt((u32)(ex * ex + ey * ey));    // в 1/16 px
            if (d >= half + 8)
                continue;
            u32 a = d <= half - 8 ? alpha : alpha * (u32)(half + 8 - d) / 16;
            put(c, x, y, color, a);
        }
}

void dr_image(struct canvas* c, int x, int y, const struct dr_img* img, u32 alpha) {
    if (!img || !img->px)
        return;
    for (int j = 0; j < img->h; j++)
        for (int i = 0; i < img->w; i++) {
            u32 p = img->px[j * img->w + i];
            u32 a = (p >> 24) * alpha / 255;
            if (a)
                put(c, x + i, y + j, p & 0xFFFFFF, a);
        }
}

// билинейное масштабирование; цвет усредняется с весом альфы, чтобы края не темнели
void dr_image_scaled(struct canvas* c, int x, int y, int dw, int dh, const struct dr_img* img) {
    if (!img || !img->px || dw <= 0 || dh <= 0)
        return;
    if (dw == img->w && dh == img->h) {
        dr_image(c, x, y, img, 255);
        return;
    }
    for (int j = 0; j < dh; j++) {
        int sy = ((j * 2 + 1) * img->h * 128) / dh - 128;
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
            put(c, x + i, y + j, RGB(rr / a8, gg / a8, bb / a8), aa >> 16);
        }
    }
}

// --- шрифты ---

struct glyph {
    u8 w, h, adv;
    signed char left, top;
    u8 pad[3];
    u32 off;
} __attribute__((packed));

struct font {
    unsigned short line_h, ascent, first, count;
    u32 glyphs;
} __attribute__((packed));

static const u8* fdata;
static u32 fsize, nfonts;

int dr_set_fonts(const u8* data, u32 size) {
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

int dr_fonts_ok(void) {
    return fdata != 0;
}

static const struct font* get_font(int f) {
    if (!fdata || f < 0 || (u32)f >= nfonts)
        return 0;
    return (const struct font*)(fdata + 8) + f;
}

static const struct glyph* get_glyph(const struct font* fn, char ch) {
    u32 code = (u8)ch;
    if (code < fn->first || code >= (u32)fn->first + fn->count)
        code = '?';
    const struct glyph* g = (const struct glyph*)(fdata + fn->glyphs) + (code - fn->first);
    if ((const u8*)(g + 1) > fdata + fsize || g->off + (u32)g->w * g->h > fsize)
        return 0;
    return g;
}

static void draw_glyph(struct canvas* c, int x, int y, const struct glyph* g, u32 color) {
    const u8* a = fdata + g->off;
    for (int j = 0; j < g->h; j++)
        for (int i = 0; i < g->w; i++)
            if (a[j * g->w + i])
                put(c, x + g->left + i, y + g->top + j, color, a[j * g->w + i]);
}

int dr_text_n(struct canvas* c, int x, int y, const char* s, int n, u32 color, int font) {
    const struct font* fn = get_font(font);
    int x0 = x;
    for (int k = 0; k < n && s[k]; k++) {
        const struct glyph* g = fn ? get_glyph(fn, s[k]) : 0;
        if (!g) {
            x += 8;
            continue;
        }
        draw_glyph(c, x, y, g, color);
        x += g->adv;
    }
    return x - x0;
}

int dr_text(struct canvas* c, int x, int y, const char* s, u32 color, int font) {
    return dr_text_n(c, x, y, s, 0x7FFFFFFF, color, font);
}

int dr_text_width_n(const char* s, int n, int font) {
    const struct font* fn = get_font(font);
    int w = 0;
    for (int k = 0; k < n && s[k]; k++) {
        const struct glyph* g = fn ? get_glyph(fn, s[k]) : 0;
        w += g ? g->adv : 8;
    }
    return w;
}

int dr_text_width(const char* s, int font) {
    return dr_text_width_n(s, 0x7FFFFFFF, font);
}

int dr_font_height(int font) {
    const struct font* fn = get_font(font);
    return fn ? fn->line_h : 16;
}

int dr_mono_char(struct canvas* c, int x, int y, char ch, u32 fg, u32 bg) {
    const struct font* fn = get_font(DR_FONT_MONO);
    if (!fn)
        return 0;
    if (bg != 0xFF000000u)
        dr_fill(c, x, y, 8, 16, bg);
    if (ch != ' ' && ch) {
        const struct glyph* g = get_glyph(fn, ch);
        if (g)
            draw_glyph(c, x, y, g, fg);
    }
    return 1;
}
