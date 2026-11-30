// ============================================
// BpOS — системные вызовы (int 0x80)
// rax — номер, rdi/rsi/rdx — аргументы, результат — в rax.
//   0 exit(code)        1 write(buf, len)   2 yield()
//   3 sleep(ms)         4 getpid()          5 uptime() -> тики PIT (100 Гц)
// Выполняются с IF=0 на стеке ядра задачи. Указатели проверяются
// по таблицам страниц процесса (user_ptr_ok): чужая память и ядро
// недоступны.
// ============================================

#include "frame.h"
#include "task.h"
#include "vmm.h"
#include "vga.h"
#include "pit.h"
#include "shell.h"

enum { SYS_EXIT = 0, SYS_WRITE, SYS_YIELD, SYS_SLEEP, SYS_GETPID, SYS_UPTIME };

#define WRITE_MAX 4096

static u32 last_write_version = 0;

static u64 current_cr3(void) {
    u64 cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return cr3;
}

u64 syscall_dispatch(struct frame* f) {
    switch (f->rax) {
    case SYS_EXIT:
        return task_exit(f, (int)f->rdi);
    case SYS_WRITE: {
        u64 buf = f->rdi, len = f->rsi;
        if (len > WRITE_MAX || !user_ptr_ok(current_cr3(), buf, len)) {
            f->rax = (u64)-1;
            break;
        }
        const char* s = (const char*)(uptr)buf;
        u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
        // кто-то другой (шелл, другой процесс) писал после нас и оставил
        // недописанную строку — начинаем со своей строки
        if (vga_version() != last_write_version)
            console_newline_if_needed();
        for (u64 i = 0; i < len; i++)
            vga_put_char(s[i], attr);
        last_write_version = vga_version();
        shell_output_interrupted();
        f->rax = len;
        break;
    }
    case SYS_YIELD:
        return task_yield(f);
    case SYS_SLEEP:
        f->rax = 0;
        return task_sleep(f, (u32)f->rdi);
    case SYS_GETPID:
        f->rax = (u64)task_current_pid();
        break;
    case SYS_UPTIME:
        f->rax = pit_ticks();
        break;
    default:
        f->rax = (u64)-1;
    }
    return (u64)(uptr)f;
}
