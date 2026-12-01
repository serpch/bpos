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
//  24 isatty(fd) -> 1, если fd — терминал (консоль или pty)
//  25 time() -> секунды Unix (RTC)  26 beep(freq, ms)   27 klog(buf, len)
//  28 socket(type)  29 connect(fd, ip, port)  30 sendto(fd, buf, len, ip, port)
//  31 recvfrom(fd, buf, len, src*)  32 resolve(name, ip*)  33 ping(ip, seq, rtt*)
//  34 netinfo(info*); 4-й и 5-й аргументы — в r10 и r8
//  35 spawn(path, argv, fds[3]) -> pid   36 wait(pid, status*, flags)
//  37 kill(pid)  38 listen(fd, port)  39 accept(fd, src*) -> fd
//  40 poll(pollfd*, n, timeout_ms)  41 openpty(fds[2])  42 setfg(fd, pids*, n)
//  43 sysinfo(what, arg, buf, len)  44 sysctl(op)
//  45 sigaction(sig, handler, flags, restorer)  46 sigreturn()
//  47 fork()  48 exec(path, argv)  49 mmap(addr, len, prot, flags, fd, off)  50 munmap(addr, len)
//  51 win_resize(id, w, h)
//  kill(pid, sig) и wait(..., WUNTRACED) — сигналы (signal.c)
// Пути — относительно текущего каталога процесса (task_cwd).
// read/write на канале при пустом/полном буфере усыпляют процесс.
// read(fd | READ_NONBLOCK, ...) не ждёт: FD_WOULD_BLOCK (-100), если данных нет.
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
#include "tty.h"
#include "mem.h"
#include "io.h"
#include "signal.h"

enum {
    SYS_EXIT = 0, SYS_WRITE, SYS_YIELD, SYS_SLEEP, SYS_GETPID, SYS_UPTIME,
    SYS_READ, SYS_OPEN, SYS_CLOSE, SYS_UNLINK, SYS_READDIR, SYS_SBRK,
    SYS_WIN_CREATE, SYS_WIN_PRESENT, SYS_WIN_EVENT, SYS_WIN_DESTROY,
    SYS_PIPE, SYS_DUP2, SYS_CHDIR, SYS_GETCWD, SYS_MKDIR, SYS_RMDIR, SYS_RENAME, SYS_STAT,
    SYS_ISATTY, SYS_TIME, SYS_BEEP, SYS_KLOG,
    SYS_SOCKET, SYS_CONNECT, SYS_SENDTO, SYS_RECVFROM, SYS_RESOLVE, SYS_PING, SYS_NETINFO,
    SYS_SPAWN, SYS_WAIT, SYS_KILL, SYS_LISTEN, SYS_ACCEPT,
    SYS_POLL, SYS_OPENPTY, SYS_SETFG, SYS_SYSINFO, SYS_SYSCTL,
    SYS_SIGACTION, SYS_SIGRETURN,
    SYS_FORK, SYS_EXEC, SYS_MMAP, SYS_MUNMAP, SYS_WIN_RESIZE,
};

int proc_spawn(const char* path, int cwd, int argc, char** argv);   // elf.c

#define SPAWN_ARGS 8
#define WNOHANG    1
#define WUNTRACED  2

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
    // страницы кучи и стека выделяются по требованию: дотронуться за процесс
    return len == 0 || (task_prepare_user(ptr, len) == 0 && user_ptr_ok(current_cr3(), ptr, len));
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
    // кто-то другой (шелл ядра, другой процесс) писал после нас и оставил
    // недописанную строку — начинаем со своей строки
    static int last_pid = -1;
    int pid = task_current_pid();
    if (vga_version() != last_write_version || pid != last_pid)
        console_newline_if_needed();
    for (u64 i = 0; i < len; i++)
        vga_put_char(s[i], attr);
    last_write_version = vga_version();
    last_pid = pid;
    tty_output_done(tty_console(), task_current_pid(), (const u8*)s, (u32)len);
    shell_output_interrupted();
    return (long)len;
}

