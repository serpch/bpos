// ============================================
// BpOS — системные вызовы Linux x86_64 (инструкция syscall, v3.9)
// Вход — linux_syscall_entry (interrupts.asm): кадр как у прерывания,
// вектор 0x81. Номер — в rax, аргументы — rdi, rsi, rdx, r10, r8, r9,
// результат — rax (ошибка — -errno). Обработчики построены на тех же
// функциях ядра, что и вызовы BpOS (file.c, fs.c, task.c, tty.c,
// signal.c, mmap.c). Ждущий вызов перематывает кадр на syscall
// (task_wait_input: у syscall, как у int 0x80, 2 байта) — номер и
// аргументы остаются в регистрах, вызов повторится после пробуждения.
// Неизвестный номер — -ENOSYS и строка в журнале (одна на номер).
// ============================================

#include "frame.h"
#include "task.h"
#include "file.h"
#include "fs.h"
#include "tty.h"
#include "signal.h"
#include "mmap.h"
#include "mem.h"
#include "pit.h"
#include "rtc.h"
#include "klog.h"
#include "cpu.h"
#include "vmm.h"

int  user_ok(u64 ptr, u64 len);                         // syscall.c
int  copy_user_str(char* dst, u64 src, int max);
long console_write(const char* s, u64 len);
int  task_slot_of_pid(int pid);

// --- errno ---
#define EPERM 1
#define ENOENT 2
#define ESRCH 3
#define EINTR_ 4
#define EIO 5
#define ENOEXEC 8
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define ENOMEM 12
#define EFAULT 14
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define EMFILE 24
#define ENOTTY 25
#define EFBIG 27
#define ENOSPC 28
#define ESPIPE 29
#define EPIPE 32
#define ERANGE 34
#define ENAMETOOLONG 36
#define ENOSYS 38
#define ENOTEMPTY 39

#define AT_FDCWD (-100)
#define AT_REMOVEDIR 0x200
#define AT_SYMLINK_NOFOLLOW 0x100

// флаги open Linux
#define L_O_ACCMODE   3
#define L_O_CREAT     0x40
#define L_O_EXCL      0x80
#define L_O_TRUNC     0x200
#define L_O_APPEND    0x400
#define L_O_NONBLOCK  0x800
#define L_O_DIRECTORY 0x10000
#define L_O_CLOEXEC   0x80000

#define IO_MAX   (64 * 1024)
#define PATH_MAX 192
#define ARGS_MAX 64

static long fs_err(long e) {
    switch (e) {
    case FS_E_TOO_BIG: return -EFBIG;
    case FS_E_FULL: return -ENOSPC;
    case FS_E_NAME: return -ENAMETOOLONG;
    case FS_E_NOMEM: return -ENOMEM;
    case FS_E_IO: return -EIO;
    case FS_E_NOENT: return -ENOENT;
    case FS_E_NOTDIR: return -ENOTDIR;
    case FS_E_ISDIR: return -EISDIR;
    case FS_E_NOTEMPTY: return -ENOTEMPTY;
    case FS_E_EXISTS: return -EEXIST;
    case FD_WOULD_BLOCK: return -EAGAIN;
    case FD_BROKEN_PIPE: return -EPIPE;
    }
    return e < 0 ? -EINVAL : e;
}

static u64 cur_cr3(void) {
    u64 cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return cr3;
}

static void kzero(void* p, u64 n) {
    u8* d = (u8*)p;
    for (u64 i = 0; i < n; i++)
        d[i] = 0;
}

static void kcopy(void* d, const void* s, u64 n) {
    u8* dd = (u8*)d;
    const u8* ss = (const u8*)s;
    for (u64 i = 0; i < n; i++)
        dd[i] = ss[i];
}

