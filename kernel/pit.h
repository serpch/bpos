#ifndef BPOS_PIT_H
#define BPOS_PIT_H

#include "types.h"

#define PIT_FREQ 100        // частота тиков, Гц

void pit_init(u32 freq);
u32  pit_ticks(void);
void pit_sleep_ms(u32 ms);

#endif
