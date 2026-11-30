#ifndef BPOS_GDT_H
#define BPOS_GDT_H

#include "types.h"

// селекторы (RPL3 у пользовательских уже учтён)
#define SEL_KCODE 0x08
#define SEL_KDATA 0x10
#define SEL_UDATA (0x18 | 3)
#define SEL_UCODE (0x20 | 3)
#define SEL_TSS   0x28

void gdt_init(void);                    // GDT с сегментами ring 3 + TSS, ltr
void gdt_set_kernel_stack(u64 rsp0);    // стек ядра для входа из ring 3

#endif
