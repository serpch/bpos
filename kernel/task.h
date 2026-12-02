#ifndef BPOS_TASK_H
#define BPOS_TASK_H

#include "types.h"
#include "frame.h"

#define MAX_TASKS 16

enum { T_FREE = 0, T_READY, T_RUNNING, T_SLEEPING, T_ZOMBIE, T_WAIT_INPUT };

#define HEAP_LIMIT (256ull * 1024 * 1024)    // куча процесса (sbrk) — до 256 МБ, страницы по требованию

void task_init(void);                   // текущий поток kmain() становится pid 0
// pid или -1; arg0/arg1 попадут в rdi/rsi (argc, argv), brk — начало кучи
int  task_spawn_user(const char* name, u64 cr3, u64 entry, u64 user_rsp,
                     u64 arg0, u64 arg1, u64 brk);

// вызываются из int_dispatch / syscall_dispatch, возвращают кадр для iretq
u64  sched_tick(struct frame* f);       // IRQ0: учёт тиков, вытеснение
u64  task_yield(struct frame* f);
u64  task_sleep(struct frame* f, u32 ms);
u64  task_exit(struct frame* f, int code);
u64  task_fault(struct frame* f, const char* what, u64 addr);   // исключение в ring 3
u64  task_fault_code(struct frame* f, const char* what, u64 addr, int code);
int  task_demand_page(u64 vaddr);       // #PF: 0 — страница выделена, 1 — адрес не в куче/стеке, -1 — нет памяти
int  task_prepare_user(u64 ptr, u64 len);   // ядро будет трогать память процесса: 0 или -1
u64  task_wait_input(struct frame* f);  // уснуть до ввода и повторить вызов
void task_wake_input(void);             // пришёл ввод с консоли
u64  task_sbrk(long incr);              // старый brk или (u64)-1
int  task_current_slot(void);           // индекс в таблице задач (для fd)
int  task_slot_of_pid(int pid);         // слот живой задачи или -1
int  task_cwd(void);                    // текущий каталог текущей задачи
void task_set_cwd(int slot, int cwd);

// для задачи 0 (шелл, главный цикл)
void cpu_idle(void);                    // hlt с разрешённым вытеснением задачи 0
void task_idle(void);                   // уступить CPU процессам или cpu_idle()
void task_reap(void);                   // убрать завершившиеся процессы
int  task_kill(int pid);                // 0 — убит, -1 — нет такого, -2 — pid 0
int  task_wait_child(int pid, int* code, int untraced);   // 0 — завершён, 1 — работает,
                                        // 2 — остановлен (untraced), -1 — не ребёнок
int  task_signal(int pid, int sig);     // 0, -1 — нет процесса, -2 — pid 0, -3 — плохой сигнал
struct sigstate* task_sigstate(void);   // сигналы текущей задачи (signal.c)
int* task_restarting(void);
u64  task_signal_default(struct frame* f, int sig);
void task_ps(void);

// образ программы, загруженный elf_load (elf.c)
struct elf_image {
    u64  cr3, entry, rsp, argv, brk;
    char name[16];
};
int  elf_load(const char* path, int cwd, int argc, char** argv, char** envp, struct elf_image* out);
long task_fork(struct frame* f);        // pid ребёнка (у ребёнка вызов вернёт 0) или <0
long task_exec(struct frame* f, const char* path, int argc, char** argv, char** envp);   // 0 или <0 (процесс прежний); envp 0 — по умолчанию
long task_mmap(u64 len, u32 prot, u32 flags, int fd, u32 off);
int  task_munmap(u64 addr);
int  task_munmap_range(u64 addr, u64 len);   // munmap Linux
int  task_page_fault(u64 addr, u64 err);    // 0 — исправлено, 1 — нет, -1 — нет памяти

int  task_catches_intr(int pid);
void task_set_catch_intr(int pid);
int  task_cwd_of_pid(int pid);
int  task_parent_of(int pid);
int  task_alive(int pid);
const char* task_name_of(int pid);      // имя задачи (CLOCK.ELF) или 0
void task_set_quiet(int pid);           // не сообщать в консоль о завершении (запуск из GUI)               // есть и ещё не завершился
int  task_poll_expired(u32 ms);         // poll: срок ставится при первом входе; 1 — истёк
void task_poll_done(void);

struct task_info {
    int  pid, parent, state;
    u32  ticks, mem;                    // процессорное время (тики), RSS — занято страниц (байт)
    char name[16];
};
int  task_info(int slot, struct task_info* o);
int  task_current_pid(void);

// программы Linux (linux.c, tty.c)
int  task_is_linux(void);
void task_mark_linux(void);
int  task_pid_is_linux(int pid);
void task_set_fs_base(u64 base);
u64  task_fs_base(void);
int  task_pgid_of(int pid);             // 0 — текущий; -1 — нет такого
int  task_setpgid(int pid, int pgid);   // 0 или -1
int  task_is_descendant(int pid, int anc);
int  task_list_pids(int* out, int max);
int  task_parent_pid(void);
u64  task_brk_base(void);
u64  task_set_brk(u64 want);
int  task_wait_linux(int pid, int options, int* status);   // pid, 0 — ждать, -10 — нет детей

#endif
