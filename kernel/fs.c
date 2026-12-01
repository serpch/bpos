// ============================================
// BpOS — файловая система BFS3 (BpFS: каталоги + время изменения), read-write
// Раскладка в образе (bpos.img):
//   LBA 1024: суперблок [magic "BFS3", num_slots u32, total_sectors u32]
//   LBA 1025..1048: таблица записей, 256 записей по 48 байт
//   LBA 1049+: данные файлов, по секторам выровнены
// Запись — файл или каталог: имя (до 27 символов), mtime (Unix), lba/size данных,
// parent (индекс записи каталога, FS_ROOT_ID — корень), flags (бит 0 —
// каталог). Каталоги данных не имеют: дерево задают поля parent.
// Имена сравниваются без учёта регистра (как в FAT).
// Каждый файл занимает непрерывный участок секторов; место ищется
// first-fit в промежутках между файлами (fs_alloc). Файл до 1 МБ,
// диск читается и пишется кусками по 128 секторов (ata_read/ata_write).
// Образ FS собирается tools/mkfs.py из каталога build/fsroot/.
// ============================================

#include "types.h"
#include "ata.h"
#include "mem.h"
#include "vga.h"
#include "util.h"
#include "fs.h"
#include "rtc.h"

#define FS_SUPER_LBA   1024            // LBA 1..1023 — место под ядро
#define FS_DIR_LBA     (FS_SUPER_LBA + 1)
#define FS_DIR_SECTORS 24
#define FS_DATA_LBA    (FS_DIR_LBA + FS_DIR_SECTORS)
#define FS_MAGIC       0x33534642       // "BFS3"
#define FS_ROOT_ID     0xFFFFFFFFu
#define FLAG_DIR       1u

#define NAME_LEN       27               // символов в имени (+ завершающий 0)

struct fs_entry {
    char name[NAME_LEN + 1];
    u32  mtime;                         // время изменения, секунды Unix
    u32  lba;
    u32  size;
    u32  parent;
    u32  flags;
};

static struct fs_entry dir[FS_MAX_ENTRIES];
static int fs_num = -1;             // занятая часть таблицы; слот свободен, если name[0]==0
static u32 fs_total = 0;            // размер FS в секторах, начиная с суперблока

static u32 sectors_of(const struct fs_entry* e) {
    return (e->size + 511) / 512;
}

static int is_dir(int i) {
    return i == FS_ROOT || (i >= 0 && i < fs_num && dir[i].name[0] && (dir[i].flags & FLAG_DIR));
}

static u32 parent_id(int d) {
    return d == FS_ROOT ? FS_ROOT_ID : (u32)d;
}

static char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int name_eq(const char* a, const char* b, int blen) {
    int i = 0;
    for (; i < blen; i++)
        if (!a[i] || lower(a[i]) != lower(b[i]))
            return 0;
    return a[i] == 0;
}

int fs_init(void) {
    static u16 sb[256];             // выровнена на 2 байта для insw
    if (ata_read(FS_SUPER_LBA, 1, sb) != 0)
        return -1;
    if (*(u32*)sb != FS_MAGIC)
        return -2;                  // не BFS2 (старый образ — пересоберите build.sh)
    fs_num = (int)*(u32*)(sb + 2);
    fs_total = *(u32*)(sb + 4);
    if (fs_num < 0 || fs_num > FS_MAX_ENTRIES || fs_total <= 1 + FS_DIR_SECTORS)
        return -3;
    if (ata_read(FS_DIR_LBA, FS_DIR_SECTORS, dir) != 0)
        return -1;
    return 0;
}

// --- сохраняем суперблок и таблицу записей на диск ---
static int fs_persist(void) {
    static u16 sb[256];
    for (int i = 0; i < 256; i++)
        sb[i] = 0;
    *(u32*)sb = FS_MAGIC;
    *(u32*)(sb + 2) = (u32)fs_num;
    *(u32*)(sb + 4) = fs_total;
    if (ata_write(FS_SUPER_LBA, 1, sb) != 0)
        return -1;
    return ata_write(FS_DIR_LBA, FS_DIR_SECTORS, dir);
}

