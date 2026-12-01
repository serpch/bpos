// ============================================
// BpOS — DHCP-клиент: DISCOVER -> OFFER -> REQUEST -> ACK
// Запускается при загрузке и командой dhcp; повтор каждые 2 с.
// Из ответа берём адрес, маску (опция 1), шлюз (3), DNS (6), аренду (51).
// ============================================

#include "net.h"
#include "../pit.h"
#include "../klog.h"

enum { D_IDLE, D_DISCOVER, D_REQUEST, D_BOUND };

static int state = D_IDLE;
static u32 xid = 0x42704F53;            // "BpOS"
static u32 sent_tick = 0;
static int tries = 0;
static u32 offer_ip = 0, server_id = 0;

static void send_msg(u8 type) {
    u8 p[300];
    net_zero(p, sizeof(p));
    p[0] = 1;                           // BOOTREQUEST
    p[1] = 1;                           // Ethernet
    p[2] = 6;
    put32(p + 4, xid);
    put16(p + 10, 0x8000);              // ответ — широковещательно
    net_copy(p + 28, netcfg.mac, 6);
    put32(p + 236, 0x63825363);         // magic cookie
    u8* o = p + 240;
    *o++ = 53; *o++ = 1; *o++ = type;   // тип сообщения
    if (type == 3) {                    // REQUEST: запрошенный адрес и сервер
        *o++ = 50; *o++ = 4; put32(o, offer_ip); o += 4;
        *o++ = 54; *o++ = 4; put32(o, server_id); o += 4;
    }
    *o++ = 12; *o++ = 4; *o++ = 'b'; *o++ = 'p'; *o++ = 'o'; *o++ = 's';   // имя хоста
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6;                      // что нужно
    *o++ = 255;
    udp_send(68, 0xFFFFFFFF, 67, p, (u32)(o - p));
    sent_tick = pit_ticks();
}

void dhcp_start(void) {
    xid++;
    state = D_DISCOVER;
    tries = 0;
    netcfg.configured = 0;
    netcfg.ip = 0;
    send_msg(1);                        // DISCOVER
    klog("dhcp: discover");
}

void dhcp_input(const u8* p, u32 len) {
    if (len < 240 || p[0] != 2 || get32(p + 4) != xid || get32(p + 236) != 0x63825363)
        return;
    u32 yiaddr = get32(p + 16);
    u8 type = 0;
    u32 mask = 0, gw = 0, dns = 0, sid = 0, lease = 0;
    for (u32 i = 240; i < len && p[i] != 255;) {
        u8 opt = p[i];
        if (opt == 0) {
            i++;
            continue;
        }
        if (i + 1 >= len)
            break;
        u8 l = p[i + 1];
        const u8* v = p + i + 2;
        if (i + 2 + l > len)
            break;
        if (opt == 53 && l >= 1) type = v[0];
        if (opt == 1 && l >= 4) mask = get32(v);
        if (opt == 3 && l >= 4) gw = get32(v);
        if (opt == 6 && l >= 4) dns = get32(v);
        if (opt == 54 && l >= 4) sid = get32(v);
        if (opt == 51 && l >= 4) lease = get32(v);
        i += 2u + l;
    }
    if (type == 2 && state == D_DISCOVER) {         // OFFER
        offer_ip = yiaddr;
        server_id = sid;
        state = D_REQUEST;
        tries = 0;
        send_msg(3);                                // REQUEST
    } else if (type == 5 && state == D_REQUEST) {   // ACK
        netcfg.ip = yiaddr;
        netcfg.mask = mask ? mask : 0xFFFFFF00;
        netcfg.gw = gw;
        netcfg.dns = dns;
        netcfg.lease = lease;
        netcfg.configured = 1;
        state = D_BOUND;
        char a[16], g[16], d[16];
        ip_format(netcfg.ip, a);
        ip_format(gw, g);
        ip_format(dns, d);
        klog("dhcp: lease %s gw %s dns %s (%u s)", a, g, d, lease);
        arp_request(gw);                // сразу узнать MAC шлюза
    } else if (type == 6 && state == D_REQUEST) {   // NAK — заново
        dhcp_start();
    }
}

void dhcp_tick(void) {
    if (state != D_DISCOVER && state != D_REQUEST)
        return;
    if (pit_ticks() - sent_tick < 200)
        return;
    if (++tries > 5) {
        klog("dhcp: no answer, giving up (run 'dhcp' to retry)");
        state = D_IDLE;
        return;
    }
    send_msg(state == D_DISCOVER ? 1 : 3);
}
