// ============================================
// BpOS — простейший командный шелл
// Команды: help, clear, echo, mem, memtest, ls, df, cat, touch, write, rm,
//          uptime, sleep, run, ps, kill, gui, exit, version, reboot, halt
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

#define LINE_MAX 128

static char line[LINE_MAX];
static int line_len = 0;

static const u8 input_attr = VGA_LIGHT_GRAY;    // цвет вводимых символов

static u32 prompt_version = 0;          // vga_version() сразу после вывода "> "

static void prompt(void) {
    vga_print("> ", vga_attr(VGA_LIGHT_CYAN, VGA_BLACK));
    prompt_version = vga_version();
}

static void print_2d(u32 v, u8 attr) {
    vga_put_char((char)('0' + v / 10), attr);
    vga_put_char((char)('0' + v % 10), attr);
}

static void cmd_uptime(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u32 t = pit_ticks();
    u32 secs = t / PIT_FREQ;
    vga_print("up ", attr);
    vga_print_dec(secs / 3600, attr);
    vga_put_char(':', attr);
    print_2d((secs / 60) % 60, attr);
    vga_put_char(':', attr);
    print_2d(secs % 60, attr);
    vga_print(" (", attr);
    vga_print_dec(t, attr);
    vga_print(" ticks @ ", attr);
    vga_print_dec(PIT_FREQ, attr);
    vga_print(" Hz)\n", attr);
}

// sleep N — пауза N секунд (0..3600)
static void cmd_sleep(const char* arg) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u32 n = 0;
    if (!*arg) {
        vga_print("usage: sleep <seconds>\n", attr);
        return;
    }
    for (; *arg; arg++) {
        if (*arg < '0' || *arg > '9' || n > 3600) {
            vga_print("sleep: expected number 0..3600\n", attr);
            return;
        }
        n = n * 10 + (u32)(*arg - '0');
    }
    if (n > 3600) {
        vga_print("sleep: expected number 0..3600\n", attr);
        return;
    }
    pit_sleep_ms(n * 1000);
}

int proc_spawn(const char* name, int argc, char** argv);    // elf.c

// --- процесс переднего плана и ввод консоли ---
// Пока программа запущена без '&', шелл молчит: клавиши копятся в
// input[] и отдаются ей через read(0, ...), Ctrl+C её убивает.

#define INPUT_SIZE 256
#define MAX_ARGS 8

static int fg_pid = 0;
static u8 input[INPUT_SIZE];
static u32 in_head = 0, in_tail = 0;

int shell_is_foreground(int pid) {
    return pid != 0 && pid == fg_pid;
}

// забрать до len байт ввода. Ctrl+D — «конец ввода»: читаем до него,
// а если он первый, съедаем его и возвращаем 0 (EOF)
int console_read(u8* dst, u32 len) {
    u32 n = 0;
    while (n < len && in_tail != in_head) {
        u8 c = input[in_tail % INPUT_SIZE];
        if (c == KEY_CTRL('D')) {
            if (n == 0)
                in_tail++;
            break;
        }
        dst[n++] = c;
        in_tail++;
    }
    return (int)n;
}

int console_input_pending(void) {
    return in_tail != in_head;
}

static void cmd_run(char* args) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 err = vga_attr(VGA_LIGHT_RED, VGA_BLACK);

    // разбить строку на слова; '&' в конце — фоновый запуск
    char* argv[MAX_ARGS + 1];
    int argc = 0, background = 0;
    while (*args) {
        while (*args == ' ')
            *args++ = 0;
        if (!*args)
            break;
        if (argc == MAX_ARGS) {
            vga_print("run: too many arguments (max 8)\n", err);
            return;
        }
        argv[argc++] = args;
        while (*args && *args != ' ')
            args++;
    }
    if (argc > 0 && str_eq(argv[argc - 1], "&")) {
        background = 1;
        argc--;
    }
    if (argc == 0) {
        vga_print("usage: run <program> [args...] [&]\n", attr);
        return;
    }
    argv[argc] = 0;
    const char* name = argv[0];

    int pid = proc_spawn(name, argc, argv);
    if (pid >= 0 && !background) {
        fg_pid = pid;                   // приглашение вернётся, когда процесс завершится
        in_head = in_tail = 0;
    } else if (pid >= 0) {
        vga_print("started pid ", attr);
        vga_print_dec((u32)pid, vga_attr(VGA_YELLOW, VGA_BLACK));
        vga_print(" (", attr);
        vga_print(name, attr);
        vga_print(") in background\n", attr);
    } else if (pid == -1) {
        vga_print("run: no such file: ", err);
        vga_print(name, attr);
        vga_put_char('\n', attr);
    } else if (pid == -2) {
        vga_print("run: not an x86_64 BpOS executable\n", err);
    } else if (pid == -3) {
        vga_print("run: out of memory or bad segment\n", err);
    } else {
        vga_print("run: too many tasks\n", err);
    }
}

