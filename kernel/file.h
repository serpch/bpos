#ifndef BPOS_FILE_H
#define BPOS_FILE_H

#include "types.h"

struct fs_dirent;

// Дескрипторы процессов — ссылки на объекты: ввод консоли, вывод в
// консоль, файл BFS (целиком в буфере ядра, на диск — при закрытии),
// конец канала, сокет, pty (мастер/подчинённый, tty.c). У задачи MAX_FD
// дескрипторов; по умолчанию 0 — ввод
// консоли, 1 и 2 — вывод. Шелл подставляет на 0/1/2 файлы и каналы
// (перенаправления и конвейеры).
#define MAX_FD 32

enum { FD_NONE = 0, FD_CON_IN, FD_CON_OUT, FD_FILE, FD_PIPE_R, FD_PIPE_W, FD_TCP, FD_UDP,
       FD_PTY_M, FD_PTY_S,                // pty: мастер (telnetd) и подчинённый (терминал sh)
       FD_DIR,                            // открытый каталог (getdents64, fchdir, openat)
       FD_NULL, FD_ZERO };                // /dev/null, /dev/zero

// флаги дескриптора (fcntl)
#define FDF_CLOEXEC  1                  // закрыть при exec
#define FDF_NONBLOCK 2                  // read/write не ждут: EAGAIN

#define O_RDONLY 0x000
#define O_WRONLY 0x001
#define O_RDWR   0x002
#define O_CREAT  0x040
#define O_TRUNC  0x200
#define O_APPEND 0x400

#define FD_WOULD_BLOCK (-100)           // канал пуст/полон — вызов надо повторить позже
#define FD_BROKEN_PIPE (-32)            // запись в канал без читателей (-> SIGPIPE)

#define POLLIN  1
#define POLLOUT 2
#define POLLHUP 4

struct fd_ref {
    int   type;
    void* obj;
};

// объекты (шелл создаёт их до запуска процессов)
void* file_obj_open(const char* path, int cwd, int flags, int* err);
int   pipe_create(void** rd, void** wr);    // концы чтения/записи

void fd_init_task(int slot);                // 0/1/2 — консоль, остальные пусты
void fd_install(int slot, int fd, int type, void* obj);    // заменяет (закрывает старое)
int  fd_type(int slot, int fd);

int  fd_open(int slot, const char* path, int cwd, int flags);     // fd или <0
long fd_read(int slot, int fd, u8* dst, u64 len);   // FD_WOULD_BLOCK — ждать
long fd_write(int slot, int fd, const u8* src, u64 len);
int  fd_close(int slot, int fd);            // 0 или FS_E_*
int  fd_dup2(int slot, int oldfd, int newfd);
int  fd_pipe(int slot, int fds[2]);
int  fd_socket(int slot, int type);    // 1 — TCP, 2 — UDP; fd или <0
int  fd_accept(int slot, int fd, u32* ip, u16* port);   // новый fd, FD_WOULD_BLOCK или <0
int  fd_copy(int from_slot, int from_fd, int to_slot, int to_fd);  // дескриптор в другой процесс
void* fd_object(int slot, int fd, int type);  // объект дескриптора нужного типа или 0
int  fd_openpty(int slot, int fds[2]);      // мастер, подчинённый
int  fd_ready(int slot, int fd);            // POLLIN | POLLOUT | POLLHUP; -1 — нет дескриптора
struct tty* fd_tty(int slot, int fd, int* master);   // терминал дескриптора или 0
int  fd_isatty(int slot, int fd);
int  fd_file_entry(int slot, int fd, int* writable);   // запись ФС файла (mmap) или -1
void fd_close_all(int slot);                // при завершении процесса (изменённые файлы сохраняются)

// для программ Linux (linux.c)
int  fd_lowest_free(int slot, int min);     // свободный номер >= min или -1
int  fd_dup_to(int slot, int oldfd, int min);   // копия на наименьший свободный >= min
int  fd_open_dir(int slot, int id);         // дескриптор каталога (id записи или FS_ROOT)
int  fd_open_special(int slot, int type);   // FD_NULL, FD_ZERO
int  fd_get_flags(int slot, int fd);        // FDF_* или -1
int  fd_set_flags(int slot, int fd, int flags);
void fd_fork_flags(int from_slot, int to_slot);
void fd_exec_cloexec(int slot);             // exec: закрыть дескрипторы с FDF_CLOEXEC
long fd_lseek(int slot, int fd, long off, int whence);   // новая позиция; -29 — не файл (ESPIPE)
int  fd_dir_id(int slot, int fd);           // каталог дескриптора: id, FS_ROOT или -100 (не каталог)
int  fd_dir_next(int slot, int fd, struct fs_dirent* out, u64* cookie);   // 1 — запись, 0 — конец
int  fd_truncate(int slot, int fd, u32 size);
void fd_dir_seek(int slot, int fd, u64 cookie);
u64  fd_dir_tell(int slot, int fd);

#endif
