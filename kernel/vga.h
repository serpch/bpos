#ifndef BPOS_VGA_H
#define BPOS_VGA_H

#include "types.h"

#define VGA_COLS 80
#define VGA_ROWS 25

enum {
    VGA_BLACK = 0, VGA_BLUE, VGA_GREEN, VGA_CYAN,
    VGA_RED, VGA_MAGENTA, VGA_BROWN, VGA_LIGHT_GRAY,
    VGA_DARK_GRAY, VGA_LIGHT_BLUE, VGA_LIGHT_GREEN, VGA_LIGHT_CYAN,
    VGA_LIGHT_RED, VGA_LIGHT_MAGENTA, VGA_YELLOW, VGA_WHITE,
};

u8  vga_attr(u8 fg, u8 bg);
void vga_clear(u8 attr);
void vga_put_char(char c, u8 attr);
void vga_print(const char* s, u8 attr);
void vga_print_hex(u32 v, u8 attr);
void vga_print_dec(u32 v, u8 attr);
void vga_backspace(void);

// графическая оболочка: консоль рисуется в окне «Терминал»
void vga_set_gui(int on);           // 1 — не писать в 0xB8000; 0 — вернуть текст
u16  vga_cell(int row, int col);    // ячейка теневого буфера (attr << 8 | символ)
void vga_cursor(int* row, int* col);
void vga_goto(int row, int col);     // поставить курсор
u32  vga_version(void);             // растёт при каждом изменении консоли
int  vga_cursor_visible(void);      // программа могла спрятать курсор (ESC[?25l)
void vga_ansi_reset(void);          // сбросить цвет/курсор после завершения программы

#endif
