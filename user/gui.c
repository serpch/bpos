// ============================================
// BpOS — libgui: окна и рисование для программ
// ============================================

#include "gui.h"

static u64 sys(u64 n, u64 a, u64 b, u64 c) {
    u64 ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c) : "memory");
    return ret;
}

static window windows[4];

window* win_open(int w, int h, const char* title) {
    long id = (long)sys(SYS_WIN_CREATE, (u64)w, (u64)h, (u64)title);
    if (id < 0 || id >= 4)
        return 0;
    window* win = &windows[id];
    win->id = (int)id;
    win->w = w;
    win->h = h;
    win->px = (u32*)WIN_VADDR(id);
    return win;
}

void win_present(window* win) {
    sys(SYS_WIN_PRESENT, (u64)win->id, 0, 0);
}

void win_close(window* win) {
    sys(SYS_WIN_DESTROY, (u64)win->id, 0, 0);
}

int wait_event(win_event* ev) {
    return (int)sys(SYS_WIN_EVENT, (u64)ev, 0, 0);
}

int poll_event(win_event* ev) {
    return (int)sys(SYS_WIN_EVENT, (u64)ev, READ_NONBLOCK, 0);
}

// --- рисование (всё с обрезкой по окну) ---

void put_pixel(window* win, int x, int y, u32 c) {
    if (x >= 0 && y >= 0 && x < win->w && y < win->h)
        win->px[y * win->w + x] = c;
}

void fill_rect(window* win, int x, int y, int w, int h, u32 c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > win->w) w = win->w - x;
    if (y + h > win->h) h = win->h - y;
    for (int j = 0; j < h; j++) {
        u32* row = win->px + (y + j) * win->w + x;
        for (int i = 0; i < w; i++)
            row[i] = c;
    }
}

void rect(window* win, int x, int y, int w, int h, u32 c) {
    fill_rect(win, x, y, w, 1, c);
    fill_rect(win, x, y + h - 1, w, 1, c);
    fill_rect(win, x, y, 1, h, c);
    fill_rect(win, x + w - 1, y, 1, h, c);
}

void line(window* win, int x0, int y0, int x1, int y1, u32 c) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {                          // Брезенхэм
        put_pixel(win, x0, y0, c);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void circle(window* win, int cx, int cy, int r, u32 c) {
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {                    // алгоритм средней точки
        put_pixel(win, cx + x, cy + y, c); put_pixel(win, cx - x, cy + y, c);
        put_pixel(win, cx + x, cy - y, c); put_pixel(win, cx - x, cy - y, c);
        put_pixel(win, cx + y, cy + x, c); put_pixel(win, cx - y, cy + x, c);
        put_pixel(win, cx + y, cy - x, c); put_pixel(win, cx - y, cy - x, c);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}

void fill_circle(window* win, int cx, int cy, int r, u32 c) {
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r)
                put_pixel(win, cx + dx, cy + dy, c);
}

void draw_char(window* win, int x, int y, char ch, u32 fg, u32 bg) {
    const u8* glyph = (const u8*)FONT_VADDR + (u8)ch * 16;
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < 8; i++) {
            if (glyph[j] & (0x80 >> i))
                put_pixel(win, x + i, y + j, fg);
            else if (bg != NO_BG)
                put_pixel(win, x + i, y + j, bg);
        }
}

void draw_text(window* win, int x, int y, const char* s, u32 fg, u32 bg) {
    for (; *s; s++, x += 8)
        draw_char(win, x, y, *s, fg, bg);
}

int text_width(const char* s) {
    return (int)strlen(s) * 8;
}

// sin(2*pi*a/60) * 1024 для a = 0..15, остальное — симметрией
static const short sin_q[16] = {
    0, 107, 213, 316, 416, 512, 602, 685, 761, 828, 887, 935, 974, 1002, 1018, 1024,
};

int isin60(int a) {
    a %= 60;
    if (a < 0) a += 60;
    if (a <= 15) return sin_q[a];
    if (a <= 30) return sin_q[30 - a];
    if (a <= 45) return -sin_q[a - 30];
    return -sin_q[60 - a];
}

int icos60(int a) {
    return isin60(a + 15);
}
