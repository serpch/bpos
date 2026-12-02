#ifndef BPOS_TTY_H
#define BPOS_TTY_H

#include "types.h"

// Терминалы. tty0 — консоль (клавиатура или окно «Терминал», вывод в VGA),
// pty — пара «мастер/подчинённый» для telnetd: запись в мастер — нажатия
// клавиш, чтение из мастера — то, что программы напечатали на подчинённом.
//
// Передний план — стек уровней {владелец, pids}: setfg кладёт уровень,
// уровень снимается, когда умерли все его процессы или владелец.
// Читать терминал может только процесс верхнего уровня (остальные
// получают EOF), Ctrl+C убивает процессы верхнего уровня — кроме
// шеллов, которые сказали «Ctrl+C — мне» (setfg с n = 0): им приходит байт 3.

struct tty;

void tty_init(void);
struct tty* tty_console(void);
int  tty_busy(struct tty* t);           // есть ли передний план
int  tty_is_fg(struct tty* t, int pid);
int  tty_console_top_pid(void);         // первый процесс переднего плана консоли или 0

void tty_input(struct tty* t, u8 c);    // клавиша: Ctrl+C, Ctrl+D (EOF) или в кольцо ввода
long tty_read(struct tty* t, int pid, u8* dst, u32 len);   // FD_WOULD_BLOCK — ждать
int  tty_poll_in(struct tty* t, int pid);

// pty
struct tty* pty_open(void);             // ссылки: мастер 1, подчинённый 1
void pty_hold(struct tty* t, int master);
void pty_release(struct tty* t, int master);
long pty_slave_write(struct tty* t, const u8* src, u32 len);
long pty_master_read(struct tty* t, u8* dst, u32 len);
long pty_master_write(struct tty* t, const u8* src, u32 len);
int  pty_poll(struct tty* t, int master, int pid);         // 1 — читать, 2 — писать, 4 — HUP

int  tty_setfg(struct tty* t, int caller, int via_master, const int* pids, int n);
int  tty_task_exited(int pid);          // 1 — был на переднем плане консоли
void tty_detach(int pid);               // процесс ушёл в окно: консоль ему не нужна
void tty_task_stopped(int pid);         // Ctrl+Z / SIGSTOP: снять с переднего плана
void tty_output_done(struct tty* t, int pid, const u8* s, u32 len);   // KEY_REDRAW шеллу

// для программ Linux: termios (struct termios ядра Linux, 36 байт), группы
// процессов на переднем плане, размер окна
struct ktermios {
    u32 iflag, oflag, cflag, lflag;
    u8  line;
    u8  cc[19];
};
void tty_get_termios(struct tty* t, struct ktermios* out);
void tty_set_termios(struct tty* t, const struct ktermios* in, int pid);
int  tty_set_pgrp(struct tty* t, int caller, int pgid);   // TIOCSPGRP: 0 или -1
int  tty_get_pgrp(struct tty* t);                        // TIOCGPGRP
void tty_winsize(struct tty* t, int* rows, int* cols);
int  tty_fg_pids(struct tty* t, int* out, int max);      // процессы переднего плана (Ctrl+C)

#endif
