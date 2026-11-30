// ============================================
// BpOS — драйвер клавиатуры (IRQ1, скан-коды set 1)
// ============================================

#include "types.h"
#include "io.h"
#include "vga.h"
#include "event.h"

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

static int shift_pressed = 0;

// вызывается из irq1_stub (interrupts.asm)
void irq1_handler(void) {
    u8 scancode = inb(KB_DATA_PORT);

    if (scancode == SC_LSHIFT_DOWN || scancode == SC_RSHIFT_DOWN)
        shift_pressed = 1;
    else if (scancode == SC_LSHIFT_UP || scancode == SC_RSHIFT_UP)
        shift_pressed = 0;
    else if (!(scancode & 0x80)) {      // только нажатия, отпускания игнорим
        char c = shift_pressed
               ? scancode_ascii_shift[scancode]
               : scancode_ascii[scancode];
        if (c) {                        // символ -> очередь событий (kmain)
            struct event e = { .type = EV_KEY, .key = c };
            event_push(&e);
        }
    }

    outb(PIC_EOI_PORT, PIC_EOI_CMD);    // EOI — разрешаем следующие IRQ
}

void keyboard_init(void) {
    // всё в обработчике; инициализация не нужна
}
