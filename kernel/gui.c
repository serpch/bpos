// ============================================
// BpOS — графическая оболочка 1024x768 в духе macOS (своя графика)
// Сверху — строка меню: логотип BpOS (меню системы), имя активной
// программы (меню окна), справа сеть и часы. Снизу — Dock: иконки
// увеличиваются под мышью, точка — программа запущена; клик запускает
// программу или возвращает её окно. Окна: скруглённые углы, мягкая
// тень, три кнопки слева — закрыть, свернуть в Dock, развернуть.
// Окна: «Терминал» (консоль 80x25 из vga.c), «Файлы» (BFS4), «О системе»
// и окна программ (appwin.c: пиксели из общего с процессом буфера).
// Обои рисуются один раз при входе; шрифты и иконки — из /SYS
// (tools/mkassets.py). Кадр собирается целиком, но не чаще ~30 раз в
// секунду и только если что-то изменилось.
// ============================================

#include "gui.h"
#include "gfx.h"
#include "vga.h"
#include "fs.h"
#include "pit.h"
#include "shell.h"
#include "appwin.h"
#include "klog.h"
#include "rtc.h"
#include "mem.h"
#include "task.h"
#include "io.h"
#include "keys.h"
#include "net/net.h"

int proc_spawn(const char* path, int cwd, int argc, char** argv);   // elf.c

#define MENU_H   24
#define TITLE_H  28
#define BOTTOM   8                      // полоса под содержимым (там скругление)
#define RADIUS   9
#define DOCK_BASE 48
#define DOCK_MAX  72
#define DOCK_GAP  10

// 0 — терминал, 1 — файлы, 2 — о системе, 3.. — окна программ
enum { WIN_TERM = 0, WIN_FILES = 1, WIN_ABOUT = 2, WIN_APP = 3, WIN_COUNT = 3 + APPWIN_MAX };

struct window {
    int x, y, w, h;
    const char* title;
    int visible, minimized;
    int zoomed, sx, sy, sw, sh;         // развёрнуто: сохранённое место
    int resizable;                      // тянется за правый нижний угол
};

static struct window wins[WIN_COUNT];
static int zorder[WIN_COUNT];
static int capture = -1;                // окно программы, где нажата кнопка мыши
static int cascade = 0;

static int active = 0;
static int exit_requested = 0;
static int mx = GFX_W / 2, my = GFX_H / 2;
static u8  prev_buttons = 0;
static int drag_win = -1, drag_dx = 0, drag_dy = 0;
static int resize_win = -1, resize_w = 0, resize_h = 0;    // растягиваем: контур нового размера
static int dirty = 1;
static u32 last_sec = 0, last_blink = 0, last_vga = 0, last_frame = 0;

// --- ресурсы ---

struct icon_rec {
    char name[8];
    u16 w, h, hx, hy;
    u32 off;
} __attribute__((packed));

static u8* fonts_file;
static u8* icons_file;
static u32 icons_size;
static u32* wallpaper;

static struct gfx_img find_icon(const char* name) {
    struct gfx_img im = { 0, 0, 0, 0, 0 };
    if (!icons_file || icons_size < 8)
        return im;
    u32 n = *(const u32*)(icons_file + 4);
    const struct icon_rec* r = (const struct icon_rec*)(icons_file + 8);
    for (u32 i = 0; i < n && (const u8*)(r + i + 1) <= icons_file + icons_size; i++) {
        int k = 0;
        while (k < 8 && name[k] && r[i].name[k] == name[k])
            k++;
        if ((k == 8 || !name[k]) && (k == 8 || !r[i].name[k]) &&
            r[i].off + (u32)r[i].w * r[i].h * 4 <= icons_size) {
            im.w = r[i].w;
            im.h = r[i].h;
            im.hot_x = r[i].hx;
            im.hot_y = r[i].hy;
            im.px = (const u32*)(icons_file + r[i].off);
            return im;
        }
    }
    return im;
}

static struct gfx_img ic_logo, ic_folder, ic_file, ic_app, ic_cursor, ic_about;

// --- Dock ---

struct dock_item {
    const char* label;
    const char* icon;
    const char* prog;                   // программа в /BIN или 0 — встроенное окно
    int win;                            // встроенное окно (WIN_*) или -1
    struct gfx_img img;
    int x, size;                        // раскладка текущего кадра
};

static struct dock_item dock[] = {
    { "Terminal",   "TERM",  0, WIN_TERM, {0, 0, 0, 0, 0}, 0, 0 },
    { "Files",      "FILES", 0, WIN_FILES, {0, 0, 0, 0, 0}, 0, 0 },
    { "Text Editor", "TEXT",  "/BIN/TEXTEDIT.ELF", -1, {0, 0, 0, 0, 0}, 0, 0 },
    { "Preview",    "PREVIEW", "/BIN/PREVIEW.ELF", -1, {0, 0, 0, 0, 0}, 0, 0 },
    { "Clock",      "CLOCK", "/BIN/CLOCK.ELF", -1, {0, 0, 0, 0, 0}, 0, 0 },
    { "Calculator", "CALC",  "/BIN/CALC.ELF",  -1, {0, 0, 0, 0, 0}, 0, 0 },
    { "Paint",      "PAINT", "/BIN/PAINT.ELF", -1, {0, 0, 0, 0, 0}, 0, 0 },
    { "Life",       "LIFE",  "/BIN/LIFE.ELF",  -1, {0, 0, 0, 0, 0}, 0, 0 },
    { "System Monitor", "MONITOR", "/BIN/MONITOR.ELF", -1, {0, 0, 0, 0, 0}, 0, 0 },
    { "About BpOS", "ABOUT", 0, WIN_ABOUT, {0, 0, 0, 0, 0}, 0, 0 },
};
#define DOCK_N ((int)(sizeof(dock) / sizeof(dock[0])))
static int dock_hover = -1;

// --- меню ---

enum { M_NONE = 0, M_SYSTEM, M_APP };
static int menu_open = M_NONE;
static int menu_hover = -1;
static const char* const sys_items[] = { "About BpOS", "-", "Text Mode", "Restart", "Shut Down" };
static const char* const app_items[] = { "Minimize", "Close Window" };
#define APP_MENU_X 44

