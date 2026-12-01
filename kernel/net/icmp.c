// ============================================
// BpOS — ICMP: ответ на ping и собственный ping для программ
// У каждой задачи (по слоту) один ожидающий echo-запрос; системный
// вызов ping повторяется, пока не придёт ответ или не выйдет 1 с.
// ============================================

#include "net.h"
#include "../pit.h"
#include "../task.h"

#define PING_ID 0xB905

struct ping_wait {
    int active, done;
    u32 ip;
    u16 seq;
    u32 sent_tick;
    u64 sent_tsc;
    u32 rtt_us;
};

static struct ping_wait waits[MAX_TASKS];

static u64 rdtsc(void) {
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((u64)hi << 32) | lo;
}

// частота TSC — грубо по тикам PIT, чтобы перевести такты в микросекунды.
// Вызывается из net_poll (задача 0, прерывания включены): внутри системного
// вызова IF=0 и тики PIT не идут — ожидание там зависло бы навсегда.
static u64 tsc_per_tick = 0;
void icmp_calibrate(void) {
    if (tsc_per_tick)
        return;
    u32 t0 = pit_ticks();
    while (pit_ticks() == t0) {}
    u64 a = rdtsc();
    u32 t1 = pit_ticks();
    while (pit_ticks() == t1) {}
    tsc_per_tick = rdtsc() - a;
    if (!tsc_per_tick)
        tsc_per_tick = 1;
}

static void send_echo(u8 type, u16 id, u16 seq, u32 dst, const u8* data, u32 dlen) {
    u8 p[1480];
    if (dlen > sizeof(p) - 8)
        dlen = sizeof(p) - 8;
    p[0] = type;
    p[1] = 0;
    put16(p + 2, 0);
    put16(p + 4, id);
    put16(p + 6, seq);
    net_copy(p + 8, data, dlen);
    put16(p + 2, net_fold(net_sum(p, 8 + dlen, 0)));
    ip_send(dst, 1, p, 8 + dlen);
}

void icmp_input(u32 src, const u8* p, u32 len) {
    if (len < 8 || net_fold(net_sum(p, len, 0)) != 0)
        return;
    if (p[0] == 8) {                    // echo request -> reply
        send_echo(0, get16(p + 4), get16(p + 6), src, p + 8, len - 8);
    } else if (p[0] == 0 && get16(p + 4) == PING_ID) {
        u16 seq = get16(p + 6);
        for (int i = 0; i < MAX_TASKS; i++) {
            struct ping_wait* w = &waits[i];
            if (w->active && !w->done && w->ip == src && w->seq == seq) {
                w->done = 1;
                w->rtt_us = tsc_per_tick ? (u32)((rdtsc() - w->sent_tsc) * 10000 / tsc_per_tick) : 0;
            }
        }
    }
}

int icmp_ping(int slot, u32 ip, u16 seq, u32* rtt_us) {
    struct ping_wait* w = &waits[slot];
    if (!netcfg.configured)
        return NET_E_DOWN;
    if (!w->active || w->ip != ip || w->seq != seq) {
        static const u8 payload[32] = "BpOS ping 0123456789abcdefghij";
        w->active = 1;
        w->done = 0;
        w->ip = ip;
        w->seq = seq;
        w->sent_tick = pit_ticks();
        w->sent_tsc = rdtsc();
        send_echo(8, PING_ID, seq, ip, payload, sizeof(payload));
        return NET_WOULD_BLOCK;
    }
    if (w->done) {
        *rtt_us = w->rtt_us;
        w->active = 0;
        return 0;
    }
    if (pit_ticks() - w->sent_tick >= 100) {
        w->active = 0;
        return NET_E_TIMEOUT;
    }
    return NET_WOULD_BLOCK;
}
