#ifndef BPOS_VMM_H
#define BPOS_VMM_H

#include "types.h"

// Пространство пользователя: 1..2 ГБ (PDPT[1]), 4-КБ страницы с битом U.
#define USER_BASE      0x40000000ull
#define USER_END       0x80000000ull
#define USER_STACK_TOP 0x7FFFF000ull
#define USER_STACK_SIZE (16 * 1024)

void vmm_init(void);                    // запомнить таблицы ядра
u64  vmm_kernel_cr3(void);
u64  vmm_create(void);                  // новый PML4 процесса (0 — нет памяти)
int  vmm_map_user(u64 cr3, u64 vaddr);  // выделить и отобразить обнулённую страницу
u64  vmm_lookup(u64 cr3, u64 vaddr);    // физический адрес страницы или 0
void vmm_destroy(u64 cr3);              // освободить всё пространство пользователя
int  user_ptr_ok(u64 cr3, u64 ptr, u64 len);

#endif
