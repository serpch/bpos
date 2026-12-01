// sh — командный шелл BpOS (программа, а не часть ядра).
//   sh               — интерактивный, если stdin — терминал (консоль или pty)
//   sh ФАЙЛ          — выполнить скрипт построчно (# — комментарий)
//   sh -c "СТРОКА"   — выполнить строку
// Строка: слова, "кавычки", конвейер |, перенаправления < > >>, фон &,
// несколько команд через ;, $? — код последней команды.
// Программа ищется как путь, ИМЯ.ELF или /BIN/ИМЯ.ELF и запускается
// вызовом spawn: 0/1/2 ребёнка — файлы, каналы или терминал шелла.
// Задание без & шелл делает передним планом терминала (setfg): только
// оно читает клавиши, Ctrl+C убивает его, а шелл ждёт (wait). Сам шелл
// просит Ctrl+C себе байтом (setfg с n = 0) — и сбрасывает строку.
// Редактор строки: ←/→, Home/End, Del, Backspace, история ↑/↓, Tab —
// дополнение команд и путей, Ctrl+L — очистить экран. Перерисовка — ANSI,
// её понимает и консоль BpOS, и telnet-клиент.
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

struct job {
    int  used, id;
    int  pids[MAX_STAGES], n;
    int  done[MAX_STAGES];
    char cmd[48];
};
static struct job jobs[MAX_JOBS];
static int next_job = 1;

static void job_add(const int* pids, int n, const char* cmd) {
    for (int i = 0; i < MAX_JOBS; i++) {
        struct job* j = &jobs[i];
        if (j->used)
            continue;
        j->used = 1;
        j->id = next_job++;
        j->n = n;
        for (int k = 0; k < n; k++) {
            j->pids[k] = pids[k];
            j->done[k] = 0;
        }
        int k = 0;
        for (; cmd[k] && k < (int)sizeof(j->cmd) - 1; k++)
            j->cmd[k] = cmd[k];
        j->cmd[k] = 0;
        printf("[%d]", j->id);
        for (k = 0; k < n; k++)
            printf(" %d", pids[k]);
        printf("\n");
        sleep_ms(50);                   // дать заданию напечатать приветствие до приглашения
        return;
    }
    printf("sh: too many background jobs, not tracked\n");
}

// забрать завершившиеся фоновые задания (wait без ожидания) и сообщить
static void jobs_reap(int report) {
    for (int i = 0; i < MAX_JOBS; i++) {
        struct job* j = &jobs[i];
        if (!j->used)
            continue;
        int all = 1, code = 0;
        for (int k = 0; k < j->n; k++) {
            if (!j->done[k]) {
                int st = 0;
                int r = wait(j->pids[k], &st, WNOHANG);
                if (r == EAGAIN_) {
                    all = 0;
                    continue;
                }
                j->done[k] = 1;
                if (r == 0)
                    code = st;
            }
        }
        if (all) {
            if (report)
                printf("[%d] done (code %d)  %s\n", j->id, code, j->cmd);
            j->used = 0;
        }
    }
}

