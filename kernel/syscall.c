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
//  28 socket(type)  29 connect(fd, ip, port)  30 sendto(fd, buf, len, ip, port)
//  31 recvfrom(fd, buf, len, src*)  32 resolve(name, ip*)  33 ping(ip, seq, rtt*)
//  34 netinfo(info*); 4-й и 5-й аргументы — в r10 и r8
//  35 spawn(path, argv, fds[3]) -> pid   36 wait(pid, status*, flags)
//  37 kill(pid)  38 listen(fd, port)  39 accept(fd, src*) -> fd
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
#include "net/net.h"

enum {
    SYS_EXIT = 0, SYS_WRITE, SYS_YIELD, SYS_SLEEP, SYS_GETPID, SYS_UPTIME,
    SYS_READ, SYS_OPEN, SYS_CLOSE, SYS_UNLINK, SYS_READDIR, SYS_SBRK,
    SYS_WIN_CREATE, SYS_WIN_PRESENT, SYS_WIN_EVENT, SYS_WIN_DESTROY,
    SYS_PIPE, SYS_DUP2, SYS_CHDIR, SYS_GETCWD, SYS_MKDIR, SYS_RMDIR, SYS_RENAME, SYS_STAT,
    SYS_ISATTY, SYS_TIME, SYS_BEEP, SYS_KLOG,
    SYS_SOCKET, SYS_CONNECT, SYS_SENDTO, SYS_RECVFROM, SYS_RESOLVE, SYS_PING, SYS_NETINFO,
    SYS_SPAWN, SYS_WAIT, SYS_KILL, SYS_LISTEN, SYS_ACCEPT,
};

int proc_spawn(const char* path, int cwd, int argc, char** argv);   // elf.c