static int kstrlen(const char* s) {
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static int starts_ci(const char* s, const char* pre) {
    for (; *pre; s++, pre++) {
        char a = *s, b = *pre;
        if (a >= 'a' && a <= 'z') a = (char)(a - 32);
        if (b >= 'a' && b <= 'z') b = (char)(b - 32);
        if (a != b)
            return 0;
    }
    return 1;
}

static int str_eq_ci(const char* a, const char* b) {
    return starts_ci(a, b) && kstrlen(a) == kstrlen(b);
}

// --- пути ---

// привычные каталоги Linux -> /BIN: /bin/ls, /usr/bin/env, /sbin/x
static void map_path(char* p) {
    static const char* const pre[] = { "/usr/local/bin/", "/usr/sbin/", "/usr/bin/", "/sbin/", "/bin/" };
    for (int i = 0; i < 5; i++)
        if (starts_ci(p, pre[i])) {
            int skip = kstrlen(pre[i]), n = kstrlen(p);
            char tmp[PATH_MAX];
            int k = 0;
            const char* b = "/BIN/";
            while (b[k]) { tmp[k] = b[k]; k++; }
            for (int j = skip; j <= n && k < PATH_MAX - 1; j++)
                tmp[k++] = p[j];
            tmp[PATH_MAX - 1] = 0;
            kcopy(p, tmp, PATH_MAX);
            return;
        }
}

// путь из памяти процесса: 0 или -errno
static long get_path(char* dst, u64 src) {
    int n = copy_user_str(dst, src, PATH_MAX);
    if (n < 0)
        return -EFAULT;
    if (n == 0)
        return -ENOENT;
    map_path(dst);
    return 0;
}

// каталог, относительно которого считать путь: id, FS_ROOT или -errno (-1000 - errno)
static int base_dir(int slot, int dirfd, const char* path) {
    if (path[0] == '/' || dirfd == AT_FDCWD)
        return task_cwd();
    int id = fd_dir_id(slot, dirfd);
    return id == -100 ? -1000 - (fd_type(slot, dirfd) == FD_NONE ? EBADF : ENOTDIR) : id;
}

// программы BpOS называются X.ELF: /BIN/hello -> /BIN/HELLO.ELF, если первого нет
static int resolve_elf(char* path, int base) {
    int id = fs_resolve(path, base);
    if (id >= 0 || id == FS_ROOT)
        return id;
    int n = kstrlen(path);
    if (n + 5 < PATH_MAX) {
        kcopy(path + n, ".ELF", 5);
        int id2 = fs_resolve(path, base);
        if (id2 >= 0)
            return id2;
        path[n] = 0;
    }
    return id;
}

static int is_dev(const char* p, const char* name) {
    return str_eq_ci(p, name);
}

// --- stat ---

struct lstat {
    u64 dev, ino, nlink;
    u32 mode, uid, gid, pad0;
    u64 rdev;
    long size, blksize, blocks;
    u64 atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    long reserved[3];
};

static int has_exec_name(const char* name) {
    int n = kstrlen(name), dot = -1;
    for (int i = 0; i < n; i++)
        if (name[i] == '.')
            dot = i;
    return dot < 0 || str_eq_ci(name + dot, ".ELF") || str_eq_ci(name + dot, ".SH");
}

static void fill_stat_entry(struct lstat* st, int id) {
    kzero(st, sizeof(*st));
    int dir = id == FS_ROOT || fs_is_dir(id);
    u32 size = dir ? 4096 : fs_entry_size(id);
    char path[PATH_MAX];
    fs_path_of(id, path, PATH_MAX);
    const char* name = path;
    for (const char* p = path; *p; p++)
        if (*p == '/')
            name = p + 1;
    st->dev = 0x801;
    st->ino = (u64)(id + 2);
    st->nlink = dir ? 2 : 1;
    st->mode = dir ? 040755 : (has_exec_name(name) ? 0100755 : 0100644);
    st->size = size;
    st->blksize = 4096;
    st->blocks = ((long)size + 511) / 512;
    st->atime = st->mtime = st->ctime = fs_entry_mtime(id);
}

static void fill_stat_chr(struct lstat* st, u32 mode, u64 rdev) {
    kzero(st, sizeof(*st));
    st->dev = 5;
    st->ino = rdev + 1000;
    st->nlink = 1;
    st->mode = mode;
    st->rdev = rdev;
    st->blksize = 4096;
    st->atime = st->mtime = st->ctime = time_now();
}

static long stat_fd(int slot, int fd, u64 ubuf);

static long stat_path(int slot, int dirfd, u64 upath, u64 ubuf, int flags) {
    char path[PATH_MAX];
    long e = get_path(path, upath);
    if (e == -ENOENT && (flags & 0x1000)) {         // AT_EMPTY_PATH: сам dirfd
        e = 0;
        path[0] = 0;
    }
    if (e)
        return e;
    if (!user_ok(ubuf, sizeof(struct lstat)))
        return -EFAULT;
    struct lstat st;
    if (!path[0]) {
        return stat_fd(slot, dirfd, ubuf);  // fstatat(fd, "", AT_EMPTY_PATH)
    } else if (is_dev(path, "/dev/null") || is_dev(path, "/dev/zero")) {
        fill_stat_chr(&st, 020666, is_dev(path, "/dev/null") ? 0x103 : 0x105);
    } else if (is_dev(path, "/dev/tty") || is_dev(path, "/dev/console")) {
        fill_stat_chr(&st, 020620, 0x500);
    } else if (is_dev(path, "/dev") || is_dev(path, "/dev/")) {
        fill_stat_chr(&st, 040755, 0);
        st.rdev = 0;
    } else {
        int base = base_dir(slot, dirfd, path);
        if (base <= -1000)
            return base + 1000;
        int id = resolve_elf(path, base);
        if (id < 0 && id != FS_ROOT)
            return fs_err(id);
        fill_stat_entry(&st, id);
    }
    kcopy((void*)(uptr)ubuf, &st, sizeof(st));
    return 0;
}

static long stat_fd(int slot, int fd, u64 ubuf) {
    if (!user_ok(ubuf, sizeof(struct lstat)))
        return -EFAULT;
    struct lstat st;
    int t = fd_type(slot, fd);
    int w = 0;
    switch (t) {
    case FD_NONE:
        return -EBADF;
    case FD_FILE:
        fill_stat_entry(&st, fd_file_entry(slot, fd, &w));
        break;
    case FD_DIR:
        fill_stat_entry(&st, fd_dir_id(slot, fd));
        break;
    case FD_CON_IN: case FD_CON_OUT:
        fill_stat_chr(&st, 020620, 0x401);          // /dev/tty1
        break;
    case FD_PTY_S: case FD_PTY_M:
        fill_stat_chr(&st, 020620, 0x8800);         // /dev/pts/0
        break;
    case FD_NULL: case FD_ZERO:
        fill_stat_chr(&st, 020666, t == FD_NULL ? 0x103 : 0x105);
        break;
    case FD_PIPE_R: case FD_PIPE_W:
        fill_stat_chr(&st, 010600, 0);
        st.rdev = 0;
        break;
    default:
        fill_stat_chr(&st, 0140777, 0);             // сокет
        st.rdev = 0;
    }
    kcopy((void*)(uptr)ubuf, &st, sizeof(st));
    return 0;
}

// --- открытие файлов ---

// перенести дескриптор на наименьший свободный номер (как в Linux; наши — с 3)
static int to_lowest(int slot, int fd) {
    int low = fd_lowest_free(slot, 0);
    if (low >= 0 && low < fd) {
        int fl = fd_get_flags(slot, fd);
        fd_dup2(slot, fd, low);
        fd_close(slot, fd);
        fd_set_flags(slot, low, fl);
        return low;
    }
    return fd;
}

static long do_open(int slot, int dirfd, u64 upath, int flags) {
    char path[PATH_MAX];
    long e = get_path(path, upath);
    if (e)
        return e;
    int fd;
    int acc = flags & L_O_ACCMODE;
    if (is_dev(path, "/dev/null")) {
        fd = fd_open_special(slot, FD_NULL);
    } else if (is_dev(path, "/dev/zero") || is_dev(path, "/dev/urandom") || is_dev(path, "/dev/random")) {
        fd = fd_open_special(slot, FD_ZERO);
    } else if (is_dev(path, "/dev/tty") || is_dev(path, "/dev/console") || is_dev(path, "/dev/stdin") ||
               is_dev(path, "/dev/stdout") || is_dev(path, "/dev/stderr")) {
        int src = is_dev(path, "/dev/stdout") ? 1 : is_dev(path, "/dev/stderr") ? 2 : 0;
        if (!fd_isatty(slot, src) && fd_isatty(slot, 1))
            src = 1;
        fd = fd_dup_to(slot, src, 3);
    } else {
        int base = base_dir(slot, dirfd, path);
        if (base <= -1000)
            return base + 1000;
        int id = fs_resolve(path, base);
        if (id >= 0 || id == FS_ROOT) {
            if ((flags & L_O_CREAT) && (flags & L_O_EXCL))
                return -EEXIST;
            if (id == FS_ROOT || fs_is_dir(id)) {
                if (acc != 0)
                    return -EISDIR;
                fd = fd_open_dir(slot, id);
                goto opened;
            }
            if (flags & L_O_DIRECTORY)
                return -ENOTDIR;
        } else if (id != FS_E_NOENT || !(flags & L_O_CREAT)) {
            return fs_err(id);
        }
        fd = fd_open(slot, path, base, flags & (L_O_ACCMODE | L_O_CREAT | L_O_TRUNC | L_O_APPEND));
    }
opened:
    if (fd < 0)
        return fd == -1 ? -EMFILE : fs_err(fd);
    fd_set_flags(slot, fd, ((flags & L_O_CLOEXEC) ? FDF_CLOEXEC : 0) | ((flags & L_O_NONBLOCK) ? FDF_NONBLOCK : 0));
    return to_lowest(slot, fd);
}

// --- чтение и запись ---

static long do_read(struct frame* f, int slot, int fd, u8* dst, u64 len, int* wait) {
    int t = fd_type(slot, fd);
    long r;
    if (t == FD_NONE)
        return -EBADF;
    if (t == FD_CON_OUT)                            // stdout/stderr консоли — тоже терминал
        r = tty_read(tty_console(), task_current_pid(), dst, (u32)len);
    else
        r = fd_read(slot, fd, dst, len);
    if (r == FD_WOULD_BLOCK) {
        if (fd_get_flags(slot, fd) & FDF_NONBLOCK)
            return -EAGAIN;
        *wait = 1;
        return 0;
    }
    (void)f;
    if (r == FS_E_ISDIR)
        return -EISDIR;
    return r < 0 ? (r == -1 ? -EBADF : fs_err(r)) : r;
}

static long do_write(int slot, int fd, const u8* src, u64 len, int* wait) {
    int t = fd_type(slot, fd);
    if (t == FD_NONE)
        return -EBADF;
    if (t == FD_CON_OUT || t == FD_CON_IN)
        return console_write((const char*)src, len);
    if (t == FD_DIR)
        return -EISDIR;
    long r = fd_write(slot, fd, src, len);
    if (r == FD_WOULD_BLOCK) {
        if (fd_get_flags(slot, fd) & FDF_NONBLOCK)
            return -EAGAIN;
        *wait = 1;
        return 0;
    }
    if (r == FD_BROKEN_PIPE) {
        task_signal(task_current_pid(), SIGPIPE);
        return -EPIPE;
    }
    return r < 0 ? (t == FD_FILE ? -ENOSPC : -EBADF) : r;
}

struct iovec { u64 base, len; };

// --- poll / select ---

static int ready_bits(int slot, int fd) {
    int st = fd_ready(slot, fd);
    if (st < 0)
        return -1;
    return ((st & POLLIN) ? 1 : 0) | ((st & POLLOUT) ? 4 : 0) | ((st & POLLHUP) ? 0x10 : 0);
}

static long ms_of_timespec(u64 uts) {
    if (!uts)
        return -1;
    if (!user_ok(uts, 16))
        return -2;
    const long* ts = (const long*)(uptr)uts;
    return ts[0] * 1000 + ts[1] / 1000000;
}

static long do_poll(struct frame* f, int slot, u64 ufds, long n, long tmo, u64* ret) {
    struct lpoll { int fd; short events, revents; };
    if (n < 0 || n > 64 || (n && !user_ok(ufds, (u64)n * 8))) {
        task_poll_done();
        *ret = (u64)-EINVAL;
        return 0;
    }
    struct lpoll* u = (struct lpoll*)(uptr)ufds;
    int ready = 0;
    for (long i = 0; i < n; i++) {
        if (u[i].fd < 0) {
            u[i].revents = 0;
            continue;
        }
        int st = ready_bits(slot, u[i].fd);
        short rev = st < 0 ? 0x20 : (short)(st & (u[i].events | 0x18));   // NVAL / ERR, HUP
        u[i].revents = rev;
        if (rev)
            ready++;
    }
    if (ready || tmo == 0 || (tmo > 0 && task_poll_expired((u32)tmo))) {
        task_poll_done();
        *ret = (u64)ready;
        return 0;
    }
    return (long)task_wait_input(f);
}

static long do_select(struct frame* f, int slot, int nfds, u64 ur, u64 uw, u64 ue, long tmo, u64* ret) {
    if (nfds < 0 || nfds > 1024) {
        *ret = (u64)-EINVAL;
        return 0;
    }
    u64 bytes = (u64)((nfds + 63) / 64) * 8;
    if ((ur && !user_ok(ur, bytes)) || (uw && !user_ok(uw, bytes)) || (ue && !user_ok(ue, bytes))) {
        *ret = (u64)-EFAULT;
        return 0;
    }
    u64* R = (u64*)(uptr)ur;
    u64* W = (u64*)(uptr)uw;
    u64 rr = 0, ww = 0;                 // до 64 дескрипторов (у нас MAX_FD = 32)
    int ready = 0;
    for (int fd = 0; fd < nfds && fd < 64; fd++) {
        int want_r = R && (R[0] >> fd & 1), want_w = W && (W[0] >> fd & 1);
        if (!want_r && !want_w)
            continue;
        int st = ready_bits(slot, fd);
        if (st < 0) {
            task_poll_done();
            *ret = (u64)-EBADF;
            return 0;
        }
        if (want_r && (st & 0x11)) { rr |= 1ull << fd; ready++; }
        if (want_w && (st & 4)) { ww |= 1ull << fd; ready++; }
    }
    if (ready || tmo == 0 || (tmo > 0 && task_poll_expired((u32)tmo))) {
        task_poll_done();
        if (R) R[0] = rr;
        if (W) W[0] = ww;
        if (ue) ((u64*)(uptr)ue)[0] = 0;
        *ret = (u64)ready;
        return 0;
    }
    return (long)task_wait_input(f);
}

// --- exec ---

static long copy_strv(u64 uv, char** out, int max, char* buf, int* used, int cap) {
    int n = 0;
    while (uv) {
        u64 pa = uv + (u64)n * 8;
        if (!user_ok(pa, 8))
            return -EFAULT;
        u64 sp = *(const u64*)(uptr)pa;
        if (!sp)
            break;
        if (n == max)
            return -7;                  // E2BIG
        int len = copy_user_str(buf + *used, sp, cap - *used);
        if (len < 0)
            return -7;
        out[n++] = buf + *used;
        *used += len + 1;
    }
    out[n] = 0;
    return n;
}

static long do_execve(struct frame* f, u64 upath, u64 uargv, u64 uenvp) {
    const int CAP = 12 * 1024;
    char* buf = (char*)kmalloc((u64)CAP + PATH_MAX);
    char** argv = (char**)kmalloc(sizeof(char*) * (ARGS_MAX + 1) * 2);
    long r;
    if (!buf || !argv) {
        r = -ENOMEM;
        goto out;
    }
    char* path = buf + CAP;
    r = get_path(path, upath);
    if (r)
        goto out;
    char** envp = argv + ARGS_MAX + 1;
    int used = 0;
    long argc = copy_strv(uargv, argv, ARGS_MAX, buf, &used, CAP);
    if (argc < 0) { r = argc; goto out; }
    long envc = copy_strv(uenvp, envp, ARGS_MAX, buf, &used, CAP);
    if (envc < 0) { r = envc; goto out; }
    if (argc == 0) {
        argv[0] = path;
        argv[1] = 0;
        argc = 1;
    }
    int id = resolve_elf(path, task_cwd());
    if (id < 0 || fs_is_dir(id)) {
        r = id < 0 ? fs_err(id) : -EISDIR;
        goto out;
    }
    r = task_exec(f, path, (int)argc, argv, envp);
    if (r == 0) {
        kfree(buf);
        kfree(argv);
        return 1;                       // кадр уже новой программы
    }
    if (r == -5)
        klog("linux: %s is a dynamic ELF (shared libraries are not supported yet)", path);
    r = r == -1 ? -ENOENT : r == -3 ? -ENOMEM : -ENOEXEC;
out:
    if (buf) kfree(buf);
    if (argv) kfree(argv);
    return r;
}

// --- разное ---

static u64 rnd_state;

static u64 rnd64(void) {
    if (!rnd_state)
        rnd_state = cpu_rdtsc() | 1;
    rnd_state ^= cpu_rdtsc();
    rnd_state = rnd_state * 6364136223846793005ull + 1442695040888963407ull;
    return rnd_state ^ (rnd_state >> 29);
}

static void put_str(char* dst, const char* s, int max) {
    int i = 0;
    for (; s[i] && i < max - 1; i++)
        dst[i] = s[i];
    dst[i] = 0;
}

static long do_kill(int pid, int sig) {
    if (sig < 0 || sig >= NSIG)
        return -EINVAL;
    int all[MAX_TASKS], n = task_list_pids(all, MAX_TASKS), hit = 0;
    if (pid > 0) {
        if (!task_alive(pid))
            return -ESRCH;
        return sig ? (task_signal(pid, sig) < 0 ? -ESRCH : 0) : 0;
    }
    int pg = pid == 0 ? task_pgid_of(0) : -pid;
    int me = task_current_pid();
    for (int i = 0; i < n; i++) {
        if (pid == -1 ? all[i] == me : task_pgid_of(all[i]) != pg)
            continue;
        hit = 1;
        if (sig)
            task_signal(all[i], sig);
    }
    return hit ? 0 : -ESRCH;
}

static long do_ioctl(int slot, int fd, u64 req, u64 arg) {
    int master = 0;
    struct tty* t = fd_tty(slot, fd, &master);
    if (fd_type(slot, fd) == FD_NONE)
        return -EBADF;
    if (req == 0x5421) {                // FIONBIO
        if (!user_ok(arg, 4))
            return -EFAULT;
        int fl = fd_get_flags(slot, fd);
        fd_set_flags(slot, fd, *(int*)(uptr)arg ? (fl | FDF_NONBLOCK) : (fl & ~FDF_NONBLOCK));
        return 0;
    }
    if (req == 0x5451 || req == 0x5450) {   // FIOCLEX / FIONCLEX
        int fl = fd_get_flags(slot, fd);
        fd_set_flags(slot, fd, req == 0x5451 ? (fl | FDF_CLOEXEC) : (fl & ~FDF_CLOEXEC));
        return 0;
    }
    if (!t)
        return -ENOTTY;
    switch (req) {
    case 0x5401:                        // TCGETS
        if (!user_ok(arg, sizeof(struct ktermios)))
            return -EFAULT;
        tty_get_termios(t, (struct ktermios*)(uptr)arg);
        return 0;
    case 0x5402: case 0x5403: case 0x5404: {   // TCSETS, TCSETSW, TCSETSF
        if (!user_ok(arg, sizeof(struct ktermios)))
            return -EFAULT;
        struct ktermios k;
        kcopy(&k, (const void*)(uptr)arg, sizeof(k));
        tty_set_termios(t, &k, task_current_pid());
        return 0;
    }
    case 0x5413: {                      // TIOCGWINSZ
        if (!user_ok(arg, 8))
            return -EFAULT;
        int rows, cols;
        tty_winsize(t, &rows, &cols);
        u16* w = (u16*)(uptr)arg;
        w[0] = (u16)rows;
        w[1] = (u16)cols;
        w[2] = w[3] = 0;
        return 0;
    }
    case 0x540F:                        // TIOCGPGRP
        if (!user_ok(arg, 4))
            return -EFAULT;
        *(int*)(uptr)arg = tty_get_pgrp(t);
        return 0;
    case 0x5410:                        // TIOCSPGRP
        if (!user_ok(arg, 4))
            return -EFAULT;
        return tty_set_pgrp(t, task_current_pid(), *(const int*)(uptr)arg) == 0 ? 0 : -EPERM;
    case 0x5429:                        // TIOCGSID
        if (!user_ok(arg, 4))
            return -EFAULT;
        *(int*)(uptr)arg = task_pgid_of(0);
        return 0;
    case 0x541B:                        // FIONREAD
        if (!user_ok(arg, 4))
            return -EFAULT;
        *(int*)(uptr)arg = (fd_ready(slot, fd) & POLLIN) ? 1 : 0;
        return 0;
    case 0x5414: case 0x540E: case 0x5422: case 0x540B: case 0x540A: case 0x5409:
        return 0;                       // TIOCSWINSZ, TIOCSCTTY, TIOCNOTTY, TCFLSH, TCXONC, TCSBRK
    }
    return -EINVAL;
}

static int sig_to_ours(u64 lmask) {     // в Linux бит n-1 — сигнал n
    return (int)((lmask << 1) & 0xFFFFFFFEull);
}

static u64 sig_to_linux(u32 m) {
    return (u64)(m >> 1);
}

static long do_sigaction(int sig, u64 uact, u64 uold) {
    if (sig <= 0 || sig >= NSIG)
        return -EINVAL;
    struct ksa { u64 handler, flags, restorer, mask; };
    struct sigstate* s = task_sigstate();
    if (uold) {
        if (!user_ok(uold, sizeof(struct ksa)))
            return -EFAULT;
        struct ksa* o = (struct ksa*)(uptr)uold;
        o->handler = s->handler[sig];
        o->flags = 0x04000000 | ((s->flags[sig] & SA_RESTART) ? 0x10000000 : 0);
        o->restorer = s->restorer;
        o->mask = 0;
    }
    if (uact) {
        if (!user_ok(uact, sizeof(struct ksa)))
            return -EFAULT;
        if (sig == SIGKILL || sig == SIGSTOP)
            return -EINVAL;
        const struct ksa* a = (const struct ksa*)(uptr)uact;
        u32 fl = (a->flags & 0x10000000) ? SA_RESTART : 0;
        signal_action(sig, a->handler, fl, (a->flags & 0x04000000) ? a->restorer : 0);
    }
    return 0;
}

static long do_sigprocmask(int how, u64 uset, u64 uold) {
    struct sigstate* s = task_sigstate();
    if (uold) {
        if (!user_ok(uold, 8))
            return -EFAULT;
        *(u64*)(uptr)uold = sig_to_linux(s->blocked);
    }
    if (uset) {
        if (!user_ok(uset, 8))
            return -EFAULT;
        u32 m = (u32)sig_to_ours(*(const u64*)(uptr)uset) & ~((1u << SIGKILL) | (1u << SIGSTOP));
        if (how == 0)
            s->blocked |= m;
        else if (how == 1)
            s->blocked &= ~m;
        else if (how == 2)
            s->blocked = m;
        else
            return -EINVAL;
    }
    return 0;
}

static const char* const call_names[] = {
    [0] = "read", [1] = "write", [2] = "open", [3] = "close", [4] = "stat", [5] = "fstat",
    [6] = "lstat", [7] = "poll", [8] = "lseek", [9] = "mmap", [10] = "mprotect",
    [11] = "munmap", [12] = "brk", [13] = "rt_sigaction", [14] = "rt_sigprocmask",
    [16] = "ioctl", [26] = "msync", [27] = "mincore", [29] = "shmget", [31] = "shmctl",
    [38] = "setitimer", [41] = "socket", [42] = "connect", [43] = "accept", [44] = "sendto",
    [45] = "recvfrom", [49] = "bind", [50] = "listen", [53] = "socketpair", [54] = "setsockopt",
    [56] = "clone", [64] = "semget", [101] = "ptrace", [103] = "syslog", [117] = "setresuid",
    [155] = "pivot_root", [161] = "chroot", [165] = "mount", [166] = "umount2",
    [213] = "epoll_create", [232] = "epoll_wait", [233] = "epoll_ctl", [253] = "inotify_add_watch",
    [283] = "timerfd_create", [290] = "eventfd2", [291] = "epoll_create1", [319] = "memfd_create",
};

static u8 logged[64];                   // уже сообщали «не реализован» (биты по номерам < 512)

static long nosys(u64 nr) {
    if (nr < 512 && !(logged[nr / 8] & (1 << (nr % 8)))) {
        logged[nr / 8] |= (u8)(1 << (nr % 8));
        const char* nm = nr < sizeof(call_names) / sizeof(call_names[0]) && call_names[nr] ? call_names[nr] : "?";
        klog("linux: syscall %d (%s) not implemented, pid %d", (int)nr, nm, task_current_pid());
    }
    return -ENOSYS;
}

// ============================================================

u64 linux_syscall(struct frame* f) {
    int slot = task_current_slot();
    long r = -EINVAL;
    u64 a0 = f->rdi, a1 = f->rsi, a2 = f->rdx, a3 = f->r10, a4 = f->r8;
    u64 nr = f->rax;
    task_mark_linux();
    *task_restarting() = 0;
    int wait = 0;

    switch (nr) {
    case 0: case 17: {                  // read, pread64
        int fd = (int)a0;
        u64 len = a2 > IO_MAX ? IO_MAX : a2;
        if (!user_ok(a1, len)) { r = -EFAULT; break; }
        if (nr == 17) {
            long save = fd_lseek(slot, fd, 0, 1);
            if (save < 0) { r = save == -29 ? -ESPIPE : -EBADF; break; }
            fd_lseek(slot, fd, (long)a3, 0);
            r = do_read(f, slot, fd, (u8*)(uptr)a1, len, &wait);
            fd_lseek(slot, fd, save, 0);
            break;
        }
        r = do_read(f, slot, fd, (u8*)(uptr)a1, len, &wait);
        break;
    }
    case 1: case 18: {                  // write, pwrite64
        int fd = (int)a0;
        u64 len = a2 > IO_MAX ? IO_MAX : a2;
        if (!user_ok(a1, len)) { r = -EFAULT; break; }
        if (nr == 18) {
            long save = fd_lseek(slot, fd, 0, 1);
            if (save < 0) { r = save == -29 ? -ESPIPE : -EBADF; break; }
            fd_lseek(slot, fd, (long)a3, 0);
            r = do_write(slot, fd, (const u8*)(uptr)a1, len, &wait);
            fd_lseek(slot, fd, save, 0);
            break;
        }
        r = do_write(slot, fd, (const u8*)(uptr)a1, len, &wait);
        break;
    }
    case 19: case 20: {                 // readv, writev
        long n = (long)a2;
        if (n < 0 || n > 64 || !user_ok(a1, (u64)n * 16)) { r = -EINVAL; break; }
        const struct iovec* v = (const struct iovec*)(uptr)a1;
        long total = 0;
        r = 0;
        for (long i = 0; i < n; i++) {
            u64 len = v[i].len > IO_MAX ? IO_MAX : v[i].len;
            if (!len)
                continue;
            if (!user_ok(v[i].base, len)) { r = -EFAULT; break; }
            int w = 0;
            long k = nr == 19 ? do_read(f, slot, (int)a0, (u8*)(uptr)v[i].base, len, &w)
                              : do_write(slot, (int)a0, (const u8*)(uptr)v[i].base, len, &w);
            if (w) {
                if (total == 0)
                    wait = 1;           // ничего ещё не сделали — подождать и повторить
                break;
            }
            if (k < 0) { if (total == 0) r = k; break; }
            total += k;
            if ((u64)k < len)
                break;
        }
        if (r == 0)
            r = total;
        break;
    }
    case 2:                             // open
        r = do_open(slot, AT_FDCWD, a0, (int)a1);
        break;
    case 257:                           // openat
        r = do_open(slot, (int)a0, a1, (int)a2);
        break;
    case 85:                            // creat
        r = do_open(slot, AT_FDCWD, a0, L_O_CREAT | L_O_TRUNC | 1);
        break;
    case 3:                             // close
        r = fd_close(slot, (int)a0) == -1 ? -EBADF : 0;
        break;
    case 4: case 6:                     // stat, lstat
        r = stat_path(slot, AT_FDCWD, a0, a1, 0);
        break;
    case 262:                           // newfstatat
        r = stat_path(slot, (int)a0, a1, a2, (int)a3);
        break;
    case 5:                             // fstat
        r = stat_fd(slot, (int)a0, a1);
        break;
    case 8: {                           // lseek
        long p = fd_lseek(slot, (int)a0, (long)a1, (int)a2);
        r = p == -29 ? -ESPIPE : p;
        break;
    }
    case 21: case 269: case 439: {      // access, faccessat, faccessat2
        u64 up = nr == 21 ? a0 : a1;
        int dirfd = nr == 21 ? AT_FDCWD : (int)a0;
        char path[PATH_MAX];
        r = get_path(path, up);
        if (r)
            break;
        if (starts_ci(path, "/dev/")) { r = 0; break; }
        int base = base_dir(slot, dirfd, path);
        if (base <= -1000) { r = base + 1000; break; }
        int id = resolve_elf(path, base);
        r = (id >= 0 || id == FS_ROOT) ? 0 : fs_err(id);
        break;
    }
    case 217: {                         // getdents64
        if (!user_ok(a1, a2)) { r = -EFAULT; break; }
        if (fd_dir_id(slot, (int)a0) == -100) { r = fd_type(slot, (int)a0) == FD_NONE ? -EBADF : -ENOTDIR; break; }
        u8* out = (u8*)(uptr)a1;
        u64 pos = 0, prev = fd_dir_tell(slot, (int)a0);
        for (;;) {
            struct fs_dirent de;
            u64 after = 0;
            if (fd_dir_next(slot, (int)a0, &de, &after) <= 0)
                break;
            int nl = kstrlen(de.name);
            u64 rec = (19 + (u64)nl + 1 + 7) & ~7ull;
            if (pos + rec > a2) {       // не поместилась: вернуть позицию к ней
                fd_dir_seek(slot, (int)a0, prev);
                if (pos == 0)
                    pos = (u64)-EINVAL;
                break;
            }
            *(u64*)(out + pos) = after + 1;         // d_ino: номер позиции (не 0)
            *(long*)(out + pos + 8) = (long)after;  // d_off
            *(u16*)(out + pos + 16) = (u16)rec;
            out[pos + 18] = de.is_dir ? 4 : 8;
            kcopy(out + pos + 19, de.name, (u64)nl + 1);
            pos += rec;
            prev = after;
        }
        r = (long)pos;
        break;
    }
    case 83: case 258: {                // mkdir, mkdirat
        char path[PATH_MAX];
        r = get_path(path, nr == 83 ? a0 : a1);
        if (r) break;
        int base = base_dir(slot, nr == 83 ? AT_FDCWD : (int)a0, path);
        if (base <= -1000) { r = base + 1000; break; }
        r = fs_err(fs_mkdir(path, base));
        break;
    }
    case 84: {                          // rmdir
        char path[PATH_MAX];
        r = get_path(path, a0);
        if (r) break;
        r = fs_err(fs_rmdir(path, task_cwd()));
        break;
    }
    case 87: case 263: {                // unlink, unlinkat
        char path[PATH_MAX];
        r = get_path(path, nr == 87 ? a0 : a1);
        if (r) break;
        int base = base_dir(slot, nr == 87 ? AT_FDCWD : (int)a0, path);
        if (base <= -1000) { r = base + 1000; break; }
        if (nr == 263 && (a2 & AT_REMOVEDIR)) {
            r = fs_err(fs_rmdir(path, base));
            break;
        }
        int id = fs_resolve(path, base);
        if (id >= 0 && fs_is_dir(id)) { r = -EISDIR; break; }
        r = fs_err(fs_unlink(path, base));
        break;
    }
    case 82: case 264: case 316: {      // rename, renameat, renameat2
        char a[PATH_MAX], b[PATH_MAX];
        r = get_path(a, nr == 82 ? a0 : a1);
        if (!r) r = get_path(b, nr == 82 ? a1 : a3);
        if (r) break;
        int base = task_cwd();
        if (nr != 82) {
            int ba = base_dir(slot, (int)a0, a), bb = base_dir(slot, (int)a2, b);
            if (ba <= -1000 || bb <= -1000) { r = -EBADF; break; }
            if (ba != bb && a[0] != '/' && b[0] != '/') { r = -EINVAL; break; }
            base = a[0] != '/' ? ba : bb;
        }
        r = fs_err(fs_rename(a, b, base));
        break;
    }
    case 76: case 77: {                 // truncate, ftruncate
        if (nr == 77) {
            r = fs_err(fd_truncate(slot, (int)a0, (u32)a1));
            break;
        }
        char path[PATH_MAX];
        r = get_path(path, a0);
        if (r) break;
        int id = fs_open_entry(path, task_cwd(), 0, 0);
        if (id < 0) { r = fs_err(id); break; }
        r = fs_err(fs_truncate_entry(id, (u32)a1));
        fs_close_entry(id);
        break;
    }
    case 74: case 75: case 162:         // fsync, fdatasync, sync
        fs_sync();
        r = 0;
        break;
    case 79: {                          // getcwd
        if (a1 == 0 || !user_ok(a0, a1)) { r = -EFAULT; break; }
        char tmp[PATH_MAX];
        fs_path_of(task_cwd(), tmp, PATH_MAX);
        int n = kstrlen(tmp);
        if ((u64)n + 1 > a1) { r = -ERANGE; break; }
        kcopy((void*)(uptr)a0, tmp, (u64)n + 1);
        r = n + 1;
        break;
    }
    case 80: {                          // chdir
        char path[PATH_MAX];
        r = get_path(path, a0);
        if (r) break;
        int d = fs_resolve(path, task_cwd());
        if (d < 0 && d != FS_ROOT) { r = fs_err(d); break; }
        if (d != FS_ROOT && !fs_is_dir(d)) { r = -ENOTDIR; break; }
        task_set_cwd(slot, d);
        r = 0;
        break;
    }
    case 81: {                          // fchdir
        int d = fd_dir_id(slot, (int)a0);
        if (d == -100) { r = -ENOTDIR; break; }
        task_set_cwd(slot, d);
        r = 0;
        break;
    }
    case 89: case 267:                  // readlink, readlinkat: ссылок нет
        r = -EINVAL;
        break;
    case 86: case 88: case 265: case 266:   // link, symlink: не поддерживаются
        r = -EPERM;
        break;
    case 90: case 91: case 92: case 93: case 94: case 268: case 260:   // chmod, chown...
    case 132: case 235: case 280: case 261:                            // utime, utimes, utimensat
        r = 0;
        break;
    case 95:                            // umask
        r = 022;
        break;
    case 32:                            // dup
        r = fd_dup_to(slot, (int)a0, 0);
        if (r == -1) r = -EBADF;
        break;
    case 33: case 292: {                // dup2, dup3
        if (fd_type(slot, (int)a0) == FD_NONE || (int)a1 < 0 || (int)a1 >= MAX_FD) { r = -EBADF; break; }
        if (nr == 292 && a0 == a1) { r = -EINVAL; break; }
        r = fd_dup2(slot, (int)a0, (int)a1);
        if (r >= 0)
            fd_set_flags(slot, (int)a1, (nr == 292 && (a2 & L_O_CLOEXEC)) ? FDF_CLOEXEC : 0);
        break;
    }
    case 72: {                          // fcntl
        int fd = (int)a0, fl = fd_get_flags(slot, fd);
        if (fl < 0) { r = -EBADF; break; }
        switch ((int)a1) {
        case 0: case 1030:              // F_DUPFD, F_DUPFD_CLOEXEC
            r = fd_dup_to(slot, fd, (int)a2);
            if (r >= 0 && a1 == 1030)
                fd_set_flags(slot, (int)r, FDF_CLOEXEC);
            break;
        case 1:                         // F_GETFD
            r = (fl & FDF_CLOEXEC) ? 1 : 0;
            break;
        case 2:                         // F_SETFD
            fd_set_flags(slot, fd, (a2 & 1) ? (fl | FDF_CLOEXEC) : (fl & ~FDF_CLOEXEC));
            r = 0;
            break;
        case 3: {                       // F_GETFL
            int w = 0;
            int acc = 2;
            if (fd_type(slot, fd) == FD_FILE) {
                fd_file_entry(slot, fd, &w);
                acc = w ? 2 : 0;
            } else if (fd_type(slot, fd) == FD_PIPE_R || fd_type(slot, fd) == FD_DIR) {
                acc = 0;
            } else if (fd_type(slot, fd) == FD_PIPE_W) {
                acc = 1;
            }
            r = acc | ((fl & FDF_NONBLOCK) ? L_O_NONBLOCK : 0);
            break;
        }
        case 4:                         // F_SETFL
            fd_set_flags(slot, fd, (a2 & L_O_NONBLOCK) ? (fl | FDF_NONBLOCK) : (fl & ~FDF_NONBLOCK));
            r = 0;
            break;
        default:                        // блокировки и прочее — «удалось»
            r = 0;
        }
        break;
    }
    case 22: case 293: {                // pipe, pipe2
        if (!user_ok(a0, 8)) { r = -EFAULT; break; }
        int p[2];
        if (fd_pipe(slot, p) != 0) { r = -EMFILE; break; }
        int fl = (nr == 293 && (a1 & L_O_CLOEXEC) ? FDF_CLOEXEC : 0) | (nr == 293 && (a1 & L_O_NONBLOCK) ? FDF_NONBLOCK : 0);
        fd_set_flags(slot, p[0], fl);
        fd_set_flags(slot, p[1], fl);
        ((int*)(uptr)a0)[0] = p[0];
        ((int*)(uptr)a0)[1] = p[1];
        r = 0;
        break;
    }
    case 16:                            // ioctl
        r = do_ioctl(slot, (int)a0, a1, a2);
        break;
    case 7: {                           // poll
        u64 ret = 0;
        long fr = do_poll(f, slot, a0, (long)a1, (long)(int)a2, &ret);
        if (fr)
            return (u64)fr;
        r = (long)ret;
        break;
    }
    case 271: {                         // ppoll
        long ms = ms_of_timespec(a2);
        if (ms == -2) { r = -EFAULT; break; }
        u64 ret = 0;
        long fr = do_poll(f, slot, a0, (long)a1, ms, &ret);
        if (fr)
            return (u64)fr;
        r = (long)ret;
        break;
    }
    case 23: case 270: {                // select, pselect6
        long ms = -1;
        if (nr == 23 && a4) {
            if (!user_ok(a4, 16)) { r = -EFAULT; break; }
            const long* tv = (const long*)(uptr)a4;
            ms = tv[0] * 1000 + tv[1] / 1000;
        } else if (nr == 270) {
            ms = ms_of_timespec(a4);
            if (ms == -2) { r = -EFAULT; break; }
        }
        u64 ret = 0;
        long fr = do_select(f, slot, (int)a0, a1, a2, a3, ms, &ret);
        if (fr)
            return (u64)fr;
        r = (long)ret;
        break;
    }

    // --- память ---
    case 12:                            // brk
        r = (long)task_set_brk(a0);     // 0 или неудача — вернёт текущий конец
        break;
    case 9: {                           // mmap
        if (a3 & 0x10) {                // MAP_FIXED — пока нет
            r = -EINVAL;
            break;
        }
        if (a1 == 0) { r = -EINVAL; break; }
        u32 fl = (u32)(a3 & (MAP_SHARED | MAP_PRIVATE | MAP_ANON));
        // анонимная память — всегда для чтения и записи: musl резервирует PROT_NONE
        // и открывает её mprotect'ом, а mprotect у нас пока ничего не меняет
        u32 prot = (fl & MAP_ANON) ? (PROT_READ | PROT_WRITE) : (u32)(a2 & 3);
        long m = task_mmap(a1, prot, fl, (int)a4, (u32)f->r9);
        r = m < 0 ? -ENOMEM : m;
        break;
    }
    case 11:                            // munmap
        r = task_munmap_range(a0, a1) == 0 ? 0 : -EINVAL;
        break;
    case 10: case 28: case 26:          // mprotect, madvise, msync
        r = 0;
        break;
    case 25:                            // mremap: musl тогда скопирует сам
        r = -ENOMEM;
        break;

    // --- процессы ---
    case 57: case 58:                   // fork, vfork
        r = task_fork(f);
        if (r < 0) r = -ENOMEM;
        break;
    case 56: {                          // clone: без CLONE_THREAD — это fork (posix_spawn)
        if (a0 & 0x10000) { r = nosys(nr); break; }     // CLONE_THREAD — потоков нет
        u64 rsp = f->rsp;
        if (a1)
            f->rsp = a1;                // ребёнок — на своём стеке (копия кадра)
        r = task_fork(f);
        f->rsp = rsp;
        if (r < 0) r = -ENOMEM;
        break;
    }
    case 59: {                          // execve
        long e = do_execve(f, a0, a1, a2);
        if (e == 1)
            return (u64)(uptr)f;
        r = e;
        break;
    }
    case 60: case 231:                  // exit, exit_group
        return task_exit(f, (int)(a0 & 0xFF));
    case 61: {                          // wait4
        if (a1 && !user_ok(a1, 4)) { r = -EFAULT; break; }
        if (a3 && !user_ok(a3, 144)) { r = -EFAULT; break; }
        int st = 0;
        int w = task_wait_linux((int)a0, (int)a2, &st);
        if (w == -10) { r = -ECHILD; break; }
        if (w == 0) {
            if (a2 & 1) { r = 0; break; }           // WNOHANG
            return task_wait_input(f);
        }
        if (a1)
            *(int*)(uptr)a1 = st;
        if (a3)
            kzero((void*)(uptr)a3, 144);
        r = w;
        break;
    }
    case 62:                            // kill
        r = do_kill((int)a0, (int)a1);
        break;
    case 200: case 234: {               // tkill, tgkill
        int pid = nr == 200 ? (int)a0 : (int)a1, sig = nr == 200 ? (int)a1 : (int)a2;
        r = pid > 0 ? do_kill(pid, sig) : -EINVAL;
        break;
    }
    case 39: case 186:                  // getpid, gettid
        r = task_current_pid();
        break;
    case 110:                           // getppid
        r = task_parent_pid();
        break;
    case 109:                           // setpgid
        r = task_setpgid((int)a0, (int)a1) == 0 ? 0 : -ESRCH;
        break;
    case 111:                           // getpgrp
        r = task_pgid_of(0);
        break;
    case 121: case 124: {               // getpgid, getsid
        int g = task_pgid_of((int)a0);
        r = g < 0 ? -ESRCH : g;
        break;
    }
    case 112:                           // setsid
        task_setpgid(0, 0);
        r = task_current_pid();
        break;
    case 102: case 104: case 107: case 108:     // getuid, getgid, geteuid, getegid
    case 105: case 106: case 113: case 114: case 117: case 119:   // set*id
        r = 0;
        break;
    case 118: case 120:                 // getresuid, getresgid
        if (!user_ok(a0, 4) || !user_ok(a1, 4) || !user_ok(a2, 4)) { r = -EFAULT; break; }
        *(int*)(uptr)a0 = *(int*)(uptr)a1 = *(int*)(uptr)a2 = 0;
        r = 0;
        break;
    case 115:                           // getgroups
        r = 0;
        break;
    case 218:                           // set_tid_address
        r = task_current_pid();
        break;
    case 273: case 334:                 // set_robust_list, rseq
        r = nr == 273 ? 0 : -ENOSYS;
        break;
    case 202:                           // futex: один поток — ждать некого
        r = ((a1 & 0x7F) == 0) ? -EAGAIN : 0;
        break;
    case 24:                            // sched_yield
        f->rax = 0;
        return task_yield(f);
    case 204: {                         // sched_getaffinity
        if (a1 < 8 || !user_ok(a2, 8)) { r = -EINVAL; break; }
        *(u64*)(uptr)a2 = 1;
        r = 8;
        break;
    }
    case 97: case 302: {                // getrlimit, prlimit64
        u64 out = nr == 97 ? a1 : a3;
        int res = nr == 97 ? (int)a0 : (int)a1;
        if (nr == 302 && a0 != 0 && (int)a0 != task_current_pid()) { r = -ESRCH; break; }
        r = 0;
        if (!out)
            break;
        if (!user_ok(out, 16)) { r = -EFAULT; break; }
        u64* lim = (u64*)(uptr)out;
        u64 v = res == 3 ? 8ull << 20 : res == 7 ? MAX_FD : ~0ull;    // STACK, NOFILE
        lim[0] = lim[1] = v;
        break;
    }
    case 160:                           // setrlimit
        r = 0;
        break;

    // --- сигналы ---
    case 13:                            // rt_sigaction
        r = do_sigaction((int)a0, a1, a2);
        break;
    case 14:                            // rt_sigprocmask
        r = do_sigprocmask((int)a0, a1, a2);
        break;
    case 15:                            // rt_sigreturn
        return signal_return(f);
    case 127: {                         // rt_sigpending
        if (!user_ok(a0, 8)) { r = -EFAULT; break; }
        *(u64*)(uptr)a0 = sig_to_linux(task_sigstate()->pending);
        r = 0;
        break;
    }
    case 130: case 34: {                // rt_sigsuspend, pause
        struct sigstate* s = task_sigstate();
        if (!s->suspending) {
            s->saved_mask = s->blocked;
            if (nr == 130) {
                if (!user_ok(a0, 8)) { r = -EFAULT; break; }
                s->blocked = (u32)sig_to_ours(*(const u64*)(uptr)a0) & ~((1u << SIGKILL) | (1u << SIGSTOP));
            }
            s->suspending = 1;
        }
        return task_wait_input(f);      // сигнал прервёт ожидание: EINTR (signal.c)
    }
    case 131:                           // sigaltstack
        if (a1 && user_ok(a1, 24)) {
            kzero((void*)(uptr)a1, 24);
            ((int*)(uptr)a1)[2] = 2;    // SS_DISABLE
        }
        r = 0;
        break;
    case 37: case 38: case 36:          // alarm, setitimer, getitimer: таймеров нет
        r = 0;
        break;

    // --- время ---
    case 35: case 230: {                // nanosleep, clock_nanosleep
        u64 req = nr == 35 ? a0 : a2;
        long ms = ms_of_timespec(req);
        if (ms < 0) { r = -EFAULT; break; }
        if (nr == 230 && (a1 & 1)) {    // TIMER_ABSTIME
            long now = (long)time_now() * 1000;
            ms = ms > now ? ms - now : 0;
        }
        f->rax = 0;
        if (ms == 0)
            return task_yield(f);
        return task_sleep(f, (u32)ms);
    }
    case 228: case 229: {               // clock_gettime, clock_getres
        if (!user_ok(a1, 16)) { r = a1 ? -EFAULT : 0; break; }
        long* ts = (long*)(uptr)a1;
        u32 ticks = pit_ticks();
        if (nr == 229) {
            ts[0] = 0;
            ts[1] = 1000000000 / PIT_FREQ;
        } else if (a0 == 0 || a0 == 5 || a0 == 8) {        // REALTIME (+COARSE, TAI)
            ts[0] = (long)time_now();
            ts[1] = (long)(ticks % PIT_FREQ) * (1000000000 / PIT_FREQ);
        } else {                                            // MONOTONIC, BOOTTIME, CPUTIME
            ts[0] = (long)(ticks / PIT_FREQ);
            ts[1] = (long)(ticks % PIT_FREQ) * (1000000000 / PIT_FREQ);
        }
        r = 0;
        break;
    }
    case 96: {                          // gettimeofday
        if (a0) {
            if (!user_ok(a0, 16)) { r = -EFAULT; break; }
            long* tv = (long*)(uptr)a0;
            tv[0] = (long)time_now();
            tv[1] = (long)(pit_ticks() % PIT_FREQ) * (1000000 / PIT_FREQ);
        }
        if (a1 && user_ok(a1, 8))
            kzero((void*)(uptr)a1, 8);
        r = 0;
        break;
    }
    case 201:                           // time
        if (a0 && user_ok(a0, 8))
            *(long*)(uptr)a0 = (long)time_now();
        r = (long)time_now();
        break;
    case 100: {                         // times
        if (a0 && user_ok(a0, 32))
            kzero((void*)(uptr)a0, 32);
        r = (long)pit_ticks();
        break;
    }
    case 98:                            // getrusage
        if (!user_ok(a1, 144)) { r = -EFAULT; break; }
        kzero((void*)(uptr)a1, 144);
        r = 0;
        break;

    // --- система ---
    case 63: {                          // uname
        if (!user_ok(a0, 65 * 6)) { r = -EFAULT; break; }
        char* u = (char*)(uptr)a0;
        kzero(u, 65 * 6);
        put_str(u, "BpOS", 65);
        put_str(u + 65, "bpos", 65);
        put_str(u + 130, "3.9", 65);
        put_str(u + 195, BPOS_VERSION, 65);
        put_str(u + 260, "x86_64", 65);
        put_str(u + 325, "(none)", 65);
        r = 0;
        break;
    }
    case 99: {                          // sysinfo
        if (!user_ok(a0, 112)) { r = -EFAULT; break; }
        u8* b = (u8*)(uptr)a0;
        kzero(b, 112);
        *(long*)b = (long)(pit_ticks() / PIT_FREQ);
        *(u64*)(b + 32) = (u64)mem_total_pages() * 4096;
        *(u64*)(b + 40) = (u64)mem_free_pages() * 4096;
        int pids[MAX_TASKS];
        *(u16*)(b + 80) = (u16)task_list_pids(pids, MAX_TASKS);
        *(u32*)(b + 104) = 1;
        r = 0;
        break;
    }
    case 137: case 138: {               // statfs, fstatfs
        u64 out = a1;
        if (!user_ok(out, 120)) { r = -EFAULT; break; }
        u32 info[7];
        fs_info(info);
        long* b = (long*)(uptr)out;
        kzero(b, 120);
        b[0] = 0x42465334;              // «BFS4»
        b[1] = 4096;
        b[2] = (long)(info[4] / 4);
        b[3] = b[4] = (long)((info[4] - info[3]) / 4);
        b[5] = (long)info[2];
        b[6] = (long)(info[2] - info[0] - info[1]);
        b[8] = 27;                      // длина имени
        b[9] = 4096;
        r = 0;
        break;
    }
    case 158: {                         // arch_prctl
        if (a0 == 0x1002) {             // ARCH_SET_FS
            task_set_fs_base(a1);
            r = 0;
        } else if (a0 == 0x1003) {      // ARCH_GET_FS
            if (!user_ok(a1, 8)) { r = -EFAULT; break; }
            *(u64*)(uptr)a1 = task_fs_base();
            r = 0;
        } else {
            r = -EINVAL;
        }
        break;
    }
    case 318: {                         // getrandom
        u64 len = a1 > 256 ? 256 : a1;
        if (!user_ok(a0, len)) { r = -EFAULT; break; }
        u8* b = (u8*)(uptr)a0;
        for (u64 i = 0; i < len; i++)
            b[i] = (u8)(rnd64() >> 24);
        r = (long)len;
        break;
    }
    case 332:                           // statx: musl перейдёт на fstatat
    case 435:                           // clone3: musl перейдёт на clone
        r = -ENOSYS;
        break;
    case 157:                           // prctl
        r = 0;
        break;
    default:
        r = nosys(nr);
    }
    if (wait)
        return task_wait_input(f);      // повторить вызов, когда появятся данные / место
    f->rax = (u64)r;
    return (u64)(uptr)f;
}
