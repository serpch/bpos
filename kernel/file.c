// ============================================
// BpOS — дескрипторы, открытые файлы и каналы
// Объекты со счётчиком ссылок: один файл или конец канала могут
// держать несколько дескрипторов (dup2, наследование от шелла).
//   файл  — содержимое целиком в буфере ядра; при последнем закрытии
//           изменённый буфер записывается на диск (fs_store) — и при
//           выходе процесса, иначе вывод `prog > FILE` пропал бы;
//   канал — кольцо на 4 КБ; чтение из пустого ждёт, пока есть писатели
//           (иначе EOF), запись в полный ждёт, пока есть читатели
//           (иначе -1). Ожидание — FD_WOULD_BLOCK: системный вызов
//           усыпляет процесс и повторяет вызов после пробуждения.
// Ввод/вывод консоли обрабатывает syscall.c (нужен шелл и VGA).
// ============================================

#include "file.h"
#include "fs.h"
#include "mem.h"
#include "task.h"
#include "net/net.h"

#define PIPE_SIZE 4096

struct ofile {
    int  refs;
    char path[64];
    int  cwd;
    u8*  buf;
    u32  size, cap, pos;
    int  writable, dirty;
};

struct pipe {
    int refs_r, refs_w;
    u32 head, tail;                     // head — запись, tail — чтение
    u8  data[PIPE_SIZE];
};

static struct fd_ref fds[MAX_TASKS][MAX_FD];

static void copy(u8* d, const u8* s, u64 n) {
    for (u64 i = 0; i < n; i++)
        d[i] = s[i];
}

// --- файлы ---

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

void* file_obj_open(const char* path, int cwd, int flags, int* err) {
    int acc = flags & 3;
    u32 size = 0;
    int isdir = 0;
    int exists = fs_stat(path, cwd, &size, &isdir) == 0;
    if (exists && isdir) {
        *err = FS_E_ISDIR;
        return 0;
    }
    if (!exists && !(flags & O_CREAT)) {
        *err = FS_E_NOENT;
        return 0;
    }
    struct ofile* f = (struct ofile*)kmalloc(sizeof(struct ofile));
    if (!f) {
        *err = FS_E_NOMEM;
        return 0;
    }
    f->refs = 1;
    f->cwd = cwd;
    int n = 0;
    for (; path[n] && n < 63; n++)
        f->path[n] = path[n];
    f->path[n] = 0;
    f->buf = 0;
    f->size = f->cap = f->pos = 0;
    f->writable = acc != O_RDONLY;
    f->dirty = 0;
    if (exists && !(flags & O_TRUNC)) {
        u8* data = (u8*)fs_read(path, cwd, &size);
        if (!data) {
            kfree(f);
            *err = FS_E_IO;
            return 0;
        }
        f->buf = data;
        f->size = f->cap = size;
    } else if (f->writable) {
        f->dirty = 1;                   // новый/обрезанный файл появится при закрытии
    }
    if (flags & O_APPEND)
        f->pos = f->size;
    return f;
}

static int file_release(struct ofile* f) {
    if (--f->refs > 0)
        return 0;
    int rc = 0;
    if (f->dirty)
        rc = fs_store(f->path, f->cwd, f->buf, f->size);
    if (f->buf)
        kfree(f->buf);
    kfree(f);
    return rc;
}

// --- каналы ---

int pipe_create(void** rd, void** wr) {
    struct pipe* p = (struct pipe*)kmalloc(sizeof(struct pipe));
    if (!p)
        return -1;
    p->refs_r = p->refs_w = 1;
    p->head = p->tail = 0;
    *rd = p;
    *wr = p;
    return 0;
}

static void pipe_release(struct pipe* p, int writer) {
    if (writer)
        p->refs_w--;
    else
        p->refs_r--;
    task_wake_input();                  // ждущая сторона увидит EOF / разрыв
    if (p->refs_r <= 0 && p->refs_w <= 0)
        kfree(p);
}

// --- таблица дескрипторов ---