static void cmd_jobs(void) {
    jobs_reap(1);
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used) {
            printf("[%d] running  pid", jobs[i].id);
            for (int k = 0; k < jobs[i].n; k++)
                if (!jobs[i].done[k])
                    printf(" %d", jobs[i].pids[k]);
            printf("  %s\n", jobs[i].cmd);
        }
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
    "cd", "pwd", "exit", "help", "echo", "kill", "sleep", "clear", "jobs", "uptime",
    "date", "beep", "version", "reboot", "halt", "gui", 0,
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
    printf("built-in: %scd pwd exit help echo kill sleep clear jobs uptime date beep\n", hi);
    printf("          version reboot halt gui%s\n", no);
    printf("programs: %sany name from /BIN: ls cat wc grep head tail sort more cp mv rm\n", hi);
    printf("          mkdir rmdir touch ps mem df dmesg ifconfig ping nslookup wget nc\n");
    printf("          httpd telnetd edit snake clock paint life calc play sh%s\n", no);
    printf("syntax:   %scmd args | cmd > FILE  >> FILE  < FILE  &  ;  $?  \"quoted\"%s\n", hi, no);
    printf("keys:     %s<- -> Home End Del, Up/Down history, Tab completion, Ctrl+C, Ctrl+L%s\n", hi, no);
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
    if (argc < 2) {
        printf("usage: kill PID... | %%JOB...\n");
        return;
    }
    for (int i = 1; i < argc; i++) {
        u32 v;
        if (argv[i][0] == '%' && parse_num(argv[i] + 1, &v) == 0) {
            int found = 0;
            for (int k = 0; k < MAX_JOBS; k++)
                if (jobs[k].used && jobs[k].id == (int)v) {
                    for (int p = 0; p < jobs[k].n; p++)
                        if (!jobs[k].done[p])
                            kill(jobs[k].pids[p]);
                    found = 1;
                }
            if (!found)
                err("kill: no such job", argv[i]);
        } else if (parse_num(argv[i], &v) == 0) {
            if (kill((int)v) != 0)
                err("kill: no such process", argv[i]);
        } else {
            err("kill: bad pid", argv[i]);
        }
    }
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
        printf("shell: /BIN/SH.ELF (user mode), terminals: console + pty, poll\n");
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
            int pid = spawn(paths[i], st[i].argv, fds);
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
            kill(pids[i]);
            wait(pids[i], 0, 0);
        }
        return rc;
    }
    if (bg) {
        job_add(pids, n, cmdtext);
        return 0;
    }
    if (interactive)
        setfg(STDIN, pids, n);          // клавиши и Ctrl+C — заданию
    for (int i = 0; i < n; i++) {
        int st_code = 0;
        wait(pids[i], &st_code, 0);
        if (i == n - 1)
            rc = st_code;
    }
    restore_terminal();
    return rc;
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

static int max_len(void) {
    int m = SCREEN - 1 - prompt_w;      // строка помещается в экранную строку
    if (m > LINE_MAX - 1)
        m = LINE_MAX - 1;
    return m < 8 ? 8 : m;
}

static void prompt(void) {
    char cwd[128];
    if (getcwd(cwd, sizeof(cwd)) < 0)
        strcpy(cwd, "?");
    printf("\x1b[1;34m%s\x1b[1;36m> \x1b[0m", cwd);
    prompt_w = (int)strlen(cwd) + 2;
}

// перерисовать строку целиком: в начало, приглашение, текст, стереть хвост, курсор
static void redraw(void) {
    char cwd[128];
    if (getcwd(cwd, sizeof(cwd)) < 0)
        strcpy(cwd, "?");
    char buf[LINE_MAX + 200];
    int k = snprintf(buf, sizeof(buf), "\r\x1b[1;34m%s\x1b[1;36m> \x1b[0m", cwd);
    for (int i = 0; i < len; i++)
        buf[k++] = line[i];
    k += snprintf(buf + k, sizeof(buf) - (u64)k, "\x1b[K");
    if (len > pos)
        k += snprintf(buf + k, sizeof(buf) - (u64)k, "\x1b[%dD", len - pos);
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
    for (int i = len - 1; i >= pos; i--)
        line[i + n] = line[i];
    for (int i = 0; i < n; i++)
        line[pos + i] = s[i];
    len += n;
    pos += n;
    if (pos == len)
        write(STDOUT, s, (u64)n);       // дописали в конец — просто напечатать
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

// прочитать строку с редактированием; -1 — конец ввода (Ctrl+D на пустой строке, обрыв)
static int edit_line(void) {
    len = pos = 0;
    hist_pos = hist_count;
    int eofs = 0;
    for (;;) {
        int c = getkey();
        if (c < 0) {                    // Ctrl+D: на пустой строке — выход; два EOF подряд — обрыв
            if (len == 0 || ++eofs > 1)
                return -1;
            continue;
        }
        eofs = 0;
        switch (c) {
        case KEY_ENTER:
            line[len] = 0;
            printf("\n");
            return len;
        case KEY_BACKSPACE:
        case 127:
            if (pos > 0)
                delete_at(pos - 1);
            break;
        case KEY_DEL:   delete_at(pos); break;
        case KEY_LEFT:  if (pos > 0) { pos--; print("\x1b[D"); } break;
        case KEY_RIGHT: if (pos < len) { pos++; print("\x1b[C"); } break;
        case KEY_HOME:  pos = 0; redraw(); break;
        case KEY_END:   pos = len; redraw(); break;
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

    setfg(STDIN, 0, 0);                 // Ctrl+C на приглашении — мне (сбросить строку)
    for (;;) {
        jobs_reap(1);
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