// --- найти место под count секторов (first-fit) ---
// skip — файл, чьи старые секторы можно занять (перезапись).
// Кандидат сдвигается за конец каждого пересекающегося файла, пока
// пересечений не останется. Возвращает 0, если места нет.
static u32 fs_alloc(u32 count, const struct fs_entry* skip) {
    u32 cand = FS_DATA_LBA;
    int moved = 1;
    while (moved) {
        moved = 0;
        for (int i = 0; i < fs_num; i++) {
            const struct fs_entry* e = &dir[i];
            if (e == skip || !e->name[0] || e->size == 0)
                continue;
            u32 s = e->lba, end = e->lba + sectors_of(e);
            if (cand < end && s < cand + count) {
                cand = end;
                moved = 1;
            }
        }
    }
    if (cand + count > FS_SUPER_LBA + fs_total)
        return 0;
    return cand;
}

// --- пути ---

static int find_child(int d, const char* name, int len) {
    u32 p = parent_id(d);
    for (int i = 0; i < fs_num; i++)
        if (dir[i].name[0] && dir[i].parent == p && name_eq(dir[i].name, name, len))
            return i;
    return FS_E_NOENT;
}

// пройти путь; если last_name != 0 — последний компонент не ищется, а
// возвращается в last_name, результат — каталог-родитель
static int walk(const char* path, int cwd, char* last_name) {
    if (fs_num < 0)
        return FS_E_IO;
    int cur = (path[0] == '/') ? FS_ROOT : cwd;
    const char* p = path;
    for (;;) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        const char* s = p;
        while (*p && *p != '/')
            p++;
        int len = (int)(p - s);
        const char* rest = p;
        while (*rest == '/')
            rest++;
        int last = (*rest == 0);
        if (last && last_name) {        // родитель найден — отдаём имя
            if (len > NAME_LEN || (len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.'))
                return FS_E_NAME;
            for (int i = 0; i < len; i++)
                last_name[i] = s[i];
            last_name[len] = 0;
            return cur;
        }
        if (!is_dir(cur))
            return FS_E_NOTDIR;
        if (len == 1 && s[0] == '.')
            continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            cur = (cur == FS_ROOT || dir[cur].parent == FS_ROOT_ID) ? FS_ROOT : (int)dir[cur].parent;
            continue;
        }
        int next = find_child(cur, s, len);
        if (next < 0)
            return FS_E_NOENT;
        cur = next;
    }
    if (last_name) {
        last_name[0] = 0;               // путь вида "/" или "." — имени нет
        return FS_E_NAME;
    }
    return cur;
}

int fs_resolve(const char* path, int cwd) {
    return walk(path, cwd, 0);
}

int fs_is_dir(int id) {
    return is_dir(id);
}

// полный путь записи: "/DOCS/A.TXT"
int fs_path_of(int id, char* buf, int len) {
    int chain[32], n = 0;
    while (id != FS_ROOT && id >= 0 && n < 32) {
        chain[n++] = id;
        id = dir[id].parent == FS_ROOT_ID ? FS_ROOT : (int)dir[id].parent;
    }
    int pos = 0;
    if (n == 0 && len > 1) {
        buf[pos++] = '/';
    }
    while (n--) {
        const char* s = dir[chain[n]].name;
        if (pos + 1 < len)
            buf[pos++] = '/';
        for (int i = 0; s[i] && pos + 1 < len; i++)
            buf[pos++] = s[i];
    }
    buf[pos] = 0;
    return pos;
}

// перебор каталога: следующая запись с индексом >= *iter; 1 — есть, 0 — конец
int fs_dir_next(int d, int* iter, struct fs_dirent* out) {
    u32 p = parent_id(d);
    for (int i = *iter; i < fs_num; i++) {
        if (!dir[i].name[0] || dir[i].parent != p)
            continue;
        int k = 0;
        for (; dir[i].name[k] && k < NAME_LEN; k++)
            out->name[k] = dir[i].name[k];
        out->name[k] = 0;
        out->size = dir[i].size;
        out->mtime = dir[i].mtime;
        out->is_dir = (dir[i].flags & FLAG_DIR) ? 1 : 0;
        *iter = i + 1;
        return 1;
    }
    *iter = fs_num;
    return 0;
}

int fs_stat(const char* path, int cwd, u32* size, int* isdir) {
    return fs_stat_time(path, cwd, size, isdir, (u32*)0);
}

int fs_stat_time(const char* path, int cwd, u32* size, int* isdir, u32* mtime) {
    int id = fs_resolve(path, cwd);
    if (id < 0 && id != FS_ROOT)
        return id;
    *isdir = is_dir(id);
    *size = id == FS_ROOT ? 0 : dir[id].size;
    if (mtime)
        *mtime = id == FS_ROOT ? time_boot() : dir[id].mtime;
    return 0;
}

