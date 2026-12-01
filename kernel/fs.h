#ifndef BPOS_FS_H
#define BPOS_FS_H

#include "types.h"

// BFS3: дерево каталогов поверх плоской таблицы записей, у записей — время изменения.
// Каталог задаётся индексом записи; FS_ROOT — корень. Пути — "/A/B",
// относительные (от cwd), с "." и ".."; регистр имён не важен.

#define FS_ROOT        (-1)
#define FS_MAX_ENTRIES 256
#define FS_MAX_SIZE    (1024 * 1024)    // предел размера файла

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
int  fs_info(u32 out[7]);              // файлы, каталоги, макс. записей, КБ занято, всего, крупнейший, макс. файл

#endif
