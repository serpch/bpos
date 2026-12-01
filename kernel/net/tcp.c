// ============================================
// BpOS — TCP: активное открытие (connect) и пассивное (listen/accept),
// поток данных, закрытие
// У соединения два кольца по 16 КБ: rx — принятое и ещё не прочитанное
// программой (его свободное место — наше окно), tx — записанное
// программой и ещё не подтверждённое (начинается с байта snd_una).
// Отправка — сегментами до MSS в пределах окна получателя. Потеря —
// таймер (RTO 1 с, удвоение, 6 попыток) повторяет первый
// неподтверждённый сегмент. Приём только по порядку: чужие сегменты
// отбрасываются с повторным ACK — отправитель повторит.
// Состояния: SYN_SENT -> ESTABLISHED -> (FIN_WAIT_1 -> FIN_WAIT_2 |
// CLOSE_WAIT -> LAST_ACK) -> TIME_WAIT (2 с) -> CLOSED.
// Сервер: сокет в LISTEN не передаёт данных. SYN на его порт создаёт
// новое соединение в SYN_RCVD (ответ SYN+ACK); после ACK оно
// ESTABLISHED и ждёт в очереди (до BACKLOG), пока программа не заберёт
// его вызовом accept. Сегмент к порту, где никого нет, получает RST.
// Сокет может быть у нескольких процессов (spawn, dup2): refs — число
// дескрипторов; соединение закрывается, когда закрыт последний.
// ============================================

#include "net.h"
#include "../mem.h"
#include "../pit.h"
#include "../klog.h"

#define TCP_CONNS 16
#define BACKLOG   4
#define RING      16384
#define MSS       1460
#define RTO_MIN   100                   // тики (1 с)
#define RTO_MAX   800
#define MAX_RETRY 6

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

enum { CLOSED, SYN_SENT, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2, CLOSE_WAIT, LAST_ACK, CLOSING, TIME_WAIT,
       LISTEN, SYN_RCVD };
static const char* const state_names[] = {
    "CLOSED", "SYN_SENT", "ESTABLISHED", "FIN_WAIT_1", "FIN_WAIT_2",
    "CLOSE_WAIT", "LAST_ACK", "CLOSING", "TIME_WAIT", "LISTEN", "SYN_RCVD",
};

struct tcb {
    int used, state, started, app_closed, err;
    u32 rip;
    u16 lport, rport;
    u32 iss, snd_una, snd_nxt, snd_wnd;
    u32 rcv_nxt;
    u8* rx;
    u32 rx_tail, rx_len;
    u8* tx;
    u32 tx_start, tx_len;
    int fin_sent, peer_fin;
    u32 fin_seq;
    u32 rto, rto_tick, retries;
    int timer_on;
    u32 tw_tick;                // TIME_WAIT: начало; в очереди accept: время установления
    int refs;                   // дескрипторов на сокет
    struct tcb* parent;         // слушающий сокет, пока соединение не принято accept
};

static struct tcb conns[TCP_CONNS];
static u16 next_port = 49152;

static int seq_lt(u32 a, u32 b) { return (int)(a - b) < 0; }
static int seq_le(u32 a, u32 b) { return (int)(a - b) <= 0; }

static u32 rx_free(struct tcb* c) { return RING - c->rx_len; }

static void send_seg(struct tcb* c, u32 seq, u8 flags, const u8* data, u32 len) {
    u8 p[20 + 4 + MSS];
    u32 hl = (flags & F_SYN) ? 24 : 20;
    put16(p, c->lport);
    put16(p + 2, c->rport);
    put32(p + 4, seq);
    put32(p + 8, (flags & F_ACK) ? c->rcv_nxt : 0);
    p[12] = (u8)((hl / 4) << 4);
    p[13] = flags;
    u32 wnd = rx_free(c);
    put16(p + 14, (u16)(wnd > 65535 ? 65535 : wnd));
    put16(p + 16, 0);
    put16(p + 18, 0);
    if (flags & F_SYN) {
        p[20] = 2; p[21] = 4; put16(p + 22, MSS);      // опция MSS
    }
    net_copy(p + hl, data, len);
    u8 ph[12];
    put32(ph, netcfg.ip);
    put32(ph + 4, c->rip);
    ph[8] = 0;
    ph[9] = 6;
    put16(ph + 10, (u16)(hl + len));
    put16(p + 16, net_fold(net_sum(p, hl + len, net_sum(ph, 12, 0))));
    ip_send(c->rip, 6, p, hl + len);
}