// --- создание записей ---

static int new_entry(int parent, const char* name, u32 flags) {
    int slot = -1;
    for (int i = 0; i < fs_num; i++)
        if (!dir[i].name[0]) {
            slot = i;
            break;
        }
    if (slot < 0) {
        if (fs_num >= FS_MAX_ENTRIES)
            return FS_E_FULL;
        slot = fs_num++;
    }
    struct fs_entry* e = &dir[slot];
    for (int i = 0; i <= NAME_LEN; i++)
        e->name[i] = 0;
    for (int i = 0; name[i] && i < NAME_LEN; i++)
        e->name[i] = name[i];
    e->mtime = time_now();
    e->lba = 0;
    e->size = 0;
    e->parent = parent_id(parent);
    e->flags = flags;
    return slot;
}

int fs_mkdir(const char* path, int cwd) {
    char name[32];
    int parent = walk(path, cwd, name);
    if (parent < 0 && parent != FS_ROOT)
        return parent;
    if (!is_dir(parent))
        return FS_E_NOTDIR;
    if (find_child(parent, name, (int)str_len(name)) >= 0)
        return FS_E_EXISTS;
    int id = new_entry(parent, name, FLAG_DIR);
    if (id < 0)
        return id;
    return fs_persist() == 0 ? 0 : FS_E_IO;
}

int fs_rmdir(const char* path, int cwd) {
    int id = fs_resolve(path, cwd);
    if (id == FS_ROOT)
        return FS_E_NAME;
    if (id < 0)
        return id;
    if (!is_dir(id))
        return FS_E_NOTDIR;
    for (int i = 0; i < fs_num; i++)
        if (dir[i].name[0] && dir[i].parent == (u32)id)
            return FS_E_NOTEMPTY;
    dir[id].name[0] = 0;
    return fs_persist() == 0 ? 0 : FS_E_IO;
}

// --- файлы ---

int fs_exists(const char* path, int cwd) {
    int id = fs_resolve(path, cwd);
    return id >= 0 && !is_dir(id);
}

// прочитать файл целиком в kmalloc-буфер (освобождает вызывающий); 0 — ошибка.
// Пустой файл: буфер на 1 байт и *size = 0.
void* fs_read(const char* path, int cwd, u32* size) {
    int id = fs_resolve(path, cwd);
    if (id < 0 || is_dir(id))
        return (void*)0;
    struct fs_entry* e = &dir[id];
    u32 sectors = sectors_of(e);
    char* buf = (char*)kmalloc(sectors ? sectors * 512 : 1);
    if (!buf)
        return (void*)0;
    if (sectors && ata_read(e->lba, sectors, buf) != 0) {
        kfree(buf);
        return (void*)0;
    }
    *size = e->size;
    return buf;
}

// записать len байт data в файл (создать при отсутствии, заменить содержимое)
int fs_store(const char* path, int cwd, const void* data, u32 len) {
    if (fs_num < 0)
        return FS_E_IO;
    if (len > FS_MAX_SIZE)
        return FS_E_TOO_BIG;
    char name[32];
    int parent = walk(path, cwd, name);
    if (parent < 0 && parent != FS_ROOT)
        return parent;
    if (!is_dir(parent))
        return FS_E_NOTDIR;
    int id = find_child(parent, name, (int)str_len(name));
    if (id >= 0 && is_dir(id))
        return FS_E_ISDIR;
    struct fs_entry* e = id >= 0 ? &dir[id] : (void*)0;

    // место проверяем до создания записи, чтобы при нехватке не осталось пустого файла
    u32 sectors = (len + 511) / 512;
    u32 lba = 0;
    if (sectors) {
        lba = fs_alloc(sectors, e);
        if (!lba)
            return FS_E_FULL;
    }
    if (!e) {
        id = new_entry(parent, name, 0);
        if (id < 0)
            return id;
        e = &dir[id];
    }
    if (sectors) {
        char* buf = (char*)kmalloc(sectors * 512);
        if (!buf)
            return FS_E_NOMEM;
        const char* src = (const char*)data;
        for (u32 i = 0; i < sectors * 512; i++)
            buf[i] = i < len ? src[i] : 0;
        int rc = ata_write(lba, sectors, buf);
        kfree(buf);
        if (rc != 0)
            return FS_E_IO;
    }
    e->lba = lba;
    e->size = len;
    e->mtime = time_now();
    return fs_persist() == 0 ? 0 : FS_E_IO;
}

