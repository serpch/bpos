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
static u8 cursor_col = 0;               // 80 = «отложенный перенос»: следующий символ — с новой строки
static u8 default_attr = 0;
static int gui_mode = 0;
static int cursor_visible = 1;
static volatile u32 version = 0;

// --- ANSI escape-последовательности (подмножество, для программ) ---
//   ESC[2J очистить экран, ESC[H / ESC[r;cH курсор, ESC[K стереть до конца строки,
//   ESC[nA/B/C/D сдвиг курсора, ESC[0m сброс цвета, ESC[1m яркий, ESC[3Xm/ESC[4Xm
//   цвет текста/фона, ESC[?25l / ESC[?25h спрятать/показать курсор.
// v3.9 (vi, less, ash): ESC[1J/2K, ESC[nG/nd, ESC[nL/M (строки), ESC[nP/@/X (символы),
//   ESC[t;br — область прокрутки, ESC[7m/27m инверсия, ESC 7/8 — сохранить/вернуть
//   курсор, ESC M — обратный перевод строки, ESC c — сброс.
enum { ANSI_NONE, ANSI_ESC, ANSI_CSI };
static int ansi_state = ANSI_NONE;
static int ansi_params[4];
static int ansi_nparams = 0;
static int ansi_private = 0;            // встретился '?'
static int ansi_color = 0;              // программа задала свой цвет
static u8  ansi_fg = 7, ansi_bg = 0, ansi_bold = 0, ansi_rev = 0;
static int scroll_top = 0, scroll_bot = VGA_ROWS - 1;  // область прокрутки (ESC[t;br)
static int saved_row = 0, saved_col = 0;

static const u8 ansi_to_vga[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };    // ANSI -> индекс палитры VGA

static void put_cell(int i, u16 v) {
    shadow[i] = v;
    if (!gui_mode)
        VGA_ADDR[i] = v;
}

// аппаратный курсор VGA (CRTC 0x0E/0x0F — позиция, 0x0A бит 5 — спрятать)
static void hw_cursor_update(void) {
    if (gui_mode)
        return;
    u16 pos = (u16)(cursor_row * VGA_COLS + (cursor_col < VGA_COLS ? cursor_col : VGA_COLS - 1));
    outb(0x3D4, 0x0F); outb(0x3D5, (u8)(pos & 0xFF));
    outb(0x3D4, 0x0E); outb(0x3D5, (u8)(pos >> 8));
    outb(0x3D4, 0x0A); outb(0x3D5, cursor_visible ? 0x0D : 0x20);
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
    hw_cursor_update();
}

// сдвинуть строки [top, bot] на n вверх (n > 0) или вниз (n < 0), освободившиеся — пустые
static void scroll_rows(int top, int bot, int n) {
    u16 cell = ((u16)default_attr << 8) | ' ';
    if (n > 0) {
        for (int r = top; r <= bot; r++)
            for (int c = 0; c < VGA_COLS; c++)
                shadow[r * VGA_COLS + c] = r + n <= bot ? shadow[(r + n) * VGA_COLS + c] : cell;
    } else if (n < 0) {
        for (int r = bot; r >= top; r--)
            for (int c = 0; c < VGA_COLS; c++)
                shadow[r * VGA_COLS + c] = r + n >= top ? shadow[(r + n) * VGA_COLS + c] : cell;
    }
    if (!gui_mode)
        redraw_all();
}

static void scroll_if_needed(void) {
    if (cursor_row == scroll_bot + 1 && scroll_bot < VGA_ROWS - 1) {
        scroll_rows(scroll_top, scroll_bot, 1);     // перевод строки внизу области прокрутки
        cursor_row = (u8)scroll_bot;
        return;
    }
    if (cursor_row < VGA_ROWS)
        return;
    scroll_rows(scroll_bot < VGA_ROWS - 1 ? 0 : scroll_top, VGA_ROWS - 1, 1);
    cursor_row = VGA_ROWS - 1;
}

static u8 effective_attr(u8 attr) {
    u8 a = attr;
    if (ansi_color)
        a = (u8)((ansi_to_vga[ansi_fg] | (ansi_bold ? 8 : 0)) | (ansi_to_vga[ansi_bg] << 4));
    if (ansi_rev)
        a = (u8)(((a & 0x0F) << 4) | ((a >> 4) & 0x0F));
    return a;
}

static void erase(int from, int to, u8 attr) {         // [from, to) в ячейках
    u16 cell = ((u16)attr << 8) | ' ';
    for (int i = from; i < to; i++)
        put_cell(i, cell);
}

static int param(int i, int def) {
    return (i < ansi_nparams && ansi_params[i] > 0) ? ansi_params[i] : def;
}

