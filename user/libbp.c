// ============================================
// BpOS — мини-библиотека программ пользователя
// ============================================

#include <stdarg.h>
#include "libbp.h"

// --- системные вызовы ---
// int 0x80 обязательно 2-байтовой инструкцией: ядро перезапускает
// ждущий read, перематывая rip на 2 байта назад.

static u64 syscall3(u64 n, u64 a, u64 b, u64 c) {
    u64 ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c)
                     : "memory");
    return ret;
}

static u64 syscall5(u64 n, u64 a, u64 b, u64 c, u64 d, u64 e) {
    u64 ret;
    register u64 r10 __asm__("r10") = d;
    register u64 r8 __asm__("r8") = e;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8)
                     : "memory");
    return ret;
}

void exit(int code) {
    syscall3(SYS_EXIT, (u64)code, 0, 0);
    for (;;) {}
}

// ядро может принять только часть (канал на 4 КБ, сокет) — дописываем остаток,
// как блокирующая запись в Unix; ошибка — сразу
long write(int fd, const void* buf, u64 len) {
    const char* p = (const char*)buf;
    u64 done = 0;
    while (done < len) {
        u64 chunk = len - done;
        if (chunk > 65536)
            chunk = 65536;              // предел ядра за один вызов
        long n = (long)syscall3(SYS_WRITE, (u64)fd, (u64)(p + done), chunk);
        if (n <= 0)
            return done ? (long)done : n;
        done += (u64)n;
    }
    return (long)done;
}

long read(int fd, void* buf, u64 len) {
    return (long)syscall3(SYS_READ, (u64)fd, (u64)buf, len);
}

int open(const char* name, int flags) {
    return (int)syscall3(SYS_OPEN, (u64)name, (u64)flags, 0);
}

int close(int fd) {
    return (int)syscall3(SYS_CLOSE, (u64)fd, 0, 0);
}

int unlink(const char* name) {
    return (int)syscall3(SYS_UNLINK, (u64)name, 0, 0);
}

int stat(const char* path, stat_t* st) {
    return (int)syscall3(SYS_STAT, (u64)path, (u64)st, 0);
}

u32 time(void) {
    return (u32)syscall3(SYS_TIME, 0, 0, 0);
}

void beep(u32 freq, u32 ms) {
    syscall3(SYS_BEEP, freq, ms, 0);
}

void klog(const char* msg) {
    syscall3(SYS_KLOG, (u64)msg, strlen(msg), 0);
}

// дата из секунд Unix (алгоритм «civil from days», только целые)
void gmtime_lite(u32 t, tm_t* tm) {
    u32 days = t / 86400, rem = t % 86400;
    tm->hour = rem / 3600;
    tm->min = rem / 60 % 60;
    tm->sec = rem % 60;
    tm->wday = (days + 4) % 7;          // 1970-01-01 — четверг
    int z = (int)days + 719468;
    int era = z / 146097;
    int doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    tm->day = (u32)(doy - (153 * mp + 2) / 5 + 1);
    tm->month = (u32)(mp < 10 ? mp + 3 : mp - 9);
    tm->year = (u32)(yoe + era * 400 + (tm->month <= 2));
}

static void two(char* p, u32 v) {
    p[0] = (char)('0' + v / 10 % 10);
    p[1] = (char)('0' + v % 10);
}

void format_date(u32 t, char out[20]) {
    tm_t tm;
    gmtime_lite(t, &tm);
    two(out, tm.year / 100);
    two(out + 2, tm.year % 100);
    out[4] = '-';
    two(out + 5, tm.month);
    out[7] = '-';
    two(out + 8, tm.day);
    out[10] = ' ';
    two(out + 11, tm.hour);
    out[13] = ':';
    two(out + 14, tm.min);
    out[16] = ':';
    two(out + 17, tm.sec);
    out[19] = 0;
}

int socket(int type) {
    return (int)syscall3(SYS_SOCKET, (u64)type, 0, 0);
}

int connect(int fd, u32 ip, u32 port) {
    return (int)syscall3(SYS_CONNECT, (u64)fd, ip, port);
}

long sendto(int fd, const void* buf, u64 len, u32 ip, u32 port) {
    return (long)syscall5(SYS_SENDTO, (u64)fd, (u64)buf, len, ip, port);
}

