#ifndef BPOS_EVENT_H
#define BPOS_EVENT_H

#include "types.h"

// События от драйверов (из обработчиков IRQ) для главного цикла kmain()
enum {
    EV_NONE  = 0,
    EV_KEY   = 1,   // key = ASCII-символ
    EV_MOUSE = 2,   // dx, dy — смещение (dy вниз положительный), buttons — биты кнопок
};

struct event {
    u8  type;
    u8  buttons;    // бит 0 — левая, бит 1 — правая, бит 2 — средняя
    u8   key;      // код клавиши, см. keys.h
    short dx, dy;
    signed char dz; // колёсико: + вниз
};

void event_push(const struct event* e);   // из IRQ (прерывания уже запрещены)
int  event_pop(struct event* out);        // из главного цикла: 1 — есть событие

#endif
