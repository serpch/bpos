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
#define FG_LEVELS 6
#define FG_PIDS   8
#define LINE_MAX  256

// termios (биты как в Linux)
#define T_ICRNL  0x100
#define T_OPOST  0x1
#define T_ONLCR  0x4
#define T_ISIG   0x1
#define T_ICANON 0x2
#define T_ECHO   0x8
#define T_ECHOE  0x10
#define T_ECHOK  0x20
#define T_ECHOCTL 0x200
#define T_ECHOKE 0x800
#define T_IEXTEN 0x8000
#define V_INTR 0
#define V_ERASE 2
#define V_KILL 3
#define V_EOF 4
#define V_TIME 5
#define V_MIN 6
#define V_SUSP 10
#define V_WERASE 14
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
    // программы Linux: termios и построчный режим (ICANON) с эхом
    struct ktermios tio;
    int tio_owner;                      // кто менял termios: после его выхода — по умолчанию
    char line[LINE_MAX];                // собираемая строка (ICANON)
    int line_len, line_done;
    u8  pend[8];                        // хвост escape-последовательности клавиши (без ICANON)
    int pend_len, pend_pos;
};

static void tio_default(struct tty* t) {
    struct ktermios* k = &t->tio;
    u8* z = (u8*)k;
    for (u32 i = 0; i < sizeof(*k); i++)
        z[i] = 0;
    k->iflag = T_ICRNL;
    k->oflag = T_OPOST | T_ONLCR;
    k->cflag = 0xBF;                    // B38400 | CS8 | CREAD
    k->lflag = T_ISIG | T_ICANON | T_ECHO | T_ECHOE | T_ECHOK | T_ECHOCTL | T_ECHOKE | T_IEXTEN;
    k->cc[V_INTR] = 3;
    k->cc[1] = 0x1C;
    k->cc[V_ERASE] = 0x7F;
    k->cc[V_KILL] = 0x15;
    k->cc[V_EOF] = 4;
    k->cc[V_MIN] = 1;
    k->cc[8] = 0x11;
    k->cc[9] = 0x13;
    k->cc[V_SUSP] = 0x1A;
    k->cc[12] = 0x12;
    k->cc[V_WERASE] = 0x17;
    k->cc[15] = 0x16;
    t->tio_owner = 0;
    t->line_len = t->line_done = 0;
    t->pend_len = t->pend_pos = 0;
}

static struct tty con;
static struct tty ptys[MAX_PTY];

