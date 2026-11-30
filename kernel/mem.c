// ============================================
// BpOS — менеджер памяти
// pmm: bitmap-аллокатор физических страниц 4 КБ
//      в фиксированной куче 1 МБ .. 16 МБ.
// Сегменты плоские (identity mapping), поэтому
// физический адрес = виртуальный.
// kmalloc/kfree: цельные блоки из страниц, в начале
// блока хранится 4-байтовый заголовок с числом страниц.
// ============================================

#include "mem.h"
#include "vga.h"

#define PMM_START 0x100000          // 1 МБ
#define PMM_END   0x1000000         // 16 МБ (back buffer GUI ~1.9 МБ)
#define NUM_PAGES ((PMM_END - PMM_START) / PAGE_SIZE)   // 3840 страниц

static u8 bitmap[NUM_PAGES / 8];    // бит i = 1: страница i занята

static void bit_set(u32 i)   { bitmap[i / 8] |=  (u8)(1 << (i % 8)); }
static void bit_clear(u32 i) { bitmap[i / 8] &= (u8)~(1 << (i % 8)); }
static int  bit_test(u32 i)  { return (bitmap[i / 8] >> (i % 8)) & 1; }

void mem_init(void) {
    for (u32 i = 0; i < NUM_PAGES / 8; i++)
        bitmap[i] = 0;
}

u32 pmm_alloc_page(void) {
    for (u32 i = 0; i < NUM_PAGES; i++) {
        if (!bit_test(i)) {
            bit_set(i);
            return PMM_START + i * PAGE_SIZE;
        }
    }
    return 0;
}

void pmm_free_page(u32 addr) {
    if (addr < PMM_START || addr >= PMM_END)
        return;
    bit_clear((addr - PMM_START) / PAGE_SIZE);
}

u32 mem_total_pages(void) {
    return NUM_PAGES;
}

u32 mem_free_pages(void) {
    u32 n = 0;
    for (u32 i = 0; i < NUM_PAGES; i++)
        if (!bit_test(i))
            n++;
    return n;
}

// --- kmalloc: ищем непрерывный прогон свободных страниц (first-fit) ---
static u32 alloc_run(u32 pages) {
    u32 run = 0;
    for (u32 i = 0; i < NUM_PAGES; i++) {
        run = bit_test(i) ? 0 : run + 1;
        if (run == pages) {
            u32 first = i + 1 - pages;
            for (u32 j = first; j <= i; j++)
                bit_set(j);
            return PMM_START + first * PAGE_SIZE;
        }
    }
    return 0;
}

// непрерывные страницы, выровненные на 4 КБ (буферы окон программ)
u32 pmm_alloc_pages(u32 n) {
    return n ? alloc_run(n) : 0;
}

void pmm_free_pages(u32 addr, u32 n) {
    for (u32 i = 0; i < n; i++)
        pmm_free_page(addr + i * PAGE_SIZE);
}

// заголовок блока — 16 байт: число страниц + выравнивание,
// чтобы указатель из kmalloc был выровнен на 16 (ABI x86_64)
#define KMALLOC_HDR 16

void* kmalloc(u32 size) {
    u32 pages = (size + KMALLOC_HDR + PAGE_SIZE - 1) / PAGE_SIZE;
    u32 addr = alloc_run(pages);
    if (!addr)
        return (void*)0;
    *(u32*)(uptr)addr = pages;
    return (void*)(uptr)(addr + KMALLOC_HDR);
}

void kfree(void* ptr) {
    if (!ptr)
        return;
    u32 addr = (u32)((uptr)ptr - KMALLOC_HDR);
    u32 pages = *(u32*)(uptr)addr;
    u32 first = (addr - PMM_START) / PAGE_SIZE;
    for (u32 i = first; i < first + pages; i++)
        bit_clear(i);
}

// --- вывод статистики ---
void mem_print_stats(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 num = vga_attr(VGA_YELLOW, VGA_BLACK);
    u32 free_pages = mem_free_pages();
    vga_print("heap: 1MB..16MB, page 4KB\n", attr);
    vga_print("pages total: ", attr);
    vga_print_dec(mem_total_pages(), num);
    vga_print(", free: ", attr);
    vga_print_dec(free_pages, num);
    vga_print(" (", attr);
    vga_print_dec(free_pages * PAGE_SIZE / 1024, num);
    vga_print(" KB)\n", attr);
}

// --- самотест: выделяем и освобождаем блоки разных размеров ---
void mem_self_test(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 ok = vga_attr(VGA_LIGHT_GREEN, VGA_BLACK);
    u8 bad = vga_attr(VGA_LIGHT_RED, VGA_BLACK);
    int pass = 1;

    u32 free_before = mem_free_pages();

    void* a = kmalloc(100);         // 1 страница + заголовок
    void* b = kmalloc(8192);        // несколько страниц
    void* c = kmalloc(37);

    if (!a || !b || !c) {
        vga_print("memtest: alloc FAILED\n", bad);
        pass = 0;
    } else {
        // пишем по всей длине b — проверяем, что страницы реальные
        u8* p = (u8*)b;
        for (u32 i = 0; i < 8192; i++)
            p[i] = (u8)i;
        u32 sum = 0;
        for (u32 i = 0; i < 8192; i++)
            sum += p[i];
        if (sum == 0) {
            vga_print("memtest: memory readback FAILED\n", bad);
            pass = 0;
        }
        kfree(a);
        kfree(b);
        kfree(c);
        if (mem_free_pages() != free_before) {
            vga_print("memtest: leak detected\n", bad);
            pass = 0;
        }
    }

    if (pass)
        vga_print("memtest: alloc + readback + free OK\n", ok);
}