static void set_state(struct tcb* c, int s) {
    if (c->state == s)
        return;
    char a[16];
    ip_format(c->rip, a);
    if (s == LISTEN || c->state == LISTEN)
        klog("tcp: port %u %s -> %s", c->lport, state_names[c->state], state_names[s]);
    else
        klog("tcp: %u <-> %s:%u %s -> %s", c->lport, a, c->rport, state_names[c->state], state_names[s]);
    c->state = s;
}

static void timer_start(struct tcb* c) {
    c->timer_on = 1;
    c->rto_tick = pit_ticks() + c->rto;
}

// байты данных в полёте (без FIN)
static u32 inflight(struct tcb* c) {
    u32 end = c->fin_sent ? c->fin_seq : c->snd_nxt;
    return end - c->snd_una;
}

static void copy_from_tx(struct tcb* c, u32 offset, u8* dst, u32 n) {
    for (u32 i = 0; i < n; i++)
        dst[i] = c->tx[(c->tx_start + offset + i) % RING];
}

// отправить, что позволяет окно; FIN — когда программа закрыла сокет и всё ушло
static void output(struct tcb* c) {
    if (c->state != ESTABLISHED && c->state != CLOSE_WAIT)
        return;
    u8 buf[MSS];
    while (!c->fin_sent) {
        u32 fl = inflight(c);
        u32 unsent = c->tx_len - fl;
        if (!unsent || fl >= c->snd_wnd)
            break;
        u32 n = unsent;
        if (n > MSS) n = MSS;
        if (n > c->snd_wnd - fl) n = c->snd_wnd - fl;
        copy_from_tx(c, fl, buf, n);
        send_seg(c, c->snd_nxt, F_ACK | F_PSH, buf, n);
        c->snd_nxt += n;
        if (!c->timer_on)
            timer_start(c);
    }
    if (c->app_closed && !c->fin_sent && inflight(c) == c->tx_len) {
        c->fin_seq = c->snd_nxt;
        send_seg(c, c->snd_nxt, F_FIN | F_ACK, 0, 0);
        c->snd_nxt++;
        c->fin_sent = 1;
        set_state(c, c->state == ESTABLISHED ? FIN_WAIT_1 : LAST_ACK);
        if (!c->timer_on)
            timer_start(c);
    }
}

static void release(struct tcb* c) {
    if (c->rx) kfree(c->rx);
    if (c->tx) kfree(c->tx);
    c->rx = c->tx = 0;
    c->used = 0;
}

// кольца больше не нужны: программа закрыла сокет, а соединение лишь
// досиживает TIME_WAIT (отвечает ACK на повторы FIN)
static void drop_rings(struct tcb* c) {
    if (c->app_closed && c->state == TIME_WAIT && c->rx) {
        kfree(c->rx);
        kfree(c->tx);
        c->rx = c->tx = 0;
        c->rx_len = c->tx_len = 0;
    }
}

void* tcp_create(void) {
    int free_slot = -1, oldest_tw = -1;
    for (int i = 0; i < TCP_CONNS; i++) {
        struct tcb* c = &conns[i];
        if (!c->used) {
            free_slot = i;
            break;
        }
        if (c->state == TIME_WAIT && c->app_closed &&
            (oldest_tw < 0 || seq_lt(c->tw_tick, conns[oldest_tw].tw_tick)))
            oldest_tw = i;
    }
    if (free_slot < 0 && oldest_tw >= 0) {
        // все места заняты: самое старое закрытое соединение в TIME_WAIT
        // уступает место (его порт уже никто не ждёт)
        set_state(&conns[oldest_tw], CLOSED);
        release(&conns[oldest_tw]);
        free_slot = oldest_tw;
    }
    for (int i = free_slot < 0 ? TCP_CONNS : free_slot; i < TCP_CONNS; i++) {
        struct tcb* c = &conns[i];
        if (c->used)
            continue;
        net_zero(c, sizeof(*c));
        c->rx = (u8*)kmalloc(RING);
        c->tx = (u8*)kmalloc(RING);
        if (!c->rx || !c->tx) {
            release(c);
            return 0;
        }
        c->used = 1;
        c->state = CLOSED;
        c->rto = RTO_MIN;
        c->refs = 1;
        return c;
    }
    return 0;
}

