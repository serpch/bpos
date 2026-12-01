// ============================================
// BpOS — адресные пространства процессов
// У ядра identity-map 0..4 ГБ большими страницами (kernel_entry.asm):
// PML4[0] -> PDPT ядра -> 4 PD по 1 ГБ.
// У процесса свой PML4 и свой PDPT:
//   PDPT[0], [2], [3] — копии записей ядра (без бита U: из ring 3 недоступны),
//   PDPT[1] — 1..2 ГБ, пространство пользователя на 4-КБ страницах с битом U.
// Таблицы и страницы берутся из pmm_alloc_page(); вся управляемая память
// лежит в identity-map ядра (окна 1 МБ..1 ГБ и 2..3 ГБ), поэтому ядро пишет
// в них прямо по физическому адресу.
// ============================================

#include "vmm.h"
#include "mem.h"

#define PTE_P  0x001ull
#define PTE_RW 0x002ull
#define PTE_U  0x004ull
#define PTE_PS 0x080ull
#define PTE_SHARED 0x200ull     // бит 9 (AVL): страница чужая (окно, шрифт) — vmm_destroy её не освобождает
#define ADDR_MASK 0x000FFFFFFFFFF000ull

static u64 kernel_cr3;
static u64* kernel_pdpt;

static u64* table(u64 entry) {
    return (u64*)(uptr)(entry & ADDR_MASK);
}

static u64 new_table(void) {
    u32 page = pmm_alloc_page();
    if (!page)
        return 0;
    u64* t = (u64*)(uptr)page;
    for (int i = 0; i < 512; i++)
        t[i] = 0;
    return page;
}

void vmm_init(void) {
    __asm__ volatile("mov %%cr3, %0" : "=r"(kernel_cr3));
    kernel_pdpt = table(table(kernel_cr3)[0]);
}

u64 vmm_kernel_cr3(void) {
    return kernel_cr3;
}

u64 vmm_create(void) {
    u64 pml4 = new_table();
    u64 pdpt = new_table();
    if (!pml4 || !pdpt) {
        if (pml4) pmm_free_page((u32)pml4);
        if (pdpt) pmm_free_page((u32)pdpt);
        return 0;
    }
    u64* p = table(pdpt);
    p[0] = kernel_pdpt[0];              // 0..1 ГБ: ядро, куча, VGA (только супервизор)
    p[2] = kernel_pdpt[2];
    p[3] = kernel_pdpt[3];              // 3..4 ГБ: framebuffer BGA
    table(pml4)[0] = pdpt | PTE_P | PTE_RW | PTE_U;
    return pml4;
}

// найти (или создать) запись PT для vaddr; 0 — нет памяти
static u64* walk(u64 cr3, u64 vaddr, int create) {
    u64* pdpt = table(table(cr3)[0]);
    u64* e = &pdpt[(vaddr >> 30) & 511];
    for (int level = 0; level < 2; level++) {       // PDPT -> PD -> PT
        if (!(*e & PTE_P)) {
            if (!create)
                return 0;
            u64 t = new_table();
            if (!t)
                return 0;
            *e = t | PTE_P | PTE_RW | PTE_U;
        }
        u64 idx = level == 0 ? (vaddr >> 21) & 511 : (vaddr >> 12) & 511;
        e = &table(*e)[idx];
    }
    return e;
}

int vmm_map_user(u64 cr3, u64 vaddr) {
    if (vaddr < USER_BASE || vaddr >= USER_END)
        return -1;
    u64* pte = walk(cr3, vaddr, 1);
    if (!pte)
        return -1;
    if (*pte & PTE_P)
        return 0;                       // уже отображена (общая страница сегментов)
    u64 page = new_table();             // обнулённая страница
    if (!page)
        return -1;
    *pte = page | PTE_P | PTE_RW | PTE_U;
    return 0;
}

// отобразить чужую физическую страницу (буфер окна, шрифт); не освобождается в vmm_destroy
int vmm_map_shared(u64 cr3, u64 vaddr, u64 paddr, int writable) {
    if (vaddr < USER_BASE || vaddr >= USER_END)
        return -1;
    u64* pte = walk(cr3, vaddr, 1);
    if (!pte)
        return -1;
    *pte = (paddr & ADDR_MASK) | PTE_P | PTE_U | PTE_SHARED | (writable ? PTE_RW : 0);
    __asm__ volatile("invlpg (%0)" :: "r"(vaddr) : "memory");
    return 0;
}

void vmm_unmap_shared(u64 cr3, u64 vaddr) {
    u64* pte = walk(cr3, vaddr, 0);
    if (pte && (*pte & PTE_SHARED)) {
        *pte = 0;
        __asm__ volatile("invlpg (%0)" :: "r"(vaddr) : "memory");
    }
}

u64 vmm_lookup(u64 cr3, u64 vaddr) {
    if (vaddr < USER_BASE || vaddr >= USER_END)
        return 0;
    u64* pte = walk(cr3, vaddr, 0);
    if (!pte || !(*pte & PTE_P))
        return 0;
    return (*pte & ADDR_MASK) | (vaddr & 0xFFF);
}

void vmm_destroy(u64 cr3) {
    if (!cr3 || cr3 == kernel_cr3)
        return;
    u64* pdpt = table(table(cr3)[0]);
    u64 pd_e = pdpt[1];                 // только пространство пользователя
    if (pd_e & PTE_P) {
        u64* pd = table(pd_e);
        for (int i = 0; i < 512; i++) {
            if (!(pd[i] & PTE_P))
                continue;
            u64* pt = table(pd[i]);
            for (int j = 0; j < 512; j++)
                if ((pt[j] & PTE_P) && !(pt[j] & PTE_SHARED))
                    pmm_free_page((u32)(pt[j] & ADDR_MASK));
            pmm_free_page((u32)(pd[i] & ADDR_MASK));
        }
        pmm_free_page((u32)(pd_e & ADDR_MASK));
    }
    pmm_free_page((u32)(table(cr3)[0] & ADDR_MASK));    // PDPT процесса
    pmm_free_page((u32)(cr3 & ADDR_MASK));              // PML4
}

int user_ptr_ok(u64 cr3, u64 ptr, u64 len) {
    if (ptr < USER_BASE || ptr >= USER_END || len > USER_END - ptr)
        return 0;
    for (u64 p = ptr & ~0xFFFull; p < ptr + len; p += 4096)
        if (!vmm_lookup(cr3, p))
            return 0;
    return 1;
}

// сколько страниц пространства пользователя отображено (без общих: окна, шрифт)
u32 vmm_user_pages(u64 cr3) {
    if (!cr3 || cr3 == kernel_cr3)
        return 0;
    u64* pdpt = table(table(cr3)[0]);
    u64 pd_e = pdpt[1];
    if (!(pd_e & PTE_P))
        return 0;
    u32 n = 0;
    u64* pd = table(pd_e);
    for (int i = 0; i < 512; i++) {
        if (!(pd[i] & PTE_P))
            continue;
        u64* pt = table(pd[i]);
        for (int j = 0; j < 512; j++)
            if ((pt[j] & PTE_P) && !(pt[j] & PTE_SHARED))
                n++;
    }
    return n;
}