static void ansi_sgr(void) {
    if (ansi_nparams == 0) {
        ansi_params[0] = 0;
        ansi_nparams = 1;
    }
    for (int i = 0; i < ansi_nparams; i++) {
        int p = ansi_params[i];
        if (p == 0) {
            ansi_color = 0; ansi_fg = 7; ansi_bg = 0; ansi_bold = 0; ansi_rev = 0;
        } else if (p == 1) {
            ansi_color = 1; ansi_bold = 1;
        } else if (p == 7) {
            ansi_rev = 1;
        } else if (p == 27) {
            ansi_rev = 0;
        } else if (p == 22) {
            ansi_bold = 0;
        } else if (p == 39) {
            ansi_fg = 7;
        } else if (p == 49) {
            ansi_bg = 0;
        } else if (p >= 30 && p <= 37) {
            ansi_color = 1; ansi_fg = (u8)(p - 30);
        } else if (p >= 40 && p <= 47) {
            ansi_color = 1; ansi_bg = (u8)(p - 40);
        }
    }
}

static void ansi_command(char cmd, u8 attr) {
    int row = cursor_row, col = cursor_col < VGA_COLS ? cursor_col : VGA_COLS - 1;
    u8 a = effective_attr(attr);
    switch (cmd) {
    case 'H': case 'f':
        row = param(0, 1) - 1;
        col = param(1, 1) - 1;
        break;
    case 'A': row -= param(0, 1); break;
    case 'B': row += param(0, 1); break;
    case 'C': col += param(0, 1); break;
    case 'D': col -= param(0, 1); break;
    case 'J':
        if (param(0, 0) == 2 || param(0, 0) == 3)
            erase(0, VGA_COLS * VGA_ROWS, a);
        else if (param(0, 0) == 1)                      // от начала экрана до курсора
            erase(0, row * VGA_COLS + col + 1, a);
        else                                            // от курсора до конца экрана
            erase(row * VGA_COLS + col, VGA_COLS * VGA_ROWS, a);
        break;
    case 'K':
        if (param(0, 0) == 1)
            erase(row * VGA_COLS, row * VGA_COLS + col + 1, a);
        else if (param(0, 0) == 2)
            erase(row * VGA_COLS, (row + 1) * VGA_COLS, a);
        else
            erase(row * VGA_COLS + col, (row + 1) * VGA_COLS, a);
        break;
    case 'G': case '`':
        col = param(0, 1) - 1;
        break;
    case 'd':
        row = param(0, 1) - 1;
        break;
    case 'E': row += param(0, 1); col = 0; break;
    case 'F': row -= param(0, 1); col = 0; break;
    case 'L': case 'M': {                               // вставить / удалить строки
        int bot = row <= scroll_bot ? scroll_bot : VGA_ROWS - 1;
        int n = param(0, 1);
        scroll_rows(row, bot, cmd == 'L' ? -n : n);
        col = 0;
        break;
    }
    case 'P': case '@': case 'X': {                     // удалить / вставить / стереть символы
        int n = param(0, 1);
        int base = row * VGA_COLS;
        u16 blank = ((u16)a << 8) | ' ';
        if (cmd == 'X') {
            erase(base + col, base + (col + n < VGA_COLS ? col + n : VGA_COLS), a);
        } else if (cmd == 'P') {
            for (int c = col; c < VGA_COLS; c++)
                put_cell(base + c, c + n < VGA_COLS ? shadow[base + c + n] : blank);
        } else {
            for (int c = VGA_COLS - 1; c >= col; c--)
                put_cell(base + c, c - n >= col ? shadow[base + c - n] : blank);
        }
        break;
    }
    case 'r':
        scroll_top = param(0, 1) - 1;
        scroll_bot = param(1, VGA_ROWS) - 1;
        if (scroll_top < 0 || scroll_bot >= VGA_ROWS || scroll_top >= scroll_bot) {
            scroll_top = 0;
            scroll_bot = VGA_ROWS - 1;
        }
        row = 0;
        col = 0;
        break;
    case 's':
        saved_row = row; saved_col = col;
        break;
    case 'u':
        row = saved_row; col = saved_col;
        break;
    case 'm':
        ansi_sgr();
        break;
    case 'h': case 'l':
        if (ansi_private && param(0, 0) == 25)
            cursor_visible = (cmd == 'h');
        break;
    }
    if (row < 0) row = 0;
    if (row >= VGA_ROWS) row = VGA_ROWS - 1;
    if (col < 0) col = 0;
    if (col >= VGA_COLS) col = VGA_COLS - 1;
    cursor_row = (u8)row;
    cursor_col = (u8)col;
}

