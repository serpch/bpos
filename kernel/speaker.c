// ============================================
// BpOS — PC speaker: тон через канал 2 PIT
// Частота — делитель 1193180/f в канале 2 (режим 3, меандр), динамик
// включают биты 0 (gate канала 2) и 1 (данные динамика) порта 0x61.
// speaker_tone не блокирует: запоминает тик окончания, а speaker_tick
// (из обработчика IRQ0) выключает звук, когда время вышло.
// В QEMU звук слышен с -audiodev sdl,id=snd -machine pcspk-audiodev=snd.
// ============================================

#include "speaker.h"
#include "io.h"
#include "pit.h"
#include "klog.h"

static volatile u32 off_tick = 0;
static volatile int playing = 0;

static void off(void) {
    outb(0x61, inb(0x61) & (u8)~0x03);
    playing = 0;
}

void speaker_tone(u32 freq, u32 ms) {
    if (freq < 20 || freq > 20000 || ms == 0) {
        off();
        return;
    }
    if (ms > 5000)
        ms = 5000;
    u32 div = 1193180 / freq;
    outb(0x43, 0xB6);                   // канал 2, lo/hi, режим 3
    outb(0x42, (u8)(div & 0xFF));
    outb(0x42, (u8)(div >> 8));
    outb(0x61, inb(0x61) | 0x03);
    u32 ticks = (ms * PIT_FREQ + 999) / 1000;
    off_tick = pit_ticks() + (ticks ? ticks : 1);
    playing = 1;
    klog("speaker on %u Hz %u ms", freq, ms);
}

void speaker_tick(void) {
    if (playing && (int)(pit_ticks() - off_tick) >= 0)
        off();
}

int speaker_playing(void) {
    return playing;
}