int fs_unlink(const char* path, int cwd) {
    int id = fs_resolve(path, cwd);
    if (id == FS_ROOT)
        return FS_E_ISDIR;
    if (id < 0)
        return id;
    if (is_dir(id))
        return FS_E_ISDIR;
    dir[id].name[0] = 0;
    dir[id].size = 0;
    return fs_persist() == 0 ? 0 : FS_E_IO;
}

// переименовать/переместить; если new — каталог, перемещаем внутрь под старым именем;
// существующий файл new заменяется
int fs_rename(const char* oldp, const char* newp, int cwd) {
    int id = fs_resolve(oldp, cwd);
    if (id == FS_ROOT)
        return FS_E_NAME;
    if (id < 0)
        return id;
    int target = fs_resolve(newp, cwd);
    int parent;
    char name[32];
    if (target == FS_ROOT || (target >= 0 && is_dir(target))) {
        parent = target;
        int k = 0;
        for (; dir[id].name[k]; k++)
            name[k] = dir[id].name[k];
        name[k] = 0;
    } else {
        parent = walk(newp, cwd, name);
        if (parent < 0 && parent != FS_ROOT)
            return parent;
        if (!is_dir(parent))
            return FS_E_NOTDIR;
    }
    // нельзя переместить каталог внутрь самого себя
    for (int p = parent; p != FS_ROOT; p = dir[p].parent == FS_ROOT_ID ? FS_ROOT : (int)dir[p].parent)
        if (p == id)
            return FS_E_NAME;
    int existing = find_child(parent, name, (int)str_len(name));
    if (existing >= 0 && existing != id) {
        if (is_dir(existing))
            return FS_E_EXISTS;
        dir[existing].name[0] = 0;      // заменить файл
        dir[existing].size = 0;
    }
    for (int i = 0; i <= NAME_LEN; i++)
        dir[id].name[i] = 0;
    for (int i = 0; name[i] && i < NAME_LEN; i++)
        dir[id].name[i] = name[i];
    dir[id].parent = parent_id(parent);
    return fs_persist() == 0 ? 0 : FS_E_IO;
}

const char* fs_strerror(int err) {
    switch (err) {
    case FS_E_TOO_BIG:  return "file too large";
    case FS_E_FULL:     return "disk full";
    case FS_E_NAME:     return "bad name";
    case FS_E_NOMEM:    return "out of memory";
    case FS_E_NOENT:    return "no such file or directory";
    case FS_E_NOTDIR:   return "not a directory";
    case FS_E_ISDIR:    return "is a directory";
    case FS_E_NOTEMPTY: return "directory not empty";
    case FS_E_EXISTS:   return "already exists";
    default:            return "disk I/O error";
    }
}

// --- команды шелла ---

static void report(const char* what, const char* path, int rc) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    vga_print(what, vga_attr(VGA_LIGHT_RED, VGA_BLACK));
    vga_print(": ", attr);
    vga_print(path, attr);
    vga_print(": ", attr);
    vga_print(fs_strerror(rc), attr);
    vga_put_char('\n', attr);
}

void fs_list(const char* path, int cwd) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 name_attr = vga_attr(VGA_YELLOW, VGA_BLACK);
    u8 dir_attr = vga_attr(VGA_LIGHT_BLUE, VGA_BLACK);
    int d = fs_resolve(path, cwd);
    if (d < 0 && d != FS_ROOT) {
        report("ls", path, d);
        return;
    }
    if (!is_dir(d)) {                   // ls FILE — одна строка
        vga_print(dir[d].name, name_attr);
        vga_print("  ", attr);
        vga_print_dec(dir[d].size, attr);
        vga_print(" bytes\n", attr);
        return;
    }
    struct fs_dirent de;
    int it = 0, any = 0;
    while (fs_dir_next(d, &it, &de)) {
        any = 1;
        if (de.is_dir) {
            vga_print(de.name, dir_attr);
            vga_print("/\n", dir_attr);
        } else {
            vga_print(de.name, name_attr);
            vga_print("  ", attr);
            vga_print_dec(de.size, attr);
            vga_print(" bytes\n", attr);
        }
    }
    if (!any)
        vga_print("(empty)\n", attr);
}

