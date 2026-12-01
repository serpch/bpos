// sh — командный шелл BpOS (программа, а не часть ядра).
//   sh               — интерактивный, если stdin — терминал (консоль или pty)
//   sh ФАЙЛ          — выполнить скрипт построчно (# — комментарий)
//   sh -c "СТРОКА"   — выполнить строку
// Строка: слова, "кавычки", конвейер |, перенаправления < > >>, фон &,
// несколько команд через ;, $? — код последней команды.
// Программа ищется как путь, ИМЯ.ELF или /BIN/ИМЯ.ELF и запускается
// парой fork + exec: в ребёнке (копии шелла) на 0/1/2 ставятся файлы,
// каналы или терминал шелла, лишние дескрипторы закрываются, и exec.
// Задание без & шелл делает передним планом терминала (setfg): только
// оно читает клавиши, Ctrl+C (SIGINT) прерывает его, Ctrl+Z (SIGTSTP)
// останавливает, а шелл ждёт (wait с WUNTRACED). Остановленное задание
// продолжают fg (на переднем плане) и bg (в фоне) — сигналом SIGCONT.
// О фоновых заданиях шелл узнаёт по SIGCHLD сразу, даже посреди набора
// строки. Сам шелл просит Ctrl+C/Ctrl+Z себе байтами (setfg с n = 0).
// Редактор строки: ←/→, Home/End, Del, Backspace, история ↑/↓, Tab —
// дополнение команд и путей, Ctrl+L — очистить экран. Строка до 160
// символов прокручивается по горизонтали в одной экранной строке.
// Перерисовка — ANSI, её понимает и консоль BpOS, и telnet-клиент.
#include "libbp.h"

#define LINE_MAX   160
#define HIST_MAX   16
#define MAX_ARGS   8                    // столько аргументов передаёт spawn
#define MAX_STAGES 4
#define MAX_JOBS   8
#define SCREEN     80

static int interactive = 0;             // stdin — терминал: приглашение, редактор, задания
static int last_status = 0;             // $?

static void err(const char* a, const char* b) {
    if (interactive)
        fdprintf(STDERR, "\x1b[1;31m%s\x1b[0m", a);
    else
        fdprintf(STDERR, "sh: %s", a);
    if (b)
        fdprintf(STDERR, ": %s", b);
    fdprintf(STDERR, "\n");
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int upper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }

// ============================================================
// фоновые задания
// ============================================================

enum { J_RUNNING, J_STOPPED };

struct job {
    int  used, id, state;
    int  pids[MAX_STAGES], n;
    int  done[MAX_STAGES];
    int  code;                          // код последней стадии
    char cmd[48];
};
static struct job jobs[MAX_JOBS];
static int next_job = 1;
static int cur_job = 0;                 // %+ — последнее остановленное или запущенное
static volatile int got_chld = 0;       // пришёл SIGCHLD

static void on_chld(int sig) {
    (void)sig;
    got_chld = 1;                       // разберёмся в главном цикле
}

// строка редактора сейчас на экране: перед сообщением о задании её стереть
static int line_shown = 0, line_cleared = 0;

static void before_report(void) {
    if (line_shown && !line_cleared) {
        print("\r\x1b[K");
        line_cleared = 1;
    }
}

static struct job* job_store(const struct job* src) {
    for (int i = 0; i < MAX_JOBS; i++)
        if (!jobs[i].used) {
            jobs[i] = *src;
            jobs[i].used = 1;
            if (!jobs[i].id)
                jobs[i].id = next_job++;
            cur_job = jobs[i].id;
            return &jobs[i];
        }
    return 0;
}

static void job_init(struct job* j, const int* pids, int n, const char* cmd) {
    memset(j, 0, sizeof(*j));
    j->n = n;
    for (int k = 0; k < n; k++)
        j->pids[k] = pids[k];
    int k = 0;
    for (; cmd[k] && k < (int)sizeof(j->cmd) - 1; k++)
        j->cmd[k] = cmd[k];
    while (k > 0 && (j->cmd[k - 1] == ' ' || j->cmd[k - 1] == '&'))
        k--;                            // "spin &" -> "spin"
    j->cmd[k] = 0;
}

static void job_add(const int* pids, int n, const char* cmd) {
    struct job j;
    job_init(&j, pids, n, cmd);
    struct job* p = job_store(&j);
    if (!p) {
        printf("sh: too many jobs, not tracked\n");
        return;
    }
    printf("[%d]", p->id);
    for (int k = 0; k < n; k++)
        printf(" %d", pids[k]);
    printf("\n");
    sleep_ms(50);                       // дать заданию напечатать приветствие до приглашения
}

// %N, %+, % или пусто — текущее задание
static struct job* job_find(const char* spec) {
    int id = cur_job;
    if (spec && spec[0] == '%' && spec[1] >= '0' && spec[1] <= '9')
        id = atoi(spec + 1);
    else if (spec && spec[0] >= '0' && spec[0] <= '9')
        id = atoi(spec);
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].id == id)
            return &jobs[i];
    if (!spec || !strcmp(spec, "%") || !strcmp(spec, "%+"))
        for (int i = MAX_JOBS - 1; i >= 0; i--)     // текущего нет — любое
            if (jobs[i].used)
                return &jobs[i];
    return 0;
}

