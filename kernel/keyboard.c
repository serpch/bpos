// ============================================
// BpOS — драйвер клавиатуры (IRQ1, скан-коды set 1)
// ============================================

#include "types.h"
#include "io.h"
#include "vga.h"
#include "event.h"
#include "keys.h"

#define KB_DATA_PORT 0x60
#define PIC_EOI_PORT 0x20
#define PIC_EOI_CMD  0x20

// скан-коды set 1 -> ASCII (US раскладка)
static const char scancode_ascii[128] = {
    0,   0,   '1', '2', '3', '4', '5', '6',
    '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i',
    'o', 'p', '[', ']', '\n', 0,   'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';',
    '\'', '`', 0,   '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0,   '*',
    0,   ' ',
};

// те же клавиши с нажатым Shift
static const char scancode_ascii_shift[128] = {
    0,   0,   '!', '@', '#', '$', '%', '^',
    '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I',
    'O', 'P', '{', '}', '\n', 0,   'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':',
    '"', '~', 0,   '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0,   '*',
    0,   ' ',
};

#define SC_LSHIFT_DOWN 0x2A
#define SC_RSHIFT_DOWN 0x36
#define SC_LSHIFT_UP   0xAA
#define SC_RSHIFT_UP   0xB6

#define SC_CTRL_DOWN   0x1D             // левый Ctrl (правый — 0xE0 0x1D)
#define SC_CTRL_UP     0x9D
#define SC_ESC         0x01
#define SC_EXTENDED    0xE0             // префикс расширенных клавиш

static int shift_pressed = 0;
static int ctrl_pressed = 0;
static int extended = 0;                // предыдущий байт был 0xE0

static void push_key(u8 k) {
    struct event e = { .type = EV_KEY, .key = k };
    event_push(&e);
}

// расширенные скан-коды (после 0xE0): стрелки, Home/End/Delete
static u8 extended_key(u8 sc) {
    switch (sc) {
    case 0x48: return KEY_UP;
    case 0x50: return KEY_DOWN;
    case 0x4B: return KEY_LEFT;
    case 0x4D: return KEY_RIGHT;
    case 0x47: return KEY_HOME;
    case 0x4F: return KEY_END;
    case 0x53: return KEY_DEL;
    }
    return 0;
}

// вызывается из int_dispatch (IRQ1)
void irq1_handler(void) {
    u8 scancode = inb(KB_DATA_PORT);

    if (scancode == SC_EXTENDED) {
        extended = 1;
    } else if (extended) {
        extended = 0;
        if ((scancode & 0x7F) == SC_CTRL_DOWN)          // правый Ctrl
            ctrl_pressed = !(scancode & 0x80);
        else if (!(scancode & 0x80)) {
            u8 k = extended_key(scancode);
            if (k)
                push_key(k);
        }
    } else if (scancode == SC_LSHIFT_DOWN || scancode == SC_RSHIFT_DOWN) {
        shift_pressed = 1;
    } else if (scancode == SC_LSHIFT_UP || scancode == SC_RSHIFT_UP) {
        shift_pressed = 0;
    } else if (scancode == SC_CTRL_DOWN) {
        ctrl_pressed = 1;
    } else if (scancode == SC_CTRL_UP) {
        ctrl_pressed = 0;
    } else if (scancode == SC_ESC) {
        push_key(KEY_ESC);
    } else if (!(scancode & 0x80)) {    // только нажатия, отпускания игнорим
        char c = shift_pressed
               ? scancode_ascii_shift[scancode]
               : scancode_ascii[scancode];
        if (c && ctrl_pressed && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            c = (char)KEY_CTRL(c);      // Ctrl+буква -> 1..26
        if (c)
            push_key((u8)c);            // символ -> очередь событий (kmain)
    }

    outb(PIC_EOI_PORT, PIC_EOI_CMD);    // EOI — разрешаем следующие IRQ
}

void keyboard_init(void) {
    // всё в обработчике; инициализация не нужна
}
