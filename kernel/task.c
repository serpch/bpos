// ============================================
// BpOS — задачи и планировщик (round-robin с вытеснением по таймеру)
//
// pid 0 — само ядро: цикл kmain() с шеллом и GUI, стек 0x90000,
// таблицы страниц ядра. Остальные задачи — процессы ring 3, у каждого
// свой стек ядра (сюда CPU кладёт кадр при входе из ring 3, адрес
// берётся из TSS.rsp0) и своё адресное пространство (CR3).
//
// Переключение: каждая задача «заморожена» в виде кадра прерывания
// на своём стеке ядра; schedule() запоминает rsp кадра текущей задачи
// и возвращает rsp кадра следующей — int_common делает iretq уже в неё.
//
// Ядро не вытесняется: по таймеру переключаемся, только если прерван
// ring 3 или задача 0 стоит в cpu_idle(). Обработчики прерываний и
// системных вызовов идут с IF=0, поэтому шелл, VGA, ФС и GUI работают
// без блокировок.
// ============================================

#include "task.h"
#include "gdt.h"
#include "vmm.h"
#include "mem.h"
#include "vga.h"
#include "pit.h"
#include "shell.h"
#include "file.h"
#include "appwin.h"
#include "klog.h"
#include "tty.h"

#define KSTACK_SIZE (16 * 1024)

struct task {
    int  pid;
    int  state;
    char name[16];
    u64  rsp;               // сохранённый кадр (struct frame*)
    u64  cr3;
    u8*  kstack;            // kmalloc, KSTACK_SIZE
    u32  wake_tick;
    u32  ticks;             // процессорное время в тиках PIT
    int  exit_code;
    int  reported;          // сообщение о гибели уже напечатано
    u64  brk_base, brk;     // куча процесса: [brk_base, brk), растёт через sbrk
    int  cwd;               // текущий каталог (индекс записи BFS2, FS_ROOT — корень)
    int  parent;            // pid создателя: 0 — шелл ядра, иначе процесс (spawn)
    int  released;          // зомби: память и дескрипторы уже освобождены, ждёт wait
    int  catch_intr;        // Ctrl+C на терминале — байтом 3, а не kill (шелл)
    int  poll_on;           // poll ждёт со сроком poll_deadline
    u32  poll_deadline;
};

static struct task tasks[MAX_TASKS];
static int cur = 0;
static int next_pid = 1;
static volatile int task0_idle = 0;

static const u8 MSG = 0x0B;             // светло-голубой на чёрном
static const u8 ERR = 0x0C;             // светло-красный на чёрном

void task_init(void) {
    for (int i = 0; i < MAX_TASKS; i++)
        tasks[i].state = T_FREE;
    struct task* t = &tasks[0];
    t->pid = 0;
    t->state = T_RUNNING;
    const char* n = "kernel";
    for (int i = 0; n[i]; i++)
        t->name[i] = n[i];
    t->cr3 = vmm_kernel_cr3();
    cur = 0;
}

int task_current_pid(void) {
    return tasks[cur].pid;
}

int task_spawn_user(const char* name, u64 cr3, u64 entry, u64 user_rsp,
                    u64 arg0, u64 arg1, u64 brk) {
    int slot = -1;
    for (int i = 1; i < MAX_TASKS; i++)
        if (tasks[i].state == T_FREE) {
            slot = i;
            break;
        }
    if (slot < 0)
        return -1;
    u8* kstack = (u8*)kmalloc(KSTACK_SIZE);
    if (!kstack)
        return -1;

    struct task* t = &tasks[slot];
    t->pid = next_pid++;
    int i = 0;
    for (; name[i] && i < 15; i++)
        t->name[i] = name[i];
    t->name[i] = 0;
    t->cr3 = cr3;
    t->kstack = kstack;
    t->ticks = 0;
    t->exit_code = 0;
    t->reported = 0;
    t->brk_base = t->brk = brk;
    t->cwd = -1;                        // FS_ROOT; шелл задаёт свой через task_set_cwd
    t->parent = tasks[cur].pid;         // шелл (0) или процесс, вызвавший spawn
    t->released = 0;
    t->catch_intr = 0;
    t->poll_on = 0;
    fd_init_task(slot);                 // 0/1/2 — консоль; шелл может подменить

    // начальный кадр: iretq из него прыгнет в entry в ring 3
    u64 top = ((u64)(uptr)kstack + KSTACK_SIZE) & ~0xFull;
    struct frame* f = (struct frame*)(uptr)(top - sizeof(struct frame));
    u64* raw = (u64*)f;
    for (u32 k = 0; k < sizeof(struct frame) / 8; k++)
        raw[k] = 0;
    f->rip = entry;
    f->cs = SEL_UCODE;
    f->rflags = 0x202;                  // IF=1
    f->rsp = user_rsp;
    f->ss = SEL_UDATA;
    f->rdi = arg0;                      // main(argc, argv) через crt0
    f->rsi = arg1;
    t->rsp = (u64)(uptr)f;
    t->state = T_READY;
    klog("proc: started pid %d %s", t->pid, t->name);
    return t->pid;
}