static const char* mark(struct job* j) {
    return j->id == cur_job ? "+" : " ";
}

// ждать задание на переднем плане: 0 — все стадии завершились, 1 — остановлено (Ctrl+Z)
static int wait_fg(struct job* j) {
    for (int k = 0; k < j->n; k++)
        while (!j->done[k]) {
            int st = 0;
            int r = wait(j->pids[k], &st, WUNTRACED);
            if (r == EINTR)
                continue;               // SIGCHLD от другого задания
            if (r == 1)
                return 1;
            j->done[k] = 1;
            if (r == 0 && k == j->n - 1)
                j->code = st;
        }
    return 0;
}

// забрать завершившиеся и остановившиеся фоновые задания (wait без ожидания)
static void jobs_reap(int report) {
    for (int i = 0; i < MAX_JOBS; i++) {
        struct job* j = &jobs[i];
        if (!j->used)
            continue;
        int all = 1, stopped = 0;
        for (int k = 0; k < j->n; k++) {
            if (j->done[k])
                continue;
            int st = 0;
            int r = wait(j->pids[k], &st, WNOHANG | (j->state == J_RUNNING ? WUNTRACED : 0));
            if (r == EAGAIN_ || r == EINTR) {
                all = 0;
                continue;
            }
            if (r == 1) {
                stopped = 1;
                all = 0;
                continue;
            }
            j->done[k] = 1;
            if (r == 0 && k == j->n - 1)
                j->code = st;
        }
        if (all) {
            if (report) {
                before_report();
                if (j->code < 0)
                    printf("[%d] done (code %d, SIG%s)  %s\n", j->id, j->code, signame(-j->code), j->cmd);
                else
                    printf("[%d] done (code %d)  %s\n", j->id, j->code, j->cmd);
            }
            j->used = 0;
        } else if (stopped && j->state == J_RUNNING) {
            j->state = J_STOPPED;
            cur_job = j->id;
            if (report) {
                before_report();
                printf("[%d]%s stopped  %s\n", j->id, mark(j), j->cmd);
            }
        }
    }
}

static void cmd_jobs(void) {
    jobs_reap(1);
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used) {
            struct job* j = &jobs[i];
            printf("[%d]%s %-8s pid", j->id, mark(j), j->state == J_STOPPED ? "stopped" : "running");
            for (int k = 0; k < j->n; k++)
                if (!j->done[k])
                    printf(" %d", j->pids[k]);
            printf("  %s\n", j->cmd);
        }
}

static void restore_terminal(void);

// задание на передний план и ждать; код последней стадии или -SIGTSTP (остановлено снова)
static int run_fg(struct job* j) {
    int alive[MAX_STAGES], na = 0;
    for (int k = 0; k < j->n; k++)
        if (!j->done[k])
            alive[na++] = j->pids[k];
    if (interactive)
        setfg(STDIN, alive, na);        // сначала передний план, потом «продолжай»
    for (int k = 0; k < na; k++)
        kill(alive[k], SIGCONT);
    if (wait_fg(j)) {
        j->state = J_STOPPED;
        struct job* p = job_store(j);
        restore_terminal();
        if (p)
            printf("\n[%d]+ stopped  %s\n", p->id, p->cmd);
        else
            printf("\nsh: too many jobs, stopped job not tracked\n");
        return -SIGTSTP;
    }
    restore_terminal();
    return j->code;
}

static int cmd_fg_bg(int argc, char** argv, int bg) {
    struct job* p = job_find(argc > 1 ? argv[1] : 0);
    if (!p) {
        err(bg ? "bg" : "fg", "no such job");
        return 1;
    }
    if (bg) {
        p->state = J_RUNNING;
        cur_job = p->id;
        for (int k = 0; k < p->n; k++)
            if (!p->done[k])
                kill(p->pids[k], SIGCONT);
        printf("[%d]+ %s &\n", p->id, p->cmd);
        return 0;
    }
    struct job j = *p;                  // пока задание на переднем плане, его нет в таблице
    p->used = 0;
    j.state = J_RUNNING;
    printf("%s\n", j.cmd);
    return run_fg(&j);
}

// ============================================================
// разбор строки
// ============================================================

struct stage {
    char* argv[MAX_ARGS + 1];
    int   argc;
    char* in;                           // < файл
    char* out;                          // > или >> файл
    int   append;
};

static char words[LINE_MAX * 2 + 64];   // слова без кавычек, через \0

