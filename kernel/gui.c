// ============================================
// BpOS — графическая оболочка
// Рабочий стол с градиентом, верхняя панель с часами, иконки,
// окна «Терминал» (консоль 80x25 из vga.c) и «Файлы» (BFS).
// Окна поднимаются кликом, перетаскиваются за заголовок,
// закрываются кнопкой [x]. Закрытие терминала или команда
// exit возвращают текстовый режим.
// Кадр перерисовывается целиком, но только когда что-то
// изменилось: событие, секунда на часах, мигание курсора,
// новый вывод в консоль.
// ============================================

#include "gui.h"
#include "gfx.h"
#include "vga.h"
#include "fs.h"
#include "pit.h"
#include "shell.h"

#define TOPBAR_H 24
#define TITLE_H  22
#define BORDER   2

enum { WIN_TERM = 0, WIN_FILES = 1, WIN_COUNT = 2 };

struct window {
    int x, y, w, h;
    const char* title;
    int visible;
};

static struct window wins[WIN_COUNT] = {
    // терминал: клиентская область 640x400 (80x25 символов 8x16)
    { 110, 34, 640 + 2 * BORDER, 400 + TITLE_H + BORDER, "Terminal", 1 },
    { 470, 468, 300, 126, "Files", 1 },
};
static int zorder[WIN_COUNT] = { WIN_FILES, WIN_TERM };   // последний — сверху

// иконки рабочего стола
struct icon { int x, y; const char* label; int win; };
static const struct icon icons[2] = {
    { 24, 50,  "Terminal", WIN_TERM },
    { 24, 140, "Files",    WIN_FILES },
};
#define ICON_W 64
#define ICON_H 70

static int active = 0;
static int exit_requested = 0;
static int mx = GFX_W / 2, my = GFX_H / 2;
static u8  prev_buttons = 0;
static int drag_win = -1, drag_dx = 0, drag_dy = 0;

static int dirty = 1;
static u32 last_sec = 0, last_blink = 0, last_vga = 0;

// 16 цветов текстового режима VGA
static const u32 palette[16] = {
    RGB(0, 0, 0),       RGB(0, 0, 170),     RGB(0, 170, 0),     RGB(0, 170, 170),
    RGB(170, 0, 0),     RGB(170, 0, 170),   RGB(170, 85, 0),    RGB(170, 170, 170),
    RGB(85, 85, 85),    RGB(85, 85, 255),   RGB(85, 255, 85),   RGB(85, 255, 255),
    RGB(255, 85, 85),   RGB(255, 85, 255),  RGB(255, 255, 85),  RGB(255, 255, 255),
};

static int top_window(void) {
    for (int i = WIN_COUNT - 1; i >= 0; i--)
        if (wins[zorder[i]].visible)
            return zorder[i];
    return -1;
}

static void raise_window(int w) {
    int pos = 0;
    for (int i = 0; i < WIN_COUNT; i++)
        if (zorder[i] == w)
            pos = i;
    for (int i = pos; i < WIN_COUNT - 1; i++)
        zorder[i] = zorder[i + 1];
    zorder[WIN_COUNT - 1] = w;
}

static int inside(int px, int py, int x, int y, int w, int h) {
    return px >= x && py >= y && px < x + w && py < y + h;
}

// --- отрисовка ---

static void two_digits(char* p, u32 v) {
    p[0] = (char)('0' + v / 10 % 10);
    p[1] = (char)('0' + v % 10);
}

