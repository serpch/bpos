// ============================================
// BpOS — TCP (клиент): активное открытие, поток данных, закрытие
// У соединения два кольца по 16 КБ: rx — принятое и ещё не прочитанное
// программой (его свободное место — наше окно), tx — записанное
// программой и ещё не подтверждённое (начинается с байта snd_una).
// Отправка — сегментами до MSS в пределах окна получателя. Потеря —
// таймер (RTO 1 с, удвоение, 6 попыток) повторяет первый
// неподтверждённый сегмент. Приём только по порядку: чужие сегменты
// отбрасываются с повторным ACK — отправитель повторит.
// Состояния: SYN_SENT -> ESTABLISHED -> (FIN_WAIT_1 -> FIN_WAIT_2 |
// CLOSE_WAIT -> LAST_ACK) -> TIME_WAIT (2 с) -> CLOSED.
// ============================================

#include "net.h"
#include "../mem.h"
#include "../pit.h"
#include "../klog.h"

#define TCP_CONNS 8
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

enum { CLOSED, SYN_SENT, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2, CLOSE_WAIT, LAST_ACK, CLOSING, TIME_WAIT };
static const char* const state_names[] = {
    "CLOSED", "SYN_SENT", "ESTABLISHED", "FIN_WAIT_1", "FIN_WAIT_2",
    "CLOSE_WAIT", "LAST_ACK", "CLOSING", "TIME_WAIT",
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
    u32 tw_tick;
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
    klog("tcp: %u -> %s:%u %s -> %s", c->lport, a, c->rport, state_names[c->state], state_names[s]);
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

void* tcp_create(void) {
    for (int i = 0; i < TCP_CONNS; i++) {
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
        return c;
    }
    return 0;
}

int tcp_connect(void* cp, u32 ip, u16 port) {
    struct tcb* c = (struct tcb*)cp;
    if (c->err)
        return c->err;
    if (!c->started) {
        if (!netcfg.configured)
            return NET_E_DOWN;
        c->started = 1;
        c->rip = ip;
        c->rport = port;
        c->lport = next_port++;
        if (next_port < 49152)
            next_port = 49152;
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

void tcp_close(void* cp) {
    struct tcb* c = (struct tcb*)cp;
    c->app_closed = 1;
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
    if (!c || c->state == CLOSED)
        return;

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
        if (c->state == CLOSED) {
            if (c->app_closed)
                release(c);
            continue;
        }
        if (!c->timer_on || (int)(now - c->rto_tick) < 0)
            continue;
        // таймаут: повторить первый неподтверждённый сегмент
        // (SYN — до 4 раз: 1+2+4+8 с, данные — до 6)
        if (++c->retries > (c->state == SYN_SENT ? 4u : MAX_RETRY)) {
            c->err = NET_E_TIMEOUT;
            c->timer_on = 0;
            set_state(c, CLOSED);
            continue;
        }
        c->rto = c->rto * 2 > RTO_MAX ? RTO_MAX : c->rto * 2;
        if (c->state == SYN_SENT) {
            send_seg(c, c->iss, F_SYN, 0, 0);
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
