#ifndef BPOS_LIBBP_H
#define BPOS_LIBBP_H

// Мини-библиотека для программ BpOS: системные вызовы (int 0x80),
// строки, куча, форматированный вывод, клавиши и управление экраном.

#include "keys.h"

typedef unsigned long long u64;
typedef unsigned int       u32;
typedef unsigned char      u8;

// --- системные вызовы ---
#define SYS_EXIT    0
#define SYS_WRITE   1
#define SYS_YIELD   2
#define SYS_SLEEP   3
#define SYS_GETPID  4
#define SYS_UPTIME  5
#define SYS_READ    6
#define SYS_OPEN    7
#define SYS_CLOSE   8
#define SYS_UNLINK  9
#define SYS_READDIR 10
#define SYS_SBRK    11
#define SYS_PIPE    16
#define SYS_DUP2    17
#define SYS_CHDIR   18
#define SYS_GETCWD  19
#define SYS_MKDIR   20
#define SYS_RMDIR   21
#define SYS_RENAME  22
#define SYS_STAT    23
#define SYS_ISATTY  24
#define SYS_TIME    25
#define SYS_BEEP    26
#define SYS_KLOG    27
#define SYS_SOCKET  28
#define SYS_CONNECT 29
#define SYS_SENDTO  30
#define SYS_RECVFROM 31
#define SYS_RESOLVE 32
#define SYS_PING    33
#define SYS_NETINFO 34
#define SYS_SPAWN   35
#define SYS_WAIT    36
#define SYS_KILL    37
#define SYS_LISTEN  38
#define SYS_ACCEPT  39
#define SYS_POLL    40
#define SYS_OPENPTY 41
#define SYS_SETFG   42
#define SYS_SYSINFO 43
#define SYS_SYSCTL  44
#define SYS_SIGACTION 45
#define SYS_SIGRETURN 46
#define SYS_FORK    47
#define SYS_EXEC    48
#define SYS_MMAP    49
#define SYS_MUNMAP  50

#define STDIN  0
#define STDOUT 1
#define STDERR 2
#define READ_NONBLOCK 0x100             // read(STDIN | READ_NONBLOCK, ...) — не ждать

#define O_RDONLY 0x000
#define O_WRONLY 0x001
#define O_RDWR   0x002
#define O_CREAT  0x040
#define O_TRUNC  0x200
#define O_APPEND 0x400

void  exit(int code) __attribute__((noreturn));
long  write(int fd, const void* buf, u64 len);
long  read(int fd, void* buf, u64 len);   // stdin: ждёт клавиш (0 — Ctrl+D)
int   open(const char* name, int flags);  // fd >= 3 или < 0
int   close(int fd);                      // запись на диск — здесь
int   unlink(const char* name);
typedef struct {
    char name[32];
    u32  size;
    u32  is_dir;
    u32  mtime;                         // время изменения, секунды Unix
} dirent;

typedef struct {
    u32 size;
    u32 is_dir;
    u32 mtime;
} stat_t;

// перебор каталога: it = 0; while ((it = readdir(path, it, &de)) > 0) {...}
int   readdir(const char* path, int it, dirent* de);   // >0 — следующий it, 0 — конец, <0 — ошибка
int   stat(const char* path, stat_t* st);            // 0 или <0 (нет такого)
int   isatty(int fd);
u32   time(void);                       // секунды Unix (часы RTC, UTC)
void  beep(u32 freq, u32 ms);           // звук PC speaker, не ждёт окончания (0 — тишина)
void  klog(const char* msg);            // строка в журнал ядра (dmesg, COM1)

typedef struct {
    u32 year, month, day, hour, min, sec, wday;     // wday: 0 — воскресенье
} tm_t;
void  gmtime_lite(u32 t, tm_t* tm);
void  format_date(u32 t, char out[20]); // "YYYY-MM-DD HH:MM:SS"

// --- сеть ---
// Адреса IPv4 — u32 в порядке хоста: 10.0.2.2 = 0x0A000202.
#define SOCK_TCP 1
#define SOCK_UDP 2
#define EAGAIN_ (-100)                  // read с READ_NONBLOCK: данных пока нет (и на терминале)
#define NET_E_TIMEOUT (-20)
#define NET_E_REFUSED (-21)
#define NET_E_RESET   (-22)
#define NET_E_UNREACH (-23)
#define NET_E_DOWN    (-24)