void fs_cat(const char* path, int cwd) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u32 size = 0;
    char* buf = (char*)fs_read(path, cwd, &size);
    if (!buf) {
        int id = fs_resolve(path, cwd);
        report("cat", path, id >= 0 || id == FS_ROOT ? FS_E_ISDIR : id);
        return;
    }
    for (u32 i = 0; i < size; i++)
        vga_put_char(buf[i] ? buf[i] : ' ', attr);
    if (size && buf[size - 1] != '\n')
        vga_put_char('\n', attr);
    kfree(buf);
}

void fs_touch(const char* path, int cwd) {
    if (fs_exists(path, cwd))
        return;                         // как в Unix: существующий файл не трогаем
    int rc = fs_store(path, cwd, "", 0);
    if (rc != 0)
        report("touch", path, rc);
}

void fs_write(const char* path, int cwd, const char* text) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u32 len = str_len(text);
    int rc = fs_store(path, cwd, text, len);
    if (rc != 0) {
        report("write", path, rc);
        return;
    }
    vga_print("written ", attr);
    vga_print_dec(len, vga_attr(VGA_YELLOW, VGA_BLACK));
    vga_print(" bytes to ", attr);
    vga_print(path, vga_attr(VGA_YELLOW, VGA_BLACK));
    vga_put_char('\n', attr);
}

void fs_rm(const char* path, int cwd) {
    int rc = fs_unlink(path, cwd);
    if (rc != 0)
        report("rm", path, rc);
}

void fs_mkdir_cmd(const char* path, int cwd) {
    int rc = fs_mkdir(path, cwd);
    if (rc != 0)
        report("mkdir", path, rc);
}

void fs_rmdir_cmd(const char* path, int cwd) {
    int rc = fs_rmdir(path, cwd);
    if (rc != 0)
        report("rmdir", path, rc);
}

// статистика: файлы/каталоги, занято/свободно, крупнейший свободный промежуток
void fs_df(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 num = vga_attr(VGA_YELLOW, VGA_BLACK);
    if (fs_num < 0) {
        vga_print("fs not mounted\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        return;
    }
    u32 data_total = fs_total - 1 - FS_DIR_SECTORS;
    u32 used = 0;
    int files = 0, dirs = 0;
    for (int i = 0; i < fs_num; i++)
        if (dir[i].name[0]) {
            if (dir[i].flags & FLAG_DIR)
                dirs++;
            else
                files++;
            used += sectors_of(&dir[i]);
        }
    u32 lo = 0, hi = data_total;        // крупнейший промежуток — двоичным поиском по fs_alloc
    while (lo < hi) {
        u32 mid = (lo + hi + 1) / 2;
        if (fs_alloc(mid, (void*)0))
            lo = mid;
        else
            hi = mid - 1;
    }
    vga_print("BFS3: ", attr);
    vga_print_dec((u32)files, num);
    vga_print(" files, ", attr);
    vga_print_dec((u32)dirs, num);
    vga_print(" dirs (max ", attr);
    vga_print_dec(FS_MAX_ENTRIES, attr);
    vga_print(" entries), used ", attr);
    vga_print_dec(used / 2, num);
    vga_print(" KB of ", attr);
    vga_print_dec(data_total / 2, num);
    vga_print(" KB, free ", attr);
    vga_print_dec((data_total - used) / 2, num);
    vga_print(" KB\nlargest free extent: ", attr);
    vga_print_dec(lo / 2, num);
    vga_print(" KB, max file ", attr);
    vga_print_dec(FS_MAX_SIZE / 1024, attr);
    vga_print(" KB\n", attr);
}

// df для программ: файлов, каталогов, КБ занято/всего, крупнейший промежуток
int fs_info(u32 out[7]) {
    if (fs_num < 0)
        return -1;
    u32 data_total = fs_total - 1 - FS_DIR_SECTORS;
    u32 used = 0, files = 0, dirs = 0;
    for (int i = 0; i < fs_num; i++)
        if (dir[i].name[0]) {
            if (dir[i].flags & FLAG_DIR)
                dirs++;
            else
                files++;
            used += sectors_of(&dir[i]);
        }
    u32 lo = 0, hi = data_total;
    while (lo < hi) {
        u32 mid = (lo + hi + 1) / 2;
        if (fs_alloc(mid, (void*)0))
            lo = mid;
        else
            hi = mid - 1;
    }
    out[0] = files;
    out[1] = dirs;
    out[2] = FS_MAX_ENTRIES;
    out[3] = used / 2;
    out[4] = data_total / 2;
    out[5] = lo / 2;
    out[6] = FS_MAX_SIZE / 1024;
    return 0;
}
