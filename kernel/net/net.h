#ifndef BPOS_NET_H
#define BPOS_NET_H

// Сетевой стек BpOS: e1000 -> Ethernet -> ARP / IPv4 -> ICMP, UDP, TCP;
// DHCP и DNS поверх UDP. Адреса IPv4 внутри ядра — в порядке хоста
// (10.0.2.15 = 0x0A00020F), в пакетах — в сетевом (big-endian).
// Пакеты разбирает задача 0 (net_poll в главном цикле), таймеры — net_tick.

#include "types.h"

#define NET_WOULD_BLOCK (-100)          // как FD_WOULD_BLOCK: ждать и повторить вызов
#define NET_E_TIMEOUT   (-20)
#define NET_E_REFUSED   (-21)
#define NET_E_RESET     (-22)
#define NET_E_UNREACH   (-23)           // нет ответа ARP / нет маршрута
#define NET_E_DOWN      (-24)           // нет сетевой карты или адреса
#define NET_E_NOMEM     (-25)
#define NET_E_INVAL     (-26)
#define NET_E_INUSE     (-27)           // порт уже слушают

#define IP(a, b, c, d) (((u32)(a) << 24) | ((u32)(b) << 16) | ((u32)(c) << 8) | (u32)(d))

struct net_config {
    int up;                             // карта найдена
    int configured;                     // адрес получен (DHCP)
    u8  mac[6];
    u32 ip, mask, gw, dns;
    u32 lease;                          // секунды
    u32 rx_packets, tx_packets, rx_bytes, tx_bytes, rx_dropped;
};
extern struct net_config netcfg;

static inline u16 htons(u16 v) { return (u16)((v << 8) | (v >> 8)); }
static inline u32 htonl(u32 v) {
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
}
#define ntohs htons
#define ntohl htonl

// чтение/запись многобайтовых полей пакета (без требований к выравниванию)
static inline u16 get16(const u8* p) { return (u16)((p[0] << 8) | p[1]); }
static inline u32 get32(const u8* p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}
static inline void put16(u8* p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static inline void put32(u8* p, u32 v) {
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}

void net_copy(void* d, const void* s, u32 n);
void net_zero(void* d, u32 n);
u32  net_sum(const void* data, u32 len, u32 sum);      // накопить 16-битную сумму
u16  net_fold(u32 sum);                                 // свернуть и инвертировать

// e1000
int  e1000_init(void);                  // 0 — карта найдена, MAC в netcfg.mac
int  e1000_send(const void* frame, u32 len);
int  e1000_receive(void (*cb)(const u8* frame, u32 len));   // число принятых кадров

// net.c
void net_init(void);                    // карта + DHCP
void net_poll(void);                    // из главного цикла задачи 0
int  eth_send(const u8 dst[6], u16 type, const void* payload, u32 len);
extern const u8 eth_broadcast[6];

// arp.c
void arp_input(const u8* p, u32 len);
int  arp_lookup(u32 ip, u8 mac[6]);     // 1 — есть в кэше
void arp_request(u32 ip);
void arp_tick(void);

// ip.c
int  ip_send(u32 dst, u8 proto, const void* payload, u32 len);   // 0, NET_WOULD_BLOCK (ждёт ARP) или <0
void ip_input(const u8* p, u32 len);
int  ip_loop_poll(void);                // разобрать пакеты самому себе; сколько было
void ip_flush_pending(u32 ip);          // ARP ответил — отправить отложенные пакеты
void ip_tick(void);
u32  ip_route(u32 dst);                 // адрес следующего узла (dst или шлюз)

// icmp.c
void icmp_input(u32 src, const u8* p, u32 len);
int  icmp_ping(int slot, u32 ip, u16 seq, u32* rtt_us);   // 0 — ответ, WOULD_BLOCK, <0
void icmp_calibrate(void);              // частота TSC по PIT (только при IF=1)

// udp.c
void udp_input(u32 src, const u8* p, u32 len);
int  udp_send(u16 sport, u32 dst, u16 dport, const void* data, u32 len);
void* udp_open(u16 port);               // сокет (порт 0 — эфемерный) или 0
void udp_close(void* s);                // по последней ссылке
void udp_hold(void* s);                 // ещё одна ссылка (dup2, spawn)
int  udp_recv(void* s, void* buf, u32 len, u32* src_ip, u16* src_port);   // WOULD_BLOCK, если пусто
int  udp_sendto(void* s, const void* data, u32 len, u32 ip, u16 port);
void udp_set_peer(void* s, u32 ip, u16 port);
int  udp_send_connected(void* s, const void* data, u32 len);
int  udp_poll(void* s);                  // 1 — есть датаграмма, 2 — писать можно

// dhcp.c, dns.c — сервисы ядра поверх UDP
void dhcp_start(void);
void dhcp_input(const u8* p, u32 len);
void dhcp_tick(void);
int  dns_resolve(int slot, const char* name, u32* ip);   // 0, WOULD_BLOCK, <0
void dns_input(const u8* p, u32 len);
int  ip_parse(const char* s, u32* ip);  // "10.0.2.2" -> 0
int  ip_format(u32 ip, char* buf);      // -> "10.0.2.2"

// tcp.c
void  tcp_input(u32 src, const u8* p, u32 len);
void  tcp_tick(void);
void* tcp_create(void);
int   tcp_connect(void* c, u32 ip, u16 port);   // 0 — установлено, WOULD_BLOCK, <0
int   tcp_send(void* c, const void* data, u32 len);
int   tcp_recv(void* c, void* buf, u32 len);    // >0, 0 — конец, WOULD_BLOCK, <0
void  tcp_close(void* c);               // последний дескриптор закрыт: FIN после отправки данных
void  tcp_hold(void* c);                // ещё одна ссылка (dup2, spawn)
int   tcp_listen(void* c, u16 port);    // 0 или NET_E_INUSE / NET_E_INVAL
void* tcp_accept(void* l, u32* ip, u16* port, int* err);   // соединение или 0 (ждать / *err)
int   tcp_poll(void* c);                // 1 — читать, 2 — писать, 4 — конец (для poll)

#endif