static void draw_desktop(void) {
    for (int y = TOPBAR_H; y < GFX_H; y++)
        gfx_fill(0, y, GFX_W, 1, RGB(16, 40 + y / 7, 110 + y / 7));

    // верхняя панель
    gfx_fill(0, 0, GFX_W, TOPBAR_H, RGB(28, 30, 38));
    gfx_fill(0, TOPBAR_H - 1, GFX_W, 1, RGB(70, 80, 100));
    gfx_text(10, 4, "BpOS", RGB(120, 220, 120), GFX_TRANSPARENT);
    gfx_text(11, 4, "BpOS", RGB(120, 220, 120), GFX_TRANSPARENT);    // «жирный»
    gfx_text(54, 4, "v2.1 graphical shell", RGB(170, 175, 190), GFX_TRANSPARENT);

    u32 s = pit_ticks() / PIT_FREQ;
    char clock[] = "up 00:00:00";
    two_digits(clock + 3, s / 3600);
    two_digits(clock + 6, s / 60 % 60);
    two_digits(clock + 9, s % 60);
    gfx_text(GFX_W - 8 * 11 - 10, 4, clock, RGB(230, 230, 230), GFX_TRANSPARENT);

    // иконки
    for (int i = 0; i < 2; i++) {
        const struct icon* ic = &icons[i];
        int bx = ic->x + 8, by = ic->y;
        gfx_fill(bx, by, 48, 40, RGB(235, 235, 240));
        gfx_frame(bx, by, 48, 40, RGB(20, 20, 30));
        if (ic->win == WIN_TERM) {
            gfx_fill(bx + 4, by + 4, 40, 32, RGB(0, 0, 0));
            gfx_text(bx + 8, by + 12, ">_", RGB(85, 255, 85), GFX_TRANSPARENT);
        } else {
            gfx_fill(bx + 6, by + 8, 36, 26, RGB(240, 200, 90));
            gfx_fill(bx + 6, by + 4, 16, 6, RGB(240, 200, 90));
            gfx_frame(bx + 6, by + 8, 36, 26, RGB(150, 110, 30));
        }
        int lx = ic->x + (ICON_W - 8 * (int)(ic->win == WIN_TERM ? 8 : 5)) / 2;
        gfx_text(lx + 1, by + 45, ic->label, RGB(0, 0, 0), GFX_TRANSPARENT);
        gfx_text(lx, by + 44, ic->label, RGB(255, 255, 255), GFX_TRANSPARENT);
    }
}

static void draw_terminal(int cx, int cy) {
    for (int r = 0; r < VGA_ROWS; r++)
        for (int c = 0; c < VGA_COLS; c++) {
            u16 cell = vga_cell(r, c);
            u8 attr = (u8)(cell >> 8);
            gfx_char(cx + c * 8, cy + r * 16, (char)(cell & 0xFF),
                     palette[attr & 0x0F], palette[(attr >> 4) & 0x0F]);
        }
    // мигающий курсор-подчёркивание, только у активного окна
    if (top_window() == WIN_TERM && vga_cursor_visible() && (pit_ticks() / 50) % 2 == 0) {
        int r, c;
        vga_cursor(&r, &c);
        if (r < VGA_ROWS && c < VGA_COLS)
            gfx_fill(cx + c * 8, cy + r * 16 + 13, 8, 2, RGB(220, 220, 220));
    }
}

static void put_dec(char* buf, u32 v) {
    char tmp[12];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    int i = 0;
    while (n)
        buf[i++] = tmp[--n];
    buf[i] = 0;
}

static void draw_files(int cx, int cy, int cw, int ch) {
    gfx_fill(cx, cy, cw, ch, RGB(250, 250, 252));
    gfx_fill(cx, cy, cw, 20, RGB(225, 228, 235));
    gfx_text(cx + 8, cy + 2, "Name", RGB(40, 40, 60), GFX_TRANSPARENT);
    gfx_text(cx + cw - 8 * 10, cy + 2, "Bytes", RGB(40, 40, 60), GFX_TRANSPARENT);
    int y = cy + 24, shown = 0;
    for (int i = 0; i < fs_slots() && y + 16 <= cy + ch; i++) {
        u32 size;
        const char* name = fs_get(i, &size);
        if (!name)
            continue;
        char num[12];
        put_dec(num, size);
        gfx_fill(cx + 8, y + 4, 8, 10, RGB(240, 200, 90));    // значок файла
        gfx_text(cx + 22, y, name, RGB(20, 20, 30), GFX_TRANSPARENT);
        gfx_text(cx + cw - 8 * 10, y, num, RGB(80, 80, 100), GFX_TRANSPARENT);
        y += 18;
        shown++;
    }
    if (!shown)
        gfx_text(cx + 8, cy + 24, "(no files)", RGB(120, 120, 130), GFX_TRANSPARENT);
}