void tcp_hold(void* cp) {
    ((struct tcb*)cp)->refs++;
}

static int port_in_use(struct tcb* self, u16 port) {
    for (int i = 0; i < TCP_CONNS; i++)
        if (&conns[i] != self && conns[i].used && conns[i].lport == port &&
            (conns[i].state == LISTEN || conns[i].started))
            return 1;
    return 0;
}

// перевести новый сокет в LISTEN на порту port
int tcp_listen(void* cp, u16 port) {
    struct tcb* c = (struct tcb*)cp;
    if (c->started || c->state != CLOSED || !port)
        return NET_E_INVAL;
    for (int i = 0; i < TCP_CONNS; i++)
        if (conns[i].used && conns[i].state == LISTEN && conns[i].lport == port)
            return NET_E_INUSE;
    c->lport = port;
    if (c->rx) kfree(c->rx);            // слушающему сокету кольца не нужны
    if (c->tx) kfree(c->tx);
    c->rx = c->tx = 0;
    set_state(c, LISTEN);
    return 0;
}

// забрать из очереди самое старое установленное соединение: tcb или 0 (ждать)
void* tcp_accept(void* lp, u32* ip, u16* port, int* err) {
    struct tcb* l = (struct tcb*)lp;
    *err = 0;
    if (l->state != LISTEN) {
        *err = NET_E_INVAL;
        return 0;
    }
    struct tcb* best = 0;
    for (int i = 0; i < TCP_CONNS; i++) {
        struct tcb* c = &conns[i];
        if (c->used && c->parent == l && c->state != SYN_RCVD && c->state != CLOSED)
            if (!best || seq_lt(c->tw_tick, best->tw_tick))
                best = c;
    }
    if (!best)
        return 0;
    best->parent = 0;
    *ip = best->rip;
    *port = best->rport;
    return best;
}

int tcp_connect(void* cp, u32 ip, u16 port) {
    struct tcb* c = (struct tcb*)cp;
    if (c->err)
        return c->err;
    if (c->state == LISTEN)
        return NET_E_INVAL;
    if (!c->started) {
        if (!netcfg.configured)
            return NET_E_DOWN;
        c->started = 1;
        c->rip = ip;
        c->rport = port;
        do {
            c->lport = next_port++;
            if (next_port < 49152)
                next_port = 49152;
        } while (port_in_use(c, c->lport));
        c->iss = pit_ticks() * 64000u + (u32)c->lport * 7919u;
        c->snd_una = c->iss;
        c->snd_nxt = c->iss + 1;
        c->snd_wnd = MSS;
        set_state(c, SYN_SENT);
        send_seg(c, c->iss, F_SYN, 0, 0);
        timer_start(c);
        return NET_WOULD_BLOCK;
    }
    if (c->state == SYN_SENT)
        return NET_WOULD_BLOCK;
    if (c->state == ESTABLISHED || c->state == CLOSE_WAIT)
        return 0;
    return NET_E_RESET;
}

int tcp_send(void* cp, const void* data, u32 len) {
    struct tcb* c = (struct tcb*)cp;
    if (c->err)
        return c->err;
    if (c->state == LISTEN)
        return NET_E_INVAL;
    if (c->state == SYN_SENT)
        return NET_WOULD_BLOCK;
    if ((c->state != ESTABLISHED && c->state != CLOSE_WAIT) || c->app_closed)
        return NET_E_RESET;
    u32 space = RING - c->tx_len;
    if (!space)
        return NET_WOULD_BLOCK;
    u32 n = len < space ? len : space;
    const u8* s = (const u8*)data;
    for (u32 i = 0; i < n; i++)
        c->tx[(c->tx_start + c->tx_len + i) % RING] = s[i];
    c->tx_len += n;
    output(c);
    return (int)n;
}

