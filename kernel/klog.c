// ============================================
// BpOS — журнал ядра: COM1 (последовательный порт) и кольцо для dmesg
// COM1 настраивается на 38400 8N1 без прерываний: символ отправляется,
// когда освободится регистр передатчика (LSR бит 5). В QEMU порт
// попадает в -serial (файл, stdio, окно). Каждая строка журнала
// получает метку времени с загрузки: "[  12.34] ...".
// ============================================

#include <stdarg.h>
#include "klog.h"
#include "io.h"
#include "pit.h"
#include "vga.h"

#define COM1 0x3F8
#define RING 8192

static int present = 0;
static char ring[RING];
static u32 ring_head = 0;               // всего записано байт (позиция = head % RING)
static int at_line_start = 1;

void serial_init(void) {
    outb(COM1 + 1, 0x00);               // прерывания выключены
    outb(COM1 + 3, 0x80);               // DLAB — доступ к делителю
    outb(COM1 + 0, 0x03);               // 115200 / 3 = 38400 бод
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);               // 8 бит, без чётности, 1 стоп-бит
    outb(COM1 + 2, 0xC7);               // FIFO вкл., очистить, порог 14 байт
    outb(COM1 + 4, 0x03);               // DTR + RTS
    present = inb(COM1 + 5) != 0xFF;    // нет порта — шина читается как 0xFF
}

int serial_present(void) {
    return present;
}

void serial_putc(char c) {
    if (!present)
        return;
    for (int i = 0; i < 100000 && !(inb(COM1 + 5) & 0x20); i++) {}
    outb(COM1, (u8)c);
}

static void put(char c) {
    if (at_line_start) {
        // метка времени [ссс.сс]
        u32 t = pit_ticks();
        char stamp[16];
        u32 s = t / 100, cs = t % 100;
        int n = 0;
        stamp[n++] = '[';
        char d[10];
        int k = 0;
        do { d[k++] = (char)('0' + s % 10); s /= 10; } while (s);
        for (int pad = k; pad < 5; pad++)
            stamp[n++] = ' ';
        while (k)
            stamp[n++] = d[--k];
        stamp[n++] = '.';
        stamp[n++] = (char)('0' + cs / 10);
        stamp[n++] = (char)('0' + cs % 10);
        stamp[n++] = ']';
        stamp[n++] = ' ';
        at_line_start = 0;
        for (int i = 0; i < n; i++) {
            ring[ring_head++ % RING] = stamp[i];
            serial_putc(stamp[i]);
        }
    }
    ring[ring_head++ % RING] = c;
    if (c == '\n')
        serial_putc('\r');
    serial_putc(c);
    if (c == '\n')
        at_line_start = 1;
}

static void put_str(const char* s) {
    while (*s)
        put(*s++);
}

static void put_num(u64 v, int base) {
    char d[24];
    int k = 0;
    do {
        u64 r = v % (u64)base;
        d[k++] = (char)(r < 10 ? '0' + r : 'a' + r - 10);
        v /= (u64)base;
    } while (v);
    while (k)
        put(d[--k]);
}

void klog(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            put(*fmt);
            continue;
        }
        fmt++;
        switch (*fmt) {
        case 's': put_str(va_arg(ap, const char*)); break;
        case 'c': put((char)va_arg(ap, int)); break;
        case 'u': put_num(va_arg(ap, unsigned), 10); break;
        case 'x': put_num(va_arg(ap, unsigned), 16); break;
        case 'p': put_str("0x"); put_num(va_arg(ap, u64), 16); break;
        case 'd': {
            int v = va_arg(ap, int);
            if (v < 0) { put('-'); v = -v; }
            put_num((u64)v, 10);
            break;
        }
        case 0: fmt--; break;
        default: put('%'); put(*fmt);
        }
    }
    va_end(ap);
    if (!at_line_start)
        put('\n');                      // каждая запись — отдельная строка
}

void klog_raw(const char* s, u32 len) {
    for (u32 i = 0; i < len; i++)
        if (s[i] == '\n' || (s[i] >= 32 && s[i] < 127))
            put(s[i]);
    if (!at_line_start)
        put('\n');
}

void klog_dump(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u32 start = ring_head > RING ? ring_head - RING : 0;
    if (ring_head > RING)                       // начать с целой строки
        while (start < ring_head && ring[start % RING] != '\n')
            start++;
    for (u32 i = start; i < ring_head; i++)
        vga_put_char(ring[i % RING], attr);
}

// журнал для программ (dmesg): байты с позиции pos от начала сохранённого
// (с первой целой строки); сколько скопировано, 0 — конец
u32 klog_read(u32 pos, char* dst, u32 len) {
    u32 start = ring_head > RING ? ring_head - RING : 0;
    if (ring_head > RING)
        while (start < ring_head && ring[start % RING] != '\n')
            start++;
    u32 n = 0;
    for (u32 i = start + pos; i < ring_head && n < len; i++)
        dst[n++] = ring[i % RING];
    return n;
}
