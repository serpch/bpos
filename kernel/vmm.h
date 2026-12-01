#ifndef BPOS_VMM_H
#define BPOS_VMM_H

#include "types.h"

// Пространство пользователя: 1..2 ГБ (PDPT[1]), 4-КБ страницы с битом U.
#define USER_BASE      0x40000000ull
#define USER_END       0x80000000ull
#define USER_STACK_TOP 0x7FFFF000ull
#define USER_STACK_MAX (8ull * 1024 * 1024)    // стек растёт вниз по требованию до 8 МБ

// общие отображения: шрифт BIOS (только чтение) и буферы окон программ
#define FONT_VADDR     0x5FFFF000ull
#define WIN_VADDR(id)  (0x60000000ull + (u64)(id) * 0x01000000ull)

void vmm_init(void);                    // запомнить таблицы ядра
u64  vmm_kernel_cr3(void);
u64  vmm_create(void);                  // новый PML4 процесса (0 — нет памяти)
int  vmm_map_user(u64 cr3, u64 vaddr);  // выделить и отобразить обнулённую страницу
int  vmm_map_shared(u64 cr3, u64 vaddr, u64 paddr, int writable);  // чужая страница (окно, шрифт)
void vmm_unmap_shared(u64 cr3, u64 vaddr);
u64  vmm_lookup(u64 cr3, u64 vaddr);    // физический адрес страницы или 0
void vmm_destroy(u64 cr3);              // освободить всё пространство пользователя
int  user_ptr_ok(u64 cr3, u64 ptr, u64 len);
u32  vmm_user_pages(u64 cr3);           // страниц процесса (без общих) — RSS
u64* vmm_pte(u64 cr3, u64 vaddr, int create);
void vmm_flush(u64 cr3, u64 vaddr);
u64  vmm_fork(u64 cr3);                 // копия пространства: COW для частных страниц
int  vmm_cow_fault(u64 cr3, u64 vaddr); // 0 — скопировано/своё, 1 — не COW, -1 — нет памяти
u32  vmm_unmap_page(u64 cr3, u64 vaddr, int* dirty);
int  vmm_map_page(u64 cr3, u64 vaddr, u32 page, int writable, int mshared);

// окно mmap
#define MMAP_BASE      0x68000000ull
#define MMAP_END       0x7F000000ull

#endif