// --- выбор следующей задачи и переключение ---
static u64 schedule(struct frame* f) {
    struct task* c = &tasks[cur];
    c->rsp = (u64)(uptr)f;
    if (c->state == T_RUNNING)
        c->state = T_READY;

    u32 now = pit_ticks();
    for (int i = 0; i < MAX_TASKS; i++)
        if ((tasks[i].state == T_SLEEPING ||
             (tasks[i].state == T_WAIT_INPUT && tasks[i].poll_on)) &&
            (int)(now - (tasks[i].state == T_SLEEPING ? tasks[i].wake_tick : tasks[i].poll_deadline)) >= 0)
            tasks[i].state = T_READY;

    int next = -1;
    for (int i = 1; i <= MAX_TASKS; i++) {
        int j = (cur + i) % MAX_TASKS;
        if (tasks[j].state == T_READY) {
            next = j;
            break;
        }
    }
    if (next < 0)
        next = 0;                       // задача 0 есть всегда

    struct task* n = &tasks[next];
    n->state = T_RUNNING;
    if (next != cur) {
        u64 cr3;
        __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
        if (cr3 != n->cr3)
            __asm__ volatile("mov %0, %%cr3" :: "r"(n->cr3) : "memory");
        if (n->kstack)
            gdt_set_kernel_stack(((u64)(uptr)n->kstack + KSTACK_SIZE) & ~0xFull);
        cur = next;
    }
    return n->rsp;
}

u64 sched_tick(struct frame* f) {
    if (!(cur == 0 && task0_idle))
        tasks[cur].ticks++;             // простой ядра в hlt не считаем
    if (FRAME_FROM_USER(f) || (cur == 0 && task0_idle))
        return schedule(f);
    return (u64)(uptr)f;                // ядро не вытесняем
}

u64 task_yield(struct frame* f) {
    return schedule(f);
}

u64 task_sleep(struct frame* f, u32 ms) {
    if (cur == 0)
        return (u64)(uptr)f;            // ядро так не спит (есть pit_sleep_ms)
    tasks[cur].wake_tick = pit_ticks() + (ms * PIT_FREQ + 999) / 1000;
    tasks[cur].state = T_SLEEPING;
    return schedule(f);
}

// ждать ввода с консоли: задача засыпает, а кадр перематывается на
// инструкцию int 0x80 (2 байта: CD 80) — проснувшись, процесс повторит
// тот же системный вызов (номер и аргументы ещё в регистрах кадра)
u64 task_wait_input(struct frame* f) {
    if (cur == 0)
        return (u64)(uptr)f;
    f->rip -= 2;
    tasks[cur].state = T_WAIT_INPUT;
    return schedule(f);
}

void task_wake_input(void) {
    for (int i = 1; i < MAX_TASKS; i++)
        if (tasks[i].state == T_WAIT_INPUT)
            tasks[i].state = T_READY;
}

int task_slot_of_pid(int pid) {
    for (int i = 1; i < MAX_TASKS; i++)
        if (tasks[i].state != T_FREE && tasks[i].pid == pid)
            return i;
    return -1;
}

int task_cwd(void) {
    return tasks[cur].cwd;
}

void task_set_cwd(int slot, int cwd) {
    tasks[slot].cwd = cwd;
}

int task_current_slot(void) {
    return cur;
}

// куча процесса: отобразить страницы под [brk, brk+incr), вернуть старый brk
u64 task_sbrk(long incr) {
    struct task* t = &tasks[cur];
    if (cur == 0 || incr < 0)
        return (u64)-1;
    u64 old = t->brk, want = t->brk + (u64)incr;
    if (want > t->brk_base + HEAP_LIMIT || want > USER_STACK_TOP - USER_STACK_SIZE)
        return (u64)-1;
    for (u64 p = (old + 4095) & ~0xFFFull; p < want; p += 4096)
        if (vmm_map_user(t->cr3, p) != 0)
            return (u64)-1;
    t->brk = want;
    return old;
}

