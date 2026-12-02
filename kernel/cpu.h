#ifndef BPOS_CPU_H
#define BPOS_CPU_H

#include "types.h"

// Регистры процессора для программ Linux (v3.9):
//   SSE — включён для ring 3 (ядро собрано без SSE и регистров XMM не трогает);
//         у каждой задачи своя область fxsave (512 байт), её сохраняет и
//         восстанавливает планировщик;
//   FS  — база сегмента FS (TLS у musl), задаётся arch_prctl;
//   syscall/sysret — MSR STAR/LSTAR/FMASK, вход — linux_syscall_entry.

#define FX_SIZE 512

void cpu_init(void);                    // SSE, шаблон fxsave, вход syscall
u8*  cpu_fx_alloc(void);                // чистая область fxsave (kmalloc, выровнена на 16)
void cpu_fx_free(u8* fx);
void cpu_fx_reset(u8* fx);              // FPU/SSE «как после запуска»
void cpu_fx_save(u8* fx);
void cpu_fx_restore(const u8* fx);
void cpu_set_fs_base(u64 base);
u64  cpu_rdtsc(void);

#endif