int tcp_recv(void* cp, void* buf, u32 len) {
    struct tcb* c = (struct tcb*)cp;
    if (c->state == LISTEN)
        return NET_E_INVAL;
    if (c->rx_len) {
        u32 before = rx_free(c);
        u32 n = len < c->rx_len ? len : c->rx_len;
        u8* d = (u8*)buf;
        for (u32 i = 0; i < n; i++)
            d[i] = c->rx[(c->rx_tail + i) % RING];
        c->rx_tail = (c->rx_tail + n) % RING;
        c->rx_len -= n;
        // окно было почти закрыто — сообщить, что место появилось
        if (before < RING / 4 && rx_free(c) >= RING / 4 && c->state != CLOSED)
            send_seg(c, c->snd_nxt, F_ACK, 0, 0);
        return (int)n;
    }
    if (c->err)
        return c->err;
    if (c->peer_fin || c->state == CLOSED || c->state == TIME_WAIT)
        return 0;                       // конец потока
    if (!c->started)
        return NET_E_INVAL;
    return NET_WOULD_BLOCK;
}

// сбросить непринятое соединение (очередь закрытого слушателя)
static void reset_conn(struct tcb* c) {
    if (c->state != CLOSED)
        send_seg(c, c->snd_nxt, F_RST | F_ACK, 0, 0);
    set_state(c, CLOSED);
    release(c);
}

void tcp_close(void* cp) {
    struct tcb* c = (struct tcb*)cp;
    if (--c->refs > 0)
        return;                         // сокет ещё открыт в другом процессе
    c->app_closed = 1;
    if (c->state == LISTEN) {
        for (int i = 0; i < TCP_CONNS; i++)
            if (conns[i].used && conns[i].parent == c)
                reset_conn(&conns[i]);
        set_state(c, CLOSED);
        release(c);
        return;
    }
    if (c->state == CLOSED || c->state == SYN_SENT) {
        if (c->state == SYN_SENT)
            send_seg(c, c->snd_nxt, F_RST, 0, 0);
        set_state(c, CLOSED);
        release(c);
        return;
    }
    if (c->rx_len && !c->peer_fin) {
        // программа ушла, не дочитав: сбросить соединение
        send_seg(c, c->snd_nxt, F_RST | F_ACK, 0, 0);
        set_state(c, CLOSED);
        release(c);
        return;
    }
    output(c);                          // FIN, когда отправится всё записанное
}

// SYN на слушающий порт: новое соединение в SYN_RCVD, ответ SYN+ACK
static void new_incoming(struct tcb* l, u32 src, u16 sport, u16 dport, u32 seq, u32 wnd) {
    int pending = 0;
    for (int i = 0; i < TCP_CONNS; i++)
        if (conns[i].used && conns[i].parent == l)
            pending++;
    if (pending >= BACKLOG)
        return;                         // очередь полна: клиент повторит SYN
    struct tcb* c = (struct tcb*)tcp_create();
    if (!c)
        return;
    c->started = 1;
    c->parent = l;
    c->rip = src;
    c->rport = sport;
    c->lport = dport;
    c->rcv_nxt = seq + 1;
    c->iss = pit_ticks() * 64000u + (u32)sport * 7919u;
    c->snd_una = c->iss;
    c->snd_nxt = c->iss + 1;
    c->snd_wnd = wnd;
    set_state(c, SYN_RCVD);
    send_seg(c, c->iss, F_SYN | F_ACK, 0, 0);
    timer_start(c);
}

// RST на сегмент к порту, где никого нет (RFC 793)
static void send_reset(u32 src, u16 sport, u16 dport, u32 seq, u32 ack, u8 flags, u32 dlen) {
    if (flags & F_RST)
        return;
    struct tcb t;
    net_zero(&t, sizeof(t));
    t.rip = src;
    t.rport = sport;
    t.lport = dport;
    t.rx_len = RING;                    // окно 0
    if (flags & F_ACK) {
        send_seg(&t, ack, F_RST, 0, 0);
    } else {
        t.rcv_nxt = seq + dlen + ((flags & F_SYN) ? 1 : 0) + ((flags & F_FIN) ? 1 : 0);
        send_seg(&t, 0, F_RST | F_ACK, 0, 0);
    }
}