// разбить команду (без ;) на стадии; 0 — успех, 1 — пусто, <0 — ошибка (напечатана)
static int parse(const char* s, struct stage* st, int* nst, int* bg) {
    int n = 0, wpos = 0;
    *bg = 0;
    for (int i = 0; i < MAX_STAGES; i++) {
        st[i].argc = 0;
        st[i].in = st[i].out = 0;
        st[i].append = 0;
    }
    char** pending = 0;                 // куда положить следующее слово (< или >)
    while (*s) {
        while (*s == ' ' || *s == '\t')
            s++;
        if (!*s)
            break;
        if (*bg) {
            err("syntax error", "'&' must be last");
            return -1;
        }
        if (*s == '|' || *s == '<' || *s == '>' || *s == '&') {
            if (pending) {
                err("syntax error", "file name expected");
                return -1;
            }
            if (*s == '|') {
                if (st[n].argc == 0 || n + 1 >= MAX_STAGES) {
                    err("syntax error", n + 1 >= MAX_STAGES ? "too many | (max 4 stages)" : "empty command");
                    return -1;
                }
                n++;
                s++;
            } else if (*s == '<') {
                pending = &st[n].in;
                s++;
            } else if (*s == '>') {
                st[n].append = s[1] == '>';
                s += st[n].append ? 2 : 1;
                pending = &st[n].out;
            } else {
                *bg = 1;
                s++;
            }
            continue;
        }
        // слово: "кавычки", $? — код последней команды
        char* w = &words[wpos];
        while (*s && *s != ' ' && *s != '\t' && *s != '|' && *s != '<' && *s != '>' && *s != '&') {
            if (wpos >= (int)sizeof(words) - 16) {
                s++;
                continue;
            }
            if (*s == '"') {
                s++;
                while (*s && *s != '"' && wpos < (int)sizeof(words) - 16) {
                    if (s[0] == '$' && s[1] == '?') {  // $? работает и в кавычках
                        char num[16];
                        int k = snprintf(num, sizeof(num), "%d", last_status);
                        for (int i = 0; i < k; i++)
                            words[wpos++] = num[i];
                        s += 2;
                    } else {
                        words[wpos++] = *s++;
                    }
                }
                if (*s == '"')
                    s++;
            } else if (s[0] == '$' && s[1] == '?') {
                char num[16];
                int k = snprintf(num, sizeof(num), "%d", last_status);
                for (int i = 0; i < k; i++)
                    words[wpos++] = num[i];
                s += 2;
            } else {
                words[wpos++] = *s++;
            }
        }
        words[wpos++] = 0;
        if (pending) {
            *pending = w;
            pending = 0;
        } else if (st[n].argc < MAX_ARGS) {
            st[n].argv[st[n].argc++] = w;
        } else {
            err("too many arguments", "max 8 words per command");
            return -1;
        }
    }
    if (pending) {
        err("syntax error", "file name expected");
        return -1;
    }
    if (st[n].argc == 0) {
        if (n > 0)
            err("syntax error", "empty command after |");
        return n > 0 ? -1 : 1;
    }
    for (int i = 0; i <= n; i++) {
        st[i].argv[st[i].argc] = 0;
        if ((st[i].in && i > 0) || (st[i].out && i < n)) {
            err("syntax error", "< only on the first command, > only on the last");
            return -1;
        }
    }
    *nst = n + 1;
    return 0;
}

// ============================================================
// поиск программ
// ============================================================

static int is_file(const char* path) {
    stat_t st;
    return stat(path, &st) == 0 && !st.is_dir;
}

// путь к ELF для команды name (в out); 0 — найдено
static int find_program(const char* name, char* out, int max) {
    int len = (int)strlen(name);
    if (len + 10 >= max)
        return -1;
    int has_slash = 0;
    for (int i = 0; name[i]; i++)
        if (name[i] == '/')
            has_slash = 1;
    strcpy(out, name);
    if (is_file(out))
        return 0;
    strcpy(out + len, ".ELF");
    if (is_file(out))
        return 0;
    if (has_slash)
        return -1;
    strcpy(out, "/BIN/");
    for (int i = 0; i < len; i++)
        out[5 + i] = (char)upper(name[i]);
    strcpy(out + 5 + len, ".ELF");
    return is_file(out) ? 0 : -1;
}

// ============================================================
// встроенные команды
// ============================================================

static const char* const builtin_names[] = {
    "cd", "pwd", "exit", "help", "echo", "kill", "sleep", "clear", "jobs", "fg", "bg",
    "uptime", "date", "beep", "version", "reboot", "halt", "gui", 0,
};

static int is_builtin(const char* c) {
    for (int i = 0; builtin_names[i]; i++)
        if (!strcmp(c, builtin_names[i]))
            return 1;
    return 0;
}

static void cmd_help(void) {
    const char* hi = interactive ? "\x1b[1;33m" : "";
    const char* no = interactive ? "\x1b[0m" : "";
    printf("sh - BpOS user shell (/BIN/SH.ELF); 'exit' returns to the kernel shell\n");
    printf("built-in: %scd pwd exit help echo kill sleep clear jobs fg bg uptime date\n", hi);
    printf("          beep version reboot halt gui%s\n", no);
    printf("programs: %sany name from /BIN: ls cat wc grep head tail sort more cp mv rm\n", hi);
    printf("          mkdir rmdir touch ps mem memhog df du fsck dmesg ifconfig ping nslookup\n");
    printf("          wget nc httpd telnetd edit snake clock paint life calc play yes sh%s\n", no);
    printf("syntax:   %scmd args | cmd > FILE  >> FILE  < FILE  &  ;  $?  \"quoted\"%s\n", hi, no);
    printf("keys:     %s<- -> Home End Del, Up/Down history, Tab completion, Ctrl+L%s\n", hi, no);
    printf("jobs:     %sCtrl+C interrupt, Ctrl+Z stop, fg/bg [%%N], jobs, kill [-SIG] %%N%s\n", hi, no);
    printf("scripts:  %ssh FILE, sh -c \"line\"%s\n", hi, no);
}