typedef struct {
    u32 up, configured;
    u32 ip, mask, gw, dns;
    u8  mac[8];
    u32 rx_packets, tx_packets, rx_bytes, tx_bytes;
} net_info;

int   socket(int type);                 // fd или <0
int   connect(int fd, u32 ip, u32 port);    // TCP: ждёт соединения; UDP: адресат по умолчанию
long  sendto(int fd, const void* buf, u64 len, u32 ip, u32 port);
long  recvfrom(int fd, void* buf, u64 len, u32* ip, u32* port);   // ждёт датаграмму
int   resolve(const char* name, u32* ip);   // DNS (или "10.0.2.2"); 0 / <0
int   ping(u32 ip, u32 seq, u32* rtt_us);   // 0 — ответ, <0 — таймаут (1 с)
int   netinfo(net_info* info);
int   ip_parse(const char* s, u32* ip);
void  ip_format(u32 ip, char out[16]);
#define NET_E_INUSE (-27)
int   listen(int fd, u32 port);         // TCP-сокет -> LISTEN; 0 / <0
int   accept(int fd, u32* ip, u32* port);   // ждёт соединения -> новый fd;
                                        // accept(fd | READ_NONBLOCK, ...) — EAGAIN_, если нет

// --- процессы ---
// spawn: argv с нулём в конце; fds[3] — какие дескрипторы стать 0/1/2 ребёнка
// (-1 или fds = 0 — свои 0/1/2); каталог — текущий
#define WNOHANG   1
#define WUNTRACED 2                     // wait вернёт 1, если ребёнок остановлен (*status = сигнал)
int   spawn(const char* path, char** argv, const int fds[3]);   // pid или <0
int   wait(int pid, int* status, int flags);    // 0, 1 (WUNTRACED, остановлен), EAGAIN_ (WNOHANG,
                                                // жив), EINTR, <0 — не ребёнок
// --- сигналы ---
// Действие по умолчанию: HUP INT PIPE TERM KILL — завершить (код -номер),
// STOP TSTP — остановить, CONT — продолжить, CHLD — ничего.
// Обработчик fn(sig) вызывается «посреди» программы; ждущий read/wait/poll/accept
// после него вернёт EINTR (с SA_RESTART — продолжит ждать). getkey() тогда вернёт 0.
#define SIGHUP   1
#define SIGINT   2                      // Ctrl+C
#define SIGKILL  9                      // не перехватывается
#define SIGPIPE  13                     // запись в канал без читателей
#define SIGTERM  15                     // kill по умолчанию в sh
#define SIGCHLD  17                     // ребёнок завершился или остановился
#define SIGCONT  18                     // продолжить (fg, bg)
#define SIGSTOP  19                     // остановить (не перехватывается)
#define SIGTSTP  20                     // Ctrl+Z
#define EINTR    (-4)
#define SA_RESTART 1
typedef void (*sighandler_t)(int);
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
sighandler_t signal(int sig, sighandler_t fn);              // -> прежний обработчик
sighandler_t sigaction(int sig, sighandler_t fn, int flags);
int   kill(int pid, int sig);           // 0 или <0 (нет процесса)

// fork: копия процесса (страницы общие до первой записи) — родителю pid ребёнка, ребёнку 0.
// exec: заменить программу в этом процессе (pid, дескрипторы, каталог остаются);
// возвращается только при ошибке
int   fork(void);
int   exec(const char* path, char** argv);

// mmap: файл или память в адресное пространство; страницы — по требованию
#define PROT_READ   1
#define PROT_WRITE  2
#define MAP_SHARED  1                   // изменения видны другим (и попадают в файл)
#define MAP_PRIVATE 2                   // своя копия
#define MAP_ANON    0x20                // без файла: нули
#define MAP_FAILED  ((void*)-1)
void* mmap(void* addr, u64 len, int prot, int flags, int fd, u64 off);   // MAP_FAILED — ошибка
int   munmap(void* addr, u64 len);      // снять область целиком (addr — её начало)
const char* signame(int sig);           // "INT", "TERM", ...
int   signum(const char* name);         // "INT", "SIGINT", "2" -> 2; -1 — нет такого