u64 syscall_dispatch(struct frame* f) {
    int slot = task_current_slot();
    long r = -1;
    *task_restarting() = 0;             // вызов выполняется заново (или впервые)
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
        if (r == FD_BROKEN_PIPE) {      // читателей нет: SIGPIPE себе (по умолчанию — смерть)
            task_signal(task_current_pid(), SIGPIPE);
            r = -1;
        }
        break;
    }

    case SYS_READ: {
        int fd = (int)(f->rdi & 0xFF);
        u64 buf = f->rsi, len = f->rdx;
        int nonblock = (f->rdi & READ_NONBLOCK) != 0;
        if (len > IO_MAX || !user_ok(buf, len))
            break;
        // консоль и pty — tty.c: фоновому процессу EOF, Ctrl+D — EOF
        r = fd_read(slot, fd, (u8*)(uptr)buf, len);
        if (r == FD_WOULD_BLOCK && !nonblock)
            return task_wait_input(f);  // пусто: уснуть и повторить вызов
        break;                          // с READ_NONBLOCK: FD_WOULD_BLOCK — «пока нет» (EAGAIN)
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
        int w = task_wait_child((int)f->rdi, &code, (f->rdx & WUNTRACED) != 0);
        if (w == 2) {                   // остановлен: 1, *status = сигнал
            if (f->rsi)
                *(int*)(uptr)f->rsi = code;
            r = 1;
            break;
        }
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

    case SYS_KILL: {
        // kill(pid, sig): 0 — SIGKILL (как до v3.3); себе — доставка при возврате в ring 3
        int sig = f->rsi ? (int)f->rsi : SIGKILL;
        r = task_signal((int)f->rdi, sig);
        break;
    }

    case SYS_SIGACTION:
        // sigaction(sig, handler, flags, restorer) -> прежний обработчик
        r = signal_action((int)f->rdi, f->rsi, (u32)f->rdx, f->r10);
        break;

    case SYS_SIGRETURN:
        return signal_return(f);        // rax и прочие — из сохранённого кадра

    case SYS_FORK:
        r = task_fork(f);               // ребёнку — 0 (в копии кадра)
        break;

    case SYS_EXEC: {
        // exec(path, argv): та же разборка аргументов, что у spawn
        static char ebuf[PATH_MAX + 512];
        char* kargv[SPAWN_ARGS + 1];
        if (copy_user_str(ebuf, f->rdi, PATH_MAX) <= 0)
            break;
        int used = PATH_MAX, argc = 0, bad = 0;
        while (f->rsi) {
            u64 pa = f->rsi + (u64)argc * 8;
            if (!user_ok(pa, 8)) { bad = 1; break; }
            u64 sp = *(const u64*)(uptr)pa;
            if (!sp)
                break;
            if (argc == SPAWN_ARGS) { bad = 1; break; }
            int n = copy_user_str(ebuf + used, sp, (int)sizeof(ebuf) - used);
            if (n < 0) { bad = 1; break; }
            kargv[argc++] = ebuf + used;
            used += n + 1;
        }
        if (bad)
            break;
        if (!argc)
            kargv[argc++] = ebuf;
        kargv[argc] = 0;
        r = task_exec(f, ebuf, argc, kargv);
        if (r == 0)
            return (u64)(uptr)f;        // кадр уже новой программы
        break;
    }

    case SYS_MMAP:
        // mmap(addr (подсказка не используется), len, prot, flags, fd, off) -> адрес
        r = task_mmap(f->rsi, (u32)f->rdx, (u32)f->r10, (int)f->r8, (u32)f->r9);
        break;

    case SYS_MUNMAP:
        r = task_munmap(f->rdi);
        break;

    case SYS_WIN_RESIZE:
        // win_resize(id, w, h): после WE_RESIZE — новый буфер пикселей того же окна
        r = appwin_resize(slot, current_cr3(), (int)f->rdi, (int)f->rsi, (int)f->rdx);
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

    case SYS_POLL: {
        // poll(pollfd* fds, n, timeout_ms): pollfd = {int fd; short events; short revents};
        // -> число готовых, 0 — срок вышел; timeout < 0 — ждать всегда
        u64 p = f->rdi;
        long n = (long)f->rsi, tmo = (long)f->rdx;
        if (n < 0 || n > 64 || (n && !user_ok(p, (u64)n * 8))) {
            task_poll_done();
            break;
        }
        struct upoll { int fd; short events, revents; }* u = (struct upoll*)(uptr)p;
        int ready = 0;
        for (long i = 0; i < n; i++) {
            int st = fd_ready(slot, u[i].fd);
            short rev = st < 0 ? 8 : (short)(st & (u[i].events | POLLHUP));    // 8 — POLLNVAL
            u[i].revents = rev;
            if (rev)
                ready++;
        }
        if (ready || tmo == 0 || (tmo > 0 && task_poll_expired((u32)tmo))) {
            task_poll_done();
            r = ready;
            break;
        }
        return task_wait_input(f);      // любое событие (пакет, клавиша, канал) или срок
    }

    case SYS_OPENPTY: {
        if (!user_ok(f->rdi, 8))
            break;
        int k[2];
        r = fd_openpty(slot, k);
        if (r == 0) {
            ((int*)(uptr)f->rdi)[0] = k[0];
            ((int*)(uptr)f->rdi)[1] = k[1];
        }
        break;
    }

    case SYS_SETFG: {
        // setfg(fd, pids*, n): группа переднего плана терминала fd; n = 0 — «Ctrl+C — мне»
        int m = 0, n = (int)f->rdx;
        struct tty* t = fd_tty(slot, (int)f->rdi, &m);
        if (!t || n < 0 || n > 4 || (n && !user_ok(f->rsi, (u64)n * 4)))
            break;
        int pids[4];
        for (int i = 0; i < n; i++)
            pids[i] = ((const int*)(uptr)f->rsi)[i];
        r = tty_setfg(t, task_current_pid(), m, pids, n);
        break;
    }

    case SYS_SYSINFO: {
        // sysinfo(what, arg, buf, len) — сведения для ps, mem, df, dmesg, version
        u64 b = f->rdx, len = f->r10;
        if (len > IO_MAX || !user_ok(b, len))
            break;
        switch (f->rdi) {
        case 1: {                       // SI_PROC: задача в слоте arg
            struct task_info ti;
            if (len < sizeof(ti))
                break;
            r = task_info((int)f->rsi, &ti);
            if (r == 0)
                *(struct task_info*)(uptr)b = ti;
            break;
        }
        case 2:                         // SI_MEM: страниц всего, свободно, размер страницы
            if (len < 12)
                break;
            ((u32*)(uptr)b)[0] = mem_total_pages();
            ((u32*)(uptr)b)[1] = mem_free_pages();
            ((u32*)(uptr)b)[2] = PAGE_SIZE;
            if (len >= 20) {
                ((u32*)(uptr)b)[3] = mem_ram_mb();
                ((u32*)(uptr)b)[4] = mem_regions();
            }
            r = 0;
            break;
        case 3: {                       // SI_DISK: см. fs_info
            u32 o[7];
            if (len < sizeof(o))
                break;
            r = fs_info(o);
            if (r == 0)
                for (int i = 0; i < 7; i++)
                    ((u32*)(uptr)b)[i] = o[i];
            break;
        }
        case 4:                         // SI_KLOG: журнал с позиции arg
            r = klog_read((u32)f->rsi, (char*)(uptr)b, (u32)len);
            break;
        case 6:                         // SI_FSCK: arg — исправлять; отчёт текстом в buf
            r = fs_check((int)f->rsi, (char*)(uptr)b, (u32)len);
            break;
        case 5: {                       // SI_VERSION
            const char* v = BPOS_VERSION;
            u64 i = 0;
            for (; v[i] && i + 1 < len; i++)
                ((char*)(uptr)b)[i] = v[i];
            if (len)
                ((char*)(uptr)b)[i] = 0;
            r = (long)i;
            break;
        }
        }
        break;
    }

    case SYS_SYSCTL:
        // sysctl(op): 1 — перезагрузка, 2 — останов, 3 — рабочий стол вкл/выкл, 4 — DHCP заново
        if (f->rdi == 1 || f->rdi == 2)
            fs_sync();                  // кэш ФС — на диск до выключения
        if (f->rdi == 1) {
            klog("sysctl: reboot (pid %d)", task_current_pid());
            outb(0x64, 0xFE);
            for (;;)
                __asm__ volatile("hlt");
        } else if (f->rdi == 2) {
            vga_print("system halted\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
            __asm__ volatile("cli");
            for (;;)
                __asm__ volatile("hlt");
        } else if (f->rdi == 3) {
            shell_request_gui();
            r = 0;
        } else if (f->rdi == 4) {
            if (netcfg.up) {
                dhcp_start();
                r = 0;
            } else {
                r = NET_E_DOWN;
            }
        }
        break;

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
        r = fd_isatty(slot, (int)f->rdi);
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
        // win_create(w, h, title, flags) -> id; пиксели по WIN_VADDR(id); flags в r10
        char title[24];
        if (copy_user_str(title, f->rdx, 24) < 0)
            break;
        r = appwin_create(slot, task_current_pid(), current_cr3(), (int)f->rdi, (int)f->rsi, title,
                          (u32)f->r10);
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