// пауза, которую прерывает Ctrl+C (шелл получает его байтом)
static void sh_sleep(u32 ms) {
    u64 end = uptime_ticks() + (ms + 9) / 10;
    while (uptime_ticks() < end) {
        if (!interactive) {
            sleep_ms(ms);
            return;
        }
        pollfd p = { STDIN, POLLIN, 0 };
        u64 left = (end - uptime_ticks()) * 10;
        if (poll(&p, 1, (int)left) > 0) {
            int c = poll_key();
            if (c == KEY_CTRL('C')) {
                printf("^C\n");
                last_status = -9;
                return;
            }
        }
    }
}

static int parse_num(const char* s, u32* out) {
    if (!*s)
        return -1;
    u32 v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return -1;
        v = v * 10 + (u32)(*s - '0');
    }
    *out = v;
    return 0;
}

static void cmd_kill(int argc, char** argv) {
    int sig = SIGTERM, i = 1;
    if (argc > 1 && !strcmp(argv[1], "-l")) {
        static const int list[] = { SIGHUP, SIGINT, SIGKILL, SIGPIPE, SIGTERM, SIGCHLD, SIGCONT,
                                    SIGSTOP, SIGTSTP };
        for (u64 k = 0; k < sizeof(list) / sizeof(list[0]); k++)
            printf("%2d %s\n", list[k], signame(list[k]));
        return;
    }
    if (argc > 1 && argv[1][0] == '-') {
        sig = signum(argv[1] + 1);
        if (sig <= 0 || sig >= 32) {
            err("kill: unknown signal", argv[1]);
            return;
        }
        i = 2;
    }
    if (i >= argc) {
        printf("usage: kill [-SIG] PID... | %%JOB...   (kill -l - signals)\n");
        return;
    }
    for (; i < argc; i++) {
        u32 v;
        if (argv[i][0] == '%') {
            struct job* j = job_find(argv[i]);
            if (!j) {
                err("kill: no such job", argv[i]);
                continue;
            }
            for (int p = 0; p < j->n; p++)
                if (!j->done[p])
                    kill(j->pids[p], sig);
            if (sig == SIGCONT)
                j->state = J_RUNNING;
        } else if (parse_num(argv[i], &v) == 0) {
            if (kill((int)v, sig) != 0)
                err("kill: no such process", argv[i]);
        } else {
            err("kill: bad pid", argv[i]);
        }
    }
    sleep_ms(20);                       // дать сигналу сработать, чтобы jobs_reap увидел итог
}

static void print_2d(u32 v) {
    printf("%c%c", '0' + v / 10 % 10, '0' + v % 10);
}

static int run_builtin(int argc, char** argv) {
    const char* c = argv[0];
    int rc = 0;
    if (!strcmp(c, "cd")) {
        const char* p = argc > 1 ? argv[1] : "/";
        int r = chdir(p);
        if (r < 0) {
            err("cd", strerror(r));
            rc = 1;
        }
    } else if (!strcmp(c, "pwd")) {
        char b[128];
        getcwd(b, sizeof(b));
        printf("%s\n", b);
    } else if (!strcmp(c, "exit")) {
        u32 code = 0;
        if (argc > 1)
            parse_num(argv[1], &code);
        for (int i = 0; i < MAX_JOBS; i++)      // остановленные задания без шелла не продолжить
            if (jobs[i].used && jobs[i].state == J_STOPPED)
                for (int k = 0; k < jobs[i].n; k++)
                    if (!jobs[i].done[k])
                        kill(jobs[i].pids[k], SIGKILL);
        exit((int)code);
    } else if (!strcmp(c, "help")) {
        cmd_help();
    } else if (!strcmp(c, "echo")) {
        for (int i = 1; i < argc; i++)
            printf(i + 1 < argc ? "%s " : "%s", argv[i]);
        printf("\n");
    } else if (!strcmp(c, "kill")) {
        cmd_kill(argc, argv);
    } else if (!strcmp(c, "sleep")) {
        u32 n;
        if (argc < 2 || parse_num(argv[1], &n) != 0 || n > 3600) {
            printf("usage: sleep SECONDS (0..3600)\n");
            rc = 1;
        } else {
            sh_sleep(n * 1000);
        }
    } else if (!strcmp(c, "clear")) {
        print("\x1b[0m\x1b[2J\x1b[H");
    } else if (!strcmp(c, "jobs")) {
        cmd_jobs();
    } else if (!strcmp(c, "fg") || !strcmp(c, "bg")) {
        rc = cmd_fg_bg(argc, argv, c[0] == 'b');
    } else if (!strcmp(c, "uptime")) {
        u64 t = uptime_ticks();
        u32 s = (u32)(t / 100);
        printf("up %u:", s / 3600);
        print_2d(s / 60 % 60);
        printf(":");
        print_2d(s % 60);
        printf(" (%u ticks @ 100 Hz)\n", (u32)t);
    } else if (!strcmp(c, "date")) {
        char d[20];
        format_date(time(), d);
        printf("%s UTC\n", d);
    } else if (!strcmp(c, "beep")) {
        u32 freq = 880, ms = 150;
        if (argc > 1)
            parse_num(argv[1], &freq);
        if (argc > 2)
            parse_num(argv[2], &ms);
        beep(freq, ms);
    } else if (!strcmp(c, "version")) {
        char v[64];
        sysinfo(SI_VERSION, 0, v, sizeof(v));
        printf("%s\n", v);
        printf("shell: /BIN/SH.ELF, fork + exec, job control, console + pty terminals\n");
    } else if (!strcmp(c, "reboot")) {
        sysctl(SYSCTL_REBOOT);
    } else if (!strcmp(c, "halt")) {
        sysctl(SYSCTL_HALT);
    } else if (!strcmp(c, "gui")) {
        sysctl(SYSCTL_GUI);
    } else {
        return -1;
    }
    return rc;
}

