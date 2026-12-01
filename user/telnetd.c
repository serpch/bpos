// telnetd [-p ПОРТ] — удалённый шелл по протоколу telnet (по умолчанию порт 23).
// Один клиент за раз: `telnet localhost 2323` с хоста (QEMU hostfwd).
// Сервер просит клиента перейти в посимвольный режим (IAC WILL ECHO,
// IAC WILL SGA) и сам показывает набранное — так работают Windows telnet
// и PuTTY. Команда — встроенная (cd, pwd, help, exit) или программа из /BIN:
// она запускается через spawn, её stdin — канал от telnetd (введённые
// строки), stdout и stderr — канал к telnetd, который переводит "\n" в
// "\r\n" для терминала клиента. Ctrl+C прерывает программу (kill),
// Ctrl+D закрывает её ввод. Конвейеров и перенаправлений нет: их разбирает
// шелл ядра, а не telnetd.
#include "libbp.h"

#define IAC  255
#define DONT 254
#define DO   253
#define WONT 252
#define WILL 251
#define SB   250
#define SE   240
#define IP   244                        // Interrupt Process — Ctrl+C у telnet
#define OPT_ECHO 1
#define OPT_SGA  3

static int sock = -1;
static int alive = 1;                   // соединение ещё открыто

// --- вывод в сокет: "\n" -> "\r\n" ---
static void out(const char* s, long n) {
    char buf[512];
    int k = 0;
    for (long i = 0; i < n; i++) {
        if (k > (int)sizeof(buf) - 3) {
            if (write(sock, buf, (u64)k) < 0) alive = 0;
            k = 0;
        }
        if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r'))
            buf[k++] = '\r';
        buf[k++] = s[i];
    }
    if (k && write(sock, buf, (u64)k) < 0)
        alive = 0;
}

static void outs(const char* s) { out(s, (long)strlen(s)); }

// --- разбор потока telnet: команды IAC вырезаются, остаются байты клавиатуры ---
static int tstate = 0;                  // 0 — данные, 1 — после IAC, 2 — ждём опцию, 3 — SB, 4 — SB+IAC
static int last_cr = 0;

// вернуть клавишу (0..255), -1 — байт съеден протоколом
static int telnet_byte(int b) {
    switch (tstate) {
    case 0:
        if (b == IAC) { tstate = 1; return -1; }
        if (last_cr && (b == '\n' || b == 0)) { last_cr = 0; return -1; }   // CR LF / CR NUL
        last_cr = b == '\r';
        return b == '\r' ? '\n' : b;
    case 1:
        tstate = 0;
        if (b == IAC) return IAC;                       // IAC IAC — сам байт 255
        if (b == IP) return 3;                          // как Ctrl+C
        if (b >= WILL && b <= DONT) { tstate = 2; return -1; }
        if (b == SB) { tstate = 3; return -1; }
        return -1;
    case 2:
        tstate = 0;
        return -1;
    case 3:
        if (b == IAC) tstate = 4;
        return -1;
    default:
        tstate = b == SE ? 0 : 3;
        return -1;
    }
}

// прочитать одну клавишу; wait — ждать её; -1 — нет (без ожидания), -2 — клиент ушёл
static u8 inbuf[256];
static int in_len = 0, in_pos = 0;

static int get_key(int wait) {
    for (;;) {
        while (in_pos < in_len) {
            int k = telnet_byte(inbuf[in_pos++]);
            if (k >= 0)
                return k;
        }
        long n = read(wait ? sock : (sock | READ_NONBLOCK), inbuf, sizeof(inbuf));
        if (n == EAGAIN_)
            return -1;
        if (n <= 0) {
            alive = 0;
            return -2;
        }
        in_len = (int)n;
        in_pos = 0;
    }
}

// --- строка с эхом ---
static char line[256];
static int line_len = 0;

// 1 — строка готова (Enter), 0 — продолжается, 3 — Ctrl+C, 4 — Ctrl+D на пустой строке
static int edit_key(int k) {
    if (k == '\n') {
        outs("\n");
        line[line_len] = 0;
        return 1;
    }
    if (k == 3) {
        outs("^C\n");
        line_len = 0;
        return 3;
    }
    if (k == 4) {
        if (!line_len)
            return 4;
        return 0;
    }
    if (k == 8 || k == 127) {
        if (line_len) {
            line_len--;
            out("\b \b", 3);
        }
        return 0;
    }
    if (k >= 32 && k < 127 && line_len < (int)sizeof(line) - 1) {
        line[line_len++] = (char)k;
        char c = (char)k;
        out(&c, 1);
    }
    return 0;
}

// --- запуск программы ---
static int ends_with_elf(const char* s) {
    u64 n = strlen(s);
    return n > 4 && strcmp(s + n - 4, ".ELF") == 0;
}

static int find_program(const char* name, char* path, int max) {
    stat_t st;
    for (const char* p = name; *p; p++)
        if (*p == '/') {
            snprintf(path, (u64)max, "%s", name);
            return stat(path, &st) == 0 && !st.is_dir;
        }
    char up[40];
    int i = 0;
    for (; name[i] && i < 32; i++)
        up[i] = (name[i] >= 'a' && name[i] <= 'z') ? (char)(name[i] - 32) : name[i];
    up[i] = 0;
    if (ends_with_elf(up))
        snprintf(path, (u64)max, "/BIN/%s", up);
    else
        snprintf(path, (u64)max, "/BIN/%s.ELF", up);
    return stat(path, &st) == 0 && !st.is_dir;
}