static void cmd_kill(const char* arg) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 err = vga_attr(VGA_LIGHT_RED, VGA_BLACK);
    int pid = 0;
    if (!*arg) {
        vga_print("usage: kill <pid>\n", attr);
        return;
    }
    for (; *arg; arg++) {
        if (*arg < '0' || *arg > '9' || pid > 100000) {
            vga_print("kill: bad pid\n", err);
            return;
        }
        pid = pid * 10 + (*arg - '0');
    }
    int r = task_kill(pid);
    if (r == -2)
        vga_print("kill: pid 0 is the kernel\n", err);
    else if (r == -1)
        vga_print("kill: no such process\n", err);
}

static void cmd_help(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 cmd_attr = vga_attr(VGA_YELLOW, VGA_BLACK);
    vga_print("commands:\n", attr);
    vga_print("  help     ", cmd_attr); vga_print("- this list\n", attr);
    vga_print("  clear    ", cmd_attr); vga_print("- clear screen\n", attr);
    vga_print("  echo ... ", cmd_attr); vga_print("- print text\n", attr);
    vga_print("  mem      ", cmd_attr); vga_print("- memory stats\n", attr);
    vga_print("  memtest  ", cmd_attr); vga_print("- allocator self-test\n", attr);
    vga_print("  ls       ", cmd_attr); vga_print("- list files (BFS)\n", attr);
    vga_print("  df       ", cmd_attr); vga_print("- disk usage (BFS)\n", attr);
    vga_print("  cat ...  ", cmd_attr); vga_print("- print file content\n", attr);
    vga_print("  touch .. ", cmd_attr); vga_print("- create empty file\n", attr);
    vga_print("  write .. ", cmd_attr); vga_print("- write text to file\n", attr);
    vga_print("  rm ...   ", cmd_attr); vga_print("- remove file\n", attr);
    vga_print("  uptime   ", cmd_attr); vga_print("- time since boot (PIT)\n", attr);
    vga_print("  sleep N  ", cmd_attr); vga_print("- wait N seconds\n", attr);
    vga_print("  run P .. ", cmd_attr); vga_print("- run program P with args; & = background\n", attr);
    vga_print("  ps       ", cmd_attr); vga_print("- list processes\n", attr);
    vga_print("  kill N   ", cmd_attr); vga_print("- terminate process N\n", attr);
    vga_print("  gui      ", cmd_attr); vga_print("- graphical shell (QEMU/Bochs BGA)\n", attr);
    vga_print("  exit     ", cmd_attr); vga_print("- leave graphical shell\n", attr);
    vga_print("  version  ", cmd_attr); vga_print("- OS version info\n", attr);
    vga_print("  reboot   ", cmd_attr); vga_print("- restart (via 0x64)\n", attr);
    vga_print("  halt     ", cmd_attr); vga_print("- stop CPU (cli+hlt)\n", attr);
}