static void draw_window(int id, int is_top) {
    struct window* w = &wins[id];
    u32 title_bg = is_top ? RGB(40, 95, 180) : RGB(105, 110, 125);
    gfx_fill(w->x + 4, w->y + 4, w->w, w->h, RGB(10, 20, 40));          // тень
    gfx_fill(w->x, w->y, w->w, w->h, RGB(200, 202, 210));
    gfx_frame(w->x, w->y, w->w, w->h, RGB(20, 22, 30));
    gfx_fill(w->x + 1, w->y + 1, w->w - 2, TITLE_H - 1, title_bg);
    gfx_text(w->x + 8, w->y + 3, w->title, RGB(255, 255, 255), GFX_TRANSPARENT);
    // кнопка закрытия
    int bx = w->x + w->w - 20, by = w->y + 3;
    gfx_fill(bx, by, 16, 16, RGB(200, 60, 60));
    gfx_frame(bx, by, 16, 16, RGB(90, 20, 20));
    gfx_char(bx + 4, by, 'x', RGB(255, 255, 255), GFX_TRANSPARENT);

    int cx = w->x + BORDER, cy = w->y + TITLE_H;
    int cw = w->w - 2 * BORDER, ch = w->h - TITLE_H - BORDER;
    if (id == WIN_TERM)
        draw_terminal(cx, cy);
    else
        draw_files(cx, cy, cw, ch);
}

static void redraw(void) {
    draw_desktop();
    int top = top_window();
    for (int i = 0; i < WIN_COUNT; i++)
        if (wins[zorder[i]].visible)
            draw_window(zorder[i], zorder[i] == top);
    gfx_cursor(mx, my);
    gfx_flip();
    dirty = 0;
}

// --- вход / выход ---

int gui_start(void) {
    if (active)
        return 0;
    if (gfx_enter() != 0)
        return -1;
    vga_set_gui(1);
    active = 1;
    exit_requested = 0;
    drag_win = -1;
    wins[WIN_TERM].visible = 1;
    raise_window(WIN_TERM);
    dirty = 1;
    return 0;
}

static void gui_stop(void) {
    active = 0;
    gfx_leave();
    vga_set_gui(0);
}

void gui_request_exit(void) {
    exit_requested = 1;
}

int gui_active(void) {
    return active;
}

// --- события ---

static void on_click(void) {
    // окна сверху вниз
    for (int i = WIN_COUNT - 1; i >= 0; i--) {
        int id = zorder[i];
        struct window* w = &wins[id];
        if (!w->visible || !inside(mx, my, w->x, w->y, w->w, w->h))
            continue;
        raise_window(id);
        if (inside(mx, my, w->x + w->w - 20, w->y + 3, 16, 16)) {
            w->visible = 0;                     // [x]
            if (id == WIN_TERM)
                gui_request_exit();
        } else if (my < w->y + TITLE_H) {
            drag_win = id;                      // тащим за заголовок
            drag_dx = mx - w->x;
            drag_dy = my - w->y;
        }
        return;
    }
    // иконки: открыть (или поднять) окно
    for (int i = 0; i < 2; i++)
        if (inside(mx, my, icons[i].x, icons[i].y, ICON_W, ICON_H)) {
            wins[icons[i].win].visible = 1;
            raise_window(icons[i].win);
            return;
        }
}

void gui_handle_event(const struct event* e) {
    if (e->type == EV_KEY) {
        if (top_window() == WIN_TERM)
            console_key(e->key);
    } else if (e->type == EV_MOUSE) {
        mx += e->dx;
        my += e->dy;
        if (mx < 0) mx = 0;
        if (my < 0) my = 0;
        if (mx > GFX_W - 1) mx = GFX_W - 1;
        if (my > GFX_H - 1) my = GFX_H - 1;

        int left = e->buttons & 1, was = prev_buttons & 1;
        if (left && !was)
            on_click();
        else if (!left)
            drag_win = -1;
        if (left && drag_win >= 0) {
            struct window* w = &wins[drag_win];
            w->x = mx - drag_dx;
            w->y = my - drag_dy;
            if (w->y < TOPBAR_H) w->y = TOPBAR_H;
            if (w->x < -w->w + 40) w->x = -w->w + 40;
            if (w->x > GFX_W - 40) w->x = GFX_W - 40;
            if (w->y > GFX_H - TITLE_H) w->y = GFX_H - TITLE_H;
        }
        prev_buttons = e->buttons;
    }
    dirty = 1;
    if (exit_requested)
        gui_stop();
}

void gui_tick(void) {
    if (!active)
        return;
    u32 t = pit_ticks();
    if (t / PIT_FREQ != last_sec) { last_sec = t / PIT_FREQ; dirty = 1; }
    if (t / 50 != last_blink)     { last_blink = t / 50;     dirty = 1; }
    if (vga_version() != last_vga) { last_vga = vga_version(); dirty = 1; }
    if (dirty)
        redraw();
}
