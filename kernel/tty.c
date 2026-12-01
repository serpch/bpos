// ============================================
// BpOS — терминалы: консоль (tty0) и псевдотерминалы (pty)
// У терминала кольцо ввода (байты клавиш) и стек групп переднего плана.
// Консоль печатает в VGA; у pty вывод идёт в кольцо, которое читает
// мастер (telnetd), а ввод — то, что мастер записал.
// Стек переднего плана: уровень {владелец, pids} кладёт setfg (шелл
// ядра — при запуске программы, sh — при запуске задания). Уровень
// снимается, когда умерли все его процессы или владелец. Консоль без
// уровней — у шелла ядра: клавиши обрабатывает он сам (shell.c).
// ============================================

#include "tty.h"
#include "file.h"
#include "mem.h"
#include "task.h"
#include "vga.h"
#include "shell.h"
#include "keys.h"
#include "signal.h"

#define TTY_IN    256
#define PTY_OUT   4096
#define FG_LEVELS 4
#define FG_PIDS   4
#define MAX_PTY   8

struct fglevel {
    int owner;
    int pids[FG_PIDS];
    int n;
};

struct tty {
    int used, console;
    int refs_m, refs_s;                 // pty: дескрипторов на мастер и на подчинённый
    u8  in[TTY_IN];
    u32 in_head, in_tail;
    u8* out;                            // pty: напечатанное программами (PTY_OUT)
    u32 out_head, out_tail;
    struct fglevel lv[FG_LEVELS];
    int depth;
    int last_writer;                    // pty: кто писал последним
    int out_col0;                       // pty: вывод кончился переводом строки
};

static struct tty con;
static struct tty ptys[MAX_PTY];

void tty_init(void) {
    con.used = 1;
    con.console = 1;
}

struct tty* tty_console(void) {
    return &con;
}

int tty_busy(struct tty* t) {
    return t->depth > 0;
}

static int in_level(struct fglevel* l, int pid) {
    for (int i = 0; i < l->n; i++)
        if (l->pids[i] == pid)
            return 1;
    return 0;
}

int tty_is_fg(struct tty* t, int pid) {
    return pid && t->depth > 0 && in_level(&t->lv[t->depth - 1], pid);
}

int tty_console_top_pid(void) {
    return con.depth > 0 && con.lv[con.depth - 1].n > 0 ? con.lv[con.depth - 1].pids[0] : 0;
}

// --- вывод терминала (эхо ^C) ---

static void out_put(struct tty* t, const char* s) {
    if (t->console) {
        vga_print(s, vga_attr(VGA_LIGHT_GRAY, VGA_BLACK));
        return;
    }
    for (; *s; s++)
        if (t->out_head - t->out_tail < PTY_OUT)
            t->out[t->out_head++ % PTY_OUT] = (u8)*s;
    task_wake_input();
}

// --- ввод ---

static int top_catches(struct tty* t) {
    if (t->depth == 0)
        return 0;
    struct fglevel* l = &t->lv[t->depth - 1];
    for (int i = 0; i < l->n; i++)
        if (task_catches_intr(l->pids[i]))
            return 1;
    return 0;
}

void tty_input(struct tty* t, u8 c) {
    // Ctrl+C — SIGINT, Ctrl+Z — SIGTSTP группе переднего плана;
    // шелл на приглашении (setfg с n = 0) получает их байтами
    if ((c == KEY_CTRL('C') || c == KEY_CTRL('Z')) && t->depth > 0 && !top_catches(t)) {
        struct fglevel* l = &t->lv[t->depth - 1];
        int pids[FG_PIDS], n = l->n;
        for (int i = 0; i < n; i++)
            pids[i] = l->pids[i];
        out_put(t, c == KEY_CTRL('C') ? "^C\n" : "^Z\n");
        t->in_head = t->in_tail = 0;
        for (int i = 0; i < n; i++)
            task_signal(pids[i], c == KEY_CTRL('C') ? SIGINT : SIGTSTP);
        return;
    }
    if (t->in_head - t->in_tail < TTY_IN)
        t->in[t->in_head++ % TTY_IN] = c;
    task_wake_input();
}

