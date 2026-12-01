// ============================================
// BpOS — UDP: сокеты программ (очередь 8 датаграмм) и службы ядра
// Порт 68 — DHCP-клиент, 53000..53015 — DNS-запросы задач.
// ============================================

#include "net.h"
#include "../mem.h"

#define UDP_SOCKETS 8
#define UDP_QUEUE   8
#define UDP_MAXDATA 1472

struct dgram {
    u32 ip;
    u16 port;
    u16 len;
    u8  data[UDP_MAXDATA];
};

struct udp_sock {
    int used;
    u16 port;
    u32 peer_ip;
    u16 peer_port;
    u32 head, tail;
    struct dgram* q;                    // UDP_QUEUE датаграмм (kmalloc)
    int refs;                           // дескрипторов на сокет
};

static struct udp_sock socks[UDP_SOCKETS];
static u16 next_port = 40000;

int udp_send(u16 sport, u32 dst, u16 dport, const void* data, u32 len) {
    u8 p[1480];
    if (len > UDP_MAXDATA)
        return NET_E_INVAL;
    put16(p, sport);
    put16(p + 2, dport);
    put16(p + 4, (u16)(8 + len));
    put16(p + 6, 0);
    net_copy(p + 8, data, len);
    // контрольная сумма с псевдозаголовком
    u8 ph[12];
    put32(ph, netcfg.ip);
    put32(ph + 4, dst);
    ph[8] = 0;
    ph[9] = 17;
    put16(ph + 10, (u16)(8 + len));
    u16 sum = net_fold(net_sum(p, 8 + len, net_sum(ph, 12, 0)));
    put16(p + 6, sum ? sum : 0xFFFF);
    return ip_send(dst, 17, p, 8 + len);
}

void udp_input(u32 src, const u8* p, u32 len) {
    if (len < 8)
        return;
    u16 sport = get16(p), dport = get16(p + 2), ulen = get16(p + 4);
    if (ulen < 8 || ulen > len)
        return;
    const u8* data = p + 8;
    u32 dlen = ulen - 8u;
    if (dport == 68) {
        dhcp_input(data, dlen);
        return;
    }
    if (dport >= 53000 && dport < 53000 + 32 && sport == 53) {
        dns_input(data, dlen);
        return;
    }
    for (int i = 0; i < UDP_SOCKETS; i++) {
        struct udp_sock* s = &socks[i];
        if (!s->used || s->port != dport)
            continue;
        if (s->head - s->tail >= UDP_QUEUE || dlen > UDP_MAXDATA)
            return;                     // очередь полна — датаграмма теряется
        struct dgram* d = &s->q[s->head % UDP_QUEUE];
        d->ip = src;
        d->port = sport;
        d->len = (u16)dlen;
        net_copy(d->data, data, dlen);
        s->head++;
        return;
    }
}

void* udp_open(u16 port) {
    for (int i = 0; i < UDP_SOCKETS; i++)
        if (socks[i].used && port && socks[i].port == port)
            return 0;                   // порт занят
    for (int i = 0; i < UDP_SOCKETS; i++) {
        struct udp_sock* s = &socks[i];
        if (s->used)
            continue;
        s->q = (struct dgram*)kmalloc(sizeof(struct dgram) * UDP_QUEUE);
        if (!s->q)
            return 0;
        s->used = 1;
        s->port = port ? port : next_port++;
        if (next_port > 49000)
            next_port = 40000;
        s->peer_ip = 0;
        s->peer_port = 0;
        s->head = s->tail = 0;
        s->refs = 1;
        return s;
    }
    return 0;
}

void udp_hold(void* sp) {
    ((struct udp_sock*)sp)->refs++;
}

void udp_close(void* sp) {
    struct udp_sock* s = (struct udp_sock*)sp;
    if (!s || !s->used || --s->refs > 0)
        return;
    kfree(s->q);
    s->q = 0;
    s->used = 0;
}

int udp_recv(void* sp, void* buf, u32 len, u32* src_ip, u16* src_port) {
    struct udp_sock* s = (struct udp_sock*)sp;
    if (s->tail == s->head)
        return NET_WOULD_BLOCK;
    struct dgram* d = &s->q[s->tail % UDP_QUEUE];
    u32 n = d->len < len ? d->len : len;
    net_copy(buf, d->data, n);
    if (src_ip)
        *src_ip = d->ip;
    if (src_port)
        *src_port = d->port;
    s->tail++;
    return (int)n;
}

int udp_sendto(void* sp, const void* data, u32 len, u32 ip, u16 port) {
    struct udp_sock* s = (struct udp_sock*)sp;
    int rc = udp_send(s->port, ip, port, data, len);
    return rc < 0 && rc != NET_WOULD_BLOCK ? rc : (int)len;
}

void udp_set_peer(void* sp, u32 ip, u16 port) {
    struct udp_sock* s = (struct udp_sock*)sp;
    s->peer_ip = ip;
    s->peer_port = port;
}

int udp_send_connected(void* sp, const void* data, u32 len) {
    struct udp_sock* s = (struct udp_sock*)sp;
    if (!s->peer_ip)
        return NET_E_INVAL;
    return udp_sendto(sp, data, len, s->peer_ip, s->peer_port);
}

// готовность для poll: 1 — есть датаграмма, 2 — писать можно всегда
int udp_poll(void* sp) {
    struct udp_sock* s = (struct udp_sock*)sp;
    return (s->tail != s->head ? 1 : 0) | 2;
}
