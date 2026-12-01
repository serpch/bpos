// ============================================
// BpOS — сеть: общая часть (Ethernet, контрольные суммы, опрос, таймеры)
// ============================================

#include "net.h"
#include "../pit.h"
#include "../task.h"
#include "../klog.h"

struct net_config netcfg;
const u8 eth_broadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static u32 last_tick = 0;

void net_copy(void* d, const void* s, u32 n) {
    u8* dd = (u8*)d;
    const u8* ss = (const u8*)s;
    for (u32 i = 0; i < n; i++)
        dd[i] = ss[i];
}

void net_zero(void* d, u32 n) {
    u8* dd = (u8*)d;
    for (u32 i = 0; i < n; i++)
        dd[i] = 0;
}

// контрольная сумма Интернета: сумма 16-битных слов (big-endian) с переносом
u32 net_sum(const void* data, u32 len, u32 sum) {
    const u8* p = (const u8*)data;
    while (len > 1) {
        sum += (u32)((p[0] << 8) | p[1]);
        p += 2;
        len -= 2;
    }
    if (len)
        sum += (u32)(p[0] << 8);
    return sum;
}

u16 net_fold(u32 sum) {
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)~sum;
}

int eth_send(const u8 dst[6], u16 type, const void* payload, u32 len) {
    static u8 frame[1514];
    if (!netcfg.up || len > 1500)
        return NET_E_DOWN;
    net_copy(frame, dst, 6);
    net_copy(frame + 6, netcfg.mac, 6);
    put16(frame + 12, type);
    net_copy(frame + 14, payload, len);
    return e1000_send(frame, len + 14) == 0 ? 0 : NET_E_DOWN;
}

static void eth_input(const u8* f, u32 len) {
    u16 type = get16(f + 12);
    if (type == 0x0806)
        arp_input(f + 14, len - 14);
    else if (type == 0x0800)
        ip_input(f + 14, len - 14);
}

void net_init(void) {
    net_zero(&netcfg, sizeof(netcfg));
    if (e1000_init() != 0) {
        klog("net: no e1000 network card");
        return;
    }
    netcfg.up = 1;
    dhcp_start();
}

// главный цикл задачи 0: принять кадры, раз в 100 мс — таймеры;
// любое событие будит ждущие процессы (они повторят свой вызов)
void net_poll(void) {
    if (!netcfg.up)
        return;
    icmp_calibrate();                   // один раз, нужны идущие тики (IF=1)
    int got = e1000_receive(eth_input);
    got += ip_loop_poll();
    u32 now = pit_ticks();
    int ticked = 0;
    if (now - last_tick >= 10) {
        last_tick = now;
        arp_tick();
        ip_tick();
        dhcp_tick();
        tcp_tick();
        ticked = 1;
    }
    if (got || ticked)
        task_wake_input();
}

int ip_format(u32 ip, char* buf) {
    int n = 0;
    for (int i = 3; i >= 0; i--) {
        u32 b = (ip >> (i * 8)) & 0xFF;
        if (b >= 100) buf[n++] = (char)('0' + b / 100);
        if (b >= 10) buf[n++] = (char)('0' + b / 10 % 10);
        buf[n++] = (char)('0' + b % 10);
        if (i)
            buf[n++] = '.';
    }
    buf[n] = 0;
    return n;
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
        if (part < 3) {
            if (*s != '.')
                return -1;
            s++;
        }
    }
    if (*s)
        return -1;
    *ip = v;
    return 0;
}
