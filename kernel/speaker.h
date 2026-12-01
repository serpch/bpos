#ifndef BPOS_SPEAKER_H
#define BPOS_SPEAKER_H

#include "types.h"

void speaker_tone(u32 freq, u32 ms);    // включить тон на ms (freq 0 — выключить)
void speaker_tick(void);                // из IRQ0: выключить, когда время вышло
int  speaker_playing(void);

#endif