// ============================================================
// запуск
// ============================================================

static void spawn_error(const char* name, int rc) {
    if (rc == -2)
        err("not an x86_64 BpOS executable", name);
    else if (rc == -3)
        err("out of memory", name);
    else if (rc == -4)
        err("too many processes", name);
    else
        err("cannot start", name);
}

static void restore_terminal(void) {
    if (interactive)
        print("\x1b[0m\x1b[?25h");      // программа могла оставить цвет или скрыть курсор
}

// встроенная команда с перенаправлениями: подменить 0/1 на время выполнения
static int run_builtin_redirected(struct stage* s) {
    int saved_in = -1, saved_out = -1, fd;
    if (s->in) {
        fd = open(s->in, O_RDONLY);
        if (fd < 0) {
            err(s->in, strerror(fd));
            return 1;
        }
        saved_in = dup2(STDIN, 14);
        dup2(fd, STDIN);
        close(fd);
    }
    if (s->out) {
        fd = open(s->out, O_WRONLY | O_CREAT | (s->append ? O_APPEND : O_TRUNC));
        if (fd < 0) {
            err(s->out, strerror(fd));
            if (saved_in >= 0) { dup2(saved_in, STDIN); close(saved_in); }
            return 1;
        }
        saved_out = dup2(STDOUT, 15);
        dup2(fd, STDOUT);
        close(fd);
    }
    int rc = run_builtin(s->argc, s->argv);
    if (saved_out >= 0) {
        dup2(saved_out, STDOUT);        // close старого 1 — файл сохраняется на диск
        close(saved_out);
    }
    if (saved_in >= 0) {
        dup2(saved_in, STDIN);
        close(saved_in);
    }
    return rc;
}

static int run_pipeline(struct stage* st, int n, int bg, const char* cmdtext) {
    char paths[MAX_STAGES][96];
    for (int i = 0; i < n; i++)
        if (find_program(st[i].argv[0], paths[i], sizeof(paths[i])) != 0) {
            if (is_builtin(st[i].argv[0]))
                err("built-in command cannot be in a pipeline or background", st[i].argv[0]);
            else if (interactive)
                fdprintf(STDERR, "\x1b[1;31m%s\x1b[0m: command not found\n", st[i].argv[0]);
            else
                fdprintf(STDERR, "sh: %s: command not found\n", st[i].argv[0]);
            return 127;
        }

    int in_fd = -1, out_fd = -1;
    if (st[0].in) {
        in_fd = open(st[0].in, O_RDONLY);
        if (in_fd < 0) {
            err(st[0].in, strerror(in_fd));
            return 1;
        }
    }
    if (st[n - 1].out) {
        out_fd = open(st[n - 1].out, O_WRONLY | O_CREAT | (st[n - 1].append ? O_APPEND : O_TRUNC));
        if (out_fd < 0) {
            err(st[n - 1].out, strerror(out_fd));
            if (in_fd >= 0)
                close(in_fd);
            return 1;
        }
    }
    int pipes[MAX_STAGES][2];
    int np = 0;
    for (; np < n - 1; np++)
        if (pipe(pipes[np]) != 0)
            break;
    int pids[MAX_STAGES], started = 0, rc = 0;
    if (np == n - 1) {
        for (int i = 0; i < n; i++) {
            int fds[3];
            fds[0] = i == 0 ? (in_fd >= 0 ? in_fd : STDIN) : pipes[i - 1][0];
            fds[1] = i == n - 1 ? (out_fd >= 0 ? out_fd : STDOUT) : pipes[i][1];
            fds[2] = STDERR;
            // как в Unix: fork — копия шелла (страницы общие до записи), в ребёнке
            // дескрипторы ставятся на 0/1/2, лишние закрываются, и exec — программа
            int pid = fork();
            if (pid == 0) {
                for (int k = 0; k < 3; k++)
                    if (fds[k] != k)
                        dup2(fds[k], k);
                for (int fd = 3; fd < 16; fd++)
                    close(fd);          // концы каналов и файлы перенаправлений
                int e = exec(paths[i], st[i].argv);
                spawn_error(st[i].argv[0], e);
                exit(126);
            }
            if (pid < 0) {
                spawn_error(st[i].argv[0], pid);
                rc = 126;
                break;
            }
            pids[started++] = pid;
        }
    } else {
        err("cannot create pipe", 0);
        rc = 1;
    }
    // у шелла концы каналов и файлы не остаются: иначе читатель не увидит EOF
    for (int i = 0; i < np; i++) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }
    if (in_fd >= 0)
        close(in_fd);
    if (out_fd >= 0)
        close(out_fd);
    if (rc) {
        for (int i = 0; i < started; i++) {
            kill(pids[i], SIGKILL);
            wait(pids[i], 0, 0);
        }
        return rc;
    }
    if (bg) {
        job_add(pids, n, cmdtext);
        return 0;
    }
    struct job j;
    job_init(&j, pids, n, cmdtext);
    if (interactive)
        setfg(STDIN, pids, n);          // клавиши, Ctrl+C и Ctrl+Z — заданию
    if (wait_fg(&j)) {                  // Ctrl+Z: задание остановлено
        j.state = J_STOPPED;
        struct job* p = job_store(&j);
        restore_terminal();
        if (p)
            printf("\n[%d]+ stopped  %s\n", p->id, p->cmd);
        return -SIGTSTP;
    }
    restore_terminal();
    return j.code;
}

