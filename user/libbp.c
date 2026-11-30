// ============================================
// BpOS — мини-библиотека программ пользователя
// ============================================

#include "libbp.h"

static u64 syscall3(u64 n, u64 a, u64 b, u64 c) {
    u64 ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c)
                     : "memory");
    return ret;
}

void exit(int code) {
    syscall3(SYS_EXIT, (u64)code, 0, 0);
    for (;;) {}
}

long write(const char* buf, u64 len) {
    return (long)syscall3(SYS_WRITE, (u64)buf, len, 0);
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

void print(const char* s) {
    u64 n = 0;
    while (s[n])
        n++;
    write(s, n);
}

void print_num(u64 v) {
    char buf[21];
    int i = 20;
    buf[i] = 0;
    do {
        buf[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    print(&buf[i]);
}
