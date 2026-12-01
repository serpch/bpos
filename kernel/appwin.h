#ifndef BPOS_APPWIN_H
#define BPOS_APPWIN_H

#include "types.h"

// Окна программ: пиксели в общем буфере (физически непрерывные страницы),
// отображённом и в ядро (identity), и в процесс по WIN_VADDR(id).

#define APPWIN_MAX      8               // окон в системе
#define APPWIN_PER_PROC 4               // окон у одного процесса (id 0..3)
#define APPWIN_MAX_W    1000
#define APPWIN_MAX_H    700
#define WINF_RESIZABLE  1               // окно можно растягивать за угол (WE_RESIZE)

enum { WE_NONE = 0, WE_KEY, WE_MOUSE_DOWN, WE_MOUSE_UP, WE_MOUSE_MOVE, WE_CLOSE,
       WE_RESIZE,                       // x, y — новый размер (вызовите win_resize)
       WE_SCROLL };                     // y — шаги колёсика (+ вниз)

// событие окна — так же его видит программа (user/gui.h)
struct win_event {
    u32 type;
    int win;                            // id окна у процесса
    int x, y;                           // мышь: координаты в клиентской области
    u32 buttons;                        // бит 0 — левая кнопка
    u32 key;                            // WE_KEY: код клавиши (keys.h)
};

// из системных вызовов (контекст процесса)
int  appwin_create(int slot, int pid, u64 cr3, int w, int h, const char* title, u32 flags);  // id или <0
int  appwin_resize(int slot, u64 cr3, int id, int w, int h);   // новый буфер на месте старого
int  appwin_present(int slot, int id);
int  appwin_destroy(int slot, u64 cr3, int id);
int  appwin_next_event(int slot, struct win_event* out);   // 1 — есть, 0 — нет
void appwin_destroy_all(int slot);      // процесс умер (task_reap)

// из GUI (задача 0); aw — глобальный индекс окна 0..APPWIN_MAX-1
void appwin_post(int aw, const struct win_event* e);
const u32* appwin_pixels(int aw, int* w, int* h);
int  appwin_take_dirty(void);           // было ли present с прошлой перерисовки
void appwin_kill_all(void);             // выход из GUI: завершить владельцев окон
int  appwin_owner(int aw);              // pid владельца окна или 0
int  appwin_flags(int aw);

#endif
