// ============================================
// BpOS — менеджер памяти
// pmm: bitmap-аллокатор физических страниц 4 КБ по карте памяти BIOS.
//   Загрузчик кладёт записи E820 в 0x504 (число — в 0x500). Ядро берёт
//   области типа 1 (usable), обрезанные до окон, которые оно видит
//   identity-картой и которые не отданы программам: [1 МБ, 1 ГБ) и
//   [2 ГБ, 3 ГБ). Окно 1..2 ГБ — адреса программ, 3..4 ГБ — MMIO и
//   framebuffer. Без E820 — старая куча 1..16 МБ.
//   Битовая карта (1 — занято или нет памяти) и счётчики ссылок (u16 на
//   страницу) лежат в начале первой подходящей области, их страницы
//   отмечены занятыми. Счётчик нужен fork: одна физическая страница может
//   стоять в нескольких адресных пространствах (копирование при записи,
//   общая память) — освобождается она, когда счётчик дошёл до нуля.
// Сегменты плоские (identity mapping), поэтому
// физический адрес = виртуальный.
// kmalloc/kfree: цельные блоки из страниц, в начале
// блока хранится заголовок с числом страниц.
// ============================================

#include "mem.h"
#include "vga.h"
#include "klog.h"

#define E820_COUNT ((volatile u16*)0x500)
#define E820_BUF   ((const struct e820*)0x504)
#define WIN1_LO    0x100000ull          // 1 МБ
#define WIN1_HI    0x40000000ull        // 1 ГБ
#define WIN2_LO    0x80000000ull        // 2 ГБ
#define WIN2_HI    0xC0000000ull        // 3 ГБ

struct e820 {
    u64 base, len;
    u32 type, attr;
} __attribute__((packed));

static u8* bitmap;                      // бит i = 1: страница i занята или её нет
static u16* refs;                       // сколько отображений / владельцев у страницы
static u32 num_pages;                   // страниц с адреса 0 до верхней управляемой
static u32 managed;                     // страниц под управлением (были свободны при старте)
static u32 free_count;
static u32 first_free;                  // подсказка: ниже свободных нет
static u64 ram_bytes;                   // RAM по E820 (usable)
static u32 regions;

static void bit_set(u32 i)   { bitmap[i / 8] |=  (u8)(1 << (i % 8)); }
static void bit_clear(u32 i) { bitmap[i / 8] &= (u8)~(1 << (i % 8)); }
static int  bit_test(u32 i)  { return (bitmap[i / 8] >> (i % 8)) & 1; }

// пересечение области с окнами ядра: вызвать fn для каждого куска
static void clip(u64 b, u64 e, void (*fn)(u64, u64)) {
    static const u64 win[2][2] = { { WIN1_LO, WIN1_HI }, { WIN2_LO, WIN2_HI } };
    for (int w = 0; w < 2; w++) {
        u64 lo = b > win[w][0] ? b : win[w][0];
        u64 hi = e < win[w][1] ? e : win[w][1];
        lo = (lo + PAGE_SIZE - 1) & ~(u64)(PAGE_SIZE - 1);
        hi &= ~(u64)(PAGE_SIZE - 1);
        if (lo < hi)
            fn(lo, hi);
    }
}

static u64 top, first_lo, first_hi;

static void note_range(u64 lo, u64 hi) {
    if (hi > top)
        top = hi;
    if (!first_hi && hi - lo >= 4 * 1024 * 1024)
        first_lo = lo, first_hi = hi;   // здесь поселятся битовая карта и счётчики
}

static void free_range(u64 lo, u64 hi) {
    for (u64 a = lo; a < hi; a += PAGE_SIZE) {
        u32 i = (u32)(a / PAGE_SIZE);
        if (bit_test(i)) {
            bit_clear(i);
            free_count++;
        }
    }
}