static void execute_one(char* s) {
    struct stage st[MAX_STAGES];
    int n = 0, bg = 0;
    int r = parse(s, st, &n, &bg);
    if (r == 1)
        return;
    if (r < 0) {
        last_status = 2;
        return;
    }
    if (n == 1 && !bg && is_builtin(st[0].argv[0])) {
        last_status = run_builtin_redirected(&st[0]);
        return;
    }
    while (*s == ' ')
        s++;
    last_status = run_pipeline(st, n, bg, s);
}

// строка: команды через ; (вне кавычек), # — комментарий до конца строки
static void execute_line(char* line) {
    char* start = line;
    int quoted = 0;
    for (char* p = line;; p++) {
        if (*p == '"')
            quoted = !quoted;
        if (!quoted && *p == '#' && (p == line || p[-1] == ' ')) {
            *p = 0;
        }
        if (*p == 0 || (!quoted && *p == ';')) {
            int end = *p == 0;
            *p = 0;
            execute_one(start);
            if (end)
                break;
            start = p + 1;
        }
    }
}

// ============================================================
// редактор строки (интерактивный режим)
// ============================================================

static char line[LINE_MAX];
static int len = 0, pos = 0;
static int prompt_w = 0;
static char history[HIST_MAX][LINE_MAX];
static int hist_count = 0, hist_pos = 0;

static int off = 0;                     // первый видимый символ (горизонтальная прокрутка)

static int max_len(void) {
    return LINE_MAX - 1;
}

// ширина окна строки: приглашение + окно < 80 колонок, переносов нет
static int win_w(void) {
    int w = SCREEN - 1 - prompt_w;
    return w < 10 ? 10 : w;
}

static void prompt(void) {
    char cwd[128];
    if (getcwd(cwd, sizeof(cwd)) < 0)
        strcpy(cwd, "?");
    printf("\x1b[1;34m%s\x1b[1;36m> \x1b[0m", cwd);
    prompt_w = (int)strlen(cwd) + 2;
    off = 0;
}

// перерисовать строку: в начало, приглашение, видимая часть, стереть хвост, курсор
static void redraw(void) {
    int w = win_w();
    if (pos < off + (off > 0))          // курсор не должен стоять на маркере '<'
        off = pos > 0 ? pos - 1 : 0;
    if (pos > off + w)
        off = pos - w;
    if (off > 0 && len - off < w) {     // стёрли в конце — показать больше слева
        off = len - w;
        if (off < 0)
            off = 0;
    }
    char cwd[128];
    if (getcwd(cwd, sizeof(cwd)) < 0)
        strcpy(cwd, "?");
    char buf[LINE_MAX + 200];
    int k = snprintf(buf, sizeof(buf), "\r\x1b[1;34m%s\x1b[1;36m> \x1b[0m", cwd);
    prompt_w = (int)strlen(cwd) + 2;
    int end = len < off + w ? len : off + w;
    for (int i = off; i < end; i++)
        buf[k++] = (i == off && off > 0) ? '<' : line[i];    // '<' — слева есть ещё
    k += snprintf(buf + k, sizeof(buf) - (u64)k, "\x1b[K");
    if (end > pos)
        k += snprintf(buf + k, sizeof(buf) - (u64)k, "\x1b[%dD", end - pos);
    write(STDOUT, buf, (u64)k);
}

static void set_line(const char* s) {
    len = 0;
    while (s[len] && len < max_len()) {
        line[len] = s[len];
        len++;
    }
    pos = len;
    redraw();
}

static void insert_text(const char* s, int n) {
    if (len + n > max_len())
        n = max_len() - len;
    if (n <= 0) {
        write(STDOUT, "\a", 1);
        return;
    }
    int at_end = pos == len;
    for (int i = len - 1; i >= pos; i--)
        line[i + n] = line[i];
    for (int i = 0; i < n; i++)
        line[pos + i] = s[i];
    len += n;
    pos += n;
    if (at_end && pos - off <= win_w())
        write(STDOUT, s, (u64)n);       // дописали в конец и влезло — просто напечатать
    else
        redraw();
}