void tty_init(void) {
    con.used = 1;
    con.console = 1;
    tio_default(&con);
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

// член уровня: в списке или его потомок из той же группы процессов
// (дети программы Linux наследуют группу и передний план, как в Linux)
static int level_member(struct fglevel* l, int pid) {
    if (in_level(l, pid))
        return 1;
    int g = task_pgid_of(pid);
    if (g <= 0)
        return 0;
    for (int i = 0; i < l->n; i++)
        if (task_pgid_of(l->pids[i]) == g && task_is_descendant(pid, l->pids[i]))
            return 1;
    return 0;
}

int tty_is_fg(struct tty* t, int pid) {
    return pid && t->depth > 0 && level_member(&t->lv[t->depth - 1], pid);
}

int tty_fg_pids(struct tty* t, int* out, int max) {
    if (t->depth == 0)
        return 0;
    struct fglevel* l = &t->lv[t->depth - 1];
    int all[MAX_TASKS], n = task_list_pids(all, MAX_TASKS), k = 0;
    for (int i = 0; i < n && k < max; i++)
        if (level_member(l, all[i]))
            out[k++] = all[i];
    return k;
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
    if ((c == KEY_CTRL('C') || c == KEY_CTRL('Z')) && t->depth > 0 && !top_catches(t) &&
        (t->tio.lflag & T_ISIG)) {
        int pids[MAX_TASKS];
        int n = tty_fg_pids(t, pids, MAX_TASKS);
        t->line_len = t->line_done = 0;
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
static long linux_read(struct tty* t, u8* dst, u32 len);

long tty_read(struct tty* t, int pid, u8* dst, u32 len) {
    if (!tty_is_fg(t, pid))             // фоновому процессу ввод не положен: EOF
        return should_wait(t, pid) ? FD_WOULD_BLOCK : 0;   // (или ждать своей очереди)
    if (task_pid_is_linux(pid))
        return linux_read(t, dst, len);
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
    if (task_pid_is_linux(pid) && (t->tio.lflag & T_ICANON) && !t->line_done) {
        // построчный режим: готово, когда строка набрана (дособираем её здесь)
        u8 tmp;
        if (linux_read(t, &tmp, 0) == FD_WOULD_BLOCK && !t->line_done)
            return !t->console && t->refs_m <= 0;
        return 1;
    }
    return t->pend_pos < t->pend_len || t->in_tail != t->in_head || (!t->console && t->refs_m <= 0);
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
        tio_default(t);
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
    if (con.tio_owner == pid)           // программа Linux не вернула терминал: по умолчанию
        tio_default(&con);
    for (int i = 0; i < MAX_PTY; i++)
        if (ptys[i].used && ptys[i].tio_owner == pid)
            tio_default(&ptys[i]);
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

// ============================================================
// программы Linux: построчный режим, клавиши VT100, termios, группы
// ============================================================

static void echo_str(struct tty* t, const char* s) {
    out_put(t, s);
}

static void echo_char(struct tty* t, u8 c) {
    char b[3] = { 0, 0, 0 };
    if (c < 32 && c != '\n' && c != '\t' && (t->tio.lflag & T_ECHOCTL)) {
        b[0] = '^';
        b[1] = (char)(c + '@');
    } else {
        b[0] = (char)c;
    }
    echo_str(t, b);
}

// клавиша BpOS -> байты для программы Linux (последовательности VT100)
static int key_bytes(struct tty* t, u8 c, u8* out) {
    const char* seq = 0;
    switch (c) {
    case KEY_UP: seq = "\033[A"; break;
    case KEY_DOWN: seq = "\033[B"; break;
    case KEY_RIGHT: seq = "\033[C"; break;
    case KEY_LEFT: seq = "\033[D"; break;
    case KEY_HOME: seq = "\033[H"; break;
    case KEY_END: seq = "\033[F"; break;
    case KEY_DEL: seq = "\033[3~"; break;
    case KEY_REDRAW: return 0;
    }
    if (seq) {
        int n = 0;
        while (seq[n]) {
            out[n] = (u8)seq[n];
            n++;
        }
        return n;
    }
    if (c >= 0x80)
        return 0;
    if (c == KEY_BACKSPACE)
        c = t->tio.cc[V_ERASE] ? t->tio.cc[V_ERASE] : 0x7F;
    else if (c == KEY_ENTER)
        c = (t->tio.iflag & T_ICRNL) ? '\n' : '\r';
    out[0] = c;
    return 1;
}

static long linux_read(struct tty* t, u8* dst, u32 len) {
    struct ktermios* k = &t->tio;
    if (k->lflag & T_ICANON) {
        // собрать строку: стирание, Ctrl+U, Ctrl+W, Ctrl+D; эхо — по мере ввода
        while (!t->line_done && t->in_tail != t->in_head) {
            u8 c = t->in[t->in_tail++ % TTY_IN];
            if (c == KEY_REDRAW || (c >= 0x80 && c != KEY_ENTER))
                continue;
            if (c == KEY_BACKSPACE || c == 0x7F || c == k->cc[V_ERASE]) {
                if (t->line_len > 0) {
                    t->line_len--;
                    if (k->lflag & T_ECHO)
                        echo_str(t, "\b \b");
                }
                continue;
            }
            if (c == k->cc[V_KILL]) {
                while (t->line_len > 0) {
                    t->line_len--;
                    if (k->lflag & T_ECHO)
                        echo_str(t, "\b \b");
                }
                continue;
            }
            if (c == k->cc[V_WERASE]) {
                while (t->line_len > 0 && t->line[t->line_len - 1] == ' ') {
                    t->line_len--;
                    if (k->lflag & T_ECHO) echo_str(t, "\b \b");
                }
                while (t->line_len > 0 && t->line[t->line_len - 1] != ' ') {
                    t->line_len--;
                    if (k->lflag & T_ECHO) echo_str(t, "\b \b");
                }
                continue;
            }
            if (c == k->cc[V_EOF]) {
                t->line_done = 1;       // Ctrl+D: отдать набранное (пустое — EOF)
                break;
            }
            if (c == KEY_ENTER || c == '\r') {
                if (t->line_len < LINE_MAX)
                    t->line[t->line_len++] = '\n';
                if (k->lflag & (T_ECHO | 0x40))     // ECHO или ECHONL
                    echo_str(t, "\n");
                t->line_done = 1;
                break;
            }
            if (t->line_len < LINE_MAX - 1) {
                t->line[t->line_len++] = (char)c;
                if (k->lflag & T_ECHO)
                    echo_char(t, c);
            }
        }
        if (!len)
            return t->line_done ? 0 : FD_WOULD_BLOCK;
        if (!t->line_done)
            return (!t->console && t->refs_m <= 0) ? 0 : FD_WOULD_BLOCK;
        u32 n = (u32)t->line_len < len ? (u32)t->line_len : len;
        for (u32 i = 0; i < n; i++)
            dst[i] = (u8)t->line[i];
        for (int i = (int)n; i < t->line_len; i++)
            t->line[i - (int)n] = t->line[i];
        t->line_len -= (int)n;
        if (t->line_len == 0)
            t->line_done = 0;
        return (long)n;
    }
    // без ICANON: байты сразу (клавиши — последовательностями VT100)
    u32 n = 0;
    while (n < len) {
        if (t->pend_pos < t->pend_len) {
            dst[n++] = t->pend[t->pend_pos++];
            continue;
        }
        if (t->in_tail == t->in_head)
            break;
        u8 c = t->in[t->in_tail++ % TTY_IN];
        u8 b[8];
        int m = key_bytes(t, c, b);
        if (m <= 0)
            continue;
        if ((k->lflag & T_ECHO) && m == 1 && b[0] >= 32 && b[0] < 127)
            echo_char(t, b[0]);
        for (int i = 0; i < m; i++)
            t->pend[i] = b[i];
        t->pend_len = m;
        t->pend_pos = 0;
    }
    if (n)
        return (long)n;
    if (!t->console && t->refs_m <= 0)
        return 0;
    if (k->cc[V_MIN] == 0 && k->cc[V_TIME] == 0)
        return 0;                       // «не ждать»
    return FD_WOULD_BLOCK;
}

static void tio_copy(struct ktermios* d, const struct ktermios* src) {
    u8* dd = (u8*)d;
    const u8* ss = (const u8*)src;
    for (u32 i = 0; i < sizeof(*d); i++)
        dd[i] = ss[i];
}

void tty_get_termios(struct tty* t, struct ktermios* out) {
    tio_copy(out, &t->tio);
}

void tty_set_termios(struct tty* t, const struct ktermios* in, int pid) {
    int was_canon = (t->tio.lflag & T_ICANON) != 0;
    tio_copy(&t->tio, in);
    t->tio_owner = pid;
    if (was_canon && !(t->tio.lflag & T_ICANON) && t->line_len) {
        // набранное в строке — обратно в кольцо ввода (не потерять)
        t->line_len = t->line_done = 0;
    }
}

int tty_get_pgrp(struct tty* t) {
    if (t->depth == 0 || t->lv[t->depth - 1].n == 0)
        return 0;
    return task_pgid_of(t->lv[t->depth - 1].pids[0]);
}

// TIOCSPGRP: группа pgid — на передний план. Своя группа вызывающего — снять
// уровни выше его; чужая (задание шелла) — новый уровень с её процессами.
int tty_set_pgrp(struct tty* t, int caller, int pgid) {
    if (!tty_is_fg(t, caller))
        return -1;
    if (task_pgid_of(caller) == pgid) {
        for (int k = t->depth - 1; k >= 0; k--)
            if (level_member(&t->lv[k], caller)) {
                t->depth = k + 1;
                break;
            }
        task_wake_input();
        return 0;
    }
    int all[MAX_TASKS], n = task_list_pids(all, MAX_TASKS);
    int pids[FG_PIDS], m = 0;
    for (int i = 0; i < n && m < FG_PIDS; i++)
        if (task_pgid_of(all[i]) == pgid)
            pids[m++] = all[i];
    if (m == 0)
        return -1;
    struct fglevel* top = &t->lv[t->depth - 1];
    if (top->owner != caller && t->depth >= FG_LEVELS)
        return -1;
    struct fglevel* l = top->owner == caller && !level_member(top, caller) ? top : &t->lv[t->depth++];
    l->owner = caller;
    l->n = m;
    for (int i = 0; i < m; i++)
        l->pids[i] = pids[i];
    task_wake_input();
    return 0;
}

void tty_winsize(struct tty* t, int* rows, int* cols) {
    *rows = t->console ? 25 : 24;
    *cols = 80;
}