static void run(const char* path, char** argv) {
    int pin[2], pout[2];
    if (pipe(pin) < 0 || pipe(pout) < 0) {
        outs("telnetd: out of descriptors\n");
        return;
    }
    int fds[3] = { pin[0], pout[1], pout[1] };
    int pid = spawn(path, argv, fds);
    close(pin[0]);
    close(pout[1]);
    if (pid < 0) {
        close(pin[1]);
        close(pout[0]);
        outs("telnetd: cannot start program\n");
        return;
    }
    int in_open = 1, out_eof = 0, done = 0, status = 0;
    line_len = 0;
    char buf[512];
    while (!(done && out_eof)) {
        int progress = 0;
        long n = read(pout[0] | READ_NONBLOCK, buf, sizeof(buf));
        if (n > 0) {
            out(buf, n);
            progress = 1;
        } else if (n != EAGAIN_) {
            out_eof = 1;
        }
        if (!done && alive) {
            int k;
            while ((k = get_key(0)) >= 0) {
                progress = 1;
                int e = edit_key(k);
                if (e == 3) {
                    kill(pid);
                } else if (e == 4 && in_open) {
                    close(pin[1]);
                    in_open = 0;
                } else if (e == 1 && in_open) {
                    line[line_len++] = '\n';
                    write(pin[1], line, (u64)line_len);
                    line_len = 0;
                }
            }
            if (!alive)
                kill(pid);              // клиент ушёл — программу не бросаем работать вслепую
        }
        if (!done && wait(pid, &status, WNOHANG) == 0) {
            done = 1;
            progress = 1;
            if (in_open) {
                close(pin[1]);
                in_open = 0;
            }
        }
        if (!progress)
            sleep_ms(10);
    }
    if (in_open)
        close(pin[1]);
    close(pout[0]);
    line_len = 0;
    if (status != 0 && status != -9) {
        char m[40];
        snprintf(m, sizeof(m), "[exit code %d]\n", status);
        outs(m);
    }
}

// --- команды ---
static int split(char* s, char** argv, int max) {
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ') s++;
        if (!*s)
            break;
        if (*s == '"') {
            argv[n++] = ++s;
            while (*s && *s != '"') s++;
        } else {
            argv[n++] = s;
            while (*s && *s != ' ') s++;
        }
        if (*s)
            *s++ = 0;
    }
    argv[n] = 0;
    return n;
}

// 0 — дальше, 1 — выйти
static int execute(char* s) {
    char* argv[9];
    int argc = split(s, argv, 8);
    if (!argc)
        return 0;
    if (strcmp(argv[0], "exit") == 0 || strcmp(argv[0], "logout") == 0)
        return 1;
    if (strcmp(argv[0], "help") == 0) {
        outs("BpOS remote shell: programs from /BIN with arguments, e.g. ls, cat FILE, wc, echo.\n"
             "builtins: cd DIR, pwd, help, exit. Ctrl+C stops a program, Ctrl+D ends its input.\n"
             "no pipes or redirections here (use the local shell for those).\n");
        return 0;
    }
    if (strcmp(argv[0], "pwd") == 0) {
        char cwd[128];
        getcwd(cwd, sizeof(cwd));
        outs(cwd);
        outs("\n");
        return 0;
    }
    if (strcmp(argv[0], "cd") == 0) {
        int rc = chdir(argc > 1 ? argv[1] : "/");
        if (rc < 0) {
            outs("cd: ");
            outs(strerror(rc));
            outs("\n");
        }
        return 0;
    }
    char path[64];
    if (!find_program(argv[0], path, sizeof(path))) {
        outs(argv[0]);
        outs(": command not found\n");
        return 0;
    }
    run(path, argv);
    return 0;
}

static void prompt(void) {
    char cwd[128], p[160];
    getcwd(cwd, sizeof(cwd));
    snprintf(p, sizeof(p), "bpos:%s$ ", cwd);
    outs(p);
}

static void session(u32 ip) {
    static const u8 nego[] = { IAC, WILL, OPT_ECHO, IAC, WILL, OPT_SGA, IAC, DO, OPT_SGA };
    write(sock, nego, sizeof(nego));
    tstate = 0;
    last_cr = 0;
    in_len = in_pos = 0;
    line_len = 0;
    alive = 1;
    chdir("/");
    char a[16];
    ip_format(ip, a);
    fdprintf(STDERR, "telnetd: session from %s\n", a);
    outs("\nWelcome to BpOS v3.1 remote shell. Type 'help'.\n");
    prompt();
    while (alive) {
        int k = get_key(1);
        if (k < 0)
            break;
        int e = edit_key(k);
        if (e == 4)
            break;
        if (e == 1) {
            line_len = 0;
            if (execute(line))
                break;
        }
        if (e == 1 || e == 3)
            if (alive)
                prompt();
    }
    if (alive)
        outs("bye\n");
    fdprintf(STDERR, "telnetd: session from %s closed\n", a);
}

int main(int argc, char** argv) {
    u32 port = 23;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = (u32)atoi(argv[++i]);
        } else {
            print("usage: telnetd [-p port]\n");
            return 2;
        }
    }
    int ls = socket(SOCK_TCP);
    int rc = ls < 0 ? ls : listen(ls, port);
    if (rc < 0) {
        printf("telnetd: port %u: %s\n", port, strerror(rc));
        return 1;
    }
    fdprintf(STDERR, "telnetd: listening on port %u (pid %d)\n", port, getpid());
    for (;;) {
        u32 ip, rport;
        sock = accept(ls, &ip, &rport);
        if (sock < 0)
            continue;
        session(ip);
        close(sock);
        sock = -1;
    }
}