void mem_init(void) {
    u32 n = *E820_COUNT;
    const struct e820* m = E820_BUF;
    static struct e820 fallback = { 0x100000, 0xF00000, 1, 1 };    // без E820: 1..16 МБ
    if (n == 0 || n > 32) {
        m = &fallback;
        n = 1;
    }
    top = first_lo = first_hi = 0;
    ram_bytes = 0;
    regions = 0;
    for (u32 k = 0; k < n; k++) {
        klog("e820: %p len %p type %d", m[k].base, m[k].len, m[k].type);
        if (m[k].type != 1)
            continue;
        ram_bytes += m[k].len;
        regions++;
        clip(m[k].base, m[k].base + m[k].len, note_range);
    }
    num_pages = (u32)(top / PAGE_SIZE);
    u32 bm_bytes = (num_pages + 7) / 8;
    u32 bm_round = (bm_bytes + PAGE_SIZE - 1) & ~(u32)(PAGE_SIZE - 1);
    u32 meta_pages = (bm_round + num_pages * 2 + PAGE_SIZE - 1) / PAGE_SIZE;
    bitmap = (u8*)(uptr)first_lo;
    refs = (u16*)(uptr)(first_lo + bm_round);
    for (u32 i = 0; i < num_pages; i++)
        refs[i] = 0;
    for (u32 i = 0; i < bm_bytes; i++)
        bitmap[i] = 0xFF;               // сначала всё занято
    free_count = 0;
    for (u32 k = 0; k < n; k++)
        if (m[k].type == 1)
            clip(m[k].base, m[k].base + m[k].len, free_range);
    // E820 может перекрываться: занятые (не 1) области — снова занять
    for (u32 k = 0; k < n; k++) {
        if (m[k].type == 1)
            continue;
        u64 b = m[k].base & ~(u64)(PAGE_SIZE - 1), e = m[k].base + m[k].len;
        for (u64 a = b; a < e && a < top; a += PAGE_SIZE) {
            u32 i = (u32)(a / PAGE_SIZE);
            if (!bit_test(i)) {
                bit_set(i);
                free_count--;
            }
        }
    }
    for (u32 i = 0; i < meta_pages; i++) { // страницы самой карты и счётчиков
        u32 idx = (u32)(first_lo / PAGE_SIZE) + i;
        if (!bit_test(idx)) {
            bit_set(idx);
            free_count--;
        }
    }
    managed = free_count;
    first_free = 0;
    klog("mem: RAM %d MB in %d regions, managed %d MB (%d pages), bitmap+refs %d KB at %p",
         (int)(ram_bytes >> 20), regions, (int)(managed / 256), managed, meta_pages * 4, first_lo);
}

u32 pmm_alloc_page(void) {
    for (u32 i = first_free; i < num_pages; i++) {
        if (!bit_test(i)) {
            bit_set(i);
            refs[i] = 1;
            free_count--;
            first_free = i + 1;
            return i * PAGE_SIZE;
        }
    }
    first_free = num_pages;
    return 0;
}

void pmm_free_page(u32 addr) {
    u32 i = addr / PAGE_SIZE;
    if (addr < WIN1_LO || i >= num_pages || !bit_test(i))
        return;
    if (refs[i] > 1) {                  // страница ещё у кого-то (fork, общая память)
        refs[i]--;
        return;
    }
    refs[i] = 0;
    bit_clear(i);
    free_count++;
    if (i < first_free)
        first_free = i;
}

// ещё одна ссылка на занятую страницу (fork: та же страница у ребёнка)
void pmm_ref(u32 addr) {
    u32 i = addr / PAGE_SIZE;
    if (i < num_pages && bit_test(i) && refs[i] < 0xFFFF)
        refs[i]++;
}

u32 pmm_refcount(u32 addr) {
    u32 i = addr / PAGE_SIZE;
    return i < num_pages ? refs[i] : 0;
}

u32 mem_total_pages(void) {
    return managed;
}

u32 mem_free_pages(void) {
    return free_count;
}

u32 mem_ram_mb(void) {
    return (u32)(ram_bytes >> 20);
}

u32 mem_regions(void) {
    return regions;
}

// --- kmalloc: ищем непрерывный прогон свободных страниц (first-fit) ---
static u32 alloc_run(u32 pages) {
    u32 run = 0;
    for (u32 i = first_free; i < num_pages; i++) {
        run = bit_test(i) ? 0 : run + 1;
        if (run == pages) {
            u32 first = i + 1 - pages;
            for (u32 j = first; j <= i; j++) {
                bit_set(j);
                refs[j] = 1;
            }
            free_count -= pages;
            if (first == first_free)
                first_free = i + 1;
            return first * PAGE_SIZE;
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
    pmm_free_pages(addr, pages);
}

// --- вывод статистики ---
void mem_print_stats(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 num = vga_attr(VGA_YELLOW, VGA_BLACK);
    vga_print("RAM ", attr);
    vga_print_dec(mem_ram_mb(), num);
    vga_print(" MB (E820), managed ", attr);
    vga_print_dec(managed / 256, num);
    vga_print(" MB, page 4KB\npages total: ", attr);
    vga_print_dec(managed, num);
    vga_print(", free: ", attr);
    vga_print_dec(free_count, num);
    vga_print(" (", attr);
    vga_print_dec(free_count / 256, num);
    vga_print(" MB)\n", attr);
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