u64 task_exit(struct frame* f, int code) {
    if (cur == 0)
        return (u64)(uptr)f;
    tasks[cur].exit_code = code;
    tasks[cur].state = T_ZOMBIE;        // стек и память освободит task_reap()
    if (tty_task_exited(tasks[cur].pid) && code == 0)
        tasks[cur].reported = 1;        // штатный выход программы переднего плана — без сообщения
    task_wake_input();                  // родитель может ждать в wait
    return schedule(f);
}

static const char* hex_digits = "0123456789ABCDEF";

static void print_hex64(u64 v, u8 attr) {
    vga_print("0x", attr);
    for (int i = 15; i >= 0; i--)
        vga_put_char(hex_digits[(v >> (i * 4)) & 0xF], attr);
}

u64 task_fault(struct frame* f, const char* what, u64 addr) {
    struct task* t = &tasks[cur];
    console_newline_if_needed();
    vga_print("[pid ", ERR);
    vga_print_dec((u32)t->pid, ERR);
    vga_print(" ", ERR);
    vga_print(t->name, ERR);
    vga_print(" killed: ", ERR);
    vga_print(what, ERR);
    vga_print(" at rip ", ERR);
    print_hex64(f->rip, ERR);
    if (addr) {
        vga_print(", addr ", ERR);
        print_hex64(addr, ERR);
    }
    vga_print("]\n", ERR);
    shell_output_interrupted();
    klog("proc: pid %d %s killed: %s at rip %p addr %p", t->pid, t->name, what, f->rip, addr);
    t->exit_code = -1;
    t->reported = 1;
    t->state = T_ZOMBIE;
    tty_task_exited(t->pid);
    task_wake_input();
    return schedule(f);
}

// --- задача 0 ---

void cpu_idle(void) {
    task0_idle = 1;
    __asm__ volatile("sti; hlt");
    task0_idle = 0;
}

void task_idle(void) {
    for (int i = 1; i < MAX_TASKS; i++)
        if (tasks[i].state == T_READY) {
            // уступить процессам: int 0x80 (yield) работает и из ring 0
            __asm__ volatile("int $0x80" :: "a"(2ull) : "memory");
            return;
        }
    cpu_idle();
}

// жив ли процесс-родитель (не шелл ядра)
static int parent_alive(int pid) {
    if (pid == 0)
        return 0;
    for (int i = 1; i < MAX_TASKS; i++)
        if (tasks[i].pid == pid && tasks[i].state != T_FREE && tasks[i].state != T_ZOMBIE)
            return 1;
    return 0;
}

// освободить всё, кроме записи в таблице (код выхода ждёт wait родителя)
static void task_release(int i) {
    struct task* t = &tasks[i];
    if (t->released)
        return;
    fd_close_all(i);                    // каналы закрываются, изменённые файлы сохраняются
    appwin_destroy_all(i);              // окна процесса исчезают с экрана
    vmm_destroy(t->cr3);
    kfree(t->kstack);
    t->kstack = 0;
    t->cr3 = 0;
    t->released = 1;
}

void task_reap(void) {
    for (int i = 1; i < MAX_TASKS; i++) {
        struct task* t = &tasks[i];
        if (t->state != T_ZOMBIE)
            continue;
        if (!t->released) {
            // о детях процессов (spawn) сообщает их родитель, а не консоль
            if (t->parent)
                t->reported = 1;
            if (!t->reported) {
                console_newline_if_needed();
                vga_print("[pid ", MSG);
                vga_print_dec((u32)t->pid, MSG);
                vga_print(" ", MSG);
                vga_print(t->name, MSG);
                vga_print(" exited, code ", MSG);
                if (t->exit_code < 0) {
                    vga_put_char('-', MSG);
                    vga_print_dec((u32)-t->exit_code, MSG);
                } else {
                    vga_print_dec((u32)t->exit_code, MSG);
                }
                vga_print("]\n", MSG);
                shell_output_interrupted();
            }
            if (t->exit_code != -1)     // -1 (исключение) уже записан в task_fault
                klog("proc: pid %d %s exited, code %d", t->pid, t->name, t->exit_code);
            task_release(i);
        }
        if (!parent_alive(t->parent))   // код выхода никому не нужен
            t->state = T_FREE;
    }
}

