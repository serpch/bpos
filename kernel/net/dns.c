// ============================================
// BpOS — DNS-резолвер: A-запрос к серверу из DHCP (UDP 53)
// У каждой задачи один запрос в полёте (порт 53000 + слот, id = слот);
// вызов resolve повторяется до ответа или таймаута (2 попытки по 1.5 с).
// Ответы кэшируются (16 имён, по TTL, но не дольше 10 минут).
// ============================================

#include "net.h"
#include "../pit.h"
#include "../task.h"
#include "../klog.h"

#define CACHE 16

struct dns_cache_e {
    char name[64];
    u32  ip;
    u32  expires;                       // тик
};

struct dns_wait {
    int  active, done, rcode;
    char name[64];
    u32  ip;
    u32  sent_tick;
    int  tries;
};

static struct dns_cache_e cache[CACHE];
static struct dns_wait waits[MAX_TASKS];
static int cache_next = 0;

static int name_eq(const char* a, const char* b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y)
            return 0;
    }
    return *a == *b;
}

static void send_query(int slot) {
    struct dns_wait* w = &waits[slot];
    u8 p[300];
    net_zero(p, 12);
    put16(p, (u16)(0x4200 + slot));     // id
    put16(p + 2, 0x0100);               // рекурсия желательна
    put16(p + 4, 1);                    // один вопрос
    u32 n = 12;
    const char* s = w->name;
    while (*s) {                        // имя: метки с длиной
        const char* dot = s;
        while (*dot && *dot != '.')
            dot++;
        u32 l = (u32)(dot - s);
        if (l == 0 || l > 63 || n + l + 2 > 280)
            break;
        p[n++] = (u8)l;
        net_copy(p + n, s, l);
        n += l;
        s = *dot ? dot + 1 : dot;
    }
    p[n++] = 0;
    put16(p + n, 1);                    // тип A
    put16(p + n + 2, 1);                // класс IN
    n += 4;
    udp_send((u16)(53000 + slot), netcfg.dns, 53, p, n);
    w->sent_tick = pit_ticks();
}

// пропустить имя (с учётом сжатия); возвращает новую позицию или 0
static u32 skip_name(const u8* p, u32 len, u32 i) {
    while (i < len) {
        u8 l = p[i];
        if (l == 0)
            return i + 1;
        if ((l & 0xC0) == 0xC0)
            return i + 2;
        i += 1u + l;
    }
    return 0;
}

void dns_input(const u8* p, u32 len) {
    if (len < 12)
        return;
    u16 id = get16(p);
    int slot = id - 0x4200;
    if (slot < 0 || slot >= MAX_TASKS || !waits[slot].active || waits[slot].done)
        return;
    struct dns_wait* w = &waits[slot];
    u16 flags = get16(p + 2), qd = get16(p + 4), an = get16(p + 6);
    w->rcode = flags & 0x0F;
    u32 i = 12;
    for (u16 k = 0; k < qd && i; k++) {
        i = skip_name(p, len, i);
        if (i)
            i += 4;
    }
    for (u16 k = 0; k < an && i && i + 10 <= len; k++) {
        i = skip_name(p, len, i);
        if (!i || i + 10 > len)
            break;
        u16 type = get16(p + i), rdlen = get16(p + i + 8);
        u32 ttl = get32(p + i + 4);
        i += 10;
        if (type == 1 && rdlen == 4 && i + 4 <= len) {
            w->ip = get32(p + i);
            w->done = 1;
            struct dns_cache_e* c = &cache[cache_next++ % CACHE];
            net_copy(c->name, w->name, 64);
            c->ip = w->ip;
            if (ttl > 600)
                ttl = 600;
            c->expires = pit_ticks() + ttl * 100;
            char a[16];
            ip_format(w->ip, a);
            klog("dns: %s -> %s", w->name, a);
            return;
        }
        i += rdlen;
    }
    w->done = 1;                        // ответ без адреса
    w->ip = 0;
}

int dns_resolve(int slot, const char* name, u32* ip) {
    // localhost и 127.x.x.x — свой же адрес: пакеты пойдут по петле (ip.c)
    if (name_eq(name, "localhost") || (ip_parse(name, ip) == 0 && (*ip >> 24) == 127)) {
        *ip = netcfg.configured ? netcfg.ip : IP(127, 0, 0, 1);
        return 0;
    }
    if (ip_parse(name, ip) == 0)
        return 0;                       // уже адрес
    for (int i = 0; i < CACHE; i++)
        if (cache[i].name[0] && name_eq(cache[i].name, name) && (int)(cache[i].expires - pit_ticks()) > 0) {
            *ip = cache[i].ip;
            return 0;
        }
    if (!netcfg.configured || !netcfg.dns)
        return NET_E_DOWN;
    struct dns_wait* w = &waits[slot];
    if (!w->active || !name_eq(w->name, name)) {
        net_zero(w, sizeof(*w));
        int k = 0;
        for (; name[k] && k < 63; k++)
            w->name[k] = name[k];
        w->active = 1;
        w->tries = 1;
        send_query(slot);
        return NET_WOULD_BLOCK;
    }
    if (w->done) {
        w->active = 0;
        if (!w->ip)
            return NET_E_UNREACH;       // имя не найдено
        *ip = w->ip;
        return 0;
    }
    if (pit_ticks() - w->sent_tick >= 150) {
        if (w->tries >= 2) {
            w->active = 0;
            return NET_E_TIMEOUT;
        }
        w->tries++;
        send_query(slot);
    }
    return NET_WOULD_BLOCK;
}