long recvfrom(int fd, void* buf, u64 len, u32* ip, u32* port) {
    u32 src[2] = { 0, 0 };
    long r = (long)syscall5(SYS_RECVFROM, (u64)fd, (u64)buf, len, (u64)src, 0);
    if (ip) *ip = src[0];
    if (port) *port = src[1];
    return r;
}

int resolve(const char* name, u32* ip) {
    return (int)syscall3(SYS_RESOLVE, (u64)name, (u64)ip, 0);
}

int ping(u32 ip, u32 seq, u32* rtt_us) {
    return (int)syscall3(SYS_PING, ip, seq, (u64)rtt_us);
}

int listen(int fd, u32 port) {
    return (int)syscall3(SYS_LISTEN, (u64)fd, port, 0);
}

int accept(int fd, u32* ip, u32* port) {
    u32 src[2] = { 0, 0 };
    int r = (int)syscall3(SYS_ACCEPT, (u64)fd, (u64)src, 0);
    if (ip) *ip = src[0];
    if (port) *port = src[1];
    return r;
}

int spawn(const char* path, char** argv, const int fds[3]) {
    return (int)syscall3(SYS_SPAWN, (u64)path, (u64)argv, (u64)fds);
}

int wait(int pid, int* status, int flags) {
    return (int)syscall3(SYS_WAIT, (u64)pid, (u64)status, (u64)flags);
}

static u64 syscall6(u64 n, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
    u64 ret;
    register u64 r10 __asm__("r10") = d;
    register u64 r8 __asm__("r8") = e;
    register u64 r9 __asm__("r9") = f;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "memory");
    return ret;
}

int fork(void) {
    return (int)syscall3(SYS_FORK, 0, 0, 0);
}

int exec(const char* path, char** argv) {
    return (int)syscall3(SYS_EXEC, (u64)path, (u64)argv, 0);
}

void* mmap(void* addr, u64 len, int prot, int flags, int fd, u64 off) {
    long r = (long)syscall6(SYS_MMAP, (u64)addr, len, (u64)prot, (u64)flags, (u64)fd, off);
    return r < 0 ? MAP_FAILED : (void*)r;
}

int munmap(void* addr, u64 len) {
    return (int)syscall3(SYS_MUNMAP, (u64)addr, len, 0);
}

int kill(int pid, int sig) {
    return (int)syscall3(SYS_KILL, (u64)pid, (u64)sig, 0);
}

extern void __sigreturn(void);          // crt0.asm

sighandler_t sigaction(int sig, sighandler_t fn, int flags) {
    return (sighandler_t)syscall5(SYS_SIGACTION, (u64)sig, (u64)fn, (u64)flags, (u64)__sigreturn, 0);
}

sighandler_t signal(int sig, sighandler_t fn) {
    return sigaction(sig, fn, 0);
}

static const char* const sig_names[] = {
    0, "HUP", "INT", 0, 0, 0, 0, 0, 0, "KILL", 0, 0, 0, "PIPE", 0, "TERM", 0, "CHLD", "CONT",
    "STOP", "TSTP",
};

const char* signame(int sig) {
    if (sig > 0 && sig < (int)(sizeof(sig_names) / sizeof(sig_names[0])) && sig_names[sig])
        return sig_names[sig];
    return "?";
}

int signum(const char* name) {
    if (name[0] >= '0' && name[0] <= '9')
        return atoi(name);
    if (name[0] == 'S' && name[1] == 'I' && name[2] == 'G')
        name += 3;
    for (int i = 1; i < (int)(sizeof(sig_names) / sizeof(sig_names[0])); i++)
        if (sig_names[i] && !strcmp(sig_names[i], name))
            return i;
    return -1;
}

int poll(pollfd* fds, int n, int timeout_ms) {
    return (int)syscall3(SYS_POLL, (u64)fds, (u64)n, (u64)(long)timeout_ms);
}

int openpty(int fds[2]) {
    return (int)syscall3(SYS_OPENPTY, (u64)fds, 0, 0);
}

int setfg(int fd, const int* pids, int n) {
    return (int)syscall3(SYS_SETFG, (u64)fd, (u64)pids, (u64)n);
}

long sysinfo(int what, u64 arg, void* buf, u64 len) {
    return (long)syscall5(SYS_SYSINFO, (u64)what, arg, (u64)buf, len, 0);
}

int sysctl(int op) {
    return (int)syscall3(SYS_SYSCTL, (u64)op, 0, 0);
}

int netinfo(net_info* info) {
    return (int)syscall3(SYS_NETINFO, (u64)info, 0, 0);
}