void tcp_input(u32 src, const u8* p, u32 len) {
    if (len < 20)
        return;
    u32 hl = (u32)(p[12] >> 4) * 4;
    if (hl < 20 || hl > len)
        return;
    u8 ph[12];
    put32(ph, src);
    put32(ph + 4, netcfg.ip);
    ph[8] = 0;
    ph[9] = 6;
    put16(ph + 10, (u16)len);
    if (net_fold(net_sum(p, len, net_sum(ph, 12, 0))) != 0)
        return;                         // испорченный сегмент
    u16 sport = get16(p), dport = get16(p + 2);
    u32 seq = get32(p + 4), ack = get32(p + 8);
    u8 flags = p[13];
    u32 wnd = get16(p + 14);
    struct tcb* c = 0;
    for (int i = 0; i < TCP_CONNS; i++)
        if (conns[i].used && conns[i].started && conns[i].rip == src &&
            conns[i].rport == sport && conns[i].lport == dport)
            c = &conns[i];
    if (!c) {
        struct tcb* l = 0;
        for (int i = 0; i < TCP_CONNS; i++)
            if (conns[i].used && conns[i].state == LISTEN && conns[i].lport == dport)
                l = &conns[i];
        if (l && (flags & (F_SYN | F_ACK | F_RST)) == F_SYN)
            new_incoming(l, src, sport, dport, seq, wnd);
        else if (!l)
            send_reset(src, sport, dport, seq, ack, flags, len - hl);
        return;
    }
    if (c->state == CLOSED)
        return;

    if (c->state == SYN_RCVD) {
        if (flags & F_RST) {
            c->timer_on = 0;
            set_state(c, CLOSED);       // tcp_tick уберёт непринятое соединение
            return;
        }
        if (flags & F_SYN) {            // наш SYN+ACK потерялся — клиент повторил SYN
            send_seg(c, c->iss, F_SYN | F_ACK, 0, 0);
            return;
        }
        if (!(flags & F_ACK) || ack != c->iss + 1)
            return;
        c->snd_una = ack;
        c->snd_wnd = wnd;
        c->timer_on = 0;
        c->retries = 0;
        c->rto = RTO_MIN;
        c->tw_tick = pit_ticks();       // время входа в очередь accept
        set_state(c, ESTABLISHED);
        // дальше — как обычный сегмент: в нём уже могут быть данные
    }

    if (flags & F_RST) {
        c->err = c->state == SYN_SENT ? NET_E_REFUSED : NET_E_RESET;
        c->timer_on = 0;
        set_state(c, CLOSED);
        if (c->app_closed)
            release(c);
        return;
    }

    if (c->state == SYN_SENT) {
        if ((flags & (F_SYN | F_ACK)) == (F_SYN | F_ACK) && ack == c->iss + 1) {
            c->rcv_nxt = seq + 1;
            c->snd_una = ack;
            c->snd_wnd = wnd;
            c->timer_on = 0;
            c->retries = 0;
            c->rto = RTO_MIN;
            set_state(c, ESTABLISHED);
            send_seg(c, c->snd_nxt, F_ACK, 0, 0);
            output(c);
        }
        return;
    }

    // подтверждение наших данных (и FIN)
    if (flags & F_ACK) {
        if (seq_lt(c->snd_una, ack) && seq_le(ack, c->snd_nxt)) {
            u32 acked = ack - c->snd_una;
            int fin_acked = c->fin_sent && ack == c->fin_seq + 1;
            u32 data_acked = fin_acked ? acked - 1 : acked;
            if (data_acked > c->tx_len)
                data_acked = c->tx_len;
            c->tx_start = (c->tx_start + data_acked) % RING;
            c->tx_len -= data_acked;
            c->snd_una = ack;
            c->retries = 0;
            c->rto = RTO_MIN;
            if (c->snd_una == c->snd_nxt)
                c->timer_on = 0;
            else
                timer_start(c);
            if (fin_acked) {
                if (c->state == FIN_WAIT_1)
                    set_state(c, FIN_WAIT_2);
                else if (c->state == CLOSING) {
                    set_state(c, TIME_WAIT);
                    c->tw_tick = pit_ticks();
                } else if (c->state == LAST_ACK) {
                    set_state(c, CLOSED);
                    if (c->app_closed) {
                        release(c);
                        return;
                    }
                }
            }
        }
        c->snd_wnd = wnd;
    }

    // данные и FIN — только по порядку
    u32 dlen = len - hl;
    const u8* data = p + hl;
    int fin = (flags & F_FIN) != 0;
    if (dlen || fin) {
        if (seq == c->rcv_nxt && !c->peer_fin) {
            u32 n = dlen < rx_free(c) ? dlen : rx_free(c);
            u32 at = (c->rx_tail + c->rx_len) % RING;
            for (u32 i = 0; i < n; i++)
                c->rx[(at + i) % RING] = data[i];
            c->rx_len += n;
            c->rcv_nxt += n;
            if (fin && n == dlen) {
                c->rcv_nxt++;
                c->peer_fin = 1;
                if (c->state == ESTABLISHED)
                    set_state(c, CLOSE_WAIT);
                else if (c->state == FIN_WAIT_1)
                    set_state(c, CLOSING);
                else if (c->state == FIN_WAIT_2) {
                    set_state(c, TIME_WAIT);
                    c->tw_tick = pit_ticks();
                }
            }
        }
        send_seg(c, c->snd_nxt, F_ACK, 0, 0);   // ACK (или повторный — для чужих сегментов)
    }
    output(c);
}

