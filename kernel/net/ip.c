// ============================================
// BpOS — IPv4: отправка с маршрутом и ожиданием ARP, приём и разбор
// Без фрагментации (DF), TTL 64. Пакет, для которого ещё нет MAC,
// ставится в очередь (4 места), ARP-запрос повторяется раз в секунду,
// после 3 попыток пакеты выбрасываются.
// Пакеты самому себе (свой адрес) идут не в карту, а в очередь петли:
// её разбирает net_poll, как принятые кадры. Сразу вызывать ip_input
// нельзя — ответ на ответ превратился бы в глубокую рекурсию на стеке ядра.
// ============================================

#include "net.h"
#include "../mem.h"
#include "../pit.h"

#define PENDING 4

struct pending {
    int used;
    u32 hop;                            // кого ждём в ARP
    u32 len;
    u32 sent_tick;
    int tries;
    u8  data[1500];                     // готовый IP-пакет
};

static struct pending* pend;            // kmalloc при первом использовании
static u16 ip_id = 1;

#define LOOP_Q 64
static u8* loopq[LOOP_Q];               // пакеты самому себе (kmalloc)
static u32 looplen[LOOP_Q];
static int lq_head = 0, lq_count = 0;

static int loop_send(const u8* pkt, u32 len) {
    if (lq_count == LOOP_Q)
        return NET_E_NOMEM;             // переполнение: пакет потерян (TCP повторит)
    u8* b = (u8*)kmalloc(len);
    if (!b)
        return NET_E_NOMEM;
    net_copy(b, pkt, len);
    int at = (lq_head + lq_count) % LOOP_Q;
    loopq[at] = b;
    looplen[at] = len;
    lq_count++;
    return 0;
}

// из net_poll: разобрать пакеты петли (только те, что были до вызова)
int ip_loop_poll(void) {
    int n = lq_count;
    for (int k = 0; k < n; k++) {
        u8* b = loopq[lq_head];
        u32 len = looplen[lq_head];
        lq_head = (lq_head + 1) % LOOP_Q;
        lq_count--;
        ip_input(b, len);
        kfree(b);
    }
    return n;
}

u32 ip_route(u32 dst) {
    if (dst == 0xFFFFFFFF || (dst & netcfg.mask) == (netcfg.ip & netcfg.mask))
        return dst;
    return netcfg.gw;
}

static int send_frame(u32 hop, const u8* pkt, u32 len) {
    u8 mac[6];
    if (hop == 0xFFFFFFFF)
        return eth_send(eth_broadcast, 0x0800, pkt, len);
    if (arp_lookup(hop, mac))
        return eth_send(mac, 0x0800, pkt, len);
    return NET_WOULD_BLOCK;
}

int ip_send(u32 dst, u8 proto, const void* payload, u32 len) {
    static u8 pkt[1500];
    if (!netcfg.up)
        return NET_E_DOWN;
    if (len > 1480)
        return NET_E_INVAL;
    if (!netcfg.configured && dst != 0xFFFFFFFF)
        return NET_E_DOWN;
    u8* h = pkt;
    h[0] = 0x45;                        // IPv4, заголовок 20 байт
    h[1] = 0;
    put16(h + 2, (u16)(20 + len));
    put16(h + 4, ip_id++);
    put16(h + 6, 0x4000);               // DF
    h[8] = 64;
    h[9] = proto;
    put16(h + 10, 0);
    put32(h + 12, netcfg.ip);
    put32(h + 16, dst);
    put16(h + 10, net_fold(net_sum(h, 20, 0)));
    net_copy(pkt + 20, payload, len);

    if (dst == netcfg.ip)
        return loop_send(pkt, 20 + len);
    u32 hop = ip_route(dst);
    if (!hop)
        return NET_E_UNREACH;
    int rc = send_frame(hop, pkt, 20 + len);
    if (rc != NET_WOULD_BLOCK)
        return rc;
    // ждём ARP: положить в очередь и спросить
    if (!pend) {
        pend = (struct pending*)kmalloc(sizeof(struct pending) * PENDING);
        if (!pend)
            return NET_E_NOMEM;
        net_zero(pend, sizeof(struct pending) * PENDING);
    }
    for (int i = 0; i < PENDING; i++)
        if (!pend[i].used) {
            pend[i].used = 1;
            pend[i].hop = hop;
            pend[i].len = 20 + len;
            pend[i].sent_tick = pit_ticks();
            pend[i].tries = 1;
            net_copy(pend[i].data, pkt, 20 + len);
            arp_request(hop);
            return 0;                   // отправится, когда придёт ответ ARP
        }
    arp_request(hop);
    return NET_E_NOMEM;
}

void ip_flush_pending(u32 ip) {
    if (!pend)
        return;
    for (int i = 0; i < PENDING; i++)
        if (pend[i].used && pend[i].hop == ip) {
            send_frame(ip, pend[i].data, pend[i].len);
            pend[i].used = 0;
        }
}

void ip_tick(void) {
    if (!pend)
        return;
    for (int i = 0; i < PENDING; i++) {
        struct pending* p = &pend[i];
        if (!p->used || pit_ticks() - p->sent_tick < 100)
            continue;
        if (p->tries >= 3) {
            p->used = 0;                // нет ответа ARP — пакет потерян (TCP повторит)
            continue;
        }
        p->tries++;
        p->sent_tick = pit_ticks();
        arp_request(p->hop);
    }
}

void ip_input(const u8* p, u32 len) {
    if (len < 20 || (p[0] >> 4) != 4)
        return;
    u32 hl = (u32)(p[0] & 0x0F) * 4;
    u32 total = get16(p + 2);
    if (hl < 20 || total > len || total < hl)
        return;
    if (net_fold(net_sum(p, hl, 0)) != 0)
        return;                         // испорченный заголовок
    if (get16(p + 6) & 0x3FFF)
        return;                         // фрагменты не собираем
    u32 src = get32(p + 12), dst = get32(p + 16);
    if (netcfg.configured && dst != netcfg.ip && dst != 0xFFFFFFFF &&
        dst != (netcfg.ip | ~netcfg.mask))
        return;
    const u8* data = p + hl;
    u32 dlen = total - hl;
    switch (p[9]) {
    case 1:  icmp_input(src, data, dlen); break;
    case 6:  tcp_input(src, data, dlen); break;
    case 17: udp_input(src, data, dlen); break;
    }
}