int ip_parse(const char* s, u32* ip) {
    u32 v = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9')
            return -1;
        u32 b = 0;
        while (*s >= '0' && *s <= '9') {
            b = b * 10 + (u32)(*s - '0');
            if (b > 255)
                return -1;
            s++;
        }
        v = (v << 8) | b;
        if (part < 3 && *s++ != '.')
            return -1;
    }
    if (*s)
        return -1;
    *ip = v;
    return 0;
}

void ip_format(u32 ip, char out[16]) {
    int n = 0;
    for (int i = 3; i >= 0; i--) {
        u32 b = (ip >> (i * 8)) & 0xFF;
        if (b >= 100) out[n++] = (char)('0' + b / 100);
        if (b >= 10) out[n++] = (char)('0' + b / 10 % 10);
        out[n++] = (char)('0' + b % 10);
        if (i)
            out[n++] = '.';
    }
    out[n] = 0;
}

int isatty(int fd) {
    return (int)syscall3(SYS_ISATTY, (u64)fd, 0, 0);
}

int pipe(int fds[2]) {
    return (int)syscall3(SYS_PIPE, (u64)fds, 0, 0);
}

int dup2(int oldfd, int newfd) {
    return (int)syscall3(SYS_DUP2, (u64)oldfd, (u64)newfd, 0);
}

int chdir(const char* path) {
    return (int)syscall3(SYS_CHDIR, (u64)path, 0, 0);
}

int getcwd(char* buf, u64 len) {
    return (int)syscall3(SYS_GETCWD, (u64)buf, len, 0);
}

int mkdir(const char* path) {
    return (int)syscall3(SYS_MKDIR, (u64)path, 0, 0);
}

int rmdir(const char* path) {
    return (int)syscall3(SYS_RMDIR, (u64)path, 0, 0);
}

int rename(const char* oldp, const char* newp) {
    return (int)syscall3(SYS_RENAME, (u64)oldp, (u64)newp, 0);
}

const char* strerror(int err) {
    switch (err) {
    case -2:  return "file too large";
    case -3:  return "disk full";
    case -4:  return "bad name";
    case -5:  return "out of memory";
    case -7:  return "no such file or directory";
    case -8:  return "not a directory";
    case -9:  return "is a directory";
    case -10: return "directory not empty";
    case -11: return "already exists";
    case -20: return "timed out";
    case -21: return "connection refused";
    case -22: return "connection reset";
    case -23: return "host unreachable / not found";
    case -24: return "network is down";
    case -25: return "out of memory";
    case -26: return "invalid argument";
    case -27: return "port already in use";
    default:  return "error";
    }
}

int readdir(const char* path, int it, dirent* de) {
    return (int)syscall3(SYS_READDIR, (u64)path, (u64)it, (u64)de);
}

void* sbrk(long incr) {
    return (void*)syscall3(SYS_SBRK, (u64)incr, 0, 0);
}

void yield(void) {
    syscall3(SYS_YIELD, 0, 0, 0);
}

void sleep_ms(u64 ms) {
    syscall3(SYS_SLEEP, ms, 0, 0);
}

int getpid(void) {
    return (int)syscall3(SYS_GETPID, 0, 0, 0);
}

u64 uptime_ticks(void) {
    return syscall3(SYS_UPTIME, 0, 0, 0);
}

// --- строки и память ---

u64 strlen(const char* s) {
    u64 n = 0;
    while (s[n])
        n++;
    return n;
}

int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (u8)*a - (u8)*b;
}

char* strcpy(char* d, const char* s) {
    char* r = d;
    while ((*d++ = *s++)) {}
    return r;
}

void* memcpy(void* d, const void* s, u64 n) {
    u8* dd = (u8*)d;
    const u8* ss = (const u8*)s;
    for (u64 i = 0; i < n; i++)
        dd[i] = ss[i];
    return d;
}

void* memmove(void* d, const void* s, u64 n) {
    u8* dd = (u8*)d;
    const u8* ss = (const u8*)s;
    if (dd < ss) {
        for (u64 i = 0; i < n; i++)
            dd[i] = ss[i];
    } else {
        for (u64 i = n; i > 0; i--)
            dd[i - 1] = ss[i - 1];
    }
    return d;
}

void* memset(void* d, int c, u64 n) {
    u8* dd = (u8*)d;
    for (u64 i = 0; i < n; i++)
        dd[i] = (u8)c;
    return d;
}

