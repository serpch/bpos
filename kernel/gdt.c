// ============================================
// BpOS — GDT для long mode с сегментами ring 3 и TSS
// kernel_entry.asm уходит в long mode со своей минимальной GDT
// (только код/данные ядра); здесь ставим полную:
//   0x08 код ядра, 0x10 данные ядра,
//   0x18 данные пользователя (DPL3), 0x20 код пользователя (DPL3, L=1),
//   0x28 TSS (16-байтный дескриптор).
// TSS нужен ради rsp0 — стека ядра, на который CPU переключается
// при прерывании или int 0x80 из ring 3.
// ============================================

#include "gdt.h"

struct tss {
    u32 reserved0;
    u64 rsp0, rsp1, rsp2;
    u64 reserved1;
    u64 ist[7];
    u64 reserved2;
    u16 reserved3;
    u16 iomap_base;
} __attribute__((packed));

static struct tss tss;
// отдельный стек для двойной ошибки, NMI и machine check (IST1):
// CPU переключается на него сам, даже если текущий стек испорчен
static u8 ist_stack[8192] __attribute__((aligned(16)));
static u64 gdt[7] __attribute__((aligned(16)));

struct gdt_ptr {
    u16 limit;
    u64 base;
} __attribute__((packed));

void gdt_init(void) {
    gdt[0] = 0;
    gdt[1] = 0x00AF9A000000FFFFull;     // код ядра: P, DPL0, L=1
    gdt[2] = 0x00CF92000000FFFFull;     // данные ядра: P, DPL0, RW
    gdt[3] = 0x00CFF2000000FFFFull;     // данные пользователя: P, DPL3, RW
    gdt[4] = 0x00AFFA000000FFFFull;     // код пользователя: P, DPL3, L=1

    tss.iomap_base = sizeof(tss);       // без карты портов: in/out из ring 3 запрещены
    tss.ist[0] = (u64)(uptr)(ist_stack + sizeof(ist_stack));
    u64 base = (u64)&tss;
    u64 limit = sizeof(tss) - 1;
    gdt[5] = (limit & 0xFFFF)
           | ((base & 0xFFFFFF) << 16)
           | (0x89ull << 40)            // P=1, DPL0, тип 9 — доступный 64-битный TSS
           | (((limit >> 16) & 0xF) << 48)
           | (((base >> 24) & 0xFF) << 56);
    gdt[6] = base >> 32;

    struct gdt_ptr p = { sizeof(gdt) - 1, (u64)gdt };
    __asm__ volatile(
        "lgdt %0\n"
        "pushq $0x08\n"                 // перезагрузить CS дальним возвратом
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        "movw $0x10, %%ax\n"
        "movw %%ax, %%ds\n"
        "movw %%ax, %%es\n"
        "movw %%ax, %%ss\n"
        "movw %%ax, %%fs\n"
        "movw %%ax, %%gs\n"
        "movw $0x28, %%ax\n"
        "ltr %%ax\n"
        :: "m"(p) : "rax", "memory");
}

// для входа по syscall (interrupts.asm): стек ядра текущей задачи и место
// под пользовательский rsp на время входа (IF=0, один процессор)
u64 syscall_kstack;
u64 syscall_user_rsp;

void gdt_set_kernel_stack(u64 rsp0) {
    tss.rsp0 = rsp0;
    syscall_kstack = rsp0;
}
