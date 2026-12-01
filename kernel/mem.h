#ifndef BPOS_MEM_H
#define BPOS_MEM_H

#include "types.h"

#define PAGE_SIZE 4096

void  mem_init(void);
u32   pmm_alloc_page(void);         // выдать одну страницу (адрес или 0)
void  pmm_free_page(u32 addr);         // счётчик ссылок -1; освобождается на нуле
void  pmm_ref(u32 addr);                // ещё одна ссылка (fork, общая память)
u32   pmm_refcount(u32 addr);
u32   pmm_alloc_pages(u32 n);       // n непрерывных страниц (адрес или 0)
void  pmm_free_pages(u32 addr, u32 n);
u32   mem_total_pages(void);
u32   mem_free_pages(void);
u32   mem_ram_mb(void);                 // RAM по карте E820 (usable), МБ
u32   mem_regions(void);                // сколько областей usable

void* kmalloc(u32 size);            // поблочный аллокатор поверх страниц
void  kfree(void* ptr);

void  mem_print_stats(void);
void  mem_self_test(void);

#endif
