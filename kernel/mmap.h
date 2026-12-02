#ifndef BPOS_MMAP_H
#define BPOS_MMAP_H

#include "types.h"

// Области mmap процесса (окно MMAP_BASE..MMAP_END). Страницы — по требованию:
// анонимные — нули, файл MAP_PRIVATE — своя копия, файл MAP_SHARED — общая
// страница из кэша страниц файлов (её видят все, кто отобразил этот файл).

#define PROT_READ   1
#define PROT_WRITE  2
#define MAP_SHARED  1
#define MAP_PRIVATE 2
#define MAP_ANON    0x20
#define MAX_VMA     48

struct vma {
    u64 start, len;                     // len = 0 — свободна
    u32 prot, flags;
    int file;                           // запись ФС или -1
    u32 off;                            // смещение в файле (кратно 4 КБ)
};

struct mm {
    struct vma v[MAX_VMA];
};

void mm_init(struct mm* m);
long mm_map(struct mm* m, u64 len, u32 prot, u32 flags, int file, u32 off);   // адрес или <0
int  mm_unmap(struct mm* m, u64 cr3, u64 addr);                 // 0 или -1
int  mm_unmap_range(struct mm* m, u64 cr3, u64 addr, u64 len);  // munmap Linux: любой кусок
void mm_release(struct mm* m, u64 cr3);                         // выход, exec: снять всё
void mm_fork(struct mm* dst, const struct mm* src);             // копия областей (+ссылки на файлы)
int  mm_fault(struct mm* m, u64 cr3, u64 vaddr, int write);     // 0 — готово, 1 — не в области,
                                                                // -1 — нет памяти, -2 — нарушение прав
#endif