// не на переднем плане: 1 — подождать (передний план вот-вот дойдёт до него:
// шелл-родитель ещё не вызвал setfg; или pty, где группы ещё нет), 0 — EOF
static int should_wait(struct tty* t, int pid) {
    if (!t->console && t->depth == 0)
        return 1;
    int parent = task_parent_of(pid);
    return parent > 0 && tty_is_fg(t, parent);
}

// забрать до len байт. Ctrl+D — «конец ввода»: читаем до него,
// а если он первый, съедаем его и возвращаем 0 (EOF)
long tty_read(struct tty* t, int pid, u8* dst, u32 len) {
    if (!tty_is_fg(t, pid))             // фоновому процессу ввод не положен: EOF
        return should_wait(t, pid) ? FD_WOULD_BLOCK : 0;   // (или ждать своей очереди)
    if (t->in_tail == t->in_head)
        return (!t->console && t->refs_m <= 0) ? 0 : FD_WOULD_BLOCK;
    int shell = task_catches_intr(pid);
    u32 n = 0;
    while (n < len && t->in_tail != t->in_head) {
        u8 c = t->in[t->in_tail % TTY_IN];
        if (c == KEY_CTRL('D')) {
            if (n == 0) {
                t->in_tail++;
                return 0;               // EOF
            }
            break;
        }
        t->in_tail++;
        if (c == KEY_REDRAW && !shell)
            continue;                   // «перерисуй строку» — только шеллу
        dst[n++] = c;
    }
    if (n == 0 && len && t->in_tail == t->in_head)
        return FD_WOULD_BLOCK;          // были только KEY_REDRAW — ждать дальше
    return (long)n;
}

int tty_poll_in(struct tty* t, int pid) {
    if (!tty_is_fg(t, pid))
        return !should_wait(t, pid);    // EOF без ожидания
    return t->in_tail != t->in_head || (!t->console && t->refs_m <= 0);
}

// --- pty ---

struct tty* pty_open(void) {
    for (int i = 0; i < MAX_PTY; i++) {
        struct tty* t = &ptys[i];
        if (t->used)
            continue;
        u8* out = (u8*)kmalloc(PTY_OUT);
        if (!out)
            return 0;
        t->used = 1;
        t->console = 0;
        t->refs_m = t->refs_s = 1;
        t->in_head = t->in_tail = 0;
        t->out = out;
        t->out_head = t->out_tail = 0;
        t->depth = 0;
        t->last_writer = 0;
        t->out_col0 = 1;
        return t;
    }
    return 0;
}

void pty_hold(struct tty* t, int master) {
    if (master)
        t->refs_m++;
    else
        t->refs_s++;
}

void pty_release(struct tty* t, int master) {
    if (master)
        t->refs_m--;
    else
        t->refs_s--;
    task_wake_input();                  // другая сторона увидит EOF
    if (t->refs_m <= 0 && t->refs_s <= 0) {
        kfree(t->out);
        t->out = 0;
        t->used = 0;
    }
}

long pty_slave_write(struct tty* t, const u8* src, u32 len) {
    if (t->refs_m <= 0)
        return (long)len;               // мастер закрыт: вывод некому читать
    if (t->out_head - t->out_tail >= PTY_OUT - 2)
        return FD_WOULD_BLOCK;
    int pid = task_current_pid();
    if (len && pid != t->last_writer && !t->out_col0)
        t->out[t->out_head++ % PTY_OUT] = '\n';   // чужая недописанная строка — начать свою
    t->last_writer = pid;
    u32 n = 0;
    while (n < len && t->out_head - t->out_tail < PTY_OUT)
        t->out[t->out_head++ % PTY_OUT] = src[n++];
    if (n)
        t->out_col0 = src[n - 1] == '\n';
    tty_output_done(t, pid, src, n);
    task_wake_input();
    return (long)n;
}

// вывел процесс не с переднего плана, а наверху — шелл на приглашении:
// строка шелла испорчена — дать ему KEY_REDRAW, когда вывод дошёл до \n
void tty_output_done(struct tty* t, int pid, const u8* s, u32 len) {
    if (!len || s[len - 1] != '\n' || tty_is_fg(t, pid) || !top_catches(t))
        return;
    if (t->in_head != t->in_tail && t->in[(t->in_head - 1) % TTY_IN] == KEY_REDRAW)
        return;                         // уже ждёт
    if (t->in_head - t->in_tail < TTY_IN)
        t->in[t->in_head++ % TTY_IN] = KEY_REDRAW;
    task_wake_input();
}

