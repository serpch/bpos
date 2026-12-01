// sigdemo — пример обработчиков сигналов.
//   sigdemo      — ловит SIGINT (Ctrl+C), SIGTERM, SIGCHLD и считает их; c — запустить
//                  ребёнка (придёт SIGCHLD), q — выход. Из другой сессии: kill -TERM PID.
//   sigdemo -c   — самопроверка: регистры после обработчиков целы, ждущий read
//                  возвращает EINTR, а с SA_RESTART — продолжает ждать.
//   sigdemo -f   — обработчик с ошибкой (запись по адресу 16): убит процесс, а не ОС.
#include "libbp.h"

static volatile int n_int = 0, n_term = 0, n_chld = 0, n_any = 0;

static void on_sig(int sig) {
    n_any++;
    if (sig == SIGINT) n_int++;
    if (sig == SIGTERM) n_term++;
    if (sig == SIGCHLD) n_chld++;
}

// вычисление на многих переменных: компилятор держит их в регистрах
static u64 crunch(int with_signals) {
    u64 a = 1, b = 2, c = 3, d = 5, e = 7, f = 11;
    for (int i = 0; i < 2000; i++) {
        a = a * 6364136223846793005ull + b;
        b ^= a >> 7;
        c += b * 31 + (u64)i;
        d = (d << 3) ^ c;
        e += d % 1000003;
        f ^= e + a;
        if (with_signals && i % 50 == 0)
            kill(getpid(), SIGINT);     // обработчик сработает на выходе из вызова
    }
    return a ^ b ^ c ^ d ^ e ^ f;
}

static int check(void) {
    int bad = 0;
    signal(SIGINT, on_sig);
    u64 ref = crunch(0);
    n_int = 0;
    u64 got = crunch(1);
    printf("registers: %d signals handled, result %s\n", n_int, got == ref && n_int == 40 ? "PASS" : "FAIL");
    bad += !(got == ref && n_int == 40);

    // ребёнок через секунду шлёт нам SIGINT, а потом пишет в наш канал
    int p[2];
    char cmd[80];
    snprintf(cmd, sizeof(cmd), "sleep 1; kill -INT %d; echo late", getpid());
    char* argv[4] = { "sh", "-c", cmd, 0 };
    char buf[32];

    pipe(p);
    int fds[3] = { -1, p[1], -1 };
    int pid = spawn("/BIN/SH.ELF", argv, fds);
    close(p[1]);
    u64 t0 = uptime_ticks();
    long r = read(p[0], buf, sizeof(buf));
    printf("EINTR: read -> %d after %u ms %s\n", (int)r, (u32)((uptime_ticks() - t0) * 10),
           r == EINTR ? "PASS" : "FAIL");
    bad += r != EINTR;
    wait(pid, 0, 0);
    close(p[0]);

    sigaction(SIGINT, on_sig, SA_RESTART);
    pipe(p);
    fds[1] = p[1];
    pid = spawn("/BIN/SH.ELF", argv, fds);
    close(p[1]);
    int before = n_int;
    r = read(p[0], buf, sizeof(buf) - 1);
    buf[r > 0 ? r : 0] = 0;
    printf("SA_RESTART: read -> \"%s\" (%d), handler ran %s\n", r > 0 ? "late" : "?", (int)r,
           (r == 5 && n_int == before + 1) ? "PASS" : "FAIL");
    bad += !(r == 5 && n_int == before + 1);
    wait(pid, 0, 0);
    close(p[0]);
    return bad;
}

static void on_bad(int sig) {
    (void)sig;
    *(volatile int*)16 = 1;             // #PF в обработчике
}

int main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "-c"))
        return check();
    if (argc > 1 && !strcmp(argv[1], "-f")) {
        signal(SIGINT, on_bad);
        kill(getpid(), SIGINT);
        printf("still alive?!\n");
        return 1;
    }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGCHLD, on_sig);
    printf("sigdemo pid %d: Ctrl+C, 'kill -TERM %d' from elsewhere, c - child, q - quit\n",
           getpid(), getpid());
    int seen = 0;
    for (;;) {
        int k = getkey();               // 0 — ожидание прервал сигнал
        if (n_any != seen) {
            seen = n_any;
            printf("signals: SIGINT %d, SIGTERM %d, SIGCHLD %d\n", n_int, n_term, n_chld);
        }
        if (k == 'q' || k < 0)
            break;
        if (k == 'c') {
            char* av[2] = { "hello", 0 };
            int fds[3] = { -1, -1, -1 };
            int pid = spawn("/BIN/HELLO.ELF", av, fds);
            printf("started child %d\n", pid);
        }
    }
    printf("bye: SIGINT %d, SIGTERM %d, SIGCHLD %d\n", n_int, n_term, n_chld);
    return 0;
}