// poll: ждать, пока один из дескрипторов будет готов; -> число готовых, 0 — срок
// вышел (timeout_ms < 0 — ждать всегда, 0 — только проверить)
#define POLLIN   1                      // можно читать (данные, конец потока, соединение для accept)
#define POLLOUT  2                      // можно писать
#define POLLHUP  4                      // другая сторона закрыла
#define POLLNVAL 8                      // нет такого дескриптора
typedef struct {
    int   fd;
    short events, revents;
} pollfd;
int   poll(pollfd* fds, int n, int timeout_ms);

// терминалы: openpty -> fds[0] мастер (его пишет и читает сервер), fds[1] — подчинённый
// (stdin/stdout программы). setfg(fd, pids, n) — группа переднего плана терминала:
// только она читает ввод, Ctrl+C убивает её; setfg(fd, 0, 0) — «Ctrl+C мне байтом 3» (шелл)
int   openpty(int fds[2]);
int   setfg(int fd, const int* pids, int n);

// сведения о системе (ps, mem, df, dmesg, version)
#define SI_PROC    1                    // arg — слот: 0 — есть, -1 — пусто, -2 — конец
#define SI_MEM     2                    // u32[3]: страниц всего, свободно, размер страницы
#define SI_DISK    3                    // u32[7]: файлов, каталогов, макс. записей, КБ занято, КБ всего,
                                        //         размер блока, макс. файл (КБ)
#define SI_KLOG    4                    // arg — позиция; -> байт скопировано, 0 — конец
#define SI_VERSION 5
#define SI_FSCK    6                    // arg — исправлять; отчёт текстом в buf; -> число проблем
typedef struct {
    int  pid, parent, state;            // state: 1 ready, 2 run, 3 sleep, 4 zombie, 5 input
    u32  ticks, mem;                    // процессорное время (тики), куча (байт)
    char name[16];
} proc_info;
long  sysinfo(int what, u64 arg, void* buf, u64 len);
#define SYSCTL_REBOOT 1
#define SYSCTL_HALT   2
#define SYSCTL_GUI    3                 // рабочий стол: включить / выключить
#define SYSCTL_DHCP   4
int   sysctl(int op);
int   pipe(int fds[2]);
int   dup2(int oldfd, int newfd);
int   chdir(const char* path);
int   getcwd(char* buf, u64 len);
int   mkdir(const char* path);
int   rmdir(const char* path);
int   rename(const char* oldp, const char* newp);
const char* strerror(int err);                     // текст ошибки ФС (коды < 0)
void* sbrk(long incr);                    // (void*)-1 — нет памяти
void  yield(void);
void  sleep_ms(u64 ms);
int   getpid(void);
u64   uptime_ticks(void);                 // 100 тиков в секунду

// --- строки и память ---
u64   strlen(const char* s);
int   strcmp(const char* a, const char* b);
char* strcpy(char* d, const char* s);
void* memcpy(void* d, const void* s, u64 n);
void* memmove(void* d, const void* s, u64 n);
void* memset(void* d, int c, u64 n);
int   atoi(const char* s);

void* malloc(u64 n);
void  free(void* p);
void* realloc(void* p, u64 n);

// --- вывод ---
void  print(const char* s);
void  print_num(u64 n);
int   printf(const char* fmt, ...);       // %s %d %u %x %c %%, ширина: %5d %-8s %08x
int   fdprintf(int fd, const char* fmt, ...);
int   snprintf(char* buf, u64 size, const char* fmt, ...);   // длина без обрезки

// --- ввод ---
int   getkey(void);                       // ждать клавишу (коды из keys.h), -1 — EOF
int   poll_key(void);                     // клавиша или -1, если не нажата
long  readline(char* buf, u64 max);       // строка с эхом и Backspace; -1 — EOF

// построчное чтение из файла/канала/stdin (без эха): длина строки без '\n' или -1 (EOF)
typedef struct {
    int  fd;
    int  len, pos, eof;
    char buf[1024];
} reader;
void  reader_init(reader* r, int fd);
long  reader_line(reader* r, char* out, u64 max);
int   open_input(int argc, char** argv, int i);   // fd файла argv[i] или STDIN, если аргументов нет

// --- экран (ANSI) 80x25, координаты с 0 ---
#define SCREEN_W 80
#define SCREEN_H 25
enum { BLACK, RED, GREEN, YELLOW, BLUE, MAGENTA, CYAN, WHITE };
void  clear_screen(void);
void  goto_xy(int x, int y);
void  set_color(int fg, int bg, int bright);
void  reset_color(void);
void  show_cursor(int on);

#endif
