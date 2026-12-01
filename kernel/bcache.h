#ifndef BPOS_BCACHE_H
#define BPOS_BCACHE_H

#include "types.h"

// Кэш блоков ФС: 32 блока по 4 КБ, вытеснение LRU, отложенная запись.
// Указатель от bget действует до следующего bget (блок может быть вытеснен),
// поэтому изменения отмечаются bdirty сразу после записи в буфер.

#define BLOCK_SIZE 4096

int  bcache_init(u32 base_lba);         // base_lba — LBA блока 0 ФС; 0 или -1 (нет памяти)
u8*  bget(u32 blk, int read);           // read = 0: блок будет перезаписан целиком, с диска не читать
void bdirty(u32 blk);
void bforget(u32 blk);                  // блок освобождён: его изменения не нужны
int  bsync(void);                       // записать все изменённые; 0 или -1
int  bread_raw(u32 blk, void* buf);     // мимо кэша (метаданные)
int  bwrite_raw(u32 blk, const void* buf);

#endif