static void delete_at(int p) {
    if (p < 0 || p >= len)
        return;
    for (int i = p; i < len - 1; i++)
        line[i] = line[i + 1];
    len--;
    if (pos > p)
        pos--;
    redraw();
}

static void move_to(int p) {
    int old = pos;
    pos = p;
    if (pos >= off && pos <= off + win_w() && (off == 0 || pos > off)) {
        if (pos == old - 1)
            print("\x1b[D");
        else if (pos == old + 1)
            print("\x1b[C");
        else
            redraw();
    } else {
        redraw();                       // курсор вышел из окна — прокрутить
    }
}

static void history_add(const char* s) {
    if (!s[0])
        return;
    if (hist_count > 0 && !strcmp(history[(hist_count - 1) % HIST_MAX], s))
        return;
    strcpy(history[hist_count % HIST_MAX], s);
    hist_count++;
}

// --- Tab: дополнение ---

#define MAX_MATCH 64
static char matches[MAX_MATCH][32];
static int  match_dir[MAX_MATCH];
static int  nmatch;

static int ci_prefix(const char* name, const char* pre, int n) {
    for (int i = 0; i < n; i++)
        if (!name[i] || lower(name[i]) != lower(pre[i]))
            return 0;
    return 1;
}

static void add_match(const char* s, int is_dir) {
    for (int i = 0; i < nmatch; i++)
        if (!strcmp(matches[i], s))
            return;
    if (nmatch >= MAX_MATCH)
        return;
    int k = 0;
    for (; s[k] && k < 31; k++)
        matches[nmatch][k] = s[k];
    matches[nmatch][k] = 0;
    match_dir[nmatch++] = is_dir;
}

static void complete(void) {
    int ws = pos;                       // начало дополняемого слова
    while (ws > 0 && line[ws - 1] != ' ' && line[ws - 1] != '|' && line[ws - 1] != ';' &&
           line[ws - 1] != '<' && line[ws - 1] != '>')
        ws--;
    int first = 1;                      // первое слово команды — имя программы
    for (int i = ws - 1; i >= 0; i--) {
        if (line[i] == '|' || line[i] == ';')
            break;
        if (line[i] != ' ')
            first = 0;
    }
    char word[LINE_MAX];
    int wl = pos - ws;
    for (int i = 0; i < wl; i++)
        word[i] = line[ws + i];
    word[wl] = 0;
    int slash = -1;
    for (int i = 0; i < wl; i++)
        if (word[i] == '/')
            slash = i;
    nmatch = 0;
    const char* pre = word + slash + 1;
    int pl = wl - slash - 1;
    dirent de;
    if (first && slash < 0) {
        for (int i = 0; builtin_names[i]; i++)
            if (ci_prefix(builtin_names[i], pre, pl))
                add_match(builtin_names[i], 0);
        int it = 0;
        while ((it = readdir("/BIN", it, &de)) > 0) {
            int n = (int)strlen(de.name);
            if (n > 4 && !strcmp(de.name + n - 4, ".ELF") && ci_prefix(de.name, pre, pl)) {
                char nm[32];
                for (int i = 0; i < n - 4; i++)
                    nm[i] = (char)lower(de.name[i]);
                nm[n - 4] = 0;
                add_match(nm, 0);
            }
        }
    }
    char dir[LINE_MAX];
    if (slash < 0) {
        strcpy(dir, ".");
    } else if (slash == 0) {
        strcpy(dir, "/");
    } else {
        for (int i = 0; i < slash; i++)
            dir[i] = word[i];
        dir[slash] = 0;
    }
    int it = 0;
    while ((it = readdir(dir, it, &de)) > 0)
        if (ci_prefix(de.name, pre, pl))
            add_match(de.name, (int)de.is_dir);
    if (nmatch == 0) {
        write(STDOUT, "\a", 1);
        return;
    }
    // общий префикс всех вариантов
    int common = (int)strlen(matches[0]);
    for (int i = 1; i < nmatch; i++) {
        int k = 0;
        while (k < common && matches[i][k] && lower(matches[i][k]) == lower(matches[0][k]))
            k++;
        common = k;
    }
    if (common > pl) {
        insert_text(matches[0] + pl, common - pl);
        if (nmatch == 1)
            insert_text(match_dir[0] ? "/" : " ", 1);
        return;
    }
    if (nmatch == 1) {
        insert_text(match_dir[0] ? "/" : " ", 1);
        return;
    }
    // несколько вариантов — показать
    printf("\n");
    int col = 0;
    for (int i = 0; i < nmatch; i++) {
        char item[40];
        int n = snprintf(item, sizeof(item), "%s%s", matches[i], match_dir[i] ? "/" : "");
        if (col + 16 > SCREEN - 1) {
            printf("\n");
            col = 0;
        }
        printf("%s", item);
        for (int k = n; k < 16; k++)
            printf(" ");
        col += 16;
    }
    printf("\n");
    prompt();
    redraw();
}