// --- Файлы ---

static int files_dir = FS_ROOT;
static int files_scroll = 0, files_sel = -1;
static u32 files_click_tick = 0;
static int files_click_row = -1;

// --- палитра терминала: цвета VGA, приглушённые под тёмный фон ---
static const u32 palette[16] = {
    RGB(30, 31, 36),    RGB(70, 110, 220),  RGB(80, 190, 110),  RGB(70, 180, 190),
    RGB(220, 85, 80),   RGB(190, 100, 200), RGB(205, 150, 70),  RGB(215, 218, 224),
    RGB(110, 114, 124), RGB(120, 160, 255), RGB(130, 230, 150), RGB(120, 225, 235),
    RGB(255, 120, 110), RGB(235, 140, 245), RGB(250, 220, 110), RGB(255, 255, 255),
};
static u32* term_cache;
static u32 term_version = 0xFFFFFFFF;

static const char* const months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

// ============================================================
// окна
// ============================================================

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

static void show_window(int w) {
    wins[w].visible = 1;
    wins[w].minimized = 0;
    raise_window(w);
    dirty = 1;
}

static int inside(int px, int py, int x, int y, int w, int h) {
    return px >= x && py >= y && px < x + w && py < y + h;
}

static int window_at(int px, int py) {
    for (int i = WIN_COUNT - 1; i >= 0; i--) {
        struct window* w = &wins[zorder[i]];
        if (w->visible && inside(px, py, w->x, w->y, w->w, w->h))
            return zorder[i];
    }
    return -1;
}

static void init_windows(void) {
    static int done = 0;
    if (done)
        return;
    done = 1;
    struct window* t = &wins[WIN_TERM];
    t->w = 640 + 24;
    t->h = TITLE_H + 400 + 16 + BOTTOM;
    t->x = (GFX_W - t->w) / 2 - 60;
    t->y = MENU_H + 26;
    t->title = "Terminal";
    struct window* f = &wins[WIN_FILES];
    f->w = 430;
    f->h = 330;
    f->x = GFX_W - f->w - 30;
    f->y = MENU_H + 290;
    f->title = "Files";
    f->resizable = 1;
    struct window* a = &wins[WIN_ABOUT];
    a->w = 420;
    a->h = 210;
    a->x = (GFX_W - a->w) / 2;
    a->y = 200;
    a->title = "About BpOS";
    int k = 0;
    for (int i = WIN_APP; i < WIN_COUNT; i++)
        zorder[k++] = i;                // программы, затем встроенные окна
    zorder[k++] = WIN_ABOUT;
    zorder[k++] = WIN_FILES;
    zorder[k++] = WIN_TERM;
}

// --- окна программ (вызывает appwin.c) ---

void gui_app_open(int aw, int w, int h, const char* title) {
    struct window* win = &wins[WIN_APP + aw];
    win->w = w;
    win->h = h + TITLE_H + BOTTOM;
    win->x = 180 + cascade * 30;        // «лесенкой», чтобы окна не легли одно на другое
    win->y = 70 + cascade * 26;
    cascade = (cascade + 1) % 6;
    if (win->x + win->w > GFX_W)
        win->x = GFX_W - win->w;
    if (win->y + win->h > GFX_H - 90)
        win->y = GFX_H - 90 - win->h;
    if (win->x < 0) win->x = 0;
    if (win->y < MENU_H) win->y = MENU_H;
    win->title = title;
    win->zoomed = 0;
    win->resizable = (appwin_flags(aw) & WINF_RESIZABLE) != 0;
    show_window(WIN_APP + aw);
}

// программа сменила буфер (win_resize): окно подстраивается
void gui_app_resized(int aw, int w, int h) {
    struct window* win = &wins[WIN_APP + aw];
    win->w = w;
    win->h = h + TITLE_H + BOTTOM;
    dirty = 1;
}

void gui_app_close(int aw) {
    int id = WIN_APP + aw;
    wins[id].visible = 0;
    wins[id].minimized = 0;
    if (capture == id)
        capture = -1;
    if (drag_win == id)
        drag_win = -1;
    dirty = 1;
}

// окно программы с таким именем задачи (CLOCK.ELF) или -1
static int app_window_of(const char* prog) {
    const char* base = prog;
    for (const char* p = prog; *p; p++)
        if (*p == '/')
            base = p + 1;
    for (int aw = 0; aw < APPWIN_MAX; aw++) {
        int pid = appwin_owner(aw);
        if (pid <= 0)
            continue;
        const char* n = task_name_of(pid);
        if (!n)
            continue;
        int k = 0;
        while (n[k] && base[k] && n[k] == base[k])
            k++;
        if (!n[k] && !base[k])
            return WIN_APP + aw;
    }
    return -1;
}

// запустить программу; arg — путь к документу (Файлы: .TXT -> Текст) или 0
static void launch(const char* path, int cwd, const char* arg) {
    const char* base = path;
    for (const char* p = path; *p; p++)
        if (*p == '/')
            base = p + 1;
    char name[16];
    int k = 0;
    for (; base[k] && base[k] != '.' && k < 15; k++)
        name[k] = (char)(base[k] >= 'A' && base[k] <= 'Z' ? base[k] + 32 : base[k]);
    name[k] = 0;
    char* argv[3] = { name, (char*)arg, 0 };
    int pid = proc_spawn(path, cwd, arg ? 2 : 1, argv);
    if (pid > 0)
        task_set_quiet(pid);            // из Dock: без «[pid N exited]» в консоли
    klog("gui: launch %s -> pid %d", path, pid);
}

// ============================================================
// обои: сумерки и мягкие волны (целочисленно, один раз)
// ============================================================

// синус в градусах, *1024 (приближение Бхаскары)
static int isin(int deg) {
    deg %= 360;
    if (deg < 0)
        deg += 360;
    int sign = 1;
    if (deg >= 180) {
        deg -= 180;
        sign = -1;
    }
    int p = deg * (180 - deg);
    return sign * (4 * p * 1024) / (40500 - p);
}

static u32 lerp(u32 a, u32 b, int k, int n) {           // k из n
    int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    int br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    return RGB(ar + (br - ar) * k / n, ag + (bg - ag) * k / n, ab + (bb - ab) * k / n);
}

