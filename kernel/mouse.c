// ============================================
// BpOS — мышь PS/2 (IRQ12, порт AUX контроллера 8042)
// Пакет 3 байта: [флаги][dx][dy] (с колёсиком — 4-й байт: прокрутка;
// включается «волшебной» последовательностью частот 200, 100, 80 — после
// неё мышь IntelliMouse отвечает ID 3). Флаги: бит 0..2 — кнопки,
// бит 3 — всегда 1 (синхронизация), бит 4/5 — знак dx/dy,
// бит 6/7 — переполнение. Готовое движение -> очередь событий.
// ============================================

#include "types.h"
#include "io.h"
#include "event.h"
#include "klog.h"

#define KBC_DATA   0x60
#define KBC_STATUS 0x64
#define KBC_CMD    0x64

static u8 packet[4];
static int packet_idx = 0;
static int packet_len = 3;              // 4 — мышь с колёсиком

static void wait_write(void) {
    for (int i = 0; i < 100000; i++)
        if (!(inb(KBC_STATUS) & 0x02))
            return;
}

static int wait_read(void) {
    for (int i = 0; i < 100000; i++)
        if (inb(KBC_STATUS) & 0x01)
            return 1;
    return 0;
}

static void mouse_write(u8 v) {
    wait_write();
    outb(KBC_CMD, 0xD4);                // следующий байт — устройству AUX
    wait_write();
    outb(KBC_DATA, v);
    if (wait_read())
        (void)inb(KBC_DATA);            // ACK 0xFA
}

void mouse_init(void) {
    wait_write();
    outb(KBC_CMD, 0xA8);                // включить порт AUX

    wait_write();
    outb(KBC_CMD, 0x20);                // прочитать командный байт
    u8 cfg = wait_read() ? inb(KBC_DATA) : 0;
    cfg |= 0x02;                        // IRQ12 разрешено
    cfg &= (u8)~0x20;                   // тактирование AUX включено
    wait_write();
    outb(KBC_CMD, 0x60);                // записать командный байт
    wait_write();
    outb(KBC_DATA, cfg);

    mouse_write(0xF6);                  // настройки по умолчанию
    // колёсико: частоты 200, 100, 80, затем «какой ты?» — 3 значит IntelliMouse
    static const u8 rates[3] = { 200, 100, 80 };
    for (int i = 0; i < 3; i++) {
        mouse_write(0xF3);
        mouse_write(rates[i]);
    }
    mouse_write(0xF2);
    int id = wait_read() ? inb(KBC_DATA) : 0;
    packet_len = id == 3 ? 4 : 3;
    klog("mouse: PS/2 id %d, %s", id, id == 3 ? "wheel (IntelliMouse)" : "no wheel");
    mouse_write(0xF4);                  // включить потоковую передачу

    // выбросить запоздавшие ACK, чтобы первый пакет не съехал
    for (int i = 0; i < 16 && (inb(KBC_STATUS) & 0x01); i++)
        (void)inb(KBC_DATA);
    packet_idx = 0;
}

// вызывается из irq12_stub (interrupts.asm)
void irq12_handler(void) {
    u8 b = inb(KBC_DATA);

    if (packet_idx == 0 && (!(b & 0x08) || b == 0xFA)) {
        // не первый байт пакета (или ACK команды) — ждём синхронизации
    } else {
        packet[packet_idx++] = b;
        if (packet_idx == packet_len) {
            packet_idx = 0;
            u8 f = packet[0];
            if (!(f & 0xC0)) {          // пакеты с переполнением отбрасываем
                int dx = packet[1] - ((f & 0x10) ? 256 : 0);
                int dy = packet[2] - ((f & 0x20) ? 256 : 0);
                struct event e = {
                    .type = EV_MOUSE,
                    .buttons = (u8)(f & 0x07),
                    .dx = (short)dx,
                    .dy = (short)-dy,       // у PS/2 вверх — плюс, на экране — минус
                    .dz = packet_len == 4 ? (signed char)((packet[3] & 0x08) ? (packet[3] | 0xF0) : (packet[3] & 0x0F)) : 0,
                };
                event_push(&e);
            }
        }
    }

    outb(0xA0, 0x20);                   // EOI slave
    outb(0x20, 0x20);                   // EOI master
}