void tcp_tick(void) {
    u32 now = pit_ticks();
    for (int i = 0; i < TCP_CONNS; i++) {
        struct tcb* c = &conns[i];
        if (!c->used)
            continue;
        if (c->state == TIME_WAIT && now - c->tw_tick >= 200) {
            set_state(c, CLOSED);
        }
        drop_rings(c);
        if (c->state == CLOSED) {
            if (c->app_closed || c->parent)  // закрыт программой или так и не принят
                release(c);
            continue;
        }
        if (c->state == LISTEN)
            continue;
        if (!c->timer_on || (int)(now - c->rto_tick) < 0)
            continue;
        // таймаут: повторить первый неподтверждённый сегмент
        // (SYN — до 4 раз: 1+2+4+8 с, данные — до 6)
        if (++c->retries > (c->state == SYN_SENT || c->state == SYN_RCVD ? 4u : MAX_RETRY)) {
            c->err = NET_E_TIMEOUT;
            c->timer_on = 0;
            set_state(c, CLOSED);
            continue;
        }
        c->rto = c->rto * 2 > RTO_MAX ? RTO_MAX : c->rto * 2;
        if (c->state == SYN_SENT) {
            send_seg(c, c->iss, F_SYN, 0, 0);
        } else if (c->state == SYN_RCVD) {
            send_seg(c, c->iss, F_SYN | F_ACK, 0, 0);
        } else {
            u32 fl = inflight(c);
            if (fl) {
                u8 buf[MSS];
                u32 n = fl > MSS ? MSS : fl;
                copy_from_tx(c, 0, buf, n);
                send_seg(c, c->snd_una, F_ACK | F_PSH, buf, n);
            } else if (c->fin_sent) {
                send_seg(c, c->fin_seq, F_FIN | F_ACK, 0, 0);
            }
        }
        timer_start(c);
    }
}

// готовность для poll: бит 1 — можно читать (данные, конец, ошибка, соединение
// для accept), 2 — можно писать, 4 — поток закончен (HUP)
int tcp_poll(void* cp) {
    struct tcb* c = (struct tcb*)cp;
    int r = 0;
    if (c->state == LISTEN) {
        for (int i = 0; i < TCP_CONNS; i++)
            if (conns[i].used && conns[i].parent == c && conns[i].state != SYN_RCVD &&
                conns[i].state != CLOSED)
                return 1;
        return 0;
    }
    if (!c->started && c->state == CLOSED)
        return 1 | 2;                   // ни к чему не подключён: вызов сразу вернёт ошибку
    if (c->rx_len || c->err || c->peer_fin || c->state == CLOSED || c->state == TIME_WAIT)
        r |= 1;
    if (c->err || c->peer_fin || c->state == CLOSED || c->state == TIME_WAIT)
        r |= 4;
    if (c->state != SYN_SENT && c->state != SYN_RCVD) {
        if ((c->state != ESTABLISHED && c->state != CLOSE_WAIT) || c->app_closed || c->err ||
            c->tx_len < RING)
            r |= 2;
    }
    return r;
}
