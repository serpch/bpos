// ============================================
// BpOS — системные вызовы (int 0x80)
// rax — номер, rdi/rsi/rdx — аргументы, результат — в rax (<0 — ошибка).
//   0 exit(code)              1 write(fd, buf, len)     2 yield()
//   3 sleep(ms)               4 getpid()                5 uptime() -> тики (100 Гц)
//   6 read(fd, buf, len)      7 open(name, flags)       8 close(fd)
//   9 unlink(name)           10 readdir(i, name, size*) 11 sbrk(incr)
//  12 win_create(w, h, title) 13 win_present(id)       14 win_event(ev*, flags)
//  15 win_destroy(id)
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

enum {
    SYS_EXIT = 0, SYS_WRITE, SYS_YIELD, SYS_SLEEP, SYS_GETPID, SYS_UPTIME,
    SYS_READ, SYS_OPEN, SYS_CLOSE, SYS_UNLINK, SYS_READDIR, SYS_SBRK,
    SYS_WIN_CREATE, SYS_WIN_PRESENT, SYS_WIN_EVENT, SYS_WIN_DESTROY,
};

#define IO_MAX        (64 * 1024)       // за один read/write
#define READ_NONBLOCK 0x100
#define NAME_MAX      32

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
        u64 fd = f->rdi, buf = f->rsi, len = f->rdx;
        if (len > IO_MAX || !user_ok(buf, len))
            break;
        if (fd == 1 || fd == 2)
            r = console_write((const char*)(uptr)buf, len);
        else
            r = file_write(slot, (int)fd, (const u8*)(uptr)buf, len);
        break;
    }

    case SYS_READ: {
        u64 fd = f->rdi & 0xFF, buf = f->rsi, len = f->rdx;
        int nonblock = (f->rdi & READ_NONBLOCK) != 0;
        if (len > IO_MAX || !user_ok(buf, len))
            break;
        if (fd != 0) {
            r = file_read(slot, (int)fd, (u8*)(uptr)buf, len);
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
        char name[NAME_MAX];
        if (copy_user_str(name, f->rdi, NAME_MAX) <= 0)
            break;
        r = file_open(slot, name, (int)f->rsi);
        break;
    }

    case SYS_CLOSE:
        r = file_close(slot, (int)f->rdi);
        break;

    case SYS_UNLINK: {
        char name[NAME_MAX];
        if (copy_user_str(name, f->rdi, NAME_MAX) <= 0)
            break;
        r = fs_unlink(name);
        break;
    }

    case SYS_READDIR: {
        // readdir(i, name[32], size*): 1 — файл, 0 — пустой слот, -1 — конец
        int i = (int)f->rdi;
        if (i < 0 || i >= fs_slots()) {
            r = -1;
            break;
        }
        if (!user_ok(f->rsi, NAME_MAX) || !user_ok(f->rdx, 4))
            break;
        u32 size = 0;
        const char* n = fs_get(i, &size);
        char* dst = (char*)(uptr)f->rsi;
        if (!n) {
            dst[0] = 0;
            r = 0;
            break;
        }
        int k = 0;
        for (; n[k] && k < NAME_MAX - 1; k++)
            dst[k] = n[k];
        dst[k] = 0;
        *(u32*)(uptr)f->rdx = size;
        r = 1;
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