static void make_wallpaper(void) {
    if (!wallpaper)
        wallpaper = (u32*)kmalloc(GFX_W * GFX_H * 4);
    if (!wallpaper)
        return;
    // небо: индиго -> фиолетовый -> персиковый
    static const u32 sky[3] = { RGB(28, 36, 92), RGB(112, 72, 150), RGB(240, 150, 120) };
    for (int y = 0; y < GFX_H; y++) {
        int half = GFX_H / 2;
        u32 c = y < half ? lerp(sky[0], sky[1], y, half) : lerp(sky[1], sky[2], y - half, GFX_H - half);
        for (int x = 0; x < GFX_W; x++)
            wallpaper[y * GFX_W + x] = c;
    }
    // волны: под линией y = base + amp*sin(...) полупрозрачная заливка с мягким краем
    static const struct { int base, amp, period, phase; u32 color; int alpha; } waves[4] = {
        { 470, 40, 900, 20,  RGB(90, 70, 170),  110 },
        { 540, 34, 700, 140, RGB(150, 80, 160), 120 },
        { 610, 28, 1100, 260, RGB(60, 50, 120), 140 },
        { 680, 22, 800, 80,  RGB(40, 30, 80),   170 },
    };
    for (int w = 0; w < 4; w++)
        for (int x = 0; x < GFX_W; x++) {
            int top = waves[w].base + waves[w].amp * isin(x * 360 / waves[w].period + waves[w].phase) / 1024;
            for (int y = top; y < GFX_H; y++) {
                if (y < 0)
                    continue;
                int a = waves[w].alpha;
                if (y - top < 24)
                    a = a * (y - top + 1) / 25;     // мягкий край
                u32* p = &wallpaper[y * GFX_W + x];
                *p = lerp(*p, waves[w].color, a, 255);
            }
        }
}

// ============================================================
// отрисовка
// ============================================================