// возвращает 1, если символ съеден escape-последовательностью
static int ansi_feed(char c, u8 attr) {
    if (ansi_state == ANSI_NONE) {
        if (c != 27)
            return 0;
        ansi_state = ANSI_ESC;
        return 1;
    }
    if (ansi_state == ANSI_ESC) {
        if (c == '7' || c == '8' || c == 'M' || c == 'c' || c == 'D' || c == 'E') {
            ansi_state = ANSI_NONE;
            if (c == '7') {
                saved_row = cursor_row;
                saved_col = cursor_col < VGA_COLS ? cursor_col : VGA_COLS - 1;
            } else if (c == '8') {
                cursor_row = (u8)saved_row;
                cursor_col = (u8)saved_col;
            } else if (c == 'M') {                      // вверх; на верху области — прокрутка вниз
                if (cursor_row == scroll_top)
                    scroll_rows(scroll_top, scroll_bot, -1);
                else if (cursor_row > 0)
                    cursor_row--;
            } else if (c == 'D' || c == 'E') {          // вниз (E — ещё и в начало строки)
                if (c == 'E')
                    cursor_col = 0;
                cursor_row++;
                scroll_if_needed();
            } else {                                    // ESC c: сброс терминала
                ansi_color = 0; ansi_fg = 7; ansi_bg = 0; ansi_bold = 0; ansi_rev = 0;
                scroll_top = 0; scroll_bot = VGA_ROWS - 1;
                erase(0, VGA_COLS * VGA_ROWS, default_attr);
                cursor_row = 0; cursor_col = 0;
            }
            return 1;
        }
        if (c == '[') {
            ansi_state = ANSI_CSI;
            ansi_nparams = 0;
            ansi_private = 0;
            for (int i = 0; i < 4; i++)
                ansi_params[i] = 0;
        } else {
            ansi_state = ANSI_NONE;                     // неподдерживаемое — пропускаем
        }
        return 1;
    }
    // ANSI_CSI: параметры через ';', затем буква-команда
    if (c == '?') {
        ansi_private = 1;
    } else if (c >= '0' && c <= '9') {
        if (ansi_nparams == 0)
            ansi_nparams = 1;
        int* p = &ansi_params[ansi_nparams - 1];
        if (*p < 1000)
            *p = *p * 10 + (c - '0');
    } else if (c == ';') {
        if (ansi_nparams == 0)
            ansi_nparams = 1;
        if (ansi_nparams < 4)
            ansi_nparams++;
    } else {
        ansi_command(c, attr);
        ansi_state = ANSI_NONE;
    }
    return 1;
}

void vga_ansi_reset(void) {
    ansi_state = ANSI_NONE;
    ansi_color = 0;
    ansi_fg = 7; ansi_bg = 0; ansi_bold = 0; ansi_rev = 0;
    scroll_top = 0; scroll_bot = VGA_ROWS - 1;
    cursor_visible = 1;
    hw_cursor_update();
}

int vga_cursor_visible(void) {
    return cursor_visible;
}

void vga_put_char(char c, u8 attr) {
    version++;
    if (ansi_feed(c, attr)) {
        hw_cursor_update();
        return;
    }
    if (c == '\n') {
        cursor_col = 0;
        cursor_row++;
        scroll_if_needed();
    } else if (c == '\r') {
        cursor_col = 0;
    } else if (c == '\b') {
        if (cursor_col > 0)
            cursor_col--;
    } else if (c == '\t') {
        do
            vga_put_char(' ', attr);
        while (cursor_col % 8 && cursor_col < VGA_COLS);
        return;
    } else {
        if (cursor_col >= VGA_COLS) {                   // отложенный перенос
            cursor_col = 0;
            cursor_row++;
            scroll_if_needed();
        }
        put_cell(cursor_row * VGA_COLS + cursor_col, ((u16)effective_attr(attr) << 8) | (u8)c);
        cursor_col++;                                   // 80 — перенос при следующем символе
    }
    hw_cursor_update();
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
    hw_cursor_update();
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
        hw_cursor_update();
    }
}

u16 vga_cell(int row, int col) {
    return shadow[row * VGA_COLS + col];
}

void vga_cursor(int* row, int* col) {
    *row = cursor_row;
    *col = cursor_col;
}

// поставить курсор (для редактора строки шелла)
void vga_goto(int row, int col) {
    if (row < 0) row = 0;
    if (row >= VGA_ROWS) row = VGA_ROWS - 1;
    if (col < 0) col = 0;
    if (col > VGA_COLS) col = VGA_COLS;
    cursor_row = (u8)row;
    cursor_col = (u8)col;
    version++;
    hw_cursor_update();
}

u32 vga_version(void) {
    return version;
}
