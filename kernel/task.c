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
#include "signal.h"
#include "mmap.h"
#include "cpu.h"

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
    struct sigstate sig;    // обработчики и ждущие сигналы
    int  stopped;           // остановлен (SIGSTOP/SIGTSTP): планировщик пропускает
    int  stop_reported;     // родитель уже узнал об остановке (wait WUNTRACED)
    int  restarting;        // кадр перемотан на int 0x80 (ждущий вызов повторится)
    struct mm mm;           // области mmap
    int  quiet;             // запущен из GUI: о завершении в консоль не сообщать
    u8*  fx;                // состояние FPU/SSE (fxsave, 512 байт), у задачи 0 — нет
    u64  fs_base;           // база FS (arch_prctl, TLS программ Linux)
    int  linux_abi;         // делала вызовы по syscall (программа Linux)
    int  pgid;              // группа процессов (setpgid; передний план терминала)
};

static struct task tasks[MAX_TASKS];
static int cur = 0;
static int next_pid = 1;
static volatile int task0_idle = 0;

static u64 schedule(struct frame* f);

// родителю-процессу — SIGCHLD (ребёнок вышел, погиб или остановился)
static void notify_parent(int i) {
    int pp = tasks[i].parent;
    if (pp > 0)
        task_signal(pp, SIGCHLD);
}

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
    u8* fx = cpu_fx_alloc();
    if (!fx) {
        kfree(kstack);
        return -1;
    }

    struct task* t = &tasks[slot];
    t->pid = next_pid++;
    t->fx = fx;
    t->fs_base = 0;
    t->linux_abi = 0;
    t->pgid = t->pid;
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
    t->stopped = t->stop_reported = t->restarting = 0;
    t->quiet = 0;
    mm_init(&t->mm);
    {
        u8* z = (u8*)&t->sig;
        for (u32 k = 0; k < sizeof(t->sig); k++)
            z[k] = 0;
    }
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
        if (tasks[j].state == T_READY && !tasks[j].stopped) {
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
        // FPU/SSE и FS: ядро их не трогает, поэтому в CPU — состояние последней
        // задачи пользователя; задача 0 своего не имеет
        if (c->fx && c->state != T_FREE)
            cpu_fx_save(c->fx);
        if (n->fx) {
            cpu_fx_restore(n->fx);
            cpu_set_fs_base(n->fs_base);
        }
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
    tasks[cur].restarting = 1;          // сигнал с обработчиком может прервать: EINTR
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
// куча: только сдвинуть границу; страницы появятся при первом обращении (#PF)
u64 task_sbrk(long incr) {
    struct task* t = &tasks[cur];
    if (cur == 0 || incr < 0)
        return (u64)-1;
    u64 old = t->brk, want = t->brk + (u64)incr;
    if (want > t->brk_base + HEAP_LIMIT || want > FONT_VADDR)
        return (u64)-1;
    t->brk = want;
    return old;
}

// ошибка страницы по адресу vaddr в текущем процессе: внутри кучи или стека —
// выделить обнулённую страницу. 0 — готово, 1 — адрес чужой, -1 — нет памяти
int task_demand_page(u64 vaddr) {
    struct task* t = &tasks[cur];
    if (cur == 0)
        return 1;
    u64 page = vaddr & ~0xFFFull;
    int in_heap = page >= (t->brk_base & ~0xFFFull) && page < ((t->brk + 4095) & ~0xFFFull);
    int in_stack = page >= USER_STACK_TOP - USER_STACK_MAX && page < USER_STACK_TOP;
    if (!in_heap && !in_stack)
        return 1;
    return vmm_map_user(t->cr3, page) == 0 ? 0 : -1;
}

// перед тем как ядро прочитает или запишет буфер процесса: отобразить
// недостающие страницы кучи и стека; 0 — можно, -1 — адрес плохой или нет памяти
int task_prepare_user(u64 ptr, u64 len) {
    if (cur == 0 || len == 0)
        return 0;
    if (ptr < USER_BASE || ptr >= USER_END || len > USER_END - ptr)
        return -1;
    u64 cr3 = tasks[cur].cr3;
    for (u64 p = ptr & ~0xFFFull; p < ptr + len; p += 4096) {
        if (!vmm_lookup(cr3, p)) {
            int r = mm_fault(&tasks[cur].mm, cr3, p, 0);
            if (r == 1)
                r = task_demand_page(p);
            if (r != 0)
                return -1;
        }
        // ядро может писать сюда (буфер read): общую после fork страницу — скопировать
        if (vmm_cow_fault(cr3, p) < 0)
            return -1;
    }
    return 0;
}

// #PF из ring 3: err бит 0 — страница есть (нарушение прав), бит 1 — запись.
// 0 — исправлено (повторить инструкцию), 1 — настоящая ошибка, -1 — нет памяти
int task_page_fault(u64 addr, u64 err) {
    if (cur == 0)
        return 1;
    struct task* t = &tasks[cur];
    if ((err & 1) && (err & 2)) {       // запись в защищённую: может, копия при записи
        int r = vmm_cow_fault(t->cr3, addr);
        return r;
    }
    if (err & 1)
        return 1;
    int r = mm_fault(&t->mm, t->cr3, addr, (err & 2) != 0);
    if (r == 1)
        return task_demand_page(addr);
    return r == -2 ? 1 : r;
}

// --- fork / exec / mmap ---

long task_fork(struct frame* f) {
    struct task* p = &tasks[cur];
    if (cur == 0)
        return -1;
    int slot = -1;
    for (int i = 1; i < MAX_TASKS; i++)
        if (tasks[i].state == T_FREE) {
            slot = i;
            break;
        }
    if (slot < 0)
        return -4;
    u8* kstack = (u8*)kmalloc(KSTACK_SIZE);
    if (!kstack)
        return -3;
    u8* fx = cpu_fx_alloc();
    if (!fx) {
        kfree(kstack);
        return -3;
    }
    u64 cr3 = vmm_fork(p->cr3);
    if (!cr3) {
        kfree(kstack);
        cpu_fx_free(fx);
        return -3;
    }
    struct task* t = &tasks[slot];
    {                                   // имя, cwd, куча, сигналы, области mmap...
        u8* d = (u8*)t;
        const u8* s = (const u8*)p;
        for (u32 k = 0; k < sizeof(struct task); k++)
            d[k] = s[k];
    }
    t->pid = next_pid++;
    t->parent = p->pid;
    t->cr3 = cr3;
    t->fx = fx;
    cpu_fx_save(fx);                    // регистры родителя сейчас в CPU (fs_base и pgid — копии)
    t->kstack = kstack;
    t->ticks = 0;
    t->exit_code = 0;
    t->reported = 0;
    t->released = 0;
    t->catch_intr = 0;
    t->poll_on = 0;
    t->stopped = t->stop_reported = t->restarting = 0;
    t->sig.pending = 0;
    t->sig.in_handler = 0;
    mm_fork(&t->mm, &p->mm);
    fd_init_task(slot);
    for (int fd = 0; fd < MAX_FD; fd++)
        if (fd_copy(cur, fd, slot, fd) != 0)
            fd_close(slot, fd);         // у родителя закрыт — у ребёнка тоже
    fd_fork_flags(cur, slot);           // O_CLOEXEC и O_NONBLOCK наследуются
    // кадр ребёнка — копия кадра родителя на своём стеке ядра; fork вернёт ему 0
    u64 top = ((u64)(uptr)kstack + KSTACK_SIZE) & ~0xFull;
    struct frame* cf = (struct frame*)(uptr)(top - sizeof(struct frame));
    u8* d = (u8*)cf;
    const u8* s = (const u8*)f;
    for (u32 k = 0; k < sizeof(struct frame); k++)
        d[k] = s[k];
    cf->rax = 0;
    t->rsp = (u64)(uptr)cf;
    t->state = T_READY;
    klog("proc: fork pid %d -> pid %d %s", p->pid, t->pid, t->name);
    return t->pid;
}

long task_exec(struct frame* f, const char* path, int argc, char** argv, char** envp) {
    struct task* t = &tasks[cur];
    if (cur == 0)
        return -1;
    struct elf_image im;
    int rc = elf_load(path, t->cwd, argc, argv, envp, &im);
    if (rc < 0)
        return rc;                      // процесс остаётся прежним
    u64 old = t->cr3;
    appwin_destroy_all(cur);
    mm_release(&t->mm, old);
    t->cr3 = im.cr3;
    __asm__ volatile("mov %0, %%cr3" :: "r"(im.cr3) : "memory");
    vmm_destroy(old);                   // старое пространство — уже не текущее
    for (int i = 0; i < 16; i++)
        t->name[i] = im.name[i];
    t->brk_base = t->brk = im.brk;
    for (int s = 0; s < NSIG; s++)      // обработчиков больше нет (их код исчез), SIG_IGN остаётся
        if (t->sig.handler[s] != SIG_IGN)
            t->sig.handler[s] = SIG_DFL;
    t->sig.in_handler = 0;
    t->catch_intr = 0;
    t->linux_abi = 0;                   // новая программа: снова узнаем по первому syscall
    t->fs_base = 0;
    cpu_set_fs_base(0);
    cpu_fx_reset(t->fx);                // чистые FPU/SSE — и сразу в CPU (задача текущая)
    cpu_fx_restore(t->fx);
    fd_exec_cloexec(cur);               // O_CLOEXEC: такие дескрипторы закрываются
    u64 cs = f->cs, ss = f->ss;
    u8* z = (u8*)f;
    for (u32 k = 0; k < sizeof(struct frame); k++)
        z[k] = 0;
    f->rip = im.entry;
    f->cs = cs;
    f->ss = ss;
    f->rflags = 0x202;
    f->rsp = im.rsp;
    f->rdi = (u64)argc;
    f->rsi = im.argv;
    klog("proc: pid %d exec %s", t->pid, t->name);
    return 0;
}

long task_mmap(u64 len, u32 prot, u32 flags, int fd, u32 off) {
    struct task* t = &tasks[cur];
    int file = -1;
    if (!(flags & MAP_ANON)) {
        int writable = 0;
        file = fd_file_entry(cur, fd, &writable);
        if (file < 0)
            return -1;
        if ((flags & MAP_SHARED) && (prot & PROT_WRITE) && !writable)
            return -1;                  // писать в файл через память — только если открыт на запись
    }
    return mm_map(&t->mm, len, prot, flags, file, off);
}

int task_munmap(u64 addr) {
    return mm_unmap(&tasks[cur].mm, tasks[cur].cr3, addr);
}

int task_munmap_range(u64 addr, u64 len) {
    return mm_unmap_range(&tasks[cur].mm, tasks[cur].cr3, addr, len);
}

u64 task_exit(struct frame* f, int code) {
    if (cur == 0)
        return (u64)(uptr)f;
    tasks[cur].exit_code = code;
    tasks[cur].state = T_ZOMBIE;        // стек и память освободит task_reap()
    if (tty_task_exited(tasks[cur].pid) && (code == 0 || code == -SIGINT || code == -SIGKILL))
        tasks[cur].reported = 1;        // штатный выход или Ctrl+C программы переднего плана — без сообщения
    notify_parent(cur);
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
    return task_fault_code(f, what, addr, -1);
}

u64 task_fault_code(struct frame* f, const char* what, u64 addr, int code) {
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
    t->exit_code = code;
    t->reported = 1;
    t->state = T_ZOMBIE;
    tty_task_exited(t->pid);
    notify_parent(cur);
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
        if (tasks[i].state == T_READY && !tasks[i].stopped) {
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
    mm_release(&t->mm, t->cr3);         // mmap: изменённые общие страницы — в файлы
    vmm_destroy(t->cr3);
    kfree(t->kstack);
    t->kstack = 0;
    cpu_fx_free(t->fx);
    t->fx = 0;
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
            if (t->parent || t->quiet)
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

// wait(pid): 0 — завершён (*code), 1 — ещё работает, 2 — остановлен (*code = сигнал,
// только с untraced, один раз), -1 — не наш ребёнок
int task_wait_child(int pid, int* code, int untraced) {
    int me = tasks[cur].pid;
    for (int i = 1; i < MAX_TASKS; i++) {
        struct task* t = &tasks[i];
        if (t->state == T_FREE || t->pid != pid || t->parent != me)
            continue;
        if (t->state != T_ZOMBIE) {
            if (untraced && t->stopped && !t->stop_reported) {
                t->stop_reported = 1;
                *code = SIGTSTP;
                return 2;
            }
            return 1;
        }
        if (!t->released && t->exit_code != -1)
            klog("proc: pid %d %s exited, code %d", t->pid, t->name, t->exit_code);
        task_release(i);
        *code = t->exit_code;
        t->state = T_FREE;
        return 0;
    }
    return -1;
}

// завершить задачу i (не текущую) с кодом code
static void terminate(int i, int code) {
    struct task* t = &tasks[i];
    t->exit_code = code;
    t->reported = 0;
    t->state = T_ZOMBIE;
    t->stopped = 0;
    if (tty_task_exited(t->pid) && (code == -SIGINT || code == -SIGKILL))
        t->reported = 1;                // Ctrl+C / kill программы переднего плана — без сообщения
    notify_parent(i);
    task_wake_input();
}

int task_kill(int pid) {
    return task_signal(pid, SIGKILL);
}

// остановить / продолжить задачу i
static void stop_task(int i) {
    struct task* t = &tasks[i];
    if (t->stopped)
        return;
    t->stopped = 1;
    t->stop_reported = 0;
    tty_task_stopped(t->pid);           // клавиши — снова шеллу
    notify_parent(i);
    task_wake_input();                  // родитель ждёт в wait (WUNTRACED)
}

static void cont_task(int i) {
    tasks[i].stopped = 0;
    tasks[i].stop_reported = 0;
}

// действие по умолчанию — как в Linux: CHLD, CONT, URG, WINCH — ничего,
// STOP, TSTP, TTIN, TTOU — остановить, остальные — завершить
static int default_ignored(int sig) {
    return sig == SIGCHLD || sig == SIGCONT || sig == 23 || sig == 28;
}

static int default_stops(int sig) {
    return sig == SIGSTOP || sig == SIGTSTP || sig == 21 || sig == 22;
}

static int default_kills(int sig) {
    return !default_ignored(sig) && !default_stops(sig);
}

// отправить сигнал: 0 — доставлен, -1 — нет такого процесса, -2 — pid 0, -3 — плохой номер
int task_signal(int pid, int sig) {
    if (pid == 0)
        return -2;
    if (sig <= 0 || sig >= NSIG)
        return -3;
    int i = task_slot_of_pid(pid);
    if (i < 0 || tasks[i].state == T_ZOMBIE)
        return -1;
    struct task* t = &tasks[i];
    u64 h = t->sig.handler[sig];
    if (sig == SIGKILL || sig == SIGSTOP)
        h = SIG_DFL;                    // не перехватываются
    if (sig == SIGCONT)
        cont_task(i);
    if (h == SIG_IGN)
        return 0;
    if ((t->sig.blocked & (1u << sig)) && sig != SIGKILL && sig != SIGSTOP) {
        t->sig.pending |= 1u << sig;    // заблокирован (sigprocmask): ждёт
        return 0;
    }
    if (h == SIG_DFL && default_ignored(sig))
        return 0;
    if (h == SIG_DFL && i != cur) {
        if (default_kills(sig))
            terminate(i, -sig);
        else
            stop_task(i);               // STOP, TSTP
        return 0;
    }
    // обработчик (или действие по умолчанию для текущей задачи — при возврате в ring 3)
    t->sig.pending |= 1u << sig;
    if (t->state == T_WAIT_INPUT || t->state == T_SLEEPING)
        t->state = T_READY;             // прервать ожидание
    return 0;
}

// --- для signal.c ---

struct sigstate* task_sigstate(void) {
    return &tasks[cur].sig;
}

int* task_restarting(void) {
    return &tasks[cur].restarting;
}

// действие по умолчанию над текущей задачей (сигнал себе): новый rsp кадра
u64 task_signal_default(struct frame* f, int sig) {
    if (default_kills(sig))
        return task_exit(f, -sig);
    if (default_stops(sig)) {
        stop_task(cur);
        return schedule(f);
    }
    return (u64)(uptr)f;
}

// --- для программ Linux (linux.c) ---

int task_is_linux(void) {
    return tasks[cur].linux_abi;
}

void task_mark_linux(void) {
    tasks[cur].linux_abi = 1;
}

int task_pid_is_linux(int pid) {
    int i = task_slot_of_pid(pid);
    return i >= 0 && tasks[i].linux_abi;
}

void task_set_fs_base(u64 base) {
    tasks[cur].fs_base = base;
    cpu_set_fs_base(base);
}

u64 task_fs_base(void) {
    return tasks[cur].fs_base;
}

int task_pgid_of(int pid) {
    if (pid == 0)
        return tasks[cur].pgid;
    int i = task_slot_of_pid(pid);
    return i >= 0 && tasks[i].state != T_ZOMBIE ? tasks[i].pgid : -1;
}

int task_setpgid(int pid, int pgid) {
    int i = pid ? task_slot_of_pid(pid) : cur;
    if (i <= 0 || tasks[i].state == T_ZOMBIE)
        return -1;
    if (i != cur && tasks[i].parent != tasks[cur].pid)
        return -1;                      // только себе и своим детям
    tasks[i].pgid = pgid ? pgid : tasks[i].pid;
    return 0;
}

// pid — потомок anc (сам anc тоже)
int task_is_descendant(int pid, int anc) {
    for (int depth = 0; pid > 0 && depth < MAX_TASKS; depth++) {
        if (pid == anc)
            return 1;
        int i = task_slot_of_pid(pid);
        if (i < 0)
            return 0;
        pid = tasks[i].parent;
    }
    return 0;
}

// живые процессы: pid'ы в out (до max), -> сколько
int task_list_pids(int* out, int max) {
    int n = 0;
    for (int i = 1; i < MAX_TASKS && n < max; i++)
        if (tasks[i].state != T_FREE && tasks[i].state != T_ZOMBIE)
            out[n++] = tasks[i].pid;
    return n;
}

int task_parent_pid(void) {
    return tasks[cur].parent;
}

u64 task_brk_base(void) {
    return tasks[cur].brk_base;
}

// brk Linux: установить конец кучи (можно и уменьшить); -> новый конец
u64 task_set_brk(u64 want) {
    struct task* t = &tasks[cur];
    if (want >= t->brk_base && want <= t->brk_base + HEAP_LIMIT && want < FONT_VADDR)
        t->brk = want;
    return t->brk;
}

void task_ps(void) {
    static const char* const names[] = { "free", "ready", "run", "sleep", "zombie", "input" };   // + stop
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

const char* task_name_of(int pid) {
    int i = task_slot_of_pid(pid);
    return i >= 0 ? tasks[i].name : 0;
}

void task_set_quiet(int pid) {
    int i = task_slot_of_pid(pid);
    if (i >= 0)
        tasks[i].quiet = 1;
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
    o->state = t->stopped && t->state != T_ZOMBIE ? 6 : t->state;   // 6 — остановлен
    o->ticks = t->ticks;
    o->mem = vmm_user_pages(t->cr3) * 4096;   // RSS: реально занятые страницы
    for (int k = 0; k < 16; k++)
        o->name[k] = t->name[k];
    return 0;
}

// wait4 Linux: pid > 0 — этот ребёнок, -1 — любой, 0 — из своей группы, < -1 — из
// группы -pid. -> pid (статус в *status в формате Linux), 0 — подходящие есть, но
// ещё живы, -10 — подходящих детей нет (ECHILD)
int task_wait_linux(int pid, int options, int* status) {
    int me = tasks[cur].pid, mypg = tasks[cur].pgid, found = 0;
    for (int i = 1; i < MAX_TASKS; i++) {
        struct task* t = &tasks[i];
        if (t->state == T_FREE || t->parent != me)
            continue;
        if (!(pid == -1 || (pid > 0 && t->pid == pid) || (pid == 0 && t->pgid == mypg) ||
              (pid < -1 && t->pgid == -pid)))
            continue;
        found = 1;
        if (t->state != T_ZOMBIE) {
            if ((options & 2) && t->stopped && !t->stop_reported) {     // WUNTRACED
                t->stop_reported = 1;
                *status = 0x7F | (SIGTSTP << 8);
                return t->pid;
            }
            continue;
        }
        if (!t->released && t->exit_code != -1)
            klog("proc: pid %d %s exited, code %d", t->pid, t->name, t->exit_code);
        task_release(i);
        int code = t->exit_code, child = t->pid;
        if (code >= 0)
            *status = (code & 0xFF) << 8;                   // нормальный выход
        else if (code > -32)
            *status = code == -1 ? 11 : -code;              // убит сигналом (-1 — сбой: SIGSEGV)
        else
            *status = (code & 0xFF) << 8;
        t->state = T_FREE;
        return child;
    }
    return found ? 0 : -10;
}
