#ifndef BPOS_LIBGUI_H
#define BPOS_LIBGUI_H

// libgui — окна для программ BpOS (нужна графическая оболочка: команда gui).
// Пиксели окна лежат в памяти процесса (win->px, 32 бита: 0x00RRGGBB),
// рисуем прямо в неё, на экран — win_present().
// Два уровня: простое рисование (put_pixel, line, draw_text шрифтом BIOS)
// и элементы интерфейса ui_* в стиле рабочего стола (сглаженный шрифт
// DejaVu и иконки из /SYS, кнопки, сегменты, списки, полосы прокрутки).

#include "libbp.h"
#include "../common/draw.h"

#define SYS_WIN_CREATE  12
#define SYS_WIN_PRESENT 13
#define SYS_WIN_EVENT   14
#define SYS_WIN_DESTROY 15
#define SYS_WIN_RESIZE  51

#define FONT_VADDR 0x5FFFF000ull        // шрифт BIOS 8x16, отображён ядром (только чтение)
#define WIN_VADDR(id) (0x60000000ull + (u64)(id) * 0x01000000ull)

#define NO_BG 0xFF000000u               // текст без фона
#define WIN_RESIZABLE 1                 // win_open_ex: окно тянется за угол (придёт WE_RESIZE)

enum { WE_NONE = 0, WE_KEY, WE_MOUSE_DOWN, WE_MOUSE_UP, WE_MOUSE_MOVE, WE_CLOSE,
       WE_RESIZE,                       // x, y — новый размер: вызовите win_resize
       WE_SCROLL };                     // y — шаги колёсика (+ вниз)

typedef struct {
    u32 type;
    int win;                            // id окна
    int x, y;                           // мышь в координатах окна
    u32 buttons;                        // бит 0 — левая кнопка нажата
    u32 key;                            // WE_KEY: код клавиши (keys.h)
} win_event;

typedef struct {
    int id, w, h;
    u32* px;
    struct canvas cv;                   // тот же буфер для ui_* и dr_*
} window;

window* win_open(int w, int h, const char* title);     // 0, если GUI не запущен
window* win_open_ex(int w, int h, const char* title, u32 flags);
int     win_resize(window* win, int w, int h);  // после WE_RESIZE: 0 — буфер новый
void    win_present(window* win);
void    win_close(window* win);
int     wait_event(win_event* ev);      // ждать событие любого окна
int     poll_event(win_event* ev);      // 1 — есть событие, 0 — нет

// --- простое рисование ---
void put_pixel(window* win, int x, int y, u32 c);
void fill_rect(window* win, int x, int y, int w, int h, u32 c);
void rect(window* win, int x, int y, int w, int h, u32 c);
void line(window* win, int x0, int y0, int x1, int y1, u32 c);
void circle(window* win, int cx, int cy, int r, u32 c);
void fill_circle(window* win, int cx, int cy, int r, u32 c);
void draw_char(window* win, int x, int y, char ch, u32 fg, u32 bg);
void draw_text(window* win, int x, int y, const char* s, u32 fg, u32 bg);
int  text_width(const char* s);         // 8 px на символ

// sin/cos угла a/60 оборота, умноженные на 1024 (для часов; без FPU)
int  isin60(int a);
int  icos60(int a);

// --- тема и элементы интерфейса ---
#define UI_BG      RGB(236, 236, 238)   // фон окна
#define UI_PANEL   RGB(246, 246, 248)   // панель инструментов
#define UI_CONTROL RGB(255, 255, 255)   // кнопки, поля, списки
#define UI_BORDER  RGB(200, 200, 206)
#define UI_TEXT    RGB(28, 28, 32)
#define UI_TEXT2   RGB(120, 120, 130)   // второстепенный текст
#define UI_ACCENT  RGB(10, 122, 255)    // синий: выделение, основная кнопка
#define UI_ZEBRA   RGB(245, 246, 248)
enum { UI_NORMAL = 0, UI_PRIMARY = 1 };
enum { FONT_UI = DR_FONT_UI, FONT_BOLD = DR_FONT_BOLD, FONT_MONO = DR_FONT_MONO, FONT_BIG = DR_FONT_BIG };

typedef struct { int x, y, w, h; } ui_rect;

int  ui_init(void);                     // шрифты и иконки из /SYS (mmap); win_open зовёт сам
int  ui_inside(ui_rect r, int x, int y);
int  ui_text(window* win, int x, int y, const char* s, u32 color, int font);   // -> ширина
int  ui_text_width(const char* s, int font);
int  ui_font_height(int font);
void ui_text_center(window* win, ui_rect r, const char* s, u32 color, int font);
void ui_toolbar(window* win, int h);    // панель сверху окна с тонкой линией снизу
void ui_button(window* win, ui_rect r, const char* label, int style, int pressed);
void ui_segments(window* win, ui_rect r, const char* const* labels, int n, int selected);
int  ui_segment_at(ui_rect r, int n, int x, int y);    // номер сегмента под точкой или -1
void ui_swatch(window* win, int cx, int cy, int r, u32 color, int selected);
void ui_field(window* win, ui_rect r, const char* text, int focused);
void ui_row(window* win, ui_rect r, int index, int selected);       // фон строки списка
void ui_scrollbar(window* win, ui_rect track, int total, int visible, int offset);
void ui_graph(window* win, ui_rect r, const int* values, int n, int max, u32 color);
int  ui_icon(window* win, int x, int y, int size, const char* name);  // иконка из ICONS.BIN

// BMP 24/32 бита без сжатия: пиксели 0x00RRGGBB (malloc, освобождает вызывающий)
int  bmp_load(const char* path, u32** px, int* w, int* h);   // 0 или <0
int  bmp_save(const char* path, const u32* px, int w, int h);  // 24 бита

#endif
