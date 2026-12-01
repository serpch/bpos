// ============================================
// BpOS — libgui: окна, рисование и элементы интерфейса для программ
// Окно — буфер пикселей в памяти процесса (ядро отображает его по
// WIN_VADDR(id) и копирует на экран после win_present). Сглаженный шрифт
// и иконки — файлы /SYS/FONTS.BIN и /SYS/ICONS.BIN, отображённые mmap
// (страницы подгружаются по требованию); рисование — common/draw.c, тот
// же код, что у рабочего стола в ядре.
// ============================================

#include "gui.h"

static u64 sys(u64 n, u64 a, u64 b, u64 c, u64 d) {
    u64 ret;
    register u64 r10 __asm__("r10") = d;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "memory");
    return ret;
}

static window windows[4];

window* win_open_ex(int w, int h, const char* title, u32 flags) {
    ui_init();
    long id = (long)sys(SYS_WIN_CREATE, (u64)w, (u64)h, (u64)title, flags);
    if (id < 0 || id >= 4)
        return 0;
    window* win = &windows[id];
    win->id = (int)id;
    win->w = w;
    win->h = h;
    win->px = (u32*)WIN_VADDR(id);
    win->cv.px = win->px;
    win->cv.w = w;
    win->cv.h = h;
    return win;
}

window* win_open(int w, int h, const char* title) {
    return win_open_ex(w, h, title, 0);
}

int win_resize(window* win, int w, int h) {
    long r = (long)sys(SYS_WIN_RESIZE, (u64)win->id, (u64)w, (u64)h, 0);
    if (r != 0)
        return (int)r;
    win->w = win->cv.w = w;
    win->h = win->cv.h = h;
    return 0;
}

void win_present(window* win) {
    sys(SYS_WIN_PRESENT, (u64)win->id, 0, 0, 0);
}

void win_close(window* win) {
    sys(SYS_WIN_DESTROY, (u64)win->id, 0, 0, 0);
}

int wait_event(win_event* ev) {
    return (int)sys(SYS_WIN_EVENT, (u64)ev, 0, 0, 0);
}

