// ============================================
// BpOS — текстовая консоль 80x25
// Все ячейки хранятся в теневом буфере shadow[]. В текстовом
// режиме они сразу копируются в видеопамять VGA (0xB8000),
// в графическом — окно «Терминал» рисует shadow[] само
// (vga_cell/vga_cursor), а счётчик vga_version() подсказывает,
// что содержимое изменилось и окно пора перерисовать.
// ============================================

#include "vga.h"
#include "io.h"

#define VGA_ADDR ((volatile u16*)0xB8000)

static u16 shadow[VGA_COLS * VGA_ROWS];
static u8 cursor_row = 0;
static u8 cursor_col = 0;
static u8 default_attr = 0;
static int gui_mode = 0;
static volatile u32 version = 0;

static void put_cell(int i, u16 v) {
    shadow[i] = v;
    if (!gui_mode)
        VGA_ADDR[i] = v;
}

static void redraw_all(void) {
    for (int i = 0; i < VGA_COLS * VGA_ROWS; i++)
        VGA_ADDR[i] = shadow[i];
}

u8 vga_attr(u8 fg, u8 bg) {
    return (u8)(fg | (bg << 4));
}

void vga_clear(u8 attr) {
    u16 cell = ((u16)attr << 8) | ' ';
    for (int i = 0; i < VGA_COLS * VGA_ROWS; i++)
        put_cell(i, cell);
    cursor_row = 0;
    cursor_col = 0;
    default_attr = attr;
    version++;
}

static void scroll_if_needed(void) {
    if (cursor_row < VGA_ROWS)
        return;
    for (int i = 0; i < (VGA_ROWS - 1) * VGA_COLS; i++)
        shadow[i] = shadow[i + VGA_COLS];
    u16 cell = ((u16)default_attr << 8) | ' ';
    for (int i = (VGA_ROWS - 1) * VGA_COLS; i < VGA_ROWS * VGA_COLS; i++)
        shadow[i] = cell;
    if (!gui_mode)
        redraw_all();
    cursor_row = VGA_ROWS - 1;
}

void vga_put_char(char c, u8 attr) {
    version++;
    if (c == '\n') {
        cursor_col = 0;
        cursor_row++;
        scroll_if_needed();
        return;
    }
    put_cell(cursor_row * VGA_COLS + cursor_col, ((u16)attr << 8) | (u8)c);
    if (++cursor_col >= VGA_COLS) {
        cursor_col = 0;
        cursor_row++;
        scroll_if_needed();
    }
}

void vga_print(const char* s, u8 attr) {
    while (*s)
        vga_put_char(*s++, attr);
}

void vga_print_hex(u32 v, u8 attr) {
    vga_print("0x", attr);
    for (int i = 7; i >= 0; i--) {
        u32 digit = (v >> (i * 4)) & 0xF;
        vga_put_char((char)(digit < 10 ? '0' + digit : 'A' + digit - 10), attr);
    }
}

void vga_print_dec(u32 v, u8 attr) {
    char buf[12];
    int n = 0;
    if (v == 0) {
        vga_put_char('0', attr);
        return;
    }
    while (v) {
        buf[n++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (n)
        vga_put_char(buf[--n], attr);
}

void vga_backspace(void) {
    if (cursor_col == 0)
        return;
    cursor_col--;
    put_cell(cursor_row * VGA_COLS + cursor_col, ((u16)default_attr << 8) | ' ');
    version++;
}

// --- возврат в текстовый режим 03h после графики ---
// В QEMU framebuffer BGA перекрывает память VGA, поэтому после
// графики затёрты и шрифт (плоскость 2), и текст, а регистры VGA
// стоят в графическом режиме. Программируем режим 80x25 заново
// (стандартная таблица регистров) и грузим шрифт, который
// загрузчик скопировал из VGA BIOS в 0x1000.

#define FONT_ADDR ((const u8*)0x1000)

static const u8 mode03_seq[5]  = { 0x03, 0x00, 0x03, 0x00, 0x02 };
static const u8 mode03_crtc[25] = {
    0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0x4F, 0x0D, 0x0E,
    0x00, 0x00, 0x00, 0x50, 0x9C, 0x0E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3, 0xFF,
};
static const u8 mode03_gc[9]   = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0E, 0x00, 0xFF };
static const u8 mode03_ac[21]  = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B,
    0x3C, 0x3D, 0x3E, 0x3F, 0x0C, 0x00, 0x0F, 0x08, 0x00,
};

static void seq_w(u8 i, u8 v) { outb(0x3C4, i); outb(0x3C5, v); }
static void gc_w(u8 i, u8 v)  { outb(0x3CE, i); outb(0x3CF, v); }

static void load_font(void) {
    // доступ к плоскости 2 линейно по 0xA0000
    seq_w(2, 0x04); seq_w(4, 0x07);
    gc_w(4, 0x02);  gc_w(5, 0x00); gc_w(6, 0x04);
    volatile u8* plane = (volatile u8*)0xA0000;
    for (int c = 0; c < 256; c++)
        for (int j = 0; j < 32; j++)
            plane[c * 32 + j] = j < 16 ? FONT_ADDR[c * 16 + j] : 0;
    // обратно к текстовой адресации (плоскости 0/1, odd/even)
    seq_w(2, 0x03); seq_w(4, 0x02);
    gc_w(4, 0x00);  gc_w(5, 0x10); gc_w(6, 0x0E);
}

static void reset_text_mode(void) {
    outb(0x3C2, 0x67);                          // misc output
    for (u8 i = 0; i < 5; i++)
        seq_w(i, mode03_seq[i]);
    outb(0x3D4, 0x03); outb(0x3D5, inb(0x3D5) | 0x80);   // разблокировать CRTC 0..7
    outb(0x3D4, 0x11); outb(0x3D5, inb(0x3D5) & 0x7F);
    for (u8 i = 0; i < 25; i++) {
        outb(0x3D4, i);
        outb(0x3D5, mode03_crtc[i]);
    }
    for (u8 i = 0; i < 9; i++)
        gc_w(i, mode03_gc[i]);
    for (u8 i = 0; i < 21; i++) {
        (void)inb(0x3DA);                       // сброс триггера AC в «индекс»
        outb(0x3C0, i);
        outb(0x3C0, mode03_ac[i]);
    }
    (void)inb(0x3DA);
    outb(0x3C0, 0x20);                          // включить отображение
    load_font();
}

// --- связь с графической оболочкой ---

void vga_set_gui(int on) {
    gui_mode = on;
    if (!on) {
        reset_text_mode();
        redraw_all();               // вернулись в текст: показать накопленное
    }
}

u16 vga_cell(int row, int col) {
    return shadow[row * VGA_COLS + col];
}

void vga_cursor(int* row, int* col) {
    *row = cursor_row;
    *col = cursor_col;
}

u32 vga_version(void) {
    return version;
}