static void ref_add(int type, void* obj) {
    if (type == FD_FILE)
        ((struct ofile*)obj)->refs++;
    else if (type == FD_PIPE_R)
        ((struct pipe*)obj)->refs_r++;
    else if (type == FD_PIPE_W)
        ((struct pipe*)obj)->refs_w++;
    else if (type == FD_TCP)
        tcp_hold(obj);
    else if (type == FD_UDP)
        udp_hold(obj);
}

static int ref_drop(int type, void* obj) {
    if (type == FD_FILE)
        return file_release((struct ofile*)obj);
    if (type == FD_TCP) {               // соединение закроется с последней ссылкой
        tcp_close(obj);
        return 0;
    }
    if (type == FD_UDP) {
        udp_close(obj);
        return 0;
    }
    if (type == FD_PIPE_R || type == FD_PIPE_W)
        pipe_release((struct pipe*)obj, type == FD_PIPE_W);
    return 0;
}

void fd_init_task(int slot) {
    for (int i = 0; i < MAX_FD; i++) {
        fds[slot][i].type = FD_NONE;
        fds[slot][i].obj = 0;
    }
    fds[slot][0].type = FD_CON_IN;
    fds[slot][1].type = FD_CON_OUT;
    fds[slot][2].type = FD_CON_OUT;
}

// поставить объект на дескриптор (ссылка переходит дескриптору)
void fd_install(int slot, int fd, int type, void* obj) {
    struct fd_ref* r = &fds[slot][fd];
    if (r->type != FD_NONE)
        ref_drop(r->type, r->obj);
    r->type = type;
    r->obj = obj;
}

int fd_type(int slot, int fd) {
    if (fd < 0 || fd >= MAX_FD)
        return FD_NONE;
    return fds[slot][fd].type;
}

static int free_fd(int slot) {
    for (int i = 3; i < MAX_FD; i++)
        if (fds[slot][i].type == FD_NONE)
            return i;
    return -1;
}

int fd_open(int slot, const char* path, int cwd, int flags) {
    int fd = free_fd(slot);
    if (fd < 0)
        return -1;
    int err = 0;
    void* f = file_obj_open(path, cwd, flags, &err);
    if (!f)
        return err;
    fds[slot][fd].type = FD_FILE;
    fds[slot][fd].obj = f;
    return fd;
}

long fd_read(int slot, int fd, u8* dst, u64 len) {
    int t = fd_type(slot, fd);
    if (t == FD_FILE) {
        struct ofile* f = (struct ofile*)fds[slot][fd].obj;
        u64 left = f->size - f->pos;
        if (len > left)
            len = left;
        copy(dst, f->buf + f->pos, len);
        f->pos += (u32)len;
        return (long)len;
    }
    if (t == FD_TCP)
        return tcp_recv(fds[slot][fd].obj, dst, (u32)len);         // NET_WOULD_BLOCK == FD_WOULD_BLOCK
    if (t == FD_UDP)
        return udp_recv(fds[slot][fd].obj, dst, (u32)len, 0, 0);
    if (t == FD_PIPE_R) {
        struct pipe* p = (struct pipe*)fds[slot][fd].obj;
        if (p->head == p->tail)
            return p->refs_w > 0 ? FD_WOULD_BLOCK : 0;     // пусто: ждать или EOF
        u64 n = 0;
        while (n < len && p->tail != p->head)
            dst[n++] = p->data[p->tail++ % PIPE_SIZE];
        task_wake_input();              // место освободилось — разбудить писателя
        return (long)n;
    }
    return -1;
}