// клавиши, набранные заранее (пока шло задание): забраны перед приглашением,
// без устаревших KEY_REDRAW — их мог прислать ребёнок, печатавший до setfg
static int ahead[64];
static int n_ahead = 0, ahead_pos = 0;

static void drain_typeahead(void) {
    u8 c;
    long r;
    while (n_ahead < 64 && (r = read(STDIN | READ_NONBLOCK, &c, 1)) != EAGAIN_ && r != EINTR) {
        if (r != 1) {
            ahead[n_ahead++] = -1;      // Ctrl+D уже прочитан — не потерять
            break;
        }
        if (c != KEY_REDRAW)
            ahead[n_ahead++] = c;
    }
}

static int next_key(void) {
    if (ahead_pos < n_ahead) {
        int c = ahead[ahead_pos++];
        if (ahead_pos == n_ahead)
            n_ahead = ahead_pos = 0;
        return c;
    }
    return getkey();
}

// прочитать строку с редактированием; -1 — конец ввода (Ctrl+D на пустой строке, обрыв)
static int edit_line(void) {
    len = pos = 0;
    hist_pos = hist_count;
    int eofs = 0;
    for (;;) {
        line_shown = 1;
        int c = next_key();
        if (c == 0 || c == KEY_REDRAW) {    // сигнал (SIGCHLD) или чужой вывод испортил строку
            line_cleared = c == KEY_REDRAW; // курсор уже в начале новой строки
            if (got_chld) {
                got_chld = 0;
                jobs_reap(1);
            }
            if (line_cleared)
                redraw();
            line_cleared = 0;
            continue;
        }
        if (c < 0) {                    // Ctrl+D: на пустой строке — выход; два EOF подряд — обрыв
            if (len == 0 || ++eofs > 1) {
                line_shown = 0;
                return -1;
            }
            continue;
        }
        eofs = 0;
        switch (c) {
        case KEY_ENTER:
            line[len] = 0;
            if (off > 0 || len > off + win_w()) {
                pos = len;
                off = 0;                // показать строку целиком перед выполнением
                char cwd[128];
                getcwd(cwd, sizeof(cwd));
                printf("\r\x1b[1;34m%s\x1b[1;36m> \x1b[0m%s\x1b[K", cwd, line);
            }
            printf("\n");
            line_shown = 0;
            return len;
        case KEY_BACKSPACE:
        case 127:
            if (pos > 0)
                delete_at(pos - 1);
            break;
        case KEY_DEL:   delete_at(pos); break;
        case KEY_LEFT:  if (pos > 0) move_to(pos - 1); break;
        case KEY_RIGHT: if (pos < len) move_to(pos + 1); break;
        case KEY_HOME:  move_to(0); break;
        case KEY_END:   move_to(len); break;
        case KEY_TAB:   complete(); break;
        case KEY_UP:
            if (hist_pos > 0 && hist_pos > hist_count - HIST_MAX) {
                hist_pos--;
                set_line(history[hist_pos % HIST_MAX]);
            }
            break;
        case KEY_DOWN:
            if (hist_pos < hist_count) {
                hist_pos++;
                set_line(hist_pos == hist_count ? "" : history[hist_pos % HIST_MAX]);
            }
            break;
        case KEY_CTRL('C'):
            printf("^C\n");
            len = pos = 0;
            hist_pos = hist_count;
            prompt();
            break;
        case KEY_CTRL('L'):
            print("\x1b[0m\x1b[2J\x1b[H");
            prompt();
            redraw();
            break;
        default:
            if (c >= 32 && c < 127) {
                char ch = (char)c;
                insert_text(&ch, 1);
            }
        }
    }
}

// ============================================================

static int run_file(int fd) {
    reader r;
    reader_init(&r, fd);
    char buf[LINE_MAX * 2];
    while (reader_line(&r, buf, sizeof(buf)) >= 0)
        execute_line(buf);
    return last_status;
}

int main(int argc, char** argv) {
    if (argc > 2 && !strcmp(argv[1], "-c")) {
        char buf[LINE_MAX * 2];
        int k = 0;
        for (int i = 2; i < argc; i++)                  // sh -c слова... — одной строкой
            k += snprintf(buf + k, sizeof(buf) - (u64)k, i + 1 < argc ? "%s " : "%s", argv[i]);
        execute_line(buf);
        return last_status;
    }
    if (argc > 1) {
        int fd = open(argv[1], O_RDONLY);
        if (fd < 0) {
            err(argv[1], strerror(fd));
            return 127;
        }
        return run_file(fd);
    }
    interactive = isatty(STDIN);
    if (!interactive)
        return run_file(STDIN);

    setfg(STDIN, 0, 0);                 // Ctrl+C/Ctrl+Z на приглашении — мне байтами
    signal(SIGCHLD, on_chld);           // о фоновых заданиях — сразу (getkey вернёт 0)
    for (;;) {
        got_chld = 0;
        jobs_reap(1);
        drain_typeahead();
        prompt();
        int n = edit_line();
        if (n < 0) {
            printf("exit\n");
            break;
        }
        history_add(line);
        char cmd[LINE_MAX];
        strcpy(cmd, line);
        execute_line(cmd);
    }
    return last_status;
}
