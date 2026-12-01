// ============================================
// BpOS — очередь событий (кольцевой буфер)
// Писатель — обработчики IRQ, читатель — главный цикл kmain().
// Подряд идущие события мыши склеиваются, чтобы очередь не
// переполнялась, пока GUI перерисовывает кадр.
// ============================================

#include "event.h"

#define EVQ_SIZE 128                    // степень двойки

static struct event q[EVQ_SIZE];
static volatile u32 head = 0;           // пишет IRQ
static volatile u32 tail = 0;           // читает kmain

void event_push(const struct event* e) {
    // склейка движения мыши: та же маска кнопок -> сложить смещения
    if (e->type == EV_MOUSE && head != tail) {
        struct event* last = &q[(head - 1) & (EVQ_SIZE - 1)];
        if (last->type == EV_MOUSE && last->buttons == e->buttons) {
            last->dx = (short)(last->dx + e->dx);
            last->dy = (short)(last->dy + e->dy);
            last->dz = (signed char)(last->dz + e->dz);
            return;
        }
    }
    if (head - tail >= EVQ_SIZE)
        return;                         // очередь полна — событие теряется
    q[head & (EVQ_SIZE - 1)] = *e;
    head++;
}

int event_pop(struct event* out) {
    int got = 0;
    __asm__ volatile("cli");
    if (tail != head) {
        *out = q[tail & (EVQ_SIZE - 1)];
        tail++;
        got = 1;
    }
    __asm__ volatile("sti");
    return got;
}
