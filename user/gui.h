#ifndef BPOS_LIBGUI_H
#define BPOS_LIBGUI_H

// libgui — окна для программ BpOS (нужна графическая оболочка: команда gui).
// Пиксели окна лежат в памяти процесса (win->px, 32 бита: 0x00RRGGBB),
// рисуем прямо в неё, на экран — win_present().

#include "libbp.h"

#define SYS_WIN_CREATE  12
#define SYS_WIN_PRESENT 13
#define SYS_WIN_EVENT   14
#define SYS_WIN_DESTROY 15

#define FONT_VADDR 0x5FFFF000ull        // шрифт BIOS 8x16, отображён ядром (только чтение)
#define WIN_VADDR(id) (0x60000000ull + (u64)(id) * 0x01000000ull)

#define RGB(r, g, b) (((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))
#define NO_BG 0xFF000000u               // текст без фона

enum { WE_NONE = 0, WE_KEY, WE_MOUSE_DOWN, WE_MOUSE_UP, WE_MOUSE_MOVE, WE_CLOSE };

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
} window;

window* win_open(int w, int h, const char* title);     // 0, если GUI не запущен
void    win_present(window* win);
void    win_close(window* win);
int     wait_event(win_event* ev);      // ждать событие любого окна
int     poll_event(win_event* ev);      // 1 — есть событие, 0 — нет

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

#endif