static void copy_wallpaper(void) {
    u64* dst = (u64*)gfx_buffer();
    if (!wallpaper) {
        gfx_fill(0, 0, GFX_W, GFX_H, RGB(70, 80, 140));
        return;
    }
    const u64* src = (const u64*)wallpaper;
    for (u32 i = 0; i < GFX_W * GFX_H / 2; i++)
        dst[i] = src[i];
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

static char* append(char* d, const char* s) {
    while (*s)
        *d++ = *s++;
    *d = 0;
    return d;
}

static char* append_dec(char* d, u32 v) {
    put_dec(d, v);
    while (*d)
        d++;
    return d;
}

// содержимое консоли 80x25 сглаженным моноширинным шрифтом; кэш перерисовывается,
// только когда консоль изменилась (vga_version)
static void draw_terminal(int cx, int cy) {
    if (!term_cache)
        term_cache = (u32*)kmalloc(640 * 400 * 4);
    if (term_cache && vga_version() != term_version) {
        term_version = vga_version();
        for (int r = 0; r < VGA_ROWS; r++)
            for (int c = 0; c < VGA_COLS; c++) {
                u16 cell = vga_cell(r, c);
                u8 attr = (u8)(cell >> 8);
                gfx_mono_char(cx + c * 8, cy + r * 16, (char)(cell & 0xFF),
                              palette[attr & 0x0F], palette[(attr >> 4) & 0x0F]);
            }
        u32* fbuf = gfx_buffer();
        for (int y = 0; y < 400; y++)
            for (int x = 0; x < 640; x++) {
                int px = cx + x, py = cy + y;
                term_cache[y * 640 + x] = (px >= 0 && py >= 0 && px < GFX_W && py < GFX_H)
                    ? fbuf[py * GFX_W + px] : palette[0];
            }
    } else if (term_cache) {
        gfx_blit(cx, cy, 640, 400, term_cache);
    } else {
        for (int r = 0; r < VGA_ROWS; r++)
            for (int c = 0; c < VGA_COLS; c++) {
                u16 cell = vga_cell(r, c);
                u8 attr = (u8)(cell >> 8);
                gfx_mono_char(cx + c * 8, cy + r * 16, (char)(cell & 0xFF),
                              palette[attr & 0x0F], palette[(attr >> 4) & 0x0F]);
            }
    }
    if (top_window() == WIN_TERM && vga_cursor_visible() && (pit_ticks() / 50) % 2 == 0) {
        int r, c;
        vga_cursor(&r, &c);
        if (r < VGA_ROWS && c < VGA_COLS)
            gfx_blend_rect(cx + c * 8, cy + r * 16 + 1, 8, 15, RGB(200, 205, 215), 170);
    }
}

static int has_ext(const char* n, const char* ext) {   // ext — ".ELF"
    int k = 0, e = 0;
    while (n[k]) k++;
    while (ext[e]) e++;
    if (k <= e)
        return 0;
    for (int i = 0; i < e; i++) {
        char c = n[k - e + i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 32);
        if (c != ext[i])
            return 0;
    }
    return 1;
}

static int is_elf(const char* n) {
    return has_ext(n, ".ELF");
}

static void draw_files(int cx, int cy, int cw, int ch) {
    gfx_fill(cx, cy, cw, ch, RGB(255, 255, 255));
    // панель: «назад» и путь
    gfx_fill(cx, cy, cw, 30, RGB(246, 246, 248));
    gfx_fill(cx, cy + 30, cw, 1, RGB(222, 222, 226));
    int can_back = files_dir != FS_ROOT;
    gfx_round_rect(cx + 10, cy + 5, 28, 20, 6, can_back ? RGB(225, 226, 232) : RGB(240, 240, 243), 255);
    gfx_text_ui(cx + 19, cy + 7, "<", can_back ? RGB(60, 60, 70) : RGB(180, 180, 186), FONT_BOLD);
    char path[64];
    fs_path_of(files_dir, path, sizeof(path));
    gfx_text_ui(cx + 48, cy + 7, path, RGB(50, 50, 58), FONT_BOLD);
    // заголовки колонок
    int ly = cy + 36;
    gfx_text_ui(cx + 34, ly, "Name", RGB(130, 130, 140), FONT_UI);
    gfx_text_ui(cx + cw - 180, ly, "Size", RGB(130, 130, 140), FONT_UI);
    gfx_text_ui(cx + cw - 100, ly, "Modified", RGB(130, 130, 140), FONT_UI);
    int y = ly + 20, row = 0, shown = 0;
    struct fs_dirent de;
    int it = 0;
    while (fs_dir_next(files_dir, &it, &de)) {
        int idx = row++;
        if (idx < files_scroll)
            continue;
        if (y + 22 > cy + ch)
            break;
        if (idx == files_sel)
            gfx_round_rect(cx + 6, y, cw - 12, 22, 5, RGB(10, 110, 230), 255);
        else if ((idx & 1) == 0)
            gfx_fill(cx + 6, y, cw - 12, 22, RGB(245, 246, 248));
        u32 tc = idx == files_sel ? RGB(255, 255, 255) : RGB(30, 30, 36);
        u32 sc = idx == files_sel ? RGB(225, 235, 255) : RGB(120, 120, 130);
        gfx_image(cx + 12, y + 3, de.is_dir ? &ic_folder : (is_elf(de.name) ? &ic_app : &ic_file), 255);
        gfx_text_ui(cx + 34, y + 3, de.name, tc, FONT_UI);
        char num[16];
        if (de.is_dir)
            append(num, "--");
        else if (de.size >= 1024)
            append(append_dec(num, (de.size + 1023) / 1024), " KB");
        else
            append(append_dec(num, de.size), " B");
        gfx_text_ui(cx + cw - 180, y + 3, num, sc, FONT_UI);
        struct rtc_date d;
        date_from_epoch(de.mtime, &d);
        char ds[24], *p = append_dec(ds, d.day);
        *p++ = ' ';
        p = append(p, months[(d.month + 11) % 12]);
        *p++ = ' ';
        append_dec(p, d.year);
        gfx_text_ui(cx + cw - 100, y + 3, ds, sc, FONT_UI);
        y += 22;
        shown++;
    }
    if (!shown && files_scroll == 0)
        gfx_text_ui(cx + 34, ly + 24, "Folder is empty", RGB(150, 150, 158), FONT_UI);
}

static void draw_about(int cx, int cy) {
    struct window* w = &wins[WIN_ABOUT];
    gfx_fill(cx, cy, w->w, w->h - TITLE_H - BOTTOM, RGB(242, 242, 245));
    gfx_image(cx + 26, cy + 22, &ic_about, 255);
    int x = cx + 112, y = cy + 14;
    gfx_text_ui(x, y, "BpOS", RGB(30, 30, 36), FONT_BIG);
    gfx_text_ui(x, y + 32, BPOS_VERSION, RGB(110, 110, 120), FONT_UI);
    char line[80], *p;
    p = append(line, "Memory     ");
    p = append_dec(p, mem_ram_mb());
    p = append(p, " MB, free ");
    p = append_dec(p, mem_free_pages() / 256);
    append(p, " MB");
    gfx_text_ui(x, y + 62, line, RGB(50, 50, 58), FONT_UI);
    u32 up = pit_ticks() / PIT_FREQ;
    p = append(line, "Uptime      ");
    p = append_dec(p, up / 3600);
    p = append(p, " h ");
    p = append_dec(p, up / 60 % 60);
    append(p, " min");
    gfx_text_ui(x, y + 82, line, RGB(50, 50, 58), FONT_UI);
    char ip[16];
    ip_format(netcfg.ip, ip);
    p = append(line, "Network    ");
    append(p, netcfg.configured ? ip : "not configured");
    gfx_text_ui(x, y + 102, line, RGB(50, 50, 58), FONT_UI);
    gfx_text_ui(x, y + 132, "x86_64 teaching operating system", RGB(130, 130, 140), FONT_UI);
}

static void draw_app(int aw, int cx, int cy) {
    int w, h;
    const u32* px = appwin_pixels(aw, &w, &h);
    if (px)
        gfx_blit(cx, cy, w, h, px);
}

static int traffic_hover(const struct window* w) {
    return inside(mx, my, w->x + 6, w->y + 4, 66, 20);
}

static void draw_window(int id, int is_top) {
    struct window* w = &wins[id];
    gfx_shadow(w->x, w->y, w->w, w->h, is_top ? 22 : 14, is_top ? 110 : 70);
    gfx_round_rect(w->x - 1, w->y - 1, w->w + 2, w->h + 2, RADIUS + 1, RGB(0, 0, 0), 60);   // контур
    u32 body = id == WIN_TERM ? palette[0] : RGB(236, 236, 238);
    u32 bar_top = is_top ? RGB(234, 234, 236) : RGB(244, 244, 246);
    u32 bar_bot = is_top ? RGB(214, 214, 217) : RGB(240, 240, 242);
    gfx_round_rect(w->x, w->y, w->w, w->h, RADIUS, body, 255);
    // заголовок: сверху скруглён, ниже — градиент
    gfx_round_rect(w->x, w->y, w->w, RADIUS * 2 + 2, RADIUS, bar_top, 255);
    gfx_gradient(w->x, w->y + RADIUS, w->w, TITLE_H - RADIUS, bar_top, bar_bot, 255);
    gfx_fill(w->x, w->y + TITLE_H - 1, w->w, 1, RGB(196, 196, 200));
    // название по центру
    int tw = gfx_text_width(w->title, FONT_BOLD);
    gfx_text_ui(w->x + (w->w - tw) / 2, w->y + 6, w->title, is_top ? RGB(70, 70, 76) : RGB(160, 160, 166), FONT_BOLD);
    // кнопки: закрыть, свернуть, развернуть
    static const u32 lights[3] = { RGB(255, 95, 86), RGB(255, 189, 46), RGB(39, 201, 63) };
    static const u32 rims[3] = { RGB(224, 68, 62), RGB(222, 161, 35), RGB(29, 173, 44) };
    int hov = traffic_hover(w);
    for (int b = 0; b < 3; b++) {
        int bx = w->x + 20 + b * 20, by = w->y + 14;
        int on = is_top || hov;
        gfx_circle(bx, by, 7, on ? rims[b] : RGB(200, 200, 204), 255);
        gfx_circle(bx, by, 6, on ? lights[b] : RGB(216, 216, 220), 255);
        if (hov) {
            if (b == 0) {
                for (int k = -3; k <= 2; k++) {
                    gfx_blend_rect(bx + k, by + k, 1, 1, RGB(90, 20, 10), 200);
                    gfx_blend_rect(bx + k, by - k - 1, 1, 1, RGB(90, 20, 10), 200);
                }
            } else {
                u32 ink = b == 1 ? RGB(130, 80, 0) : RGB(0, 90, 10);
                gfx_blend_rect(bx - 3, by - 1, 6, 1, ink, 220);
                if (b == 2)
                    gfx_blend_rect(bx - 1, by - 4, 1, 6, ink, 220);
            }
        }
    }
    int cx = w->x, cy = w->y + TITLE_H, cw = w->w, ch = w->h - TITLE_H - BOTTOM;
    if (id == WIN_TERM)
        draw_terminal(cx + 12, cy + 8);
    else if (id == WIN_FILES)
        draw_files(cx, cy, cw, ch);
    else if (id == WIN_ABOUT)
        draw_about(cx, cy);
    else
        draw_app(id - WIN_APP, cx, cy);
    if (w->resizable) {                 // уголок: три косые черты
        int gx = w->x + w->w - 4, gy = w->y + w->h - 3;
        for (int k = 0; k < 3; k++)
            for (int t = 0; t <= 3 + k * 3; t++)
                gfx_blend_rect(gx - t, gy - (3 + k * 3) + t, 1, 1, RGB(120, 120, 128), 160);
    }
}

static int in_grip(const struct window* w) {
    return w->resizable && inside(mx, my, w->x + w->w - 16, w->y + w->h - 16, 18, 18);
}

static const char* app_name(void) {
    int t = top_window();
    return t < 0 ? "BpOS" : wins[t].title;
}

static void draw_menubar(void) {
    gfx_blend_rect(0, 0, GFX_W, MENU_H, RGB(246, 246, 248), 205);
    gfx_blend_rect(0, MENU_H - 1, GFX_W, 1, RGB(0, 0, 0), 40);
    if (menu_open == M_SYSTEM)
        gfx_round_rect(6, 3, 32, 18, 5, RGB(0, 0, 0), 40);
    gfx_image(14, 4, &ic_logo, 255);
    const char* name = app_name();
    int nw = gfx_text_width(name, FONT_BOLD);
    if (menu_open == M_APP)
        gfx_round_rect(APP_MENU_X - 8, 3, nw + 16, 18, 5, RGB(0, 0, 0), 40);
    gfx_text_ui(APP_MENU_X, 4, name, RGB(20, 20, 24), FONT_BOLD);
    // справа: дата и время, сеть
    struct rtc_date d;
    date_from_epoch(time_now(), &d);
    char clock[32], *p = append_dec(clock, d.day);
    *p++ = ' ';
    p = append(p, months[(d.month + 11) % 12]);
    *p++ = ' ';
    *p++ = ' ';
    *p++ = (char)('0' + d.hour / 10);
    *p++ = (char)('0' + d.hour % 10);
    *p++ = ':';
    *p++ = (char)('0' + d.min / 10);
    *p++ = (char)('0' + d.min % 10);
    *p = 0;
    int cw = gfx_text_width(clock, FONT_UI);
    gfx_text_ui(GFX_W - 16 - cw, 4, clock, RGB(20, 20, 24), FONT_UI);
    // сеть: три полоски (тёмные — адрес получен)
    int nx = GFX_W - 16 - cw - 28;
    u32 nc = netcfg.configured ? RGB(30, 30, 34) : RGB(170, 170, 176);
    for (int b = 0; b < 3; b++)
        gfx_round_rect(nx + b * 5, 16 - (4 + b * 4), 3, 4 + b * 4, 1, nc, 255);
}

static int menu_items(int m, const char* const** items) {
    if (m == M_SYSTEM) {
        *items = sys_items;
        return (int)(sizeof(sys_items) / sizeof(sys_items[0]));
    }
    *items = app_items;
    return (int)(sizeof(app_items) / sizeof(app_items[0]));
}

static void menu_geometry(int m, int* x, int* y, int* w, int* h) {
    const char* const* it;
    int n = menu_items(m, &it);
    *x = m == M_SYSTEM ? 6 : APP_MENU_X - 8;
    *y = MENU_H + 2;
    *w = 190;
    *h = 8;
    for (int i = 0; i < n; i++)
        *h += it[i][0] == '-' ? 9 : 22;
}

// пункт меню под мышью или -1
static int menu_item_at(int m, int px, int py) {
    int x, y, w, h;
    menu_geometry(m, &x, &y, &w, &h);
    if (!inside(px, py, x, y, w, h))
        return -1;
    const char* const* it;
    int n = menu_items(m, &it);
    int iy = y + 4;
    for (int i = 0; i < n; i++) {
        int ih = it[i][0] == '-' ? 9 : 22;
        if (py >= iy && py < iy + ih)
            return it[i][0] == '-' ? -1 : i;
        iy += ih;
    }
    return -1;
}

static void draw_menu(void) {
    if (menu_open == M_NONE)
        return;
    int x, y, w, h;
    menu_geometry(menu_open, &x, &y, &w, &h);
    gfx_shadow(x, y, w, h, 14, 80);
    gfx_round_rect(x, y, w, h, 8, RGB(250, 250, 252), 235);
    const char* const* it;
    int n = menu_items(menu_open, &it);
    int iy = y + 4;
    for (int i = 0; i < n; i++) {
        if (it[i][0] == '-') {
            gfx_fill(x + 10, iy + 4, w - 20, 1, RGB(214, 214, 218));
            iy += 9;
            continue;
        }
        int hl = i == menu_hover;
        if (hl)
            gfx_round_rect(x + 5, iy, w - 10, 22, 5, RGB(10, 110, 230), 255);
        gfx_text_ui(x + 16, iy + 3, it[i], hl ? RGB(255, 255, 255) : RGB(30, 30, 36), FONT_UI);
        iy += 22;
    }
}

// раскладка Dock: размеры иконок (увеличение под мышью) и их x
static void dock_layout(int* px, int* pw) {
    // размеры считаем от центров иконок без увеличения (раскладка не «убегает»),
    // а растущий Dock раздвигаем вокруг курсора: иконка под мышью остаётся под ней
    int base_total = DOCK_N * DOCK_BASE + (DOCK_N - 1) * DOCK_GAP;
    int base_x0 = (GFX_W - base_total) / 2;
    int near = my >= GFX_H - 120 && menu_open == M_NONE && mx >= base_x0 - 40 &&
               mx < base_x0 + base_total + 40;
    int total = 0, before = 0;          // before — ширина слева от курсора
    for (int i = 0; i < DOCK_N; i++) {
        int size = DOCK_BASE;
        int bx = base_x0 + i * (DOCK_BASE + DOCK_GAP);
        if (near) {
            int c = bx + DOCK_BASE / 2;
            int d = mx > c ? mx - c : c - mx;
            if (d < 110) {
                int t = 110 - d;
                size += (DOCK_MAX - DOCK_BASE) * t * t / (110 * 110);
            }
            // доля этой ячейки (иконка + промежуток), лежащая левее курсора
            int cell = DOCK_BASE + DOCK_GAP, grown = size + DOCK_GAP;
            if (mx >= bx + cell)
                before += grown;
            else if (mx > bx)
                before += grown * (mx - bx) / cell;
        }
        dock[i].size = size;
        total += size + (i ? DOCK_GAP : 0);
    }
    int x = (GFX_W - total) / 2;
    if (near) {
        x = mx - before;
        if (x < 8) x = 8;
        if (x + total > GFX_W - 8) x = GFX_W - 8 - total;
    }
    *pw = total + 2 * 12;
    *px = x - 12;
    for (int i = 0; i < DOCK_N; i++) {
        dock[i].x = x;
        x += dock[i].size + DOCK_GAP;
    }
}

static int dock_running(int i) {
    if (dock[i].win >= 0)
        return wins[dock[i].win].visible || wins[dock[i].win].minimized;
    return app_window_of(dock[i].prog) >= 0;
}

static void draw_dock(void) {
    int px, pw;
    dock_layout(&px, &pw);
    int base_y = GFX_H - 8;             // низ иконок
    int ph = DOCK_BASE + 18;
    int py = base_y - ph + 6;
    gfx_shadow(px, py, pw, ph, 12, 60);
    gfx_round_rect(px, py, pw, ph, 16, RGB(245, 245, 250), 110);
    gfx_round_rect(px + 1, py + 1, pw - 2, ph - 2, 15, RGB(255, 255, 255), 40);
    dock_hover = -1;
    for (int i = 0; i < DOCK_N; i++) {
        int s = dock[i].size;
        int y = base_y - 8 - s;
        gfx_image_scaled(dock[i].x, y, s, s, &dock[i].img);
        if (dock_running(i))
            gfx_circle(dock[i].x + s / 2, base_y - 1, 2, RGB(30, 30, 40), 220);
        if (inside(mx, my, dock[i].x, y, s + DOCK_GAP, s + 10))
            dock_hover = i;
    }
    if (dock_hover >= 0 && menu_open == M_NONE && drag_win < 0) {
        struct dock_item* d = &dock[dock_hover];
        int tw = gfx_text_width(d->label, FONT_UI);
        int bx = d->x + d->size / 2 - tw / 2 - 10, by = base_y - 8 - d->size - 30;
        gfx_shadow(bx, by, tw + 20, 22, 8, 60);
        gfx_round_rect(bx, by, tw + 20, 22, 7, RGB(250, 250, 252), 235);
        gfx_text_ui(bx + 10, by + 3, d->label, RGB(30, 30, 36), FONT_UI);
    }
}

static void draw_cursor(void) {
    if (ic_cursor.px)
        gfx_image(mx - ic_cursor.hot_x, my - ic_cursor.hot_y, &ic_cursor, 255);
    else {
        gfx_fill(mx, my, 2, 10, RGB(255, 255, 255));
        gfx_fill(mx, my, 8, 2, RGB(255, 255, 255));
    }
}

static void redraw(void) {
    copy_wallpaper();
    int top = top_window();
    for (int i = 0; i < WIN_COUNT; i++)
        if (wins[zorder[i]].visible)
            draw_window(zorder[i], zorder[i] == top);
    if (resize_win >= 0) {              // контур будущего размера
        struct window* w = &wins[resize_win];
        gfx_round_rect(w->x, w->y, resize_w, resize_h, RADIUS, RGB(10, 110, 230), 40);
        gfx_blend_rect(w->x, w->y, resize_w, 2, RGB(10, 110, 230), 200);
        gfx_blend_rect(w->x, w->y + resize_h - 2, resize_w, 2, RGB(10, 110, 230), 200);
        gfx_blend_rect(w->x, w->y, 2, resize_h, RGB(10, 110, 230), 200);
        gfx_blend_rect(w->x + resize_w - 2, w->y, 2, resize_h, RGB(10, 110, 230), 200);
    }
    draw_menubar();
    draw_dock();
    draw_menu();
    draw_cursor();
    gfx_flip();
    dirty = 0;
    last_frame = pit_ticks();
}

// ============================================================
// вход / выход
// ============================================================

static u8* load(const char* path, u32* size) {
    u32 n = 0;
    u8* p = (u8*)fs_read(path, FS_ROOT, &n);
    if (!p)
        klog("gui: %s not found - fallback drawing", path);
    if (size)
        *size = n;
    return p;
}

int gui_start(void) {
    if (active)
        return 0;
    if (gfx_enter() != 0)
        return -1;
    if (!fonts_file) {
        u32 n = 0;
        fonts_file = load("/SYS/FONTS.BIN", &n);
        if (fonts_file && gfx_set_fonts(fonts_file, n) != 0)
            klog("gui: bad FONTS.BIN");
    }
    if (!icons_file) {
        icons_file = load("/SYS/ICONS.BIN", &icons_size);
        ic_logo = find_icon("LOGO");
        ic_folder = find_icon("SFOLDER");
        ic_file = find_icon("SFILE");
        ic_app = find_icon("SAPP");
        ic_cursor = find_icon("CURSOR");
        ic_about = find_icon("ABOUT");
        for (int i = 0; i < DOCK_N; i++)
            dock[i].img = find_icon(dock[i].icon);
    }
    if (!wallpaper)
        make_wallpaper();
    init_windows();
    vga_set_gui(1);
    active = 1;
    klog("gui: entered desktop %dx%d", GFX_W, GFX_H);
    exit_requested = 0;
    drag_win = -1;
    menu_open = M_NONE;
    term_version = 0xFFFFFFFF;
    show_window(WIN_TERM);
    dirty = 1;
    return 0;
}

static void gui_stop(void) {
    klog("gui: leaving desktop");
    appwin_kill_all();                  // окна программ без GUI не живут
    capture = -1;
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

// ============================================================
// события
// ============================================================

static void close_window(int id) {
    if (id >= WIN_APP) {                // программа решает сама (может спросить)
        struct win_event ev = { WE_CLOSE, 0, 0, 0, 0, 0 };
        appwin_post(id - WIN_APP, &ev);
        return;
    }
    wins[id].visible = 0;
    wins[id].minimized = 0;
}

static void minimize_window(int id) {
    if (id == WIN_ABOUT) {
        close_window(id);
        return;
    }
    wins[id].visible = 0;
    wins[id].minimized = 1;
}

static void zoom_window(int id) {
    struct window* w = &wins[id];
    if (id != WIN_FILES)
        return;                         // у остальных размер задан содержимым
    if (!w->zoomed) {
        w->sx = w->x; w->sy = w->y; w->sw = w->w; w->sh = w->h;
        w->x = 20;
        w->y = MENU_H + 10;
        w->w = GFX_W - 40;
        w->h = GFX_H - MENU_H - 110;
        w->zoomed = 1;
    } else {
        w->x = w->sx; w->y = w->sy; w->w = w->sw; w->h = w->sh;
        w->zoomed = 0;
    }
}

static void menu_action(int m, int item) {
    if (m == M_SYSTEM) {
        switch (item) {
        case 0:
            show_window(WIN_ABOUT);
            break;
        case 2:
            gui_request_exit();
            break;
        case 3:
            fs_sync();
            outb(0x64, 0xFE);
            break;
        case 4:
            fs_sync();
            gfx_fill(0, 0, GFX_W, GFX_H, RGB(0, 0, 0));
            gfx_text_ui(GFX_W / 2 - 80, GFX_H / 2 - 10, "BpOS has shut down.", RGB(200, 200, 200), FONT_BOLD);
            gfx_flip();
            __asm__ volatile("cli");
            for (;;)
                __asm__ volatile("hlt");
        }
        return;
    }
    int t = top_window();
    if (t < 0)
        return;
    if (item == 0)
        minimize_window(t);
    else
        close_window(t);
}

static void files_click(int cx, int cy, int cw) {
    if (inside(mx, my, cx + 10, cy + 5, 28, 20)) {      // «назад»
        if (files_dir != FS_ROOT) {
            char path[64];
            fs_path_of(files_dir, path, sizeof(path));
            int k = 0;
            while (path[k]) k++;
            while (k > 0 && path[k - 1] != '/') k--;
            path[k > 1 ? k - 1 : 1] = 0;
            int d = fs_resolve(path, FS_ROOT);
            files_dir = (d >= 0 || d == FS_ROOT) ? d : FS_ROOT;
            files_scroll = 0;
            files_sel = -1;
        }
        return;
    }
    int ly = cy + 36 + 20;
    if (my < ly || mx < cx || mx >= cx + cw)
        return;
    int idx = files_scroll + (my - ly) / 22;
    struct fs_dirent de;
    int it = 0, row = 0, found = 0;
    while (fs_dir_next(files_dir, &it, &de))
        if (row++ == idx) {
            found = 1;
            break;
        }
    if (!found) {
        files_sel = -1;
        return;
    }
    u32 now = pit_ticks();
    int dbl = files_click_row == idx && now - files_click_tick < 45;
    files_click_row = idx;
    files_click_tick = now;
    files_sel = idx;
    if (!dbl)
        return;
    files_click_row = -1;
    char path[96];
    fs_path_of(files_dir, path, sizeof(path));
    int k = 0;
    while (path[k]) k++;
    if (k > 1)
        path[k++] = '/';
    for (int i = 0; de.name[i] && k < 94; i++)
        path[k++] = de.name[i];
    path[k] = 0;
    if (de.is_dir) {
        int d = fs_resolve(path, FS_ROOT);
        if (d >= 0) {
            files_dir = d;
            files_scroll = 0;
            files_sel = -1;
        }
    } else if (is_elf(de.name)) {
        launch(path, files_dir, 0);
    } else if (has_ext(de.name, ".BMP")) {
        launch("/BIN/PREVIEW.ELF", files_dir, path);
    } else if (has_ext(de.name, ".TXT") || has_ext(de.name, ".SH") || has_ext(de.name, ".C") ||
               has_ext(de.name, ".MD") || has_ext(de.name, ".CFG")) {
        launch("/BIN/TEXTEDIT.ELF", files_dir, path);
    }
}

static void dock_click(int i) {
    struct dock_item* d = &dock[i];
    if (d->win >= 0) {
        int w = d->win;
        if (wins[w].visible && top_window() == w)
            minimize_window(w);         // уже сверху — клик сворачивает
        else
            show_window(w);
        return;
    }
    int w = app_window_of(d->prog);
    if (w >= 0)
        show_window(w);
    else
        launch(d->prog, FS_ROOT, 0);
}

static void on_click(void) {
    // открытое меню: пункт или закрыть
    if (menu_open != M_NONE) {
        int item = menu_item_at(menu_open, mx, my);
        int m = menu_open;
        menu_open = M_NONE;
        if (item >= 0) {
            menu_action(m, item);
            return;
        }
        if (my >= MENU_H)
            return;
    }
    // строка меню
    if (my < MENU_H) {
        if (mx < 40)
            menu_open = M_SYSTEM;
        else if (mx >= APP_MENU_X - 8 && mx < APP_MENU_X + gfx_text_width(app_name(), FONT_BOLD) + 8)
            menu_open = M_APP;
        menu_hover = -1;
        return;
    }
    // Dock
    if (dock_hover >= 0 && my >= GFX_H - DOCK_MAX - 30) {
        dock_click(dock_hover);
        return;
    }
    // окна сверху вниз
    for (int i = WIN_COUNT - 1; i >= 0; i--) {
        int id = zorder[i];
        struct window* w = &wins[id];
        if (!w->visible || !inside(mx, my, w->x, w->y, w->w, w->h))
            continue;
        raise_window(id);
        if (in_grip(w)) {               // правый нижний угол — растягивать
            resize_win = id;
            resize_w = w->w;
            resize_h = w->h;
            return;
        }
        if (my < w->y + TITLE_H) {
            for (int b = 0; b < 3; b++)
                if (inside(mx, my, w->x + 20 + b * 20 - 8, w->y + 6, 16, 16)) {
                    if (b == 0) close_window(id);
                    else if (b == 1) minimize_window(id);
                    else zoom_window(id);
                    return;
                }
            drag_win = id;              // тащим за заголовок
            drag_dx = mx - w->x;
            drag_dy = my - w->y;
            return;
        }
        if (id >= WIN_APP) {
            capture = id;               // нажатие внутри окна программы
            struct win_event ev = { WE_MOUSE_DOWN, 0, mx - w->x, my - w->y - TITLE_H, 1, 0 };
            appwin_post(id - WIN_APP, &ev);
        } else if (id == WIN_FILES) {
            files_click(w->x, w->y + TITLE_H, w->w);
        }
        return;
    }
}

void gui_handle_event(const struct event* e) {
    if (e->type == EV_KEY) {
        int top = top_window();
        if (top == WIN_TERM) {
            console_key(e->key);
        } else if (top == WIN_FILES) {
            if (e->key == KEY_UP && files_scroll > 0) files_scroll--;
            if (e->key == KEY_DOWN) files_scroll++;
        } else if (top >= WIN_APP) {    // клавиши — окну программы сверху
            struct win_event ev = { WE_KEY, 0, 0, 0, 0, e->key };
            appwin_post(top - WIN_APP, &ev);
        }
    } else if (e->type == EV_MOUSE) {
        mx += e->dx;
        my += e->dy;
        if (mx < 0) mx = 0;
        if (my < 0) my = 0;
        if (mx > GFX_W - 1) mx = GFX_W - 1;
        if (my > GFX_H - 1) my = GFX_H - 1;

        if (menu_open != M_NONE)
            menu_hover = menu_item_at(menu_open, mx, my);
        int left = e->buttons & 1, was = prev_buttons & 1;
        if (left && !was) {
            on_click();
        } else if (!left) {
            drag_win = -1;
            if (resize_win >= 0) {      // отпустили угол: применить размер
                struct window* w = &wins[resize_win];
                if (resize_win >= WIN_APP) {
                    struct win_event ev = { WE_RESIZE, 0, resize_w, resize_h - TITLE_H - BOTTOM, 0, 0 };
                    appwin_post(resize_win - WIN_APP, &ev);
                } else {
                    w->w = resize_w;
                    w->h = resize_h;
                    w->zoomed = 0;
                }
                resize_win = -1;
            }
            if (was && capture >= 0) {  // отпустили кнопку после нажатия в окне
                struct window* w = &wins[capture];
                struct win_event ev = { WE_MOUSE_UP, 0, mx - w->x, my - w->y - TITLE_H, 0, 0 };
                appwin_post(capture - WIN_APP, &ev);
                capture = -1;
            }
        }
        if (e->dx || e->dy) {           // движение — окну с захватом или под курсором
            int target = capture;
            if (target < 0) {
                int under = window_at(mx, my);
                if (under >= WIN_APP && my >= wins[under].y + TITLE_H)
                    target = under;
            }
            if (target >= 0 && drag_win < 0) {
                struct window* w = &wins[target];
                struct win_event ev = { WE_MOUSE_MOVE, 0, mx - w->x, my - w->y - TITLE_H,
                                        (u32)(e->buttons & 1), 0 };
                appwin_post(target - WIN_APP, &ev);
            }
        }
        if (left && resize_win >= 0) {
            struct window* w = &wins[resize_win];
            int maxw = resize_win >= WIN_APP ? APPWIN_MAX_W : GFX_W - w->x;
            int maxh = resize_win >= WIN_APP ? APPWIN_MAX_H + TITLE_H + BOTTOM : GFX_H - w->y;
            resize_w = mx - w->x + 4;
            resize_h = my - w->y + 4;
            if (resize_w < 220) resize_w = 220;
            if (resize_h < 150) resize_h = 150;
            if (resize_w > maxw) resize_w = maxw;
            if (resize_h > maxh) resize_h = maxh;
        }
        if (e->dz) {                    // колёсико — окну под курсором
            int under = window_at(mx, my);
            if (under == WIN_FILES) {
                files_scroll += e->dz * 3;
                if (files_scroll < 0)
                    files_scroll = 0;
            } else if (under >= WIN_APP) {
                struct window* w = &wins[under];
                struct win_event ev = { WE_SCROLL, 0, mx - w->x, e->dz, 0, 0 };
                appwin_post(under - WIN_APP, &ev);
            }
        }
        if (left && drag_win >= 0) {
            struct window* w = &wins[drag_win];
            w->x = mx - drag_dx;
            w->y = my - drag_dy;
            if (w->y < MENU_H) w->y = MENU_H;
            if (w->x < -w->w + 60) w->x = -w->w + 60;
            if (w->x > GFX_W - 60) w->x = GFX_W - 60;
            if (w->y > GFX_H - TITLE_H - 20) w->y = GFX_H - TITLE_H - 20;
            w->zoomed = 0;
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
    if (exit_requested) {               // запрос не от мыши (sysctl из sh)
        gui_stop();
        return;
    }
    u32 t = pit_ticks();
    if (t / PIT_FREQ != last_sec) { last_sec = t / PIT_FREQ; dirty = 1; }
    if (t / 50 != last_blink)     { last_blink = t / 50;     dirty = 1; }
    if (vga_version() != last_vga) { last_vga = vga_version(); dirty = 1; }
    if (appwin_take_dirty())       dirty = 1;
    if (dirty && t - last_frame >= 3)   // не чаще ~30 кадров в секунду
        redraw();
}
