#ifndef BPOS_KLOG_H
#define BPOS_KLOG_H

#include "types.h"

// Журнал ядра: строки с меткой времени [секунды.сотые] уходят в COM1
// (если порт есть) и в кольцо на 8 КБ (команда dmesg).

void serial_init(void);                 // COM1 0x3F8, 38400 8N1, опрос
int  serial_present(void);
void serial_putc(char c);

void klog(const char* fmt, ...);        // %s %d %u %x %c
void klog_raw(const char* s, u32 len);  // готовая строка (от программ), без формата
void klog_dump(void);
u32  klog_read(u32 pos, char* dst, u32 len);   // для dmesg: байты с позиции, 0 — конец                   // dmesg: кольцо на экран

#endif
