// ============================================
// BpOS — таймер PIT 8253/8254 (IRQ0)
// Канал 0, режим 3 (square wave), базовая частота 1193180 Гц.
// ============================================

#include "types.h"
#include "io.h"
#include "pit.h"
#include "task.h"
#include "speaker.h"

#define PIT_DATA_CH0 0x40
#define PIT_COMMAND  0x43
#define PIT_BASE_FREQ 1193180

static volatile u32 ticks = 0;

// freq — желаемая частота прерываний в Гц
void pit_init(u32 freq) {
    u16 divisor = (u16)(PIT_BASE_FREQ / freq);
    outb(PIT_COMMAND, 0x36);            // канал 0, lobyte/hibyte, режим 3
    outb(PIT_DATA_CH0, (u8)(divisor & 0xFF));
    outb(PIT_DATA_CH0, (u8)(divisor >> 8));
}

// вызывается из irq0_stub (interrupts.asm)
void irq0_handler(void) {
    ticks++;
    speaker_tick();                     // выключить звук по истечении
    outb(0x20, 0x20);                   // EOI в PIC
}

u32 pit_ticks(void) {
    return ticks;
}

// Ждать ms миллисекунд (с точностью до тика, 10 мс при 100 Гц).
// Вызывает задача 0 (шелл). Ждём через cpu_idle(): это hlt, во время
// которого планировщик может отдать CPU процессам. Если позвать с
// запрещёнными прерываниями, исходное состояние IF восстанавливается.
// Нажатия клавиш во время ожидания копятся в очереди событий.
void pit_sleep_ms(u32 ms) {
    u32 wait = (ms * PIT_FREQ + 999) / 1000;
    u32 start = ticks;
    u64 flags;
    __asm__ volatile("pushfq; popq %0" : "=r"(flags));
    while (ticks - start < wait)
        cpu_idle();
    if (!(flags & 0x200))
        __asm__ volatile("cli");
}
