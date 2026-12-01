// ============================================
// BpOS — шелл ядра (задача 0), запасной
// При загрузке он запускает /BIN/SH.ELF (shell_start_user) и отдаёт ему
// консоль; сам принимает команды, только когда передний план консоли
// пуст: sh завершился (exit), упал или его нет на диске. Приглашение —
// "kernel /> ". Набрать sh — снова пользовательский шелл.
// Строка: слова, "кавычки", конвейер |, перенаправления < > >>, фон &.
// Команды: встроенные (cd, pwd, ps, kill, gui, ...) или программы —
// путь, ИМЯ.ELF в текущем каталоге, /BIN/ИМЯ.ELF. ls/cat/rm/echo/mkdir
// берутся из /BIN, если там есть, иначе встроенные.
// Конвейер: процессы стадий запускаются сразу, между ними — каналы;
// без & это группа переднего плана консоли (tty_setfg): клавиши идут в
// её ввод, Ctrl+C убивает всю группу (tty.c), приглашение — когда все
// завершились. Редактор строки: ←/→, Home/End, Delete, история ↑/↓,
// Tab — дополнение команд и путей.
// ============================================

#include "types.h"
#include "io.h"
#include "vga.h"
#include "mem.h"
#include "util.h"
#include "fs.h"
#include "pit.h"
#include "gui.h"
#include "task.h"
#include "shell.h"
#include "keys.h"
#include "file.h"
#include "rtc.h"
#include "speaker.h"
#include "klog.h"
#include "net/net.h"
#include "tty.h"

#define LINE_MAX   160
#define HIST_MAX   16
#define MAX_ARGS   8
#define MAX_STAGES 4
#define INPUT_SIZE 256

static const u8 input_attr = VGA_LIGHT_GRAY;
#define ATTR_TEXT vga_attr(VGA_LIGHT_GRAY, VGA_BLACK)
#define ATTR_ERR  vga_attr(VGA_LIGHT_RED, VGA_BLACK)
#define ATTR_HI   vga_attr(VGA_YELLOW, VGA_BLACK)

int proc_spawn(const char* path, int cwd, int argc, char** argv);   // elf.c

// --- состояние ---
static char line[LINE_MAX];
static int line_len = 0, line_pos = 0;          // длина и позиция курсора
static int drawn_len = 0;                       // сколько символов строки на экране
static char history[HIST_MAX][LINE_MAX];
static int hist_count = 0, hist_pos = 0;
static int cwd = FS_ROOT;
static int prompt_len = 0;
static u32 prompt_version = 0;                  // vga_version() сразу после приглашения
static volatile int need_prompt = 0;


// каталог для окна «Файлы»: у программы переднего плана (sh) — её, иначе шелла ядра
int shell_cwd(void) {
    int pid = tty_console_top_pid();
    return pid ? task_cwd_of_pid(pid) : cwd;
}

static void print_err(const char* a, const char* b) {
    vga_print(a, ATTR_ERR);
    if (b) {
        vga_print(": ", ATTR_TEXT);
        vga_print(b, ATTR_TEXT);
    }
    vga_put_char('\n', ATTR_TEXT);
}

