// ============================================
// BpOS — IDT (таблица прерываний), ремаппинг PIC,
// диспетчер прерываний int_dispatch
// ============================================

#include "types.h"
#include "io.h"
#include "vga.h"
#include "frame.h"
#include "task.h"
#include "gdt.h"
#include "gui.h"
#include "gfx.h"
#include "klog.h"
#include "signal.h"

#define IDT_ENTRIES 256
#define IRQ0_VECTOR 32          // IRQ0 (таймер) после ремапа -> вектор 32
#define IRQ1_VECTOR 33          // IRQ1 после ремапа -> вектор 33
#define IRQ12_VECTOR 44         // IRQ12 (мышь PS/2) на slave PIC -> вектор 44
#define SYSCALL_VECTOR 0x80
#define LINUX_SYSCALL_VECTOR 0x81      // не вектор IDT: кадр от linux_syscall_entry

#define GATE_KERNEL 0x8E        // 64-битный interrupt gate, DPL0
#define GATE_USER   0xEE        // то же, но вызывается из ring 3 (int 0x80)

// запись IDT в long mode — 16 байт, 64-битный адрес обработчика
struct idt_entry {
    u16 offset_low;
    u16 selector;
    u8  ist;            // Interrupt Stack Table: 0 = обычный стек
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
extern void irq5_stub(void);
extern void irq9_stub(void);
extern void irq10_stub(void);
extern void irq11_stub(void);
void e1000_irq_handler(void);
extern int e1000_irq;
extern void syscall_stub(void);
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

// обработчики устройств и системных вызовов
void irq0_handler(void);
void irq1_handler(void);
void irq12_handler(void);
u64  syscall_dispatch(struct frame* f);
u64  linux_syscall(struct frame* f);    // linux.c

static void idt_set_gate(int n, u64 handler, u8 type_attr) {
    idt[n].offset_low  = (u16)(handler & 0xFFFF);
    idt[n].selector    = SEL_KCODE;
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
        idt_set_gate(i, exceptions[i], GATE_KERNEL);

    idt_set_gate(IRQ0_VECTOR, (u64)irq0_stub, GATE_KERNEL);
    idt_set_gate(IRQ1_VECTOR, (u64)irq1_stub, GATE_KERNEL);
    idt_set_gate(IRQ12_VECTOR, (u64)irq12_stub, GATE_KERNEL);
    idt_set_gate(32 + 5, (u64)irq5_stub, GATE_KERNEL);
    idt_set_gate(32 + 9, (u64)irq9_stub, GATE_KERNEL);
    idt_set_gate(32 + 10, (u64)irq10_stub, GATE_KERNEL);
    idt_set_gate(32 + 11, (u64)irq11_stub, GATE_KERNEL);
    idt_set_gate(SYSCALL_VECTOR, (u64)syscall_stub, GATE_USER);
    // NMI, #DF и #MC — на отдельном стеке (IST1 в TSS): так #DF при испорченном
    // стеке ядра покажет красный экран, а не превратится в тройную ошибку и сброс
    idt[2].ist = 1;
    idt[8].ist = 1;
    idt[18].ist = 1;

    pic_remap();

    struct idt_ptr idtp = {
        .limit = sizeof(idt) - 1,
        .base  = (u64)idt,
    };
    __asm__ volatile("lidt %0" :: "m"(idtp));
}

static const char* const exc_names[32] = {
    "#DE divide error", "#DB debug", "NMI", "#BP breakpoint",
    "#OF overflow", "#BR bound range", "#UD invalid opcode", "#NM no FPU",
    "#DF double fault", "coprocessor overrun", "#TS invalid TSS", "#NP segment not present",
    "#SS stack fault", "#GP general protection", "#PF page fault", "exception 15",
    "#MF x87 FPU error", "#AC alignment check", "#MC machine check", "#XF SIMD error",
    "#VE virtualization", "#CP control protection", "exception 22", "exception 23",
    "exception 24", "exception 25", "exception 26", "exception 27",
    "exception 28", "exception 29", "#SX security", "exception 31",
};

static void print_hex64(u64 v, u8 attr) {
    vga_print("0x", attr);
    for (int i = 15; i >= 0; i--) {
        u32 d = (u32)(v >> (i * 4)) & 0xF;
        vga_put_char((char)(d < 10 ? '0' + d : 'A' + d - 10), attr);
    }
}

// исключение в ядре — фатально: красный экран и остановка
static void kernel_panic(struct frame* f) {
    if (gui_active()) {                 // в графике текст не виден — вернуть текстовый режим
        gfx_leave();
        vga_set_gui(0);
    }
    u8 red = vga_attr(VGA_WHITE, VGA_RED);
    vga_print("\n!!! CPU EXCEPTION #", red);
    vga_print_hex((u32)f->vector, red);
    vga_print(" ", red);
    vga_print(exc_names[f->vector & 31], red);
    vga_print(", error ", red);
    vga_print_hex((u32)f->err, red);
    vga_print(", rip ", red);
    print_hex64(f->rip, red);
    vga_print(" - SYSTEM HALTED\n", red);
    u64 cr2;
    __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
    vga_print("rsp ", red);
    print_hex64(f->rsp, red);
    vga_print(", cr2 ", red);
    print_hex64(cr2, red);
    vga_put_char('\n', red);
    klog("PANIC: exception %u %s, error %x, rip %p, rsp %p, cr2 %p - system halted",
         (unsigned)f->vector, exc_names[f->vector & 31], (unsigned)f->err, f->rip, f->rsp, cr2);
    __asm__ volatile("cli");
    for (;;)
        __asm__ volatile("hlt");
}

// открыть линию IRQ устройства PCI в маске PIC: 0 или -1 (нет заглушки)
int irq_enable(int irq) {
    if (irq != 5 && irq != 9 && irq != 10 && irq != 11)
        return -1;
    if (irq < 8) {
        outb(0x21, inb(0x21) & (u8)~(1u << irq));
    } else {
        outb(0xA1, inb(0xA1) & (u8)~(1u << (irq - 8)));
        outb(0x21, inb(0x21) & (u8)~(1u << 2));     // каскад
    }
    return 0;
}

// вызывается из int_common (interrupts.asm); возвращает кадр для iretq
static u64 dispatch(struct frame* f) {
    u64 v = f->vector;
    if (v < 32) {
        if (!FRAME_FROM_USER(f))
            kernel_panic(f);
        u64 addr = 0;
        if (v == 14) {
            __asm__ volatile("mov %%cr2, %0" : "=r"(addr));
            // страницы нет (куча, стек, mmap) или запись в общую после fork (копия)
            int r = task_page_fault(addr, f->err);
            if (r == 0)
                return (u64)(uptr)f;        // исправлено — повторить инструкцию
            if (r < 0)
                return task_fault_code(f, "out of memory", addr, -12);
        }
        return task_fault(f, exc_names[v], addr);   // программа умирает, ОС живёт
    }
    switch (v) {
    case IRQ0_VECTOR:
        irq0_handler();                 // тик + EOI
        return sched_tick(f);
    case IRQ1_VECTOR:
        irq1_handler();
        break;
    case IRQ12_VECTOR:
        irq12_handler();
        break;
    case 32 + 5: case 32 + 9: case 32 + 10: case 32 + 11:
        // линия PCI: подтвердить у устройства (иначе она так и останется поднятой),
        // пакеты разберёт net_poll в главном цикле — hlt уже прерван
        if ((int)v - 32 == e1000_irq)
            e1000_irq_handler();
        if (v >= 40)
            outb(0xA0, 0x20);           // EOI slave
        outb(0x20, 0x20);               // EOI master
        break;
    case SYSCALL_VECTOR:
        return syscall_dispatch(f);
    case LINUX_SYSCALL_VECTOR:          // инструкция syscall (linux.c)
        return linux_syscall(f);
    }
    return (u64)(uptr)f;
}

// вход из int_common: обработать и перед возвратом в ring 3 доставить сигналы
u64 int_dispatch(struct frame* f) {
    return signal_deliver(dispatch(f));
}
