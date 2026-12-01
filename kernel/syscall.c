// ============================================
// BpOS — системные вызовы (int 0x80)
// rax — номер, rdi/rsi/rdx — аргументы, результат — в rax (<0 — ошибка).
//   0 exit(code)              1 write(fd, buf, len)     2 yield()
//   3 sleep(ms)               4 getpid()                5 uptime() -> тики (100 Гц)
//   6 read(fd, buf, len)      7 open(path, flags)       8 close(fd)
//   9 unlink(path)           10 readdir(path, iter, dirent*)   11 sbrk(incr)
//  12 win_create(w, h, title) 13 win_present(id)       14 win_event(ev*, flags)
//  15 win_destroy(id)        16 pipe(fds[2])           17 dup2(old, new)
//  18 chdir(path)            19 getcwd(buf, len)       20 mkdir(path)
//  21 rmdir(path)            22 rename(old, new)       23 stat(path, st*)
//  24 isatty(fd) -> 1, если fd — консоль
//  25 time() -> секунды Unix (RTC)  26 beep(freq, ms)   27 klog(buf, len)
// Пути — относительно текущего каталога процесса (task_cwd).
// read/write на канале при пустом/полном буфере усыпляют процесс.
// read(0 | READ_NONBLOCK, ...) не ждёт: 0, если клавиш нет.
// Выполняются с IF=0 на стеке ядра задачи. Все указатели проверяются
// по таблицам страниц процесса (user_ptr_ok): ядро и чужая память
// недоступны.
// ============================================

#include "frame.h"
#include "task.h"
#include "vmm.h"
#include "vga.h"
#include "pit.h"
#include "shell.h"
#include "file.h"
#include "fs.h"
#include "appwin.h"
#include "rtc.h"
#include "speaker.h"
#include "klog.h"

enum {
    SYS_EXIT = 0, SYS_WRITE, SYS_YIELD, SYS_SLEEP, SYS_GETPID, SYS_UPTIME,
    SYS_READ, SYS_OPEN, SYS_CLOSE, SYS_UNLINK, SYS_READDIR, SYS_SBRK,
    SYS_WIN_CREATE, SYS_WIN_PRESENT, SYS_WIN_EVENT, SYS_WIN_DESTROY,
    SYS_PIPE, SYS_DUP2, SYS_CHDIR, SYS_GETCWD, SYS_MKDIR, SYS_RMDIR, SYS_RENAME, SYS_STAT,
    SYS_ISATTY, SYS_TIME, SYS_BEEP, SYS_KLOG,
};

#define IO_MAX        (64 * 1024)       // за один read/write
#define READ_NONBLOCK 0x100
#define PATH_MAX      128

static u32 last_write_version = 0;

static u64 current_cr3(void) {
    u64 cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return cr3;
}

static int user_ok(u64 ptr, u64 len) {
    return len == 0 || user_ptr_ok(current_cr3(), ptr, len);
}

// скопировать строку из памяти процесса (с проверкой каждого байта)
static int copy_user_str(char* dst, u64 src, int max) {
    for (int i = 0; i < max; i++) {
        if (!user_ok(src + i, 1))
            return -1;
        dst[i] = *(const char*)(uptr)(src + i);
        if (!dst[i])
            return i;
    }
    return -1;                          // слишком длинная
}

static long console_write(const char* s, u64 len) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    // кто-то другой (шелл, другой процесс) писал после нас и оставил
    // недописанную строку — начинаем со своей строки
    if (vga_version() != last_write_version)
        console_newline_if_needed();
    for (u64 i = 0; i < len; i++)
        vga_put_char(s[i], attr);
    last_write_version = vga_version();
    shell_output_interrupted();
    return (long)len;
}

