#ifndef BPOS_FS_H
#define BPOS_FS_H

#include "types.h"

// BFS4: блоки по 4 КБ, битовая карта, у файла — прямые и косвенные указатели;
// дерево каталогов поверх плоской таблицы записей, у записей — время изменения.
// Каталог задаётся индексом записи; FS_ROOT — корень. Пути — "/A/B",
// относительные (от cwd), с "." и ".."; регистр имён не важен.

#define FS_ROOT        (-1)
#define FS_MAX_SIZE    (64 * 1024 * 1024)   // предел размера файла (на деле — размер диска)

// коды ошибок (все < -1, чтобы не путаться с FS_ROOT)
#define FS_E_TOO_BIG  (-2)
#define FS_E_FULL     (-3)
#define FS_E_NAME     (-4)
#define FS_E_NOMEM    (-5)
#define FS_E_IO       (-6)
#define FS_E_NOENT    (-7)
#define FS_E_NOTDIR   (-8)
#define FS_E_ISDIR    (-9)
#define FS_E_NOTEMPTY (-10)
#define FS_E_EXISTS   (-11)

struct fs_dirent {
    char name[32];
    u32  size;
    u32  is_dir;
    u32  mtime;                         // время изменения, секунды Unix
};

int  fs_init(void);
int  fs_resolve(const char* path, int cwd);         // индекс записи, FS_ROOT или FS_E_*
int  fs_is_dir(int id);
int  fs_path_of(int id, char* buf, int len);        // "/DOCS/A.TXT"
int  fs_dir_next(int dir, int* iter, struct fs_dirent* out);   // 1 — есть, 0 — конец
int  fs_stat(const char* path, int cwd, u32* size, int* isdir);
int  fs_stat_time(const char* path, int cwd, u32* size, int* isdir, u32* mtime);
int  fs_exists(const char* path, int cwd);         // существует ли файл (не каталог)

// открытый файл: индекс записи; читать и писать — по блокам через кэш
int  fs_open_entry(const char* path, int cwd, int create, int trunc);   // индекс или FS_E_*
void fs_close_entry(int id);
void fs_ref_entry(int id);              // +1 к открытию (mmap), пара — fs_close_entry            // последнее закрытие удалённого файла освобождает блоки
long fs_pread(int id, u32 off, void* buf, u32 len);         // байт прочитано или FS_E_*
long fs_pwrite(int id, u32 off, const void* buf, u32 len);  // байт записано или FS_E_*
u32  fs_entry_size(int id);
u32  fs_entry_mtime(int id);            // FS_ROOT — время загрузки
int  fs_truncate_entry(int id, u32 size);   // обрезать или дополнить нулями: 0 или FS_E_*
int  fs_sync(void);                     // кэш, bitmap и таблица — на диск
void fs_sync_tick(void);                // из главного цикла: fs_sync раз в секунду
int  fs_check(int fix, char* out, u32 max);   // fsck: число проблем, отчёт текстом

void* fs_read(const char* path, int cwd, u32* size);          // kmalloc-буфер или 0
int  fs_store(const char* path, int cwd, const void* data, u32 len);   // 0 или FS_E_*
int  fs_unlink(const char* path, int cwd);
int  fs_mkdir(const char* path, int cwd);
int  fs_rmdir(const char* path, int cwd);
int  fs_rename(const char* oldp, const char* newp, int cwd);
const char* fs_strerror(int err);

// команды шелла (печатают результат)
void fs_list(const char* path, int cwd);
void fs_cat(const char* path, int cwd);
void fs_touch(const char* path, int cwd);
void fs_write(const char* path, int cwd, const char* text);
void fs_rm(const char* path, int cwd);
void fs_mkdir_cmd(const char* path, int cwd);
void fs_rmdir_cmd(const char* path, int cwd);
void fs_df(void);
void fs_check_cmd(int fix);
int  fs_info(u32 out[7]);              // файлы, каталоги, макс. записей, КБ занято, КБ всего,
                                        // размер блока, макс. файл (КБ)

#endif