// wait(pid): 0 — завершён (*code), 1 — ещё работает, -1 — не наш ребёнок
int task_wait_child(int pid, int* code) {
    int me = tasks[cur].pid;
    for (int i = 1; i < MAX_TASKS; i++) {
        struct task* t = &tasks[i];
        if (t->state == T_FREE || t->pid != pid || t->parent != me)
            continue;
        if (t->state != T_ZOMBIE)
            return 1;
        if (!t->released && t->exit_code != -1)
            klog("proc: pid %d %s exited, code %d", t->pid, t->name, t->exit_code);
        task_release(i);
        *code = t->exit_code;
        t->state = T_FREE;
        return 0;
    }
    return -1;
}

int task_kill(int pid) {
    if (pid == 0)
        return -2;
    for (int i = 1; i < MAX_TASKS; i++) {
        struct task* t = &tasks[i];
        if (t->state != T_FREE && t->state != T_ZOMBIE && t->pid == pid) {
            // убивает задача 0, значит цель сейчас не выполняется
            t->exit_code = -9;
            t->reported = 0;
            t->state = T_ZOMBIE;
            if (tty_task_exited(pid))
                t->reported = 1;        // Ctrl+C / kill программы переднего плана — без сообщения
            task_wake_input();
            return 0;
        }
    }
    return -1;
}

void task_ps(void) {
    static const char* const names[] = { "free", "ready", "run", "sleep", "zombie", "input" };
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 head = vga_attr(VGA_YELLOW, VGA_BLACK);
    vga_print("PID  STATE   CPU(s)  NAME\n", head);
    for (int i = 0; i < MAX_TASKS; i++) {
        struct task* t = &tasks[i];
        if (t->state == T_FREE)
            continue;
        u32 pid = (u32)t->pid;
        vga_print_dec(pid, attr);
        vga_print(pid < 10 ? "    " : "   ", attr);
        const char* s = names[t->state];
        vga_print(s, attr);
        int len = 0;
        while (s[len])
            len++;
        for (int k = len; k < 8; k++)
            vga_put_char(' ', attr);
        u32 secs10 = t->ticks / (PIT_FREQ / 10);
        vga_print_dec(secs10 / 10, attr);
        vga_put_char('.', attr);
        vga_print_dec(secs10 % 10, attr);
        vga_print(secs10 < 100 ? "     " : "    ", attr);
        vga_print(t->name, attr);
        vga_put_char('\n', attr);
    }
}

// --- для терминалов, poll и sysinfo ---

int task_catches_intr(int pid) {
    int i = task_slot_of_pid(pid);
    return i >= 0 && tasks[i].catch_intr;
}

void task_set_catch_intr(int pid) {
    int i = task_slot_of_pid(pid);
    if (i >= 0)
        tasks[i].catch_intr = 1;
}

int task_alive(int pid) {
    int i = task_slot_of_pid(pid);
    return i >= 0 && tasks[i].state != T_ZOMBIE;
}

int task_parent_of(int pid) {
    int i = task_slot_of_pid(pid);
    return i >= 0 ? tasks[i].parent : -1;
}

int task_cwd_of_pid(int pid) {
    int i = task_slot_of_pid(pid);
    return i >= 0 ? tasks[i].cwd : -1;
}

// срок poll: при первом входе ставится; 1 — истёк
int task_poll_expired(u32 ms) {
    struct task* t = &tasks[cur];
    if (!t->poll_on) {
        t->poll_on = 1;
        t->poll_deadline = pit_ticks() + (ms * PIT_FREQ + 999) / 1000;
    }
    return (int)(pit_ticks() - t->poll_deadline) >= 0;
}

void task_poll_done(void) {
    tasks[cur].poll_on = 0;
}

// сведения о задаче по номеру слота (ps): 0 — есть, -1 — свободен, -2 — конец таблицы
int task_info(int i, struct task_info* o) {
    if (i < 0 || i >= MAX_TASKS)
        return -2;
    struct task* t = &tasks[i];
    if (t->state == T_FREE)
        return -1;
    o->pid = t->pid;
    o->parent = t->parent;
    o->state = t->state;
    o->ticks = t->ticks;
    o->mem = (u32)(t->brk - t->brk_base);
    for (int k = 0; k < 16; k++)
        o->name[k] = t->name[k];
    return 0;
}
