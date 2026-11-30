#ifndef BPOS_LIBBP_H
#define BPOS_LIBBP_H

// Мини-библиотека для программ BpOS: обёртки над int 0x80.
// Номер вызова — в rax, аргументы — rdi, rsi, rdx, результат — rax.

typedef unsigned long long u64;

#define SYS_EXIT   0
#define SYS_WRITE  1
#define SYS_YIELD  2
#define SYS_SLEEP  3
#define SYS_GETPID 4
#define SYS_UPTIME 5

void  exit(int code) __attribute__((noreturn));
long  write(const char* buf, u64 len);
void  yield(void);
void  sleep_ms(u64 ms);
int   getpid(void);
u64   uptime_ticks(void);           // тики PIT, 100 в секунду

void  print(const char* s);
void  print_num(u64 n);

#endif
