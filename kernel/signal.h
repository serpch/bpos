#ifndef BPOS_SIGNAL_H
#define BPOS_SIGNAL_H

#include "types.h"
#include "frame.h"

// Сигналы (номера как в Linux). Действие по умолчанию:
//   HUP INT PIPE TERM — завершить процесс с кодом -номер; KILL — завершить (-9),
//   STOP TSTP — остановить, CONT — продолжить, CHLD — ничего.
// Обработчик выполняется в ring 3: ядро кладёт кадр прерванного кода на
// стек процесса и «вызывает» обработчик; тот возвращается в заглушку libbp,
// которая делает sigreturn — кадр восстанавливается.
#define SIGHUP   1
#define SIGINT   2
#define SIGKILL  9
#define SIGPIPE  13
#define SIGTERM  15
#define SIGCHLD  17
#define SIGCONT  18
#define SIGSTOP  19
#define SIGTSTP  20
#define NSIG     32

#define SIG_DFL 0
#define SIG_IGN 1
#define SA_RESTART 1                    // прерванный ожидающий вызов повторить, а не EINTR
#define EINTR (-4)

struct sigstate {
    u32 pending;                        // биты ждущих доставки сигналов
    u32 in_handler;                     // биты сигналов, чей обработчик сейчас идёт
    u32 flags[NSIG];
    u64 handler[NSIG];                  // SIG_DFL, SIG_IGN или адрес в процессе
    u64 restorer;                       // заглушка sigreturn в libbp
    u32 blocked;                        // маска (rt_sigprocmask): ждут, пока не снимут
    u32 saved_mask;                     // rt_sigsuspend: маска до вызова
    u32 suspending;                     // ждём в rt_sigsuspend / pause
};

u64  signal_deliver(u64 rsp);           // при возврате в ring 3 (int_dispatch)
u64  signal_return(struct frame* f);    // вызов sigreturn
long signal_action(int sig, u64 handler, u32 flags, u64 restorer);   // старый обработчик или <0

#endif