#define SPAWN_ARGS 8
#define WNOHANG    1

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
                    r = FD_WOULD_BLOCK;    // «пока нет» (как EAGAIN), не путать с концом потока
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

    // --- сеть: ожидание (NET_WOULD_BLOCK) — уснуть и повторить вызов ---
    case SYS_SOCKET:
        r = fd_socket(slot, (int)f->rdi);
        break;

    case SYS_CONNECT: {
        // connect(fd, ip, port): TCP — ждать установления, UDP — запомнить адресата
        void* t = fd_object(slot, (int)f->rdi, FD_TCP);
        void* u = fd_object(slot, (int)f->rdi, FD_UDP);
        if (t) {
            r = tcp_connect(t, (u32)f->rsi, (u16)f->rdx);
            if (r == NET_WOULD_BLOCK)
                return task_wait_input(f);
        } else if (u) {
            udp_set_peer(u, (u32)f->rsi, (u16)f->rdx);
            r = 0;
        }
        break;
    }

    case SYS_SENDTO: {
        // sendto(fd, buf, len, ip [r10], port [r8])
        void* u = fd_object(slot, (int)f->rdi, FD_UDP);
        if (!u || f->rdx > 1472 || !user_ok(f->rsi, f->rdx))
            break;
        r = udp_sendto(u, (const void*)(uptr)f->rsi, (u32)f->rdx, (u32)f->r10, (u16)f->r8);
        break;
    }

    case SYS_RECVFROM: {
        // recvfrom(fd, buf, len, src* [r10] = {u32 ip; u32 port})
        void* u = fd_object(slot, (int)f->rdi, FD_UDP);
        if (!u || f->rdx > IO_MAX || !user_ok(f->rsi, f->rdx) || (f->r10 && !user_ok(f->r10, 8)))
            break;
        u32 ip = 0;
        u16 port = 0;
        r = udp_recv(u, (void*)(uptr)f->rsi, (u32)f->rdx, &ip, &port);
        if (r == NET_WOULD_BLOCK)
            return task_wait_input(f);
        if (f->r10) {
            ((u32*)(uptr)f->r10)[0] = ip;
            ((u32*)(uptr)f->r10)[1] = port;
        }
        break;
    }

    case SYS_RESOLVE: {
        // resolve(name, ip*) — DNS в ядре
        char name[64];
        u32 ip = 0;
        if (copy_user_str(name, f->rdi, 64) <= 0 || !user_ok(f->rsi, 4))
            break;
        r = dns_resolve(slot, name, &ip);
        if (r == NET_WOULD_BLOCK)
            return task_wait_input(f);
        if (r == 0)
            *(u32*)(uptr)f->rsi = ip;
        break;
    }

    case SYS_PING: {
        // ping(ip, seq, rtt_us*) — echo-запрос, ответ или таймаут 1 с
        u32 rtt = 0;
        if (!user_ok(f->rdx, 4))
            break;
        r = icmp_ping(slot, (u32)f->rdi, (u16)f->rsi, &rtt);
        if (r == NET_WOULD_BLOCK)
            return task_wait_input(f);
        if (r == 0)
            *(u32*)(uptr)f->rdx = rtt;
        break;
    }

    case SYS_SPAWN: {
        // spawn(path, argv (с нулём в конце), fds[3] или 0): 0..2 ребёнка — копии
        // дескрипторов fds[i] вызывающего (-1 — его же 0/1/2); каталог — текущий
        static char sbuf[PATH_MAX + 512];
        char* kargv[SPAWN_ARGS + 1];
        if (copy_user_str(sbuf, f->rdi, PATH_MAX) <= 0)
            break;
        int used = PATH_MAX, argc = 0, bad = 0;
        while (f->rsi) {
            u64 pa = f->rsi + (u64)argc * 8;
            if (!user_ok(pa, 8)) { bad = 1; break; }
            u64 sp = *(const u64*)(uptr)pa;
            if (!sp)
                break;
            if (argc == SPAWN_ARGS) { bad = 1; break; }
            int n = copy_user_str(sbuf + used, sp, (int)sizeof(sbuf) - used);
            if (n < 0) { bad = 1; break; }
            kargv[argc++] = sbuf + used;
            used += n + 1;
        }
        int fdv[3] = { -1, -1, -1 };
        if (f->rdx) {
            if (!user_ok(f->rdx, 12))
                bad = 1;
            else
                for (int i = 0; i < 3; i++)
                    fdv[i] = ((const int*)(uptr)f->rdx)[i];
        }
        if (bad)
            break;
        if (!argc)                      // argv[0] по умолчанию — путь
            kargv[argc++] = sbuf;
        kargv[argc] = 0;
        r = proc_spawn(sbuf, task_cwd(), argc, kargv);
        if (r < 0)
            break;
        int cs = task_slot_of_pid((int)r);
        for (int i = 0; i < 3; i++)
            fd_copy(slot, fdv[i] >= 0 ? fdv[i] : i, cs, i);
        break;
    }

    case SYS_WAIT: {
        // wait(pid, status*, flags): 0 и код выхода в *status; WNOHANG — EAGAIN, если жив
        if (f->rsi && !user_ok(f->rsi, 4))
            break;
        int code = 0;
        int w = task_wait_child((int)f->rdi, &code);
        if (w == 1) {
            if (f->rdx & WNOHANG) {
                r = FD_WOULD_BLOCK;
                break;
            }
            return task_wait_input(f);
        }
        if (w == 0 && f->rsi)
            *(int*)(uptr)f->rsi = code;
        r = w;
        break;
    }

    case SYS_KILL:
        if ((int)f->rdi == task_current_pid())
            return task_exit(f, -9);
        r = task_kill((int)f->rdi);
        break;

    case SYS_LISTEN: {
        void* t = fd_object(slot, (int)f->rdi, FD_TCP);
        r = t ? tcp_listen(t, (u16)f->rsi) : NET_E_INVAL;
        break;
    }

    case SYS_ACCEPT: {
        // accept(fd [| READ_NONBLOCK], src* = {u32 ip; u32 port}) -> новый fd; ждёт соединения
        if (f->rsi && !user_ok(f->rsi, 8))
            break;
        u32 ip = 0;
        u16 port = 0;
        r = fd_accept(slot, (int)(f->rdi & 0xFF), &ip, &port);
        if (r == FD_WOULD_BLOCK && !(f->rdi & READ_NONBLOCK))
            return task_wait_input(f);
        if (r >= 0 && f->rsi) {
            ((u32*)(uptr)f->rsi)[0] = ip;
            ((u32*)(uptr)f->rsi)[1] = port;
        }
        break;
    }

    case SYS_NETINFO: {
        // netinfo(struct) — см. user/libbp.h, net_info
        if (!user_ok(f->rdi, 48))
            break;
        u32* o = (u32*)(uptr)f->rdi;
        o[0] = (u32)netcfg.up;
        o[1] = (u32)netcfg.configured;
        o[2] = netcfg.ip;
        o[3] = netcfg.mask;
        o[4] = netcfg.gw;
        o[5] = netcfg.dns;
        u8* m = (u8*)&o[6];
        for (int i = 0; i < 6; i++)
            m[i] = netcfg.mac[i];
        m[6] = m[7] = 0;
        o[8] = netcfg.rx_packets;
        o[9] = netcfg.tx_packets;
        o[10] = netcfg.rx_bytes;
        o[11] = netcfg.tx_bytes;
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
