// ============================================
// BpOS — открытые файлы процессов (fd 3..7)
// open() читает файл целиком в буфер ядра (kmalloc), read/write
// работают с буфером, close() записывает изменённый буфер на диск
// через fs_store. Размер файла ограничен BFS (255 секторов).
// Если процесс умер, не закрыв файл, изменения теряются.
// ============================================

#include "file.h"
#include "fs.h"
#include "mem.h"
#include "task.h"

struct ofile {
    int  used;
    char name[32];
    u8*  buf;
    u32  size, cap, pos;
    int  writable, dirty;
};

static struct ofile files[MAX_TASKS][MAX_FD];

static void copy(u8* d, const u8* s, u64 n) {
    for (u64 i = 0; i < n; i++)
        d[i] = s[i];
}

static int grow(struct ofile* f, u32 need) {
    if (need <= f->cap)
        return 0;
    if (need > FS_MAX_SIZE)
        return -1;
    u32 cap = f->cap ? f->cap : 512;
    while (cap < need)
        cap *= 2;
    if (cap > FS_MAX_SIZE)
        cap = FS_MAX_SIZE;
    u8* nb = (u8*)kmalloc(cap);
    if (!nb)
        return -1;
    if (f->buf) {
        copy(nb, f->buf, f->size);
        kfree(f->buf);
    }
    f->buf = nb;
    f->cap = cap;
    return 0;
}

int file_open(int slot, const char* name, int flags) {
    int fd = -1;
    for (int i = 3; i < MAX_FD; i++)
        if (!files[slot][i].used) {
            fd = i;
            break;
        }
    if (fd < 0)
        return -1;                      // нет свободного дескриптора

    int acc = flags & 3;
    int exists = fs_exists(name);
    if (!exists && !(flags & O_CREAT))
        return -2;                      // нет файла

    struct ofile* f = &files[slot][fd];
    f->buf = 0;
    f->size = f->cap = f->pos = 0;
    f->writable = acc != O_RDONLY;
    f->dirty = 0;
    int n = 0;
    for (; name[n] && n < 31; n++)
        f->name[n] = name[n];
    f->name[n] = 0;

    if (exists && !(flags & O_TRUNC)) {
        u32 size = 0;
        u8* data = (u8*)fs_read(name, &size);   // 0 и для пустого файла
        if (data) {
            f->buf = data;
            f->size = f->cap = size;
        }
    } else if (f->writable) {
        f->dirty = 1;                   // O_TRUNC/O_CREAT: при close файл станет пустым/новым
    }
    if (flags & O_APPEND)
        f->pos = f->size;
    f->used = 1;
    return fd;
}

static struct ofile* get(int slot, int fd) {
    if (fd < 3 || fd >= MAX_FD || !files[slot][fd].used)
        return 0;
    return &files[slot][fd];
}

long file_read(int slot, int fd, u8* dst, u64 len) {
    struct ofile* f = get(slot, fd);
    if (!f)
        return -1;
    u64 left = f->size - f->pos;
    if (len > left)
        len = left;
    copy(dst, f->buf + f->pos, len);
    f->pos += (u32)len;
    return (long)len;
}

long file_write(int slot, int fd, const u8* src, u64 len) {
    struct ofile* f = get(slot, fd);
    if (!f || !f->writable)
        return -1;
    if ((u64)f->pos + len > FS_MAX_SIZE || grow(f, f->pos + (u32)len) != 0)
        return -1;
    copy(f->buf + f->pos, src, len);
    f->pos += (u32)len;
    if (f->pos > f->size)
        f->size = f->pos;
    f->dirty = 1;
    return (long)len;
}

int file_close(int slot, int fd) {
    struct ofile* f = get(slot, fd);
    if (!f)
        return -1;
    int rc = 0;
    if (f->dirty)
        rc = fs_store(f->name, f->buf, f->size);
    if (f->buf)
        kfree(f->buf);
    f->buf = 0;
    f->used = 0;
    return rc;
}

void file_close_all(int slot) {
    for (int fd = 3; fd < MAX_FD; fd++) {
        struct ofile* f = &files[slot][fd];
        if (!f->used)
            continue;
        if (f->buf)
            kfree(f->buf);
        f->buf = 0;
        f->used = 0;
    }
}