long fd_write(int slot, int fd, const u8* src, u64 len) {
    int t = fd_type(slot, fd);
    if (t == FD_FILE) {
        struct ofile* f = (struct ofile*)fds[slot][fd].obj;
        if (!f->writable)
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
    if (t == FD_TCP)
        return tcp_send(fds[slot][fd].obj, src, (u32)len);
    if (t == FD_UDP)
        return udp_send_connected(fds[slot][fd].obj, src, (u32)len);
    if (t == FD_PIPE_W) {
        struct pipe* p = (struct pipe*)fds[slot][fd].obj;
        if (p->refs_r <= 0)
            return -1;                  // читателей нет — канал разорван
        if (p->head - p->tail >= PIPE_SIZE)
            return FD_WOULD_BLOCK;      // полон: ждать читателя
        u64 n = 0;
        while (n < len && p->head - p->tail < PIPE_SIZE)
            p->data[p->head++ % PIPE_SIZE] = src[n++];
        task_wake_input();              // разбудить читателя
        return (long)n;
    }
    return -1;
}

int fd_close(int slot, int fd) {
    if (fd < 0 || fd >= MAX_FD || fds[slot][fd].type == FD_NONE)
        return -1;
    int rc = ref_drop(fds[slot][fd].type, fds[slot][fd].obj);
    fds[slot][fd].type = FD_NONE;
    fds[slot][fd].obj = 0;
    return rc;
}

int fd_dup2(int slot, int oldfd, int newfd) {
    if (oldfd < 0 || oldfd >= MAX_FD || newfd < 0 || newfd >= MAX_FD)
        return -1;
    struct fd_ref r = fds[slot][oldfd];
    if (r.type == FD_NONE)
        return -1;
    if (oldfd == newfd)
        return newfd;
    ref_add(r.type, r.obj);
    fd_install(slot, newfd, r.type, r.obj);
    return newfd;
}

int fd_pipe(int slot, int out[2]) {
    int r = free_fd(slot);
    if (r < 0)
        return -1;
    fds[slot][r].type = FD_PIPE_R;      // занять, чтобы второй free_fd дал другой номер
    int w = free_fd(slot);
    fds[slot][r].type = FD_NONE;
    if (w < 0)
        return -1;
    void *rd, *wr;
    if (pipe_create(&rd, &wr) != 0)
        return -1;
    fds[slot][r].type = FD_PIPE_R;
    fds[slot][r].obj = rd;
    fds[slot][w].type = FD_PIPE_W;
    fds[slot][w].obj = wr;
    out[0] = r;
    out[1] = w;
    return 0;
}

int fd_socket(int slot, int type) {
    int fd = free_fd(slot);
    if (fd < 0)
        return -1;
    void* s = type == 1 ? tcp_create() : type == 2 ? udp_open(0) : 0;
    if (!s)
        return type == 1 || type == 2 ? NET_E_NOMEM : NET_E_INVAL;
    fds[slot][fd].type = type == 1 ? FD_TCP : FD_UDP;
    fds[slot][fd].obj = s;
    return fd;
}

int fd_accept(int slot, int fd, u32* ip, u16* port) {
    if (fd < 0 || fd >= MAX_FD || fds[slot][fd].type != FD_TCP)
        return NET_E_INVAL;
    int nfd = free_fd(slot);
    if (nfd < 0)
        return -1;
    int err = 0;
    void* c = tcp_accept(fds[slot][fd].obj, ip, port, &err);
    if (!c)
        return err ? err : FD_WOULD_BLOCK;
    fds[slot][nfd].type = FD_TCP;
    fds[slot][nfd].obj = c;
    return nfd;
}

// поставить копию дескриптора from_slot:from_fd на to_slot:to_fd (spawn)
int fd_copy(int from_slot, int from_fd, int to_slot, int to_fd) {
    if (from_fd < 0 || from_fd >= MAX_FD || to_fd < 0 || to_fd >= MAX_FD)
        return -1;
    struct fd_ref r = fds[from_slot][from_fd];
    if (r.type == FD_NONE)
        return -1;
    ref_add(r.type, r.obj);
    fd_install(to_slot, to_fd, r.type, r.obj);
    return 0;
}

void* fd_object(int slot, int fd, int type) {
    if (fd < 0 || fd >= MAX_FD || fds[slot][fd].type != type)
        return 0;
    return fds[slot][fd].obj;
}

void fd_close_all(int slot) {
    for (int fd = 0; fd < MAX_FD; fd++)
        if (fds[slot][fd].type != FD_NONE)
            fd_close(slot, fd);
}
