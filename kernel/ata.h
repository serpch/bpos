#ifndef BPOS_ATA_H
#define BPOS_ATA_H

#include "types.h"

int ata_read_sectors(u32 lba, u8 count, void* buf);
int ata_write_sectors(u32 lba, u8 count, const void* buf);
int ata_read(u32 lba, u32 count, void* buf);          // любое число секторов
int ata_write(u32 lba, u32 count, const void* buf);

#endif
