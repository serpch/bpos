#ifndef BPOS_FS_H
#define BPOS_FS_H

#include "types.h"

int  fs_init(void);
void fs_list(void);
void fs_cat(const char* name);
void fs_touch(const char* name);
void fs_write(const char* name, const char* text);
void fs_rm(const char* name);
void fs_df(void);
void* fs_read(const char* name, u32* size);   // kmalloc-буфер или 0

// коды ошибок fs_store / fs_unlink
#define FS_E_TOO_BIG (-1)
#define FS_E_FULL    (-2)
#define FS_E_NAME    (-3)
#define FS_E_NOMEM   (-4)
#define FS_E_IO      (-5)
#define FS_E_NOENT   (-6)
#define FS_MAX_SIZE  (255 * 512)          // предел размера файла (ata: u8 count)

int  fs_store(const char* name, const void* data, u32 len);   // 0 или FS_E_*
int  fs_unlink(const char* name);
int  fs_exists(const char* name);
const char* fs_strerror(int err);

// перебор директории (для окна «Файлы»): слоты 0..fs_slots()-1,
// fs_get возвращает имя или 0 для пустого слота
int         fs_slots(void);
const char* fs_get(int i, u32* size);

#endif