int atoi(const char* s) {
    int sign = 1, v = 0;
    if (*s == '-') {
        sign = -1;
        s++;
    }
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    return sign * v;
}

// --- куча: список свободных блоков (как в K&R) поверх sbrk ---
// Блок = заголовок 16 байт + данные кратно 16. Свободные блоки
// упорядочены по адресу, соседние склеиваются при free.

typedef struct block {
    struct block* next;
    u64 units;                          // размер в 16-байтовых единицах, вместе с заголовком
} block;

static block base;
static block* freep = 0;

static block* morecore(u64 units) {
    if (units < 256)
        units = 256;                    // не меньше 4 КБ за раз
    void* p = sbrk((long)(units * sizeof(block)));
    if (p == (void*)-1)
        return 0;
    block* b = (block*)p;
    b->units = units;
    free((void*)(b + 1));
    return freep;
}

void* malloc(u64 n) {
    if (n == 0)
        return 0;
    u64 units = (n + sizeof(block) - 1) / sizeof(block) + 1;
    if (!freep) {
        base.next = freep = &base;
        base.units = 0;
    }
    block* prev = freep;
    for (block* b = prev->next;; prev = b, b = b->next) {
        if (b->units >= units) {
            if (b->units == units) {
                prev->next = b->next;
            } else {                    // отрезаем хвост
                b->units -= units;
                b += b->units;
                b->units = units;
            }
            freep = prev;
            return (void*)(b + 1);
        }
        if (b == freep && !(b = morecore(units)))
            return 0;
    }
}

void free(void* p) {
    if (!p)
        return;
    block* b = (block*)p - 1;
    block* q = freep;
    for (; !(b > q && b < q->next); q = q->next)
        if (q >= q->next && (b > q || b < q->next))
            break;                      // b на краю списка
    if (b + b->units == q->next) {      // склеить с правым соседом
        b->units += q->next->units;
        b->next = q->next->next;
    } else {
        b->next = q->next;
    }
    if (q + q->units == b) {            // склеить с левым соседом
        q->units += b->units;
        q->next = b->next;
    } else {
        q->next = b;
    }
    freep = q;
}

void* realloc(void* p, u64 n) {
    if (!p)
        return malloc(n);
    if (n == 0) {
        free(p);
        return 0;
    }
    block* b = (block*)p - 1;
    u64 have = (b->units - 1) * sizeof(block);
    if (have >= n)
        return p;
    void* q = malloc(n);
    if (!q)
        return 0;
    memcpy(q, p, have);
    free(p);
    return q;
}

// --- вывод ---

void print(const char* s) {
    write(STDOUT, s, strlen(s));
}

void print_num(u64 v) {
    printf("%u", (unsigned)v);
}

// printf пишет через буфер, чтобы не дёргать ядро на каждый символ;
// snprintf — в строку (str_dst), fdprintf — в любой дескриптор
static char outbuf[256];
static int outlen = 0;
static int out_fd = STDOUT;
static char* str_dst = 0;
static u64 str_cap = 0, str_len = 0;

static void out_flush(void) {
    if (outlen) {
        write(out_fd, outbuf, (u64)outlen);
        outlen = 0;
    }
}

static void out_char(char c) {
    if (str_dst) {
        if (str_len + 1 < str_cap)
            str_dst[str_len] = c;
        str_len++;
        return;
    }
    if (outlen == (int)sizeof(outbuf))
        out_flush();
    outbuf[outlen++] = c;
}

static void out_padded(const char* s, int len, int width, int left, char pad) {
    if (!left)
        for (int i = len; i < width; i++)
            out_char(pad);
    for (int i = 0; i < len; i++)
        out_char(s[i]);
    if (left)
        for (int i = len; i < width; i++)
            out_char(' ');
}

static void vfmt(const char* fmt, va_list ap);

int printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    out_fd = STDOUT;
    vfmt(fmt, ap);
    va_end(ap);
    out_flush();
    return 0;
}

int fdprintf(int fd, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    out_flush();
    out_fd = fd;
    vfmt(fmt, ap);
    va_end(ap);
    out_flush();
    out_fd = STDOUT;
    return 0;
}

int snprintf(char* buf, u64 size, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    str_dst = buf;
    str_cap = size;
    str_len = 0;
    vfmt(fmt, ap);
    va_end(ap);
    if (size)
        buf[str_len < size ? str_len : size - 1] = 0;
    str_dst = 0;
    return (int)str_len;
}