int poll_event(win_event* ev) {
    return (int)sys(SYS_WIN_EVENT, (u64)ev, READ_NONBLOCK, 0, 0);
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

// ============================================================
// тема и элементы интерфейса
// ============================================================

static const u8* icons;
static u32 icons_size;
static int ui_ready;

// файл целиком в память процесса через mmap (только чтение, по требованию)
static const u8* map_file(const char* path, u32* size) {
    stat_t st;
    if (stat(path, &st) != 0 || st.is_dir || st.size == 0)
        return 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    void* p = mmap(0, st.size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED)
        return 0;
    *size = st.size;
    return (const u8*)p;
}

int ui_init(void) {
    if (ui_ready)
        return dr_fonts_ok() ? 0 : -1;
    ui_ready = 1;
    u32 n = 0;
    const u8* f = map_file("/SYS/FONTS.BIN", &n);
    if (f)
        dr_set_fonts(f, n);
    icons = map_file("/SYS/ICONS.BIN", &icons_size);
    return dr_fonts_ok() ? 0 : -1;
}

int ui_inside(ui_rect r, int x, int y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

int ui_text(window* win, int x, int y, const char* s, u32 color, int font) {
    if (!dr_fonts_ok()) {               // запасной шрифт BIOS
        draw_text(win, x, y, s, color, NO_BG);
        return text_width(s);
    }
    return dr_text(&win->cv, x, y, s, color, font);
}

int ui_text_width(const char* s, int font) {
    return dr_fonts_ok() ? dr_text_width(s, font) : text_width(s);
}

int ui_font_height(int font) {
    return dr_font_height(font);
}

void ui_text_center(window* win, ui_rect r, const char* s, u32 color, int font) {
    int w = ui_text_width(s, font), h = ui_font_height(font);
    ui_text(win, r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, s, color, font);
}

void ui_toolbar(window* win, int h) {
    dr_gradient(&win->cv, 0, 0, win->w, h, RGB(248, 248, 250), RGB(236, 236, 240), 255);
    dr_fill(&win->cv, 0, h - 1, win->w, 1, RGB(214, 214, 220));
}

void ui_button(window* win, ui_rect r, const char* label, int style, int pressed) {
    struct canvas* c = &win->cv;
    if (style == UI_PRIMARY) {
        dr_round_rect(c, r.x, r.y + 1, r.w, r.h, 6, RGB(0, 0, 0), 30);
        dr_round_rect(c, r.x, r.y, r.w, r.h, 6, pressed ? RGB(0, 96, 210) : UI_ACCENT, 255);
        ui_text_center(win, r, label, RGB(255, 255, 255), FONT_UI);
        return;
    }
    dr_round_rect(c, r.x, r.y + 1, r.w, r.h, 6, RGB(0, 0, 0), 28);           // тень
    dr_round_rect(c, r.x, r.y, r.w, r.h, 6, RGB(196, 196, 202), 255);         // рамка
    dr_round_rect(c, r.x + 1, r.y + 1, r.w - 2, r.h - 2, 5, pressed ? RGB(222, 222, 228) : UI_CONTROL, 255);
    ui_text_center(win, r, label, UI_TEXT, FONT_UI);
}

void ui_segments(window* win, ui_rect r, const char* const* labels, int n, int selected) {
    struct canvas* c = &win->cv;
    dr_round_rect(c, r.x, r.y, r.w, r.h, 7, RGB(220, 220, 226), 255);
    int sw = r.w / n;
    for (int i = 0; i < n; i++) {
        ui_rect s = { r.x + i * sw, r.y, i == n - 1 ? r.w - i * sw : sw, r.h };
        if (i == selected) {
            dr_round_rect(c, s.x + 2, s.y + 3, s.w - 4, s.h - 4, 5, RGB(0, 0, 0), 25);
            dr_round_rect(c, s.x + 2, s.y + 2, s.w - 4, s.h - 4, 5, UI_CONTROL, 255);
        } else if (i > 0 && i - 1 != selected) {
            dr_fill(c, s.x, s.y + 6, 1, s.h - 12, RGB(196, 196, 204));
        }
        ui_text_center(win, s, labels[i], UI_TEXT, i == selected ? FONT_BOLD : FONT_UI);
    }
}

int ui_segment_at(ui_rect r, int n, int x, int y) {
    if (!ui_inside(r, x, y))
        return -1;
    int i = (x - r.x) / (r.w / n);
    return i < n ? i : n - 1;
}

void ui_swatch(window* win, int cx, int cy, int r, u32 color, int selected) {
    struct canvas* c = &win->cv;
    if (selected)
        dr_circle(c, cx, cy, r + 3, UI_ACCENT, 255);
    dr_circle(c, cx, cy, r + 1, RGB(0, 0, 0), 50);
    dr_circle(c, cx, cy, r, color, 255);
    if (selected)
        dr_circle(c, cx, cy, r / 3, RGB(255, 255, 255), 230);
}

void ui_field(window* win, ui_rect r, const char* text, int focused) {
    struct canvas* c = &win->cv;
    if (focused)
        dr_round_rect(c, r.x - 3, r.y - 3, r.w + 6, r.h + 6, 8, UI_ACCENT, 90);
    dr_round_rect(c, r.x, r.y, r.w, r.h, 5, focused ? UI_ACCENT : UI_BORDER, 255);
    dr_round_rect(c, r.x + 1, r.y + 1, r.w - 2, r.h - 2, 4, UI_CONTROL, 255);
    int th = ui_font_height(FONT_UI);
    int w = ui_text(win, r.x + 8, r.y + (r.h - th) / 2, text, UI_TEXT, FONT_UI);
    if (focused && (uptime_ticks() / 50) % 2 == 0)
        dr_fill(c, r.x + 9 + w, r.y + 5, 1, r.h - 10, UI_TEXT);
}

void ui_row(window* win, ui_rect r, int index, int selected) {
    if (selected)
        dr_round_rect(&win->cv, r.x, r.y, r.w, r.h, 5, UI_ACCENT, 255);
    else if ((index & 1) == 0)
        dr_fill(&win->cv, r.x, r.y, r.w, r.h, UI_ZEBRA);
}

void ui_scrollbar(window* win, ui_rect t, int total, int visible, int offset) {
    if (total <= visible || total <= 0)
        return;
    int th = t.h * visible / total;
    if (th < 24)
        th = 24;
    int ty = t.y + (t.h - th) * offset / (total - visible);
    dr_round_rect(&win->cv, t.x, ty, t.w, th, t.w / 2, RGB(0, 0, 0), 90);
}

void ui_graph(window* win, ui_rect r, const int* v, int n, int max, u32 color) {
    struct canvas* c = &win->cv;
    dr_round_rect(c, r.x, r.y, r.w, r.h, 6, UI_CONTROL, 255);
    for (int g = 1; g < 4; g++)
        dr_fill(c, r.x + 6, r.y + r.h * g / 4, r.w - 12, 1, RGB(236, 236, 240));
    if (n < 2 || max <= 0)
        return;
    int px = -1, py = -1;
    for (int i = 0; i < n; i++) {
        int x = r.x + 4 + (r.w - 8) * i / (n - 1);
        int val = v[i] > max ? max : (v[i] < 0 ? 0 : v[i]);
        int y = r.y + r.h - 4 - (r.h - 8) * val / max;
        dr_blend_rect(c, x, y, 1, r.y + r.h - 4 - y, color, 50);     // заливка под кривой
        if (px >= 0)
            dr_line(c, px, py, x, y, 2, color, 255);
        px = x;
        py = y;
    }
}

struct icon_rec {
    char name[8];
    unsigned short w, h, hx, hy;
    u32 off;
} __attribute__((packed));

int ui_icon(window* win, int x, int y, int size, const char* name) {
    if (!icons || icons_size < 8)
        return -1;
    u32 n = *(const u32*)(icons + 4);
    const struct icon_rec* r = (const struct icon_rec*)(icons + 8);
    for (u32 i = 0; i < n; i++) {
        int k = 0;
        while (k < 8 && name[k] && r[i].name[k] == name[k])
            k++;
        if ((k == 8 || !name[k]) && (k == 8 || !r[i].name[k]) && r[i].off + (u32)r[i].w * r[i].h * 4 <= icons_size) {
            struct dr_img im = { r[i].w, r[i].h, r[i].hx, r[i].hy, (const u32*)(icons + r[i].off) };
            dr_image_scaled(&win->cv, x, y, size, size, &im);
            return 0;
        }
    }
    return -1;
}

// ============================================================
// BMP: 24 или 32 бита, без сжатия (Рисование сохраняет, Просмотр открывает)
// ============================================================

static u32 rd32(const u8* p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static void wr32(u8* p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

int bmp_load(const char* path, u32** out, int* w, int* h) {
    u32 size = 0;
    const u8* f = map_file(path, &size);
    if (!f)
        return -1;
    int rc = -2;
    if (size >= 54 && f[0] == 'B' && f[1] == 'M') {
        u32 off = rd32(f + 10);
        int bw = (int)rd32(f + 18), bh = (int)rd32(f + 22);
        int bpp = f[28] | (f[29] << 8);
        u32 comp = rd32(f + 30);
        int flip = bh > 0;              // строки снизу вверх
        if (bh < 0)
            bh = -bh;
        int stride = ((bw * (bpp / 8)) + 3) & ~3;
        if ((bpp == 24 || bpp == 32) && (comp == 0 || comp == 3) && bw > 0 && bh > 0 &&
            bw <= 4096 && bh <= 4096 && off + (u32)stride * (u32)bh <= size) {
            u32* px = (u32*)malloc((u64)bw * (u64)bh * 4);
            if (px) {
                for (int y = 0; y < bh; y++) {
                    const u8* row = f + off + (u32)stride * (u32)(flip ? bh - 1 - y : y);
                    for (int x = 0; x < bw; x++) {
                        const u8* q = row + x * (bpp / 8);
                        px[y * bw + x] = RGB(q[2], q[1], q[0]);
                    }
                }
                *out = px;
                *w = bw;
                *h = bh;
                rc = 0;
            } else {
                rc = -3;
            }
        }
    }
    munmap((void*)f, size);
    return rc;
}

int bmp_save(const char* path, const u32* px, int w, int h) {
    int stride = (w * 3 + 3) & ~3;
    u32 data = (u32)stride * (u32)h;
    u8 head[54];
    memset(head, 0, sizeof(head));
    head[0] = 'B';
    head[1] = 'M';
    wr32(head + 2, 54 + data);
    wr32(head + 10, 54);
    wr32(head + 14, 40);
    wr32(head + 18, (u32)w);
    wr32(head + 22, (u32)h);
    head[26] = 1;
    head[28] = 24;
    wr32(head + 34, data);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return fd;
    write(fd, head, sizeof(head));
    u8* row = (u8*)malloc((u64)stride);
    if (!row) {
        close(fd);
        return -3;
    }
    memset(row, 0, (u64)stride);
    for (int y = h - 1; y >= 0; y--) {  // снизу вверх
        for (int x = 0; x < w; x++) {
            u32 c = px[y * w + x];
            row[x * 3] = (u8)c;
            row[x * 3 + 1] = (u8)(c >> 8);
            row[x * 3 + 2] = (u8)(c >> 16);
        }
        write(fd, row, (u64)stride);
    }
    free(row);
    return close(fd);
}