static void prompt(void) {
    char path[96];
    vga_print("kernel ", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
    fs_path_of(cwd, path, sizeof(path));
    vga_print(path, vga_attr(VGA_LIGHT_BLUE, VGA_BLACK));
    vga_print("> ", vga_attr(VGA_LIGHT_CYAN, VGA_BLACK));
    prompt_len = (int)str_len(path) + 2 + 7;
    prompt_version = vga_version();
    drawn_len = 0;
}

// --- редактор строки ---

// перерисовать строку: курсор строки — line_pos; начало строки вычисляется
// от текущего положения курсора на экране (сдвиг строк при прокрутке учтён)
static void redraw_from(int from) {
    int r, c;
    vga_cursor(&r, &c);
    int start = r * VGA_COLS + c - line_pos;    // абсолютная позиция начала строки
    int at = start + from;
    vga_goto(at / VGA_COLS, at % VGA_COLS);
    u8 attr = vga_attr(input_attr, VGA_BLACK);
    for (int i = from; i < line_len; i++)
        vga_put_char(line[i], attr);
    for (int i = line_len; i < drawn_len; i++)
        vga_put_char(' ', attr);                // стереть хвост старой строки
    // после печати экран мог прокрутиться — начало считаем от конца
    vga_cursor(&r, &c);
    int end = r * VGA_COLS + c;
    int printed = (line_len > drawn_len ? line_len : drawn_len) - from;
    start = end - printed - from;
    drawn_len = line_len;
    int target = start + line_pos;
    vga_goto(target / VGA_COLS, target % VGA_COLS);
}

// курсор строки (и экрана) — на позицию to; экранный курсор сейчас на line_pos
static void move_cursor(int to) {
    int r, c;
    vga_cursor(&r, &c);
    int target = r * VGA_COLS + c + (to - line_pos);
    line_pos = to;
    vga_goto(target / VGA_COLS, target % VGA_COLS);
}

// заменить строку целиком (история)
static void set_line(const char* s) {
    move_cursor(0);
    line_len = 0;
    while (s[line_len] && line_len < LINE_MAX - 1) {
        line[line_len] = s[line_len];
        line_len++;
    }
    redraw_from(0);                             // line_pos == 0
    move_cursor(line_len);
}

static void insert_char(char ch) {
    if (line_len >= LINE_MAX - 1)
        return;
    if (line_pos == line_len) {                 // быстрый путь — в конец
        line[line_len++] = ch;
        line_pos++;
        drawn_len = line_len;
        vga_put_char(ch, vga_attr(input_attr, VGA_BLACK));
        return;
    }
    for (int i = line_len; i > line_pos; i--)
        line[i] = line[i - 1];
    line[line_pos] = ch;
    line_len++;
    int from = line_pos;
    line_pos++;
    // курсор на экране всё ещё на from — redraw_from считает от line_pos
    line_pos--;
    redraw_from(from);
    move_cursor(from + 1);
}

static void delete_at(int pos) {
    if (pos < 0 || pos >= line_len)
        return;
    for (int i = pos; i < line_len - 1; i++)
        line[i] = line[i + 1];
    line_len--;
    move_cursor(pos);
    redraw_from(pos);
}

static void history_add(const char* s) {
    if (!s[0])
        return;
    if (hist_count && str_eq(history[(hist_count - 1) % HIST_MAX], s))
        return;
    char* d = history[hist_count % HIST_MAX];
    int i = 0;
    for (; s[i] && i < LINE_MAX - 1; i++)
        d[i] = s[i];
    d[i] = 0;
    hist_count++;
}

// --- разбор строки ---

enum { T_WORD, T_PIPE, T_IN, T_OUT, T_APPEND, T_BG };

struct stage {
    char* argv[MAX_ARGS + 1];
    int argc;
    char* in;                                   // < файл
    char* out;                                  // > или >> файл
    int append;
};

static char words[LINE_MAX * 2];                // слова без кавычек, через \0

// разбить строку на стадии; 0 — успех, <0 — синтаксическая ошибка (уже напечатана)
static int parse(const char* s, struct stage* st, int* nst, int* bg) {
    int n = 0, wpos = 0;
    *bg = 0;
    for (int i = 0; i < MAX_STAGES; i++) {
        st[i].argc = 0;
        st[i].in = st[i].out = 0;
        st[i].append = 0;
    }
    char** pending = 0;                         // куда положить следующее слово (< или >)
    while (*s) {
        while (*s == ' ')
            s++;
        if (!*s)
            break;
        if (*bg) {
            print_err("syntax error", "'&' must be last");
            return -1;
        }
        if (*s == '|' || *s == '<' || *s == '>' || *s == '&') {
            if (pending) {
                print_err("syntax error", "file name expected");
                return -1;
            }
            if (*s == '|') {
                if (st[n].argc == 0 || n + 1 >= MAX_STAGES) {
                    print_err("syntax error", n + 1 >= MAX_STAGES ? "too many | (max 4 stages)" : "empty command");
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
        // слово (с кавычками "...")
        char* w = &words[wpos];
        while (*s && *s != ' ' && *s != '|' && *s != '<' && *s != '>' && *s != '&') {
            if (*s == '"') {
                s++;
                while (*s && *s != '"' && wpos < (int)sizeof(words) - 2)
                    words[wpos++] = *s++;
                if (*s == '"')
                    s++;
            } else if (wpos < (int)sizeof(words) - 2) {
                words[wpos++] = *s++;
            } else {
                s++;
            }
        }
        words[wpos++] = 0;
        if (pending) {
            *pending = w;
            pending = 0;
        } else if (st[n].argc < MAX_ARGS) {
            st[n].argv[st[n].argc++] = w;
        } else {
            print_err("too many arguments", "max 8");
            return -1;
        }
    }
    if (pending) {
        print_err("syntax error", "file name expected");
        return -1;
    }
    if (st[n].argc == 0) {
        if (n > 0)
            print_err("syntax error", "empty command after |");
        return n > 0 ? -1 : 1;                  // 1 — пустая строка
    }
    for (int i = 0; i <= n; i++) {
        st[i].argv[st[i].argc] = 0;
        if ((st[i].in && i > 0) || (st[i].out && i < n)) {
            print_err("syntax error", "< only on the first command, > only on the last");
            return -1;
        }
    }
    *nst = n + 1;
    return 0;
}

// --- поиск программ ---

static char upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static int is_file(const char* path) {
    u32 size;
    int isdir;
    return fs_stat(path, cwd, &size, &isdir) == 0 && !isdir;
}

// путь к ELF для команды name (в out); 0 — найдено
static int find_program(const char* name, char* out, int max) {
    int len = (int)str_len(name);
    if (len + 10 >= max)
        return -1;
    int has_slash = 0;
    for (int i = 0; name[i]; i++)
        if (name[i] == '/')
            has_slash = 1;
    // как есть и с .ELF
    for (int i = 0; i <= len; i++)
        out[i] = name[i];
    if (is_file(out))
        return 0;
    const char* ext = ".ELF";
    for (int i = 0; i < 5; i++)
        out[len + i] = ext[i];
    if (is_file(out))
        return 0;
    if (has_slash)
        return -1;
    // /BIN/NAME.ELF
    const char* bin = "/BIN/";
    int p = 0;
    for (; bin[p]; p++)
        out[p] = bin[p];
    for (int i = 0; i < len; i++)
        out[p++] = upper(name[i]);
    for (int i = 0; i < 5; i++)
        out[p + i] = ext[i];
    return is_file(out) ? 0 : -1;
}

// --- встроенные команды ---

static void print_2d(u32 v) {
    vga_put_char((char)('0' + v / 10), ATTR_TEXT);
    vga_put_char((char)('0' + v % 10), ATTR_TEXT);
}

static int parse_uint(const char* s, u32 max, u32* out) {
    u32 n = 0;
    if (!*s)
        return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || n > max)
            return -1;
        n = n * 10 + (u32)(*s - '0');
    }
    if (n > max)
        return -1;
    *out = n;
    return 0;
}

static void print_ip(const char* label, u32 ip) {
    char s[16];
    ip_format(ip, s);
    vga_print(label, ATTR_TEXT);
    vga_print(s, ATTR_HI);
}

static void cmd_ifconfig(void) {
    u8 a = ATTR_TEXT;
    if (!netcfg.up) {
        vga_print("no network card (QEMU: -nic user,model=e1000)\n", a);
        return;
    }
    const char* hx = "0123456789abcdef";
    vga_print("eth0  e1000  ", ATTR_HI);
    vga_print(netcfg.configured ? "UP (DHCP)" : "waiting for DHCP", a);
    vga_print("\n      MAC ", a);
    for (int i = 0; i < 6; i++) {
        vga_put_char(hx[netcfg.mac[i] >> 4], ATTR_HI);
        vga_put_char(hx[netcfg.mac[i] & 15], ATTR_HI);
        if (i < 5)
            vga_put_char(':', ATTR_HI);
    }
    vga_put_char('\n', a);
    print_ip("      inet ", netcfg.ip);
    print_ip("  mask ", netcfg.mask);
    print_ip("\n      gateway ", netcfg.gw);
    print_ip("  dns ", netcfg.dns);
    vga_print("\n      rx ", a);
    vga_print_dec(netcfg.rx_packets, a);
    vga_print(" packets (", a);
    vga_print_dec(netcfg.rx_bytes, a);
    vga_print(" bytes), tx ", a);
    vga_print_dec(netcfg.tx_packets, a);
    vga_print(" packets (", a);
    vga_print_dec(netcfg.tx_bytes, a);
    vga_print(" bytes)\n", a);
}

static void cmd_help(void) {
    u8 a = ATTR_TEXT, h = ATTR_HI;
    vga_print("this is the kernel (fallback) shell; the user shell is ", a);
    vga_print("sh", h);
    vga_print(" (/BIN/SH.ELF)\n", a);
    vga_print("built-in: ", a);
    vga_print("cd pwd ls cat echo touch write rm mkdir rmdir df fsck mem memtest\n", h);
    vga_print("          ps kill run uptime sleep date beep dmesg ifconfig dhcp clear gui exit\n", h);
    vga_print("          version reboot halt crashtest(df|pf - halts!)\n", h);
    vga_print("programs: ", a);
    vga_print("any name from /BIN (ls -l, cat, wc, grep, head, tail, sort, more,\n", h);
    vga_print("          cp, mv, rm, mkdir, echo, play, ping, nslookup, wget, nc,\n", h);
    vga_print("          httpd, telnetd, sh,\n", h);
    vga_print("          edit, snake, clock, paint, life, calc)\n", h);
    vga_print("syntax:   ", a);
    vga_print("cmd args | cmd > FILE  >> FILE  < FILE  &   \"quoted words\"\n", h);
    vga_print("keys:     ", a);
    vga_print("<- -> Home End Del, Up/Down history, Tab completion, Ctrl+C\n", h);
    vga_print("see also: cat /DOCS/GUIDE.TXT\n", a);
}

static void cmd_kill(int argc, char** argv) {
    for (int i = 1; i < argc; i++) {
        u32 pid;
        if (parse_uint(argv[i], 100000, &pid) != 0) {
            print_err("kill: bad pid", argv[i]);
            continue;
        }
        int r = task_kill((int)pid);
        if (r == -2)
            print_err("kill: pid 0 is the kernel", 0);
        else if (r == -1)
            print_err("kill: no such process", argv[i]);
    }
    if (argc < 2)
        vga_print("usage: kill <pid>...\n", ATTR_TEXT);
}

static void cmd_cd(int argc, char** argv) {
    const char* p = argc > 1 ? argv[1] : "/";
    int d = fs_resolve(p, cwd);
    if (d < 0 && d != FS_ROOT) {
        print_err("cd", fs_strerror(d));
        return;
    }
    if (!fs_is_dir(d)) {
        print_err("cd", fs_strerror(FS_E_NOTDIR));
        return;
    }
    cwd = d;
}

// встроенная команда; 1 — выполнена, 0 — такой нет
static int run_builtin(int argc, char** argv) {
    const char* c = argv[0];
    u8 a = ATTR_TEXT;
    if (str_eq(c, "help")) {
        cmd_help();
    } else if (str_eq(c, "clear")) {
        vga_clear(a);
    } else if (str_eq(c, "echo")) {
        for (int i = 1; i < argc; i++) {
            vga_print(argv[i], a);
            if (i + 1 < argc)
                vga_put_char(' ', a);
        }
        vga_put_char('\n', a);
    } else if (str_eq(c, "cd")) {
        cmd_cd(argc, argv);
    } else if (str_eq(c, "pwd")) {
        char path[96];
        fs_path_of(cwd, path, sizeof(path));
        vga_print(path, a);
        vga_put_char('\n', a);
    } else if (str_eq(c, "ls")) {
        fs_list(argc > 1 ? argv[1] : ".", cwd);
    } else if (str_eq(c, "cat")) {
        for (int i = 1; i < argc; i++)
            fs_cat(argv[i], cwd);
    } else if (str_eq(c, "touch")) {
        for (int i = 1; i < argc; i++)
            fs_touch(argv[i], cwd);
    } else if (str_eq(c, "rm")) {
        for (int i = 1; i < argc; i++)
            fs_rm(argv[i], cwd);
    } else if (str_eq(c, "mkdir")) {
        for (int i = 1; i < argc; i++)
            fs_mkdir_cmd(argv[i], cwd);
    } else if (str_eq(c, "rmdir")) {
        for (int i = 1; i < argc; i++)
            fs_rmdir_cmd(argv[i], cwd);
    } else if (str_eq(c, "write")) {
        if (argc < 3) {
            vga_print("usage: write <file> <text...>\n", a);
        } else {
            char text[LINE_MAX];
            int p = 0;
            for (int i = 2; i < argc; i++) {
                for (int k = 0; argv[i][k] && p < LINE_MAX - 2; k++)
                    text[p++] = argv[i][k];
                if (i + 1 < argc && p < LINE_MAX - 2)
                    text[p++] = ' ';
            }
            text[p] = 0;
            fs_write(argv[1], cwd, text);
        }
    } else if (str_eq(c, "df")) {
        fs_df();
    } else if (str_eq(c, "fsck")) {
        fs_check_cmd(argc > 1 && str_eq(argv[1], "-f"));
    } else if (str_eq(c, "mem")) {
        mem_print_stats();
    } else if (str_eq(c, "memtest")) {
        mem_self_test();
    } else if (str_eq(c, "ps")) {
        task_ps();
    } else if (str_eq(c, "kill")) {
        cmd_kill(argc, argv);
    } else if (str_eq(c, "gui")) {
        if (gui_active())
            vga_print("already in graphical shell\n", a);
        else if (gui_start() != 0)
            print_err("gui: no Bochs/QEMU BGA video (run QEMU with -vga std)", 0);
    } else if (str_eq(c, "exit")) {
        if (gui_active())
            gui_request_exit();
        else
            vga_print("exit: not in graphical shell (use halt/reboot)\n", a);
    } else if (str_eq(c, "uptime")) {
        u32 t = pit_ticks(), s = t / PIT_FREQ;
        vga_print("up ", a);
        vga_print_dec(s / 3600, a);
        vga_put_char(':', a);
        print_2d(s / 60 % 60);
        vga_put_char(':', a);
        print_2d(s % 60);
        vga_print(" (", a);
        vga_print_dec(t, a);
        vga_print(" ticks @ 100 Hz), booted ", a);
        char boot[20];
        format_time(time_boot(), boot);
        vga_print(boot, a);
        vga_print(" UTC\n", a);
    } else if (str_eq(c, "sleep")) {
        u32 n;
        if (argc < 2 || parse_uint(argv[1], 3600, &n) != 0)
            vga_print("usage: sleep <seconds 0..3600>\n", a);
        else
            pit_sleep_ms(n * 1000);
    } else if (str_eq(c, "date")) {
        char t[20];
        format_time(time_now(), t);
        vga_print(t, a);
        vga_print(" UTC\n", a);
    } else if (str_eq(c, "beep")) {
        u32 freq = 880, ms = 150;
        if (argc > 1 && parse_uint(argv[1], 20000, &freq) != 0)
            freq = 880;
        if (argc > 2 && parse_uint(argv[2], 5000, &ms) != 0)
            ms = 150;
        speaker_tone(freq, ms);
    } else if (str_eq(c, "ifconfig")) {
        cmd_ifconfig();
    } else if (str_eq(c, "dhcp")) {
        if (!netcfg.up)
            vga_print("no network card\n", a);
        else {
            dhcp_start();
            vga_print("dhcp: requesting address (see ifconfig / dmesg)\n", a);
        }
    } else if (str_eq(c, "dmesg")) {
        klog_dump();
    } else if (str_eq(c, "crashtest")) {
        // намеренный сбой ядра — проверить красный экран и журнал
        if (argc > 1 && str_eq(argv[1], "df")) {
            klog("crashtest: double fault (rsp -> unmapped)");
            // стек на неотображённый адрес: #PF не сможет положить кадр -> #DF -> IST1
            __asm__ volatile("mov $0x7FFF00000000, %%rsp\n push %%rax" ::: "memory");
        } else if (argc > 1 && str_eq(argv[1], "pf")) {
            klog("crashtest: kernel page fault");
            *(volatile u64*)0x7FFF00000000ull = 1;
        } else {
            vga_print("usage: crashtest df|pf   (DANGER: halts the system)\n", a);
        }
    } else if (str_eq(c, "version")) {
        vga_print(BPOS_VERSION "\n",vga_attr(VGA_LIGHT_GREEN, VGA_BLACK));
        vga_print("kernel: x86_64, ring 0/3, scheduler, int 0x80, ELF, pipes, BFS4, BGA,\n", a);
        vga_print("        RTC, PC speaker, COM1 log, IST for #DF,\n", a);
        vga_print("        e1000 (IRQ), ARP, IPv4, ICMP, UDP, DHCP, DNS, loopback,\n", a);
        vga_print("        TCP client + server (listen/accept), spawn/wait/kill,\n", a);
        vga_print("        tty/pty, poll, signals (handlers, stop/cont, SIGCHLD),\n", a);
        vga_print("        E820, demand paging, fork (copy-on-write), exec, mmap\n", a);
    } else if (str_eq(c, "reboot")) {
        vga_print("rebooting...\n", ATTR_ERR);
        fs_sync();
        outb(0x64, 0xFE);                       // импульс на контроллере клавиатуры
        for (;;)
            __asm__ volatile("hlt");
    } else if (str_eq(c, "halt")) {
        fs_sync();
        vga_print("system halted\n", ATTR_ERR);
        __asm__ volatile("cli");
        for (;;)
            __asm__ volatile("hlt");
    } else {
        return 0;
    }
    return 1;
}

// команды, которые есть и программами в /BIN: программа приоритетнее
static int prefer_program(const char* c) {
    return str_eq(c, "ls") || str_eq(c, "cat") || str_eq(c, "rm") ||
           str_eq(c, "echo") || str_eq(c, "mkdir");
}

static const char* const builtin_names[] = {
    "cd", "pwd", "ls", "cat", "echo", "touch", "write", "rm", "mkdir", "rmdir", "df", "fsck",
    "mem", "memtest", "ps", "kill", "run", "uptime", "sleep", "clear", "gui", "exit",
    "version", "reboot", "halt", "help", "date", "beep", "dmesg", "crashtest",
    "ifconfig", "dhcp", 0,
};

// --- запуск конвейера ---

static void spawn_error(const char* name, int rc) {
    if (rc == -2)
        print_err("not an x86_64 BpOS executable", name);
    else if (rc == -3)
        print_err("out of memory", name);
    else if (rc == -4)
        print_err("too many processes", name);
    else
        print_err("cannot start", name);
}

static void run_pipeline(struct stage* st, int n, int bg) {
    char paths[MAX_STAGES][96];
    for (int i = 0; i < n; i++)
        if (find_program(st[i].argv[0], paths[i], sizeof(paths[i])) != 0) {
            vga_print(st[i].argv[0], ATTR_ERR);
            vga_print(": command not found\n", ATTR_TEXT);
            return;
        }

    // перенаправления: открыть файлы до запуска (ошибка — ничего не запускаем)
    void* in_obj = 0;
    void* out_obj = 0;
    int err = 0;
    if (st[0].in) {
        in_obj = file_obj_open(st[0].in, cwd, O_RDONLY, &err);
        if (!in_obj) {
            print_err(st[0].in, fs_strerror(err));
            return;
        }
    }
    if (st[n - 1].out) {
        int fl = O_WRONLY | O_CREAT | (st[n - 1].append ? O_APPEND : O_TRUNC);
        out_obj = file_obj_open(st[n - 1].out, cwd, fl, &err);
        if (!out_obj) {
            print_err(st[n - 1].out, fs_strerror(err));
            if (in_obj) {                       // ссылка ещё ничья: отдать через временный fd
                fd_install(0, MAX_FD - 1, FD_FILE, in_obj);
                fd_close(0, MAX_FD - 1);
            }
            return;
        }
    }

    // запустить стадии (ядро не вытесняет задачу 0: до первого hlt никто не стартует)
    int pids[MAX_STAGES], slots[MAX_STAGES];
    for (int i = 0; i < n; i++) {
        pids[i] = proc_spawn(paths[i], cwd, st[i].argc, st[i].argv);
        if (pids[i] < 0) {
            spawn_error(st[i].argv[0], pids[i]);
            for (int k = 0; k < i; k++)
                task_kill(pids[k]);
            if (in_obj) { fd_install(0, MAX_FD - 1, FD_FILE, in_obj); fd_close(0, MAX_FD - 1); }
            if (out_obj) { fd_install(0, MAX_FD - 1, FD_FILE, out_obj); fd_close(0, MAX_FD - 1); }
            return;
        }
        slots[i] = task_slot_of_pid(pids[i]);
    }
    if (in_obj)
        fd_install(slots[0], 0, FD_FILE, in_obj);
    if (out_obj)
        fd_install(slots[n - 1], 1, FD_FILE, out_obj);
    for (int i = 0; i + 1 < n; i++) {           // каналы между стадиями
        void *rd, *wr;
        if (pipe_create(&rd, &wr) != 0) {
            print_err("out of memory for pipe", 0);
            for (int k = 0; k < n; k++)
                task_kill(pids[k]);
            return;
        }
        fd_install(slots[i], 1, FD_PIPE_W, wr);
        fd_install(slots[i + 1], 0, FD_PIPE_R, rd);
    }

    if (bg) {
        vga_print("started in background: pid", ATTR_TEXT);
        for (int i = 0; i < n; i++) {
            vga_put_char(' ', ATTR_TEXT);
            vga_print_dec((u32)pids[i], ATTR_HI);
        }
        vga_put_char('\n', ATTR_TEXT);
        return;
    }
    tty_setfg(tty_console(), 0, 0, pids, n);      // группа переднего плана консоли
}

static void execute(char* s) {
    struct stage st[MAX_STAGES];
    int n = 0, bg = 0;
    if (parse(s, st, &n, &bg) != 0)
        return;
    // `run PROG args` — то же, что PROG args (обязательно программа)
    if (n == 1 && str_eq(st[0].argv[0], "run")) {
        if (st[0].argc < 2) {
            vga_print("usage: run <program> [args...] [&]\n", ATTR_TEXT);
            return;
        }
        for (int i = 0; i < st[0].argc; i++)
            st[0].argv[i] = st[0].argv[i + 1];
        st[0].argc--;
        run_pipeline(st, 1, bg);
        return;
    }
    int simple = (n == 1 && !st[0].in && !st[0].out && !bg);
    if (simple) {
        char tmp[96];
        if (!(prefer_program(st[0].argv[0]) && find_program(st[0].argv[0], tmp, sizeof(tmp)) == 0))
            if (run_builtin(st[0].argc, st[0].argv))
                return;
    }
    run_pipeline(st, n, bg);
}

// --- автодополнение ---

static int ci_prefix(const char* name, const char* pre, int len) {
    for (int i = 0; i < len; i++) {
        char a = name[i], b = pre[i];
        if (!a)
            return 0;
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b)
            return 0;
    }
    return 1;
}

#define MAX_MATCH 40
static char matches[MAX_MATCH][34];
static int nmatch;

static void add_match(const char* s, int is_dir) {
    if (nmatch >= MAX_MATCH)
        return;
    for (int i = 0; i < nmatch; i++)
        if (str_eq(matches[i], s))
            return;
    int k = 0;
    for (; s[k] && k < 31; k++)
        matches[nmatch][k] = s[k];
    if (is_dir)
        matches[nmatch][k++] = '/';
    matches[nmatch][k] = 0;
    nmatch++;
}

static void complete(void) {
    if (line_pos != line_len)
        return;
    int ws = line_len;
    while (ws > 0 && line[ws - 1] != ' ' && line[ws - 1] != '|' && line[ws - 1] != '<' && line[ws - 1] != '>')
        ws--;
    int first = 1;                              // первое слово стадии — команда
    for (int i = ws - 1; i >= 0; i--) {
        if (line[i] == '|')
            break;
        if (line[i] != ' ') {
            first = 0;
            break;
        }
    }
    char word[LINE_MAX];
    int wl = line_len - ws;
    for (int i = 0; i < wl; i++)
        word[i] = line[ws + i];
    word[wl] = 0;

    // разделить на каталог и префикс имени
    int slash = -1;
    for (int i = 0; i < wl; i++)
        if (word[i] == '/')
            slash = i;
    const char* pre = word + slash + 1;
    int pl = wl - slash - 1;
    nmatch = 0;

    if (first && slash < 0) {                   // команды: встроенные и /BIN
        for (int i = 0; builtin_names[i]; i++)
            if (ci_prefix(builtin_names[i], pre, pl))
                add_match(builtin_names[i], 0);
        int bin = fs_resolve("/BIN", FS_ROOT);
        struct fs_dirent de;
        int it = 0;
        while (bin >= 0 && fs_dir_next(bin, &it, &de)) {
            int n = (int)str_len(de.name);
            if (n > 4 && str_eq(de.name + n - 4, ".ELF") && ci_prefix(de.name, pre, pl)) {
                char lower_name[32];
                for (int k = 0; k < n - 4; k++)
                    lower_name[k] = (de.name[k] >= 'A' && de.name[k] <= 'Z') ? (char)(de.name[k] + 32) : de.name[k];
                lower_name[n - 4] = 0;
                add_match(lower_name, 0);
            }
        }
    } else {                                    // пути
        char dirpath[LINE_MAX];
        if (slash < 0) {
            dirpath[0] = '.';
            dirpath[1] = 0;
        } else if (slash == 0) {
            dirpath[0] = '/';
            dirpath[1] = 0;
        } else {
            for (int i = 0; i < slash; i++)
                dirpath[i] = word[i];
            dirpath[slash] = 0;
        }
        int d = fs_resolve(dirpath, cwd);
        if ((d >= 0 || d == FS_ROOT) && fs_is_dir(d)) {
            struct fs_dirent de;
            int it = 0;
            while (fs_dir_next(d, &it, &de))
                if (ci_prefix(de.name, pre, pl))
                    add_match(de.name, (int)de.is_dir);
        }
    }
    if (nmatch == 0)
        return;

    // общий префикс совпадений (без учёта регистра)
    int common = (int)str_len(matches[0]);
    for (int i = 1; i < nmatch; i++) {
        int k = 0;
        while (k < common && matches[i][k] && ci_prefix(matches[i] + k, matches[0] + k, 1))
            k++;
        common = k;
    }
    if (common > pl || nmatch == 1) {
        // заменить префикс на совпадение (регистр — как в ФС) и перерисовать
        int from = ws + slash + 1;
        move_cursor(from);
        line_len = from;
        for (int i = 0; i < common && line_len < LINE_MAX - 2; i++)
            line[line_len++] = matches[0][i];
        if (nmatch == 1 && matches[0][common - 1] != '/' && line_len < LINE_MAX - 2)
            line[line_len++] = ' ';
        redraw_from(from);                      // line_pos == from
        move_cursor(line_len);
        return;
    }
    // несколько вариантов — показать
    vga_put_char('\n', ATTR_TEXT);
    for (int i = 0; i < nmatch; i++) {
        vga_print(matches[i], ATTR_HI);
        vga_print("  ", ATTR_TEXT);
    }
    vga_put_char('\n', ATTR_TEXT);
    prompt();
    u8 attr = vga_attr(input_attr, VGA_BLACK);
    for (int i = 0; i < line_len; i++)
        vga_put_char(line[i], attr);
    drawn_len = line_pos = line_len;
}

// --- ввод ---

void shell_init(void) {
    line_len = line_pos = 0;
    prompt();
}

static void submit(void) {
    move_cursor(line_len);
    vga_put_char('\n', vga_attr(input_attr, VGA_BLACK));
    line[line_len] = 0;
    history_add(line);
    hist_pos = hist_count;
    char cmd[LINE_MAX];
    for (int i = 0; i <= line_len; i++)
        cmd[i] = line[i];
    line_len = line_pos = drawn_len = 0;
    execute(cmd);
    if (!tty_busy(tty_console()))
        prompt();
}

void shell_on_char(char c) {
    if (c == '\n')
        submit();
    else if (c == '\b') {
        if (line_pos > 0)
            delete_at(line_pos - 1);
    } else if (c >= 32 && c < 127) {
        insert_char(c);
    }
}

static void shell_key(u8 k) {
    switch (k) {
    case KEY_LEFT:  if (line_pos > 0) move_cursor(line_pos - 1); break;
    case KEY_RIGHT: if (line_pos < line_len) move_cursor(line_pos + 1); break;
    case KEY_HOME:  move_cursor(0); break;
    case KEY_END:   move_cursor(line_len); break;
    case KEY_DEL:   delete_at(line_pos); break;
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
    default:
        if (k == '\n' || k == '\b' || (k >= 32 && k < 127))
            shell_on_char((char)k);
    }
}

// /BIN/SH.ELF на переднем плане консоли (при загрузке); 0 — запущен
int shell_start_user(void) {
    char* argv[2] = { "sh", 0 };
    char path[96];
    if (find_program("sh", path, sizeof(path)) != 0)
        return -1;
    int pid = proc_spawn(path, cwd, 1, argv);
    if (pid < 0)
        return pid;
    tty_setfg(tty_console(), 0, 0, &pid, 1);
    return 0;
}

// --- ввод консоли ---

// клавиша от консоли (главный цикл kmain или окно «Терминал» в GUI):
// есть передний план — терминалу (tty.c: его ввод, Ctrl+C), иначе — шеллу ядра
void console_key(u8 c) {
    if (tty_busy(tty_console())) {
        tty_input(tty_console(), c);
        return;
    }
    if (c == KEY_CTRL('C')) {                   // без программы: бросить набранную строку
        move_cursor(line_len);
        vga_print("^C\n", ATTR_TEXT);
        line_len = line_pos = drawn_len = 0;
        hist_pos = hist_count;
        prompt();
        return;
    }
    shell_key(c);
}

// передний план консоли опустел: шелл ядра снова принимает команды
void shell_console_released(void) {
    vga_ansi_reset();                           // программа могла оставить цвет/скрытый курсор
    console_newline_if_needed();
    shell_output_interrupted();                 // shell_poll выведет приглашение
}

// процесс открыл окно: терминал ему больше не нужен
void shell_detach_foreground(int pid) {
    tty_detach(pid);
}

// --- вывод фоновых процессов поверх приглашения ---

void shell_output_interrupted(void) {
    need_prompt = 1;
}

void console_newline_if_needed(void) {
    int r, c;
    vga_cursor(&r, &c);
    if (c == 0)
        return;
    if (line_len == 0 && vga_version() == prompt_version && c == prompt_len) {
        // на строке только пустое приглашение — стираем его, shell_poll вернёт
        for (int i = 0; i < prompt_len; i++)
            vga_backspace();
        return;
    }
    vga_put_char('\n', ATTR_TEXT);
}

static volatile int gui_toggle = 0;

// sysctl(GUI) из процесса: переключить рабочий стол в цикле задачи 0
void shell_request_gui(void) {
    gui_toggle = 1;
}

// когда процесс допечатал строку — вывести приглашение и набранное заново
void shell_poll(void) {
    if (gui_toggle) {
        gui_toggle = 0;
        if (gui_active())
            gui_request_exit();
        else if (gui_start() != 0)
            klog("gui: no Bochs/QEMU BGA video (run QEMU with -vga std)");
    }
    if (!need_prompt || tty_busy(tty_console()))
        return;
    int r, c;
    vga_cursor(&r, &c);
    if (c != 0)
        return;
    need_prompt = 0;
    u8 attr = vga_attr(input_attr, VGA_BLACK);
    prompt();
    for (int i = 0; i < line_len; i++)
        vga_put_char(line[i], attr);
    drawn_len = line_len;
    int want = line_pos;                        // экранный курсор сейчас в конце строки
    line_pos = line_len;
    move_cursor(want);
}