long pty_master_read(struct tty* t, u8* dst, u32 len) {
    if (t->out_head == t->out_tail)
        return t->refs_s > 0 ? FD_WOULD_BLOCK : 0;
    u32 n = 0;
    while (n < len && t->out_tail != t->out_head)
        dst[n++] = t->out[t->out_tail++ % PTY_OUT];
    task_wake_input();                  // место освободилось — писатель продолжит
    return (long)n;
}

long pty_master_write(struct tty* t, const u8* src, u32 len) {
    u32 n = 0;
    while (n < len) {
        if (src[n] != KEY_CTRL('C') && t->in_head - t->in_tail >= TTY_IN)
            break;
        tty_input(t, src[n++]);
    }
    return n ? (long)n : FD_WOULD_BLOCK;
}

int pty_poll(struct tty* t, int master, int pid) {
    if (master) {
        int r = 0;
        if (t->out_head != t->out_tail || t->refs_s <= 0)
            r |= 1;
        if (t->refs_s <= 0)
            r |= 4;
        if (t->in_head - t->in_tail < TTY_IN)
            r |= 2;
        return r;
    }
    int r = tty_poll_in(t, pid) ? 1 : 0;
    if (t->refs_m <= 0)
        r |= 4 | 2;
    else if (t->out_head - t->out_tail < PTY_OUT)
        r |= 2;
    return r;
}

// --- передний план ---

int tty_setfg(struct tty* t, int caller, int via_master, const int* pids, int n) {
    if (n < 0 || n > FG_PIDS)
        return -1;
    if (n == 0) {                       // «Ctrl+C — мне»: шелл сам сбрасывает строку
        task_set_catch_intr(caller);
        return 0;
    }
    int allowed = via_master || tty_is_fg(t, caller) || (t->console && t->depth == 0 && caller == 0);
    if (!allowed)
        return -1;
    if (t->depth >= FG_LEVELS)
        return -1;
    struct fglevel* l = &t->lv[t->depth++];
    l->owner = caller;
    l->n = 0;
    for (int i = 0; i < n; i++)
        if (task_alive(pids[i]))       // успевший завершиться процесс — не в группу
            l->pids[l->n++] = pids[i];
    if (!l->n)
        t->depth--;
    task_wake_input();                  // дети, ждавшие своей очереди, читают дальше
    return 0;
}

// убрать pid со всех уровней терминала; 1 — был на верхнем уровне
static int remove_pid(struct tty* t, int pid) {
    int was = tty_is_fg(t, pid);
    for (int k = 0; k < t->depth; k++)
        if (t->lv[k].owner == pid && pid != 0) {
            t->depth = k;               // его уровни (и всё выше) больше некому вести
            break;
        }
    for (int k = 0; k < t->depth; k++) {
        struct fglevel* l = &t->lv[k];
        for (int i = 0; i < l->n; i++)
            if (l->pids[i] == pid) {
                l->pids[i] = l->pids[--l->n];
                break;
            }
    }
    while (t->depth > 0 && t->lv[t->depth - 1].n == 0)
        t->depth--;
    return was;
}

static void after_change(struct tty* t, int before) {
    if (t->console && before > 0 && t->depth == 0) {
        t->in_head = t->in_tail = 0;    // шелл ядра читает клавиши сам, кольцо ему не нужно
        shell_console_released();       // шелл ядра снова принимает команды
    }
    task_wake_input();
}

int tty_task_exited(int pid) {
    int before = con.depth;
    int was = remove_pid(&con, pid);
    after_change(&con, before);
    for (int i = 0; i < MAX_PTY; i++)
        if (ptys[i].used) {
            int b = ptys[i].depth;
            remove_pid(&ptys[i], pid);
            after_change(&ptys[i], b);
        }
    return was;
}

// процесс остановлен (Ctrl+Z, SIGSTOP): с переднего плана снимается, как при выходе
void tty_task_stopped(int pid) {
    tty_task_exited(pid);
}

void tty_detach(int pid) {
    int before = con.depth;
    remove_pid(&con, pid);
    after_change(&con, before);
}
