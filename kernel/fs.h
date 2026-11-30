#ifndef BPOS_FS_H
#define BPOS_FS_H

int  fs_init(void);
void fs_list(void);
void fs_cat(const char* name);
void fs_touch(const char* name);
void fs_write(const char* name, const char* text);
void fs_rm(const char* name);
void fs_df(void);

// перебор директории (для окна «Файлы»): слоты 0..fs_slots()-1,
// fs_get возвращает имя или 0 для пустого слота
int         fs_slots(void);
const char* fs_get(int i, u32* size);

#endif
