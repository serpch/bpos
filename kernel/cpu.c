// ============================================
// BpOS — SSE, база FS и вход по инструкции syscall (для программ Linux)
// CR0.EM=0, CR0.MP=1, CR4.OSFXSR и CR4.OSXMMEXCPT: SSE разрешён. Ядро
// собирается с -mno-sse и XMM не трогает, поэтому состояние FPU/SSE
// достаточно сохранять при переключении задач (fxsave/fxrstor).
// syscall: EFER.SCE, STAR — селекторы (ядро 0x08/0x10, возврат с базой
// 0x10: SS = 0x18|3, CS = 0x20|3 — как в нашей GDT), LSTAR — точка входа,
// FMASK — при входе сбросить IF, DF, TF. Возврат — обычным iretq.
// ============================================

#include "cpu.h"
#include "mem.h"

#define MSR_EFER    0xC0000080
#define MSR_STAR    0xC0000081
#define MSR_LSTAR   0xC0000082
#define MSR_FMASK   0xC0000084
#define MSR_FS_BASE 0xC0000100

extern void linux_syscall_entry(void);  // interrupts.asm

static u8 fx_template[FX_SIZE] __attribute__((aligned(16)));

static void wrmsr(u32 msr, u64 v) {
    __asm__ volatile("wrmsr" :: "c"(msr), "a"((u32)v), "d"((u32)(v >> 32)));
}

static u64 rdmsr(u32 msr) {
    u32 lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((u64)hi << 32) | lo;
}

void cpu_init(void) {
    u64 cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ull << 2);                // EM: FPU не эмулируется
    cr0 &= ~(1ull << 3);                // TS
    cr0 |= 1ull << 1;                   // MP
    cr0 |= 1ull << 5;                   // NE: ошибки x87 — исключением #MF
    __asm__ volatile("mov %0, %%cr0" :: "r"(cr0));
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ull << 9) | (1ull << 10);  // OSFXSR, OSXMMEXCPT
    __asm__ volatile("mov %0, %%cr4" :: "r"(cr4));
    u32 mxcsr = 0x1F80;                 // все исключения SSE замаскированы
    __asm__ volatile("fninit\n ldmxcsr %0" :: "m"(mxcsr));
    __asm__ volatile("fxsave %0" : "=m"(fx_template));

    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1);                   // SCE
    wrmsr(MSR_STAR, (0x10ull << 48) | (0x08ull << 32));
    wrmsr(MSR_LSTAR, (u64)(uptr)linux_syscall_entry);
    wrmsr(MSR_FMASK, 0x700);                                // TF, IF, DF
}

u8* cpu_fx_alloc(void) {
    u8* raw = (u8*)kmalloc(FX_SIZE + 16);
    if (!raw)
        return 0;
    u8* fx = (u8*)(((uptr)raw + 16) & ~(uptr)15);
    fx[-1] = (u8)(fx - raw);            // смещение — для kfree
    cpu_fx_reset(fx);
    return fx;
}

void cpu_fx_free(u8* fx) {
    if (fx)
        kfree(fx - fx[-1]);
}

void cpu_fx_reset(u8* fx) {
    for (int i = 0; i < FX_SIZE; i++)
        fx[i] = fx_template[i];
}

void cpu_fx_save(u8* fx) {
    __asm__ volatile("fxsave (%0)" :: "r"(fx) : "memory");
}

void cpu_fx_restore(const u8* fx) {
    __asm__ volatile("fxrstor (%0)" :: "r"(fx) : "memory");
}

void cpu_set_fs_base(u64 base) {
    wrmsr(MSR_FS_BASE, base);
}

u64 cpu_rdtsc(void) {
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((u64)hi << 32) | lo;
}
