// ============================================
// BpOS — драйвер Intel e1000 (82540EM, PCI 8086:100E; так же 100F, 10D3)
// Регистры — в MMIO по BAR0 (в QEMU около 0xFEB80000, это внутри
// identity-map 4 ГБ). Приём и передача — через кольца дескрипторов в
// памяти: карта сама пишет кадры в наши буферы (DMA) и ставит бит DD.
// Кольца и буферы — физически непрерывные страницы (pmm_alloc_pages),
// их физический адрес совпадает с виртуальным.
// Прерывания не используются: net_poll (главный цикл задачи 0, не реже
// 100 раз в секунду благодаря таймеру) забирает готовые кадры.
// ============================================

#include "net.h"
#include "../pci.h"
#include "../mem.h"
#include "../klog.h"

// регистры
#define REG_CTRL   0x0000
#define REG_STATUS 0x0008
#define REG_EERD   0x0014
#define REG_ICR    0x00C0
#define REG_IMS    0x00D0
#define REG_IMC    0x00D8
#define INT_LSC    (1u << 2)            // смена состояния линка
#define INT_RXDMT0 (1u << 4)            // кольцо приёма почти пусто
#define INT_RXO    (1u << 6)            // переполнение приёма
#define INT_RXT0   (1u << 7)            // кадр принят
#define REG_RCTL   0x0100
#define REG_TCTL   0x0400
#define REG_TIPG   0x0410
#define REG_RDBAL  0x2800
#define REG_RDBAH  0x2804
#define REG_RDLEN  0x2808
#define REG_RDH    0x2810
#define REG_RDT    0x2818
#define REG_TDBAL  0x3800
#define REG_TDBAH  0x3804
#define REG_TDLEN  0x3808
#define REG_TDH    0x3810
#define REG_TDT    0x3818
#define REG_MTA    0x5200
#define REG_RAL0   0x5400
#define REG_RAH0   0x5404

#define CTRL_SLU   (1u << 6)
#define CTRL_ASDE  (1u << 5)
#define CTRL_RST   (1u << 26)
#define RCTL_EN    (1u << 1)
#define RCTL_BAM   (1u << 15)
#define RCTL_SECRC (1u << 26)           // отрезать CRC — длина кадра без 4 байт
#define TCTL_EN    (1u << 1)
#define TCTL_PSP   (1u << 3)
#define TX_EOP     0x01
#define TX_IFCS    0x02
#define TX_RS      0x08
#define DESC_DD    0x01

#define RX_COUNT 32
#define TX_COUNT 16
#define BUF_SIZE 2048

struct rx_desc {
    u64 addr;
    u16 length;
    u16 csum;
    u8  status;
    u8  errors;
    u16 special;
} __attribute__((packed));

struct tx_desc {
    u64 addr;
    u16 length;
    u8  cso;
    u8  cmd;
    u8  status;
    u8  css;
    u16 special;
} __attribute__((packed));

static volatile u8* mmio;
static struct rx_desc* rx;
static struct tx_desc* tx;
static u8* rx_buf;
static u8* tx_buf;
static u32 rx_next = 0, tx_next = 0;

static u32 rd(u32 reg) { return *(volatile u32*)(mmio + reg); }
static void wr(u32 reg, u32 v) { *(volatile u32*)(mmio + reg) = v; }

static u16 eeprom_read(u8 addr) {
    wr(REG_EERD, 1u | ((u32)addr << 8));
    for (int i = 0; i < 100000; i++) {
        u32 v = rd(REG_EERD);
        if (v & (1u << 4))
            return (u16)(v >> 16);
    }
    return 0;
}

int e1000_irq = -1;                     // линия IRQ (из PCI 0x3C) или -1 — только опрос
volatile u32 e1000_irq_count;

// из int_dispatch: чтение ICR снимает запрос прерывания
void e1000_irq_handler(void) {
    (void)rd(REG_ICR);
    e1000_irq_count++;
}

int irq_enable(int irq);                // idt.c

