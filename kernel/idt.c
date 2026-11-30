// ============================================
// BpOS — IDT (таблица прерываний), ремаппинг PIC,
// обработчик исключений CPU
// ============================================

#include "types.h"
#include "io.h"
#include "vga.h"

#define IDT_ENTRIES 256
#define CODE_SEG    0x08
#define IRQ0_VECTOR 32          // IRQ0 (таймер) после ремапа -> вектор 32
#define IRQ1_VECTOR 33          // IRQ1 после ремапа -> вектор 33
#define IRQ12_VECTOR 44         // IRQ12 (мышь PS/2) на slave PIC -> вектор 44

// запись IDT в long mode — 16 байт, 64-битный адрес обработчика
struct idt_entry {
    u16 offset_low;
    u16 selector;
    u8  ist;            // Interrupt Stack Table: 0 = текущий стек
    u8  type_attr;
    u16 offset_mid;
    u32 offset_high;
    u32 reserved;
} __attribute__((packed));

struct idt_ptr {
    u16 limit;
    u64 base;
} __attribute__((packed));

static struct idt_entry idt[IDT_ENTRIES];

// стабы из interrupts.asm
extern void irq0_stub(void);
extern void irq1_stub(void);
extern void irq12_stub(void);
extern void isr0(void);  extern void isr1(void);  extern void isr2(void);
extern void isr3(void);  extern void isr4(void);  extern void isr5(void);
extern void isr6(void);  extern void isr7(void);  extern void isr8(void);
extern void isr9(void);  extern void isr10(void); extern void isr11(void);
extern void isr12(void); extern void isr13(void); extern void isr14(void);
extern void isr15(void); extern void isr16(void); extern void isr17(void);
extern void isr18(void); extern void isr19(void); extern void isr20(void);
extern void isr21(void); extern void isr22(void); extern void isr23(void);
extern void isr24(void); extern void isr25(void); extern void isr26(void);
extern void isr27(void); extern void isr28(void); extern void isr29(void);
extern void isr30(void); extern void isr31(void);

static void idt_set_gate(int n, u64 handler, u16 selector, u8 type_attr) {
    idt[n].offset_low  = (u16)(handler & 0xFFFF);
    idt[n].selector    = selector;
    idt[n].ist         = 0;
    idt[n].type_attr   = type_attr;
    idt[n].offset_mid  = (u16)((handler >> 16) & 0xFFFF);
    idt[n].offset_high = (u32)(handler >> 32);
    idt[n].reserved    = 0;
}

static void pic_remap(void) {
    outb(0x20, 0x11); io_wait();        // ICW1: инициализация
    outb(0xA0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait();        // ICW2: master -> векторы 32..39
    outb(0xA1, 0x28); io_wait();        // ICW2: slave  -> векторы 40..47
    outb(0x21, 4);    io_wait();        // ICW3: slave на IRQ2
    outb(0xA1, 2);    io_wait();
    outb(0x21, 0x01); io_wait();        // ICW4: режим 8086
    outb(0xA1, 0x01); io_wait();
    outb(0x21, 0xF8);                   // маска: IRQ0 (таймер), IRQ1 (клавиатура), IRQ2 (каскад)
    outb(0xA1, 0xEF);                   // slave: только IRQ12 (мышь)
}

void idt_init(void) {
    // исключения CPU: векторы 0..31
    static const u64 exceptions[32] = {
        (u64)isr0,  (u64)isr1,  (u64)isr2,  (u64)isr3,
        (u64)isr4,  (u64)isr5,  (u64)isr6,  (u64)isr7,
        (u64)isr8,  (u64)isr9,  (u64)isr10, (u64)isr11,
        (u64)isr12, (u64)isr13, (u64)isr14, (u64)isr15,
        (u64)isr16, (u64)isr17, (u64)isr18, (u64)isr19,
        (u64)isr20, (u64)isr21, (u64)isr22, (u64)isr23,
        (u64)isr24, (u64)isr25, (u64)isr26, (u64)isr27,
        (u64)isr28, (u64)isr29, (u64)isr30, (u64)isr31,
    };
    for (int i = 0; i < 32; i++)
        idt_set_gate(i, exceptions[i], CODE_SEG, 0x8E);   // 64-bit interrupt gate, DPL=0

    // IRQ1 — клавиатура
    idt_set_gate(IRQ1_VECTOR, (u64)irq1_stub, CODE_SEG, 0x8E);
    // IRQ12 — мышь PS/2
    idt_set_gate(IRQ12_VECTOR, (u64)irq12_stub, CODE_SEG, 0x8E);
    // IRQ0 — таймер PIT
    idt_set_gate(IRQ0_VECTOR, (u64)irq0_stub, CODE_SEG, 0x8E);

    pic_remap();

    struct idt_ptr idtp = {
        .limit = sizeof(idt) - 1,
        .base  = (u64)idt,
    };
    __asm__ volatile("lidt %0" :: "m"(idtp));
}

// вызывается из стаба в interrupts.asm
void isr_handler(u64 vector, u64 error) {
    u8 red = vga_attr(VGA_WHITE, VGA_RED);
    vga_print("\n!!! CPU EXCEPTION #", red);
    vga_print_hex((u32)vector, red);
    vga_print(", error ", red);
    vga_print_hex((u32)error, red);
    vga_print(" - SYSTEM HALTED\n", red);
    __asm__ volatile("cli");
    for (;;)
        __asm__ volatile("hlt");
}
