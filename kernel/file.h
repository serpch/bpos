#ifndef BPOS_FILE_H
#define BPOS_FILE_H

#include "types.h"

// Дескрипторы файлов процессов: 0 — ввод консоли, 1/2 — вывод в консоль,
// 3..MAX_FD-1 — файлы BFS. Файл целиком живёт в буфере ядра, на диск
// попадает при close() (если менялся).
#define MAX_FD 8

#define O_RDONLY 0x000
#define O_WRONLY 0x001
#define O_RDWR   0x002
#define O_CREAT  0x040
#define O_TRUNC  0x200
#define O_APPEND 0x400

int  file_open(int slot, const char* name, int flags);  // fd или <0
long file_read(int slot, int fd, u8* dst, u64 len);
long file_write(int slot, int fd, const u8* src, u64 len);
int  file_close(int slot, int fd);                       // 0 или FS_E_*
void file_close_all(int slot);                           // без сохранения (процесс умер)

#endif