static void vfmt(const char* fmt, va_list ap) {
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            out_char(*fmt);
            continue;
        }
        fmt++;
        int left = 0, width = 0;
        char pad = ' ';
        if (*fmt == '-') {
            left = 1;
            fmt++;
        }
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9')
            width = width * 10 + (*fmt++ - '0');
        char tmp[24];
        int n = 0;
        switch (*fmt) {
        case 's': {
            const char* s = va_arg(ap, const char*);
            if (!s)
                s = "(null)";
            out_padded(s, (int)strlen(s), width, left, ' ');
            break;
        }
        case 'c':
            tmp[0] = (char)va_arg(ap, int);
            out_padded(tmp, 1, width, left, ' ');
            break;
        case 'd': case 'u': case 'x': {
            u64 v;
            int neg = 0;
            if (*fmt == 'd') {
                long sv = va_arg(ap, int);
                if (sv < 0) {
                    neg = 1;
                    sv = -sv;
                }
                v = (u64)sv;
            } else {
                v = va_arg(ap, unsigned);
            }
            u64 basev = *fmt == 'x' ? 16 : 10;
            char digits[24];
            int k = 0;
            do {
                u64 d = v % basev;
                digits[k++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
                v /= basev;
            } while (v);
            if (neg)
                tmp[n++] = '-';
            while (k)
                tmp[n++] = digits[--k];
            out_padded(tmp, n, width, left, pad);
            break;
        }
        case '%':
            out_char('%');
            break;
        case 0:
            fmt--;
            break;
        default:
            out_char('%');
            out_char(*fmt);
        }
    }
}

// --- ввод ---

int getkey(void) {
    u8 c;
    long n = read(STDIN, &c, 1);
    if (n == EINTR)
        return 0;                       // ожидание прервал сигнал (есть обработчик)
    return n == 1 ? c : -1;
}

int poll_key(void) {
    u8 c;
    long n = read(STDIN | READ_NONBLOCK, &c, 1);
    return n == 1 ? c : -1;
}

// эхо набора — в stderr (терминал), чтобы не попасть в канал или файл stdout
long readline(char* buf, u64 max) {
    u64 n = 0;
    for (;;) {
        int c = getkey();
        if (c < 0) {
            if (n == 0)
                return -1;
            break;
        }
        if (c == KEY_ENTER) {
            write(STDERR, "\n", 1);
            break;
        }
        if (c == KEY_BACKSPACE) {
            if (n > 0) {
                n--;
                write(STDERR, "\b \b", 3);
            }
            continue;
        }
        if (c >= 32 && c < 127 && n + 1 < max) {
            char ch = (char)c;
            buf[n++] = ch;
            write(STDERR, &ch, 1);
        }
    }
    buf[n] = 0;
    return (long)n;
}

// --- экран (ANSI) ---

void clear_screen(void) {
    print("\x1b[0m\x1b[2J\x1b[H");
}

void goto_xy(int x, int y) {
    printf("\x1b[%d;%dH", y + 1, x + 1);
}

void set_color(int fg, int bg, int bright) {
    printf("\x1b[%s3%d;4%dm", bright ? "1;" : "0;", fg, bg);
}

void reset_color(void) {
    print("\x1b[0m");
}

void show_cursor(int on) {
    print(on ? "\x1b[?25h" : "\x1b[?25l");
}

// --- построчное чтение ---

void reader_init(reader* r, int fd) {
    r->fd = fd;
    r->len = r->pos = r->eof = 0;
}

long reader_line(reader* r, char* out, u64 max) {
    if (r->fd == STDIN && isatty(STDIN))
        return readline(out, max);      // с клавиатуры — с эхом и Backspace
    u64 n = 0;
    int got = 0;
    for (;;) {
        if (r->pos == r->len) {
            if (r->eof)
                break;
            long k = read(r->fd, r->buf, sizeof(r->buf));
            if (k <= 0) {
                r->eof = 1;
                break;
            }
            r->len = (int)k;
            r->pos = 0;
        }
        char c = r->buf[r->pos++];
        got = 1;
        if (c == '\n')
            break;
        if (c != '\r' && n + 1 < max)
            out[n++] = c;
    }
    out[n] = 0;
    return got ? (long)n : -1;
}

int open_input(int argc, char** argv, int i) {
    if (i >= argc)
        return STDIN;
    return open(argv[i], O_RDONLY);
}