static void shell_execute(char* cmd) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);

    while (*cmd == ' ')             // пропускаем пробелы в начале
        cmd++;
    if (!*cmd)
        return;

    if (str_eq(cmd, "help")) {
        cmd_help();
    } else if (str_eq(cmd, "clear")) {
        vga_clear(vga_attr(VGA_LIGHT_GRAY, VGA_BLACK));
    } else if (str_eq(cmd, "echo")) {
        vga_print("\n", attr);
    } else if (str_starts(cmd, "echo ")) {
        vga_print(cmd + 5, attr);
        vga_put_char('\n', attr);
    } else if (str_eq(cmd, "mem")) {
        mem_print_stats();
    } else if (str_eq(cmd, "memtest")) {
        mem_self_test();
    } else if (str_eq(cmd, "ls")) {
        fs_list();
    } else if (str_eq(cmd, "df")) {
        fs_df();
    } else if (str_eq(cmd, "cat")) {
        vga_print("usage: cat <file>\n", attr);
    } else if (str_starts(cmd, "cat ")) {
        fs_cat(cmd + 4);
    } else if (str_eq(cmd, "touch")) {
        vga_print("usage: touch <file>\n", attr);
    } else if (str_starts(cmd, "touch ")) {
        fs_touch(cmd + 6);
    } else if (str_eq(cmd, "rm")) {
        vga_print("usage: rm <file>\n", attr);
    } else if (str_starts(cmd, "rm ")) {
        fs_rm(cmd + 3);
    } else if (str_starts(cmd, "write ")) {
        char* args = cmd + 6;
        int i = 0;
        while (args[i] && args[i] != ' ')
            i++;
        if (!args[i]) {
            vga_print("usage: write <file> <text>\n", attr);
        } else {
            args[i] = 0;
            fs_write(args, args + i + 1);
        }
    } else if (str_eq(cmd, "run")) {
        vga_print("usage: run <program> [args...] [&]   (e.g. run CAT.ELF README.TXT)\n", attr);
    } else if (str_starts(cmd, "run ")) {
        cmd_run(cmd + 4);
    } else if (str_eq(cmd, "ps")) {
        task_ps();
    } else if (str_eq(cmd, "kill")) {
        vga_print("usage: kill <pid>\n", attr);
    } else if (str_starts(cmd, "kill ")) {
        cmd_kill(cmd + 5);
    } else if (str_eq(cmd, "gui")) {
        if (gui_active())
            vga_print("already in graphical shell\n", attr);
        else if (gui_start() != 0)
            vga_print("gui: no Bochs/QEMU BGA video (run QEMU with -vga std)\n",
                      vga_attr(VGA_LIGHT_RED, VGA_BLACK));
    } else if (str_eq(cmd, "exit")) {
        if (gui_active())
            gui_request_exit();
        else
            vga_print("exit: not in graphical shell (use halt/reboot)\n", attr);
    } else if (str_eq(cmd, "uptime")) {
        cmd_uptime();
    } else if (str_eq(cmd, "sleep")) {
        cmd_sleep("");
    } else if (str_starts(cmd, "sleep ")) {
        cmd_sleep(cmd + 6);
    } else if (str_eq(cmd, "version")) {
        vga_print("BpOS v2.2 - windows for programs\n", vga_attr(VGA_LIGHT_GREEN, VGA_BLACK));
        vga_print("kernel: x86_64, ring 0/3, preemptive scheduler, int 0x80, ELF, BGA\n", attr);
    } else if (str_eq(cmd, "reboot")) {
        vga_print("rebooting...\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        outb(0x64, 0xFE);           // импульс на контроллере клавиатуры
        for (;;)
            __asm__ volatile("hlt");
    } else if (str_eq(cmd, "halt")) {
        vga_print("system halted\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        __asm__ volatile("cli");
        for (;;)
            __asm__ volatile("hlt");
    } else {
        vga_print("unknown command: ", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        vga_print(cmd, attr);
        vga_put_char('\n', attr);
    }
}

void shell_init(void) {
    line_len = 0;
    prompt();
}

// клавиша от консоли (главный цикл kmain или окно «Терминал» в GUI)
void console_key(u8 c) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    if (fg_pid) {
        if (c == KEY_CTRL('C')) {
            vga_print("^C\n", attr);
            task_kill(fg_pid);          // task_reap уберёт и вернёт приглашение
            return;
        }
        if (in_head - in_tail < INPUT_SIZE)
            input[in_head++ % INPUT_SIZE] = c;
        task_wake_input();
        return;
    }
    if (c == KEY_CTRL('C')) {           // без программы: бросить набранную строку
        vga_print("^C\n", attr);
        line_len = 0;
        prompt();
        return;
    }
    if (c == '\n' || c == '\b' || (c >= 32 && c < 127))
        shell_on_char((char)c);         // стрелки и прочие коды шеллу не нужны
}

// процесс открыл окно: терминал ему больше не нужен — вернуть приглашение
void shell_detach_foreground(int pid) {
    if (!pid || pid != fg_pid)
        return;
    fg_pid = 0;
    in_head = in_tail = 0;
    console_newline_if_needed();
    shell_output_interrupted();
}

void shell_foreground_exited(void) {
    fg_pid = 0;
    in_head = in_tail = 0;
    vga_ansi_reset();                   // программа могла оставить цвет/скрытый курсор
    console_newline_if_needed();
    shell_output_interrupted();         // shell_poll выведет приглашение
}

void shell_on_char(char c) {
    u8 attr = vga_attr(input_attr, VGA_BLACK);

    if (c == '\n') {
        vga_put_char('\n', attr);
        line[line_len] = 0;
        shell_execute(line);
        line_len = 0;
        if (!fg_pid)
            prompt();
    } else if (c == '\b') {
        if (line_len > 0) {
            line_len--;
            vga_backspace();
        }
    } else if (line_len < LINE_MAX - 1) {
        line[line_len++] = c;
        vga_put_char(c, attr);
    }
}

// --- вывод фоновых процессов поверх приглашения ---

static volatile int need_prompt = 0;

void shell_output_interrupted(void) {
    need_prompt = 1;
}

void console_newline_if_needed(void) {
    int r, c;
    vga_cursor(&r, &c);
    if (c == 0)
        return;
    if (line_len == 0 && vga_version() == prompt_version && c == 2) {
        // на строке только пустое приглашение — стираем его, shell_poll вернёт
        vga_backspace();
        vga_backspace();
        return;
    }
    vga_put_char('\n', vga_attr(VGA_LIGHT_GRAY, VGA_BLACK));
}

// когда процесс допечатал строку — вывести приглашение и набранное заново
void shell_poll(void) {
    if (!need_prompt || fg_pid)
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
}