int e1000_init(void) {
    static const u16 ids[] = { 0x100E, 0x100F, 0x10D3 };
    int slot = -1;
    for (int i = 0; i < 3 && slot < 0; i++)
        slot = pci_find(0x8086, ids[i]);
    if (slot < 0)
        return -1;
    u32 bar0 = pci_read32(0, (u8)slot, 0, 0x10);
    mmio = (volatile u8*)(uptr)(bar0 & ~0xFu);
    // PCI: разрешить память и bus mastering (DMA)
    u32 cmd = pci_read32(0, (u8)slot, 0, 0x04);
    pci_write32(0, (u8)slot, 0, 0x04, cmd | 0x06);

    wr(REG_IMC, 0xFFFFFFFF);            // прерывания выключены до настройки колец
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_RST);
    for (volatile int i = 0; i < 100000; i++) {}
    wr(REG_IMC, 0xFFFFFFFF);
    (void)rd(REG_ICR);
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_SLU | CTRL_ASDE);

    // MAC: из RAL0/RAH0, если пусто — из EEPROM
    u32 ral = rd(REG_RAL0), rah = rd(REG_RAH0);
    if (ral == 0) {
        u16 w0 = eeprom_read(0), w1 = eeprom_read(1), w2 = eeprom_read(2);
        ral = (u32)w0 | ((u32)w1 << 16);
        rah = (u32)w2 | (1u << 31);
        wr(REG_RAL0, ral);
        wr(REG_RAH0, rah);
    }
    for (int i = 0; i < 4; i++)
        netcfg.mac[i] = (u8)(ral >> (8 * i));
    netcfg.mac[4] = (u8)rah;
    netcfg.mac[5] = (u8)(rah >> 8);
    for (int i = 0; i < 128; i++)
        wr(REG_MTA + i * 4, 0);

    // кольца и буферы
    u32 rx_ring = pmm_alloc_pages(1);           // 32 * 16 = 512 байт
    u32 tx_ring = pmm_alloc_pages(1);
    u32 rxb = pmm_alloc_pages(RX_COUNT * BUF_SIZE / 4096);
    u32 txb = pmm_alloc_pages(TX_COUNT * BUF_SIZE / 4096);
    if (!rx_ring || !tx_ring || !rxb || !txb)
        return -2;
    rx = (struct rx_desc*)(uptr)rx_ring;
    tx = (struct tx_desc*)(uptr)tx_ring;
    rx_buf = (u8*)(uptr)rxb;
    tx_buf = (u8*)(uptr)txb;
    net_zero(rx, 4096);
    net_zero(tx, 4096);
    for (int i = 0; i < RX_COUNT; i++)
        rx[i].addr = rxb + (u32)i * BUF_SIZE;
    for (int i = 0; i < TX_COUNT; i++) {
        tx[i].addr = txb + (u32)i * BUF_SIZE;
        tx[i].status = DESC_DD;                 // свободен
    }

    wr(REG_RDBAL, rx_ring);
    wr(REG_RDBAH, 0);
    wr(REG_RDLEN, RX_COUNT * sizeof(struct rx_desc));
    wr(REG_RDH, 0);
    wr(REG_RDT, RX_COUNT - 1);
    wr(REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);      // буфер 2 КБ (BSIZE = 00)

    wr(REG_TDBAL, tx_ring);
    wr(REG_TDBAH, 0);
    wr(REG_TDLEN, TX_COUNT * sizeof(struct tx_desc));
    wr(REG_TDH, 0);
    wr(REG_TDT, 0);
    wr(REG_TCTL, TCTL_EN | TCTL_PSP | (0x10u << 4) | (0x40u << 12));
    wr(REG_TIPG, 10 | (8u << 10) | (6u << 20));
    rx_next = 0;
    tx_next = 0;

    // прерывание о приёме: hlt главного цикла просыпается сразу, а не на тике
    int line = (int)(pci_read32(0, (u8)slot, 0, 0x3C) & 0xFF);
    if (irq_enable(line) == 0) {
        e1000_irq = line;
        (void)rd(REG_ICR);
        wr(REG_IMS, INT_RXT0 | INT_RXO | INT_RXDMT0 | INT_LSC);
    }
    klog("e1000: PCI slot %d, mmio %p, IRQ %d, MAC %x:%x:%x:%x:%x:%x, link %s", slot, (u64)(uptr)mmio,
         e1000_irq, netcfg.mac[0], netcfg.mac[1], netcfg.mac[2], netcfg.mac[3], netcfg.mac[4],
         netcfg.mac[5], (rd(REG_STATUS) & 2) ? "up" : "down");
    return 0;
}

int e1000_send(const void* frame, u32 len) {
    if (len > BUF_SIZE)
        return -1;
    struct tx_desc* d = &tx[tx_next];
    for (int i = 0; i < 100000 && !(d->status & DESC_DD); i++) {}     // ждать свободный
    if (!(d->status & DESC_DD))
        return -1;
    u32 n = len < 60 ? 60 : len;        // минимальный кадр Ethernet (без CRC)
    u8* buf = tx_buf + tx_next * BUF_SIZE;
    net_copy(buf, frame, len);
    if (n > len)
        net_zero(buf + len, n - len);
    d->length = (u16)n;
    d->cmd = TX_EOP | TX_IFCS | TX_RS;
    d->status = 0;
    tx_next = (tx_next + 1) % TX_COUNT;
    wr(REG_TDT, tx_next);
    netcfg.tx_packets++;
    netcfg.tx_bytes += n;
    return 0;
}

int e1000_receive(void (*cb)(const u8* frame, u32 len)) {
    int n = 0;
    while (rx[rx_next].status & DESC_DD) {
        struct rx_desc* d = &rx[rx_next];
        if (d->errors == 0 && d->length > 14) {
            netcfg.rx_packets++;
            netcfg.rx_bytes += d->length;
            cb(rx_buf + rx_next * BUF_SIZE, d->length);
        } else {
            netcfg.rx_dropped++;
        }
        d->status = 0;
        wr(REG_RDT, rx_next);           // вернуть дескриптор карте
        rx_next = (rx_next + 1) % RX_COUNT;
        n++;
    }
    return n;
}