u64 syscall_dispatch(struct frame* f) {
    int slot = task_current_slot();
    long r = -1;
    switch (f->rax) {
    case SYS_EXIT:
        return task_exit(f, (int)f->rdi);

    case SYS_WRITE: {
        int fd = (int)f->rdi;
        u64 buf = f->rsi, len = f->rdx;
        if (len > IO_MAX || !user_ok(buf, len))
            break;
        if (fd_type(slot, fd) == FD_CON_OUT) {
            r = console_write((const char*)(uptr)buf, len);
            break;
        }
        r = fd_write(slot, fd, (const u8*)(uptr)buf, len);
        if (r == FD_WOULD_BLOCK)
            return task_wait_input(f);  // канал полон: уснуть и повторить
        break;
    }

    case SYS_READ: {
        int fd = (int)(f->rdi & 0xFF);
        u64 buf = f->rsi, len = f->rdx;
        int nonblock = (f->rdi & READ_NONBLOCK) != 0;
        if (len > IO_MAX || !user_ok(buf, len))
            break;
        if (fd_type(slot, fd) != FD_CON_IN) {
            r = fd_read(slot, fd, (u8*)(uptr)buf, len);
            if (r == FD_WOULD_BLOCK) {
                if (nonblock) {
                    r = 0;
                    break;
                }
                return task_wait_input(f);  // канал пуст: уснуть и повторить
            }
            break;
        }
        if (!shell_is_foreground(task_current_pid())) {
            r = 0;                      // фоновому процессу ввод не положен: EOF
            break;
        }
        if (!console_input_pending()) {
            if (nonblock) {
                r = 0;
                break;
            }
            return task_wait_input(f);  // уснуть и повторить вызов при вводе
        }
        r = console_read((u8*)(uptr)buf, (u32)len);    // 0 — Ctrl+D (EOF)
        break;
    }

    case SYS_OPEN: {
        char path[PATH_MAX];
        if (copy_user_str(path, f->rdi, PATH_MAX) <= 0)
            break;
        r = fd_open(slot, path, task_cwd(), (int)f->rsi);
        break;
    }

    case SYS_CLOSE:
        r = fd_close(slot, (int)f->rdi);
        break;

    case SYS_UNLINK: {
        char path[PATH_MAX];
        if (copy_user_str(path, f->rdi, PATH_MAX) <= 0)
            break;
        r = fs_unlink(path, task_cwd());
        break;
    }

    case SYS_READDIR: {
        // readdir(path, iter, dirent*): >0 — следующий iter (запись заполнена),
        // 0 — конец каталога, <0 — ошибка
        char path[PATH_MAX];
        if (copy_user_str(path, f->rdi, PATH_MAX) < 0 || !user_ok(f->rdx, sizeof(struct fs_dirent)))
            break;
        int d = fs_resolve(path[0] ? path : ".", task_cwd());
        if (d < 0 && d != FS_ROOT) {
            r = d;
            break;
        }
        if (!fs_is_dir(d)) {
            r = FS_E_NOTDIR;
            break;
        }
        int it = (int)f->rsi;
        struct fs_dirent de;
        r = fs_dir_next(d, &it, &de) ? it : 0;
        if (r > 0)
            *(struct fs_dirent*)(uptr)f->rdx = de;
        break;
    }

    case SYS_PIPE: {
        if (!user_ok(f->rdi, 8))
            break;
        int pfd[2];
        r = fd_pipe(slot, pfd);
        if (r == 0) {
            ((int*)(uptr)f->rdi)[0] = pfd[0];
            ((int*)(uptr)f->rdi)[1] = pfd[1];
        }
        break;
    }

    case SYS_DUP2:
        r = fd_dup2(slot, (int)f->rdi, (int)f->rsi);
        break;

    case SYS_CHDIR: {
        char path[PATH_MAX];
        if (copy_user_str(path, f->rdi, PATH_MAX) <= 0)
            break;
        int d = fs_resolve(path, task_cwd());
        if (d < 0 && d != FS_ROOT)
            r = d;
        else if (!fs_is_dir(d))
            r = FS_E_NOTDIR;
        else {
            task_set_cwd(slot, d);
            r = 0;
        }
        break;
    }

    case SYS_GETCWD: {
        u64 len = f->rsi;
        if (len == 0 || len > PATH_MAX || !user_ok(f->rdi, len))
            break;
        char tmp[PATH_MAX];
        fs_path_of(task_cwd(), tmp, (int)len);
        char* dst = (char*)(uptr)f->rdi;
        for (u64 i = 0; i < len; i++) {
            dst[i] = tmp[i];
            if (!tmp[i])
                break;
        }
        r = 0;
        break;
    }

    case SYS_MKDIR: case SYS_RMDIR: {
        char path[PATH_MAX];
        if (copy_user_str(path, f->rdi, PATH_MAX) <= 0)
            break;
        r = f->rax == SYS_MKDIR ? fs_mkdir(path, task_cwd()) : fs_rmdir(path, task_cwd());
        break;
    }

    case SYS_RENAME: {
        char a[PATH_MAX], b[PATH_MAX];
        if (copy_user_str(a, f->rdi, PATH_MAX) <= 0 || copy_user_str(b, f->rsi, PATH_MAX) <= 0)
            break;
        r = fs_rename(a, b, task_cwd());
        break;
    }

    case SYS_TIME:
        r = (long)time_now();
        break;

    case SYS_BEEP:
        speaker_tone((u32)f->rdi, (u32)f->rsi);
        r = 0;
        break;

    case SYS_KLOG: {
        // строка программы в журнал ядра с префиксом "pid N name:"
        u64 len = f->rsi;
        if (len > 256 || !user_ok(f->rdi, len))
            break;
        char line[300];
        int n = 0;
        const char* pre = "pid ";
        while (*pre)
            line[n++] = *pre++;
        u32 pid = (u32)task_current_pid();
        char d[10];
        int k = 0;
        do { d[k++] = (char)('0' + pid % 10); pid /= 10; } while (pid);
        while (k)
            line[n++] = d[--k];
        line[n++] = ':';
        line[n++] = ' ';
        const char* src = (const char*)(uptr)f->rdi;
        for (u64 i = 0; i < len && n < (int)sizeof(line) - 1; i++)
            line[n++] = src[i];
        klog_raw(line, (u32)n);
        r = 0;
        break;
    }

    case SYS_ISATTY: {
        int t = fd_type(slot, (int)f->rdi);
        r = (t == FD_CON_IN || t == FD_CON_OUT) ? 1 : 0;
        break;
    }

    case SYS_STAT: {
        // stat(path, {u32 size; u32 is_dir; u32 mtime}) -> 0 или <0
        char path[PATH_MAX];
        if (copy_user_str(path, f->rdi, PATH_MAX) <= 0 || !user_ok(f->rsi, 12))
            break;
        u32 size = 0, mtime = 0;
        int isdir = 0;
        r = fs_stat_time(path, task_cwd(), &size, &isdir, &mtime);
        if (r == 0) {
            ((u32*)(uptr)f->rsi)[0] = size;
            ((u32*)(uptr)f->rsi)[1] = (u32)isdir;
            ((u32*)(uptr)f->rsi)[2] = mtime;
        }
        break;
    }

    case SYS_SBRK:
        r = (long)task_sbrk((long)f->rdi);
        break;

    case SYS_WIN_CREATE: {
        // win_create(w, h, title) -> id; пиксели по WIN_VADDR(id)
        char title[24];
        if (copy_user_str(title, f->rdx, 24) < 0)
            break;
        r = appwin_create(slot, task_current_pid(), current_cr3(), (int)f->rdi, (int)f->rsi, title);
        if (r >= 0)
            shell_detach_foreground(task_current_pid());    // оконной программе терминал не нужен
        break;
    }
    case SYS_WIN_PRESENT:
        r = appwin_present(slot, (int)f->rdi);
        break;
    case SYS_WIN_EVENT: {
        // win_event(ev*, flags): 1 — событие, 0 — нет (READ_NONBLOCK), иначе ждём
        if (!user_ok(f->rdi, sizeof(struct win_event)))
            break;
        struct win_event ev;
        if (appwin_next_event(slot, &ev)) {
            *(struct win_event*)(uptr)f->rdi = ev;
            r = 1;
        } else if (f->rsi & READ_NONBLOCK) {
            r = 0;
        } else {
            return task_wait_input(f);  // уснуть до события и повторить вызов
        }
        break;
    }
    case SYS_WIN_DESTROY:
        r = appwin_destroy(slot, current_cr3(), (int)f->rdi);
        break;

    case SYS_YIELD:
        return task_yield(f);
    case SYS_SLEEP:
        f->rax = 0;
        return task_sleep(f, (u32)f->rdi);
    case SYS_GETPID:
        r = task_current_pid();
        break;
    case SYS_UPTIME:
        r = pit_ticks();
        break;
    }
    f->rax = (u64)r;
    return (u64)(uptr)f;
}
