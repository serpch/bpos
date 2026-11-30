#ifndef BPOS_FRAME_H
#define BPOS_FRAME_H

#include "types.h"

// Кадр прерывания: так его раскладывает int_common (interrupts.asm)
// поверх того, что положил CPU. Переключение задач — это возврат
// из int_dispatch кадра другой задачи.
struct frame {
    u64 r15, r14, r13, r12, r11, r10, r9, r8;
    u64 rbp, rdi, rsi, rdx, rcx, rbx, rax;
    u64 vector, err;
    u64 rip, cs, rflags, rsp, ss;       // кладёт CPU (iretq снимает)
};

#define FRAME_FROM_USER(f) (((f)->cs & 3) == 3)

#endif
