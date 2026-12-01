// ============================================
// BpOS — ARP: IPv4 -> MAC (кэш на 16 адресов, 5 минут)
// ============================================

#include "net.h"
#include "../pit.h"
#include "../klog.h"

#define ARP_CACHE 16
#define ARP_TTL (300 * 100)             // тики

struct arp_entry {
    u32 ip;
    u8  mac[6];
    u32 stamp;
    int used;
};

static struct arp_entry cache[ARP_CACHE];

static void arp_store(u32 ip, const u8 mac[6]) {
    int slot = -1, oldest = 0;
    for (int i = 0; i < ARP_CACHE; i++) {
        if (cache[i].used && cache[i].ip == ip) {
            slot = i;
            break;
        }
        if (!cache[i].used && slot < 0)
            slot = i;
        if (cache[i].stamp < cache[oldest].stamp)
            oldest = i;
    }
    if (slot < 0)
        slot = oldest;
    int fresh = !cache[slot].used || cache[slot].ip != ip;
    cache[slot].used = 1;
    cache[slot].ip = ip;
    net_copy(cache[slot].mac, mac, 6);
    cache[slot].stamp = pit_ticks();
    if (fresh) {
        char s[16];
        ip_format(ip, s);
        klog("arp: %s is at %x:%x:%x:%x:%x:%x", s, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    ip_flush_pending(ip);
}

int arp_lookup(u32 ip, u8 mac[6]) {
    for (int i = 0; i < ARP_CACHE; i++)
        if (cache[i].used && cache[i].ip == ip && pit_ticks() - cache[i].stamp < ARP_TTL) {
            net_copy(mac, cache[i].mac, 6);
            return 1;
        }
    return 0;
}

static void arp_send(u16 op, const u8 tha[6], u32 tpa, const u8 eth_dst[6]) {
    u8 p[28];
    put16(p, 1);                        // Ethernet
    put16(p + 2, 0x0800);               // IPv4
    p[4] = 6;
    p[5] = 4;
    put16(p + 6, op);
    net_copy(p + 8, netcfg.mac, 6);
    put32(p + 14, netcfg.ip);
    net_copy(p + 18, tha, 6);
    put32(p + 24, tpa);
    eth_send(eth_dst, 0x0806, p, 28);
}

void arp_request(u32 ip) {
    static const u8 zero[6] = { 0 };
    arp_send(1, zero, ip, eth_broadcast);
}

void arp_input(const u8* p, u32 len) {
    if (len < 28 || get16(p) != 1 || get16(p + 2) != 0x0800 || p[4] != 6 || p[5] != 4)
        return;
    u16 op = get16(p + 6);
    u32 spa = get32(p + 14), tpa = get32(p + 24);
    if (spa)
        arp_store(spa, p + 8);
    if (op == 1 && netcfg.configured && tpa == netcfg.ip)
        arp_send(2, p + 8, spa, p + 8);         // ответ на запрос о нашем адресе
}

void arp_tick(void) {}
