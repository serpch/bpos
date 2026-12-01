// ============================================
// BpOS — кэш блоков файловой системы
// NBUF буферов по 4 КБ в одном kmalloc. Каждый помнит номер блока,
// признак «изменён» и время последнего обращения (счётчик). bget отдаёт
// буфер блока; если блока в кэше нет, занимает самый давно не
// использованный буфер (сначала записав его на диск, если он изменён).
// Изменённые блоки уходят на диск при вытеснении и в bsync (закрытие
// файла, раз в секунду из главного цикла, перед перезагрузкой).
// ============================================

#include "bcache.h"
#include "ata.h"
#include "mem.h"

#define NBUF 32
#define SPB  (BLOCK_SIZE / 512)         // секторов в блоке

struct buf {
    u32 blk;
    int valid, dirty;
    u32 used;                           // «время» последнего обращения
    u8* data;
};

static struct buf bufs[NBUF];
static u8* pool;
static u32 base;
static u32 clock_;

int bcache_init(u32 base_lba) {
    base = base_lba;
    if (!pool)
        pool = (u8*)kmalloc(NBUF * BLOCK_SIZE);
    if (!pool)
        return -1;
    for (int i = 0; i < NBUF; i++) {
        bufs[i].valid = bufs[i].dirty = 0;
        bufs[i].data = pool + i * BLOCK_SIZE;
    }
    return 0;
}

int bread_raw(u32 blk, void* buf) {
    return ata_read(base + blk * SPB, SPB, buf);
}

int bwrite_raw(u32 blk, const void* buf) {
    return ata_write(base + blk * SPB, SPB, buf);
}

static int flush(struct buf* b) {
    if (!b->valid || !b->dirty)
        return 0;
    b->dirty = 0;
    return bwrite_raw(b->blk, b->data);
}

u8* bget(u32 blk, int read) {
    struct buf* victim = &bufs[0];
    for (int i = 0; i < NBUF; i++) {
        struct buf* b = &bufs[i];
        if (b->valid && b->blk == blk) {
            b->used = ++clock_;
            return b->data;
        }
        if (!b->valid || (victim->valid && b->used < victim->used))
            victim = b;
    }
    if (flush(victim) != 0)
        return 0;
    victim->valid = 0;
    if (read) {
        if (bread_raw(blk, victim->data) != 0)
            return 0;
    }
    victim->blk = blk;
    victim->valid = 1;
    victim->dirty = 0;
    victim->used = ++clock_;
    return victim->data;
}

void bdirty(u32 blk) {
    for (int i = 0; i < NBUF; i++)
        if (bufs[i].valid && bufs[i].blk == blk)
            bufs[i].dirty = 1;
}

void bforget(u32 blk) {
    for (int i = 0; i < NBUF; i++)
        if (bufs[i].valid && bufs[i].blk == blk)
            bufs[i].valid = bufs[i].dirty = 0;
}

int bsync(void) {
    int rc = 0;
    for (int i = 0; i < NBUF; i++)
        if (flush(&bufs[i]) != 0)
            rc = -1;
    return rc;
}
