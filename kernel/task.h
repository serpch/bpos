#ifndef BPOS_TASK_H
#define BPOS_TASK_H

#include "types.h"
#include "frame.h"

#define MAX_TASKS 16

enum { T_FREE = 0, T_READY, T_RUNNING, T_SLEEPING, T_ZOMBIE };

void task_init(void);                   // текущий поток kmain() становится pid 0
int  task_spawn_user(const char* name, u64 cr3, u64 entry, u64 user_rsp);   // pid или -1

// вызываются из int_dispatch / syscall_dispatch, возвращают кадр для iretq
u64  sched_tick(struct frame* f);       // IRQ0: учёт тиков, вытеснение
u64  task_yield(struct frame* f);
u64  task_sleep(struct frame* f, u32 ms);
u64  task_exit(struct frame* f, int code);
u64  task_fault(struct frame* f, const char* what, u64 addr);   // исключение в ring 3

// для задачи 0 (шелл, главный цикл)
void cpu_idle(void);                    // hlt с разрешённым вытеснением задачи 0
void task_idle(void);                   // уступить CPU процессам или cpu_idle()
void task_reap(void);                   // убрать завершившиеся процессы
int  task_kill(int pid);                // 0 — убит, -1 — нет такого, -2 — pid 0
void task_ps(void);
int  task_current_pid(void);

#endif
