// ============================================
// BpOS — драйвер ATA (PIO-режим, primary bus, master)
// Чтение секторов по LBA28 через порты 0x1F0-0x1F7.
// ============================================

#include "types.h"
#include "io.h"

#define ATA_DATA   0x1F0
#define ATA_SECTCNT 0x1F2
#define ATA_LBA_LO 0x1F3
#define ATA_LBA_MID 0x1F4
#define ATA_LBA_HI 0x1F5
#define ATA_DRIVE  0x1F6
#define ATA_CMD    0x1F7

#define ATA_STATUS_BUSY 0x80
#define ATA_STATUS_DRQ  0x08
#define ATA_STATUS_ERR  0x01

#define ATA_CMD_READ   0x20
#define ATA_CMD_WRITE  0x30
#define ATA_CMD_FLUSH  0xE7

// задержка ~400 нс: четырёкратное чтение статуса
static void ata_delay(void) {
    inb(ATA_CMD);
    inb(ATA_CMD);
    inb(ATA_CMD);
    inb(ATA_CMD);
}

static void insw(u16 port, void* buf, u32 count) {
    __asm__ volatile("rep insw" : "+D"(buf), "+c"(count) : "d"(port) : "memory");
}

static void outsw(u16 port, const void* buf, u32 count) {
    __asm__ volatile("rep outsw" : "+S"(buf), "+c"(count) : "d"(port));
}

// ждём снятия BUSY (без проверки DRQ — для flush)
static int ata_wait_ready(void) {
    ata_delay();
    u8 s;
    do {
        s = inb(ATA_CMD);
    } while (s & ATA_STATUS_BUSY);
    return (s & ATA_STATUS_ERR) ? -1 : 0;
}

// ждём готовности: снимается BUSY, выставляется DRQ
static int ata_poll(void) {
    ata_delay();
    u8 s;
    do {
        s = inb(ATA_CMD);
    } while (s & ATA_STATUS_BUSY);
    if (s & ATA_STATUS_ERR)
        return -1;
    if (!(s & ATA_STATUS_DRQ))
        return -2;
    return 0;
}

// читает count секторов по LBA в buf (buf должен быть выровнен хотя бы на 2)
int ata_read_sectors(u32 lba, u8 count, void* buf) {
    outb(ATA_DRIVE, 0xE0 | (u8)((lba >> 24) & 0x0F));   // master, LBA
    ata_delay();
    outb(ATA_SECTCNT, count);
    outb(ATA_LBA_LO,  (u8)(lba & 0xFF));
    outb(ATA_LBA_MID, (u8)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HI,  (u8)((lba >> 16) & 0xFF));
    outb(ATA_CMD, ATA_CMD_READ);

    u16* out = (u16*)buf;
    for (int i = 0; i < count; i++) {
        if (ata_poll() != 0)
            return -1;
        insw(ATA_DATA, out, 256);
        out += 256;
    }
    return 0;
}

// пишет count секторов из buf по LBA (buf выровнен хотя бы на 2)
int ata_write_sectors(u32 lba, u8 count, const void* buf) {
    outb(ATA_DRIVE, 0xE0 | (u8)((lba >> 24) & 0x0F));   // master, LBA
    ata_delay();
    outb(ATA_SECTCNT, count);
    outb(ATA_LBA_LO,  (u8)(lba & 0xFF));
    outb(ATA_LBA_MID, (u8)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HI,  (u8)((lba >> 16) & 0xFF));
    outb(ATA_CMD, ATA_CMD_WRITE);

    const u16* in = (const u16*)buf;
    for (int i = 0; i < count; i++) {
        if (ata_poll() != 0)
            return -1;
        outsw(ATA_DATA, in, 256);
        in += 256;
    }

    // сброс кэша — чтобы данные точно ушли на носитель
    outb(ATA_CMD, ATA_CMD_FLUSH);
    return ata_wait_ready();
}

// любое число секторов: кусками по 128 (поле SECTCNT — один байт)
int ata_read(u32 lba, u32 count, void* buf) {
    u8* p = (u8*)buf;
    while (count) {
        u8 n = count > 128 ? 128 : (u8)count;
        if (ata_read_sectors(lba, n, p) != 0)
            return -1;
        lba += n;
        p += (u32)n * 512;
        count -= n;
    }
    return 0;
}

int ata_write(u32 lba, u32 count, const void* buf) {
    const u8* p = (const u8*)buf;
    while (count) {
        u8 n = count > 128 ? 128 : (u8)count;
        if (ata_write_sectors(lba, n, p) != 0)
            return -1;
        lba += n;
        p += (u32)n * 512;
        count -= n;
    }
    return 0;
}
