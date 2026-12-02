// ============================================
// BpOS — файловая система BFS4: блоки по 4 КБ, битовая карта, указатели
// Раскладка (номера блоков — от начала ФС, LBA 1024; блок = 8 секторов):
//   блок 0           суперблок: magic "BFS4", размеры и где что лежит
//   блоки 1..        bitmap: бит на блок, 1 — занят (служебные блоки тоже)
//   затем            таблица записей: max_entries записей по 64 байта
//   затем            данные файлов и косвенные блоки
// Запись — файл или каталог: имя (до 27 символов), mtime, size, parent
// (индекс записи каталога, FS_ROOT_ID — корень), flags (бит 0 — каталог)
// и указатели на блоки данных: 3 прямых, косвенный (блок из 1024 номеров)
// и двойной косвенный (1024 косвенных). Каталоги данных не имеют: дерево
// задают поля parent. Имена сравниваются без учёта регистра.
// Таблица записей и bitmap при монтировании читаются в память ядра;
// изменённые блоки таблицы и bitmap пишутся на диск в fs_sync. Данные
// и косвенные блоки идут через кэш (bcache.c).
// Файл читается и пишется по блокам (fs_pread/fs_pwrite) — открытый
// файл не держит в памяти ничего, кроме номера записи и позиции.
// Открытый файл можно удалить: имя исчезает сразу, а блоки — когда
// закрыт последний дескриптор (как в Unix).
// Образ ФС собирает tools/mkfs.py из каталога build/fsroot/.
// ============================================

#include "types.h"
#include "ata.h"
#include "mem.h"
#include "vga.h"
#include "util.h"
#include "fs.h"
#include "rtc.h"
#include "pit.h"
#include "bcache.h"

#define FS_LBA       1024               // LBA 1..1023 — место под ядро
#define FS_MAGIC     0x34534642         // "BFS4"
#define FS_ROOT_ID   0xFFFFFFFFu
#define FLAG_DIR     1u
#define NAME_LEN     27                 // символов в имени (+ завершающий 0)
#define PPB          (BLOCK_SIZE / 4)   // номеров блоков в косвенном блоке (1024)
#define NDIRECT      3
#define PER_BLOCK    (BLOCK_SIZE / 64)  // записей в блоке таблицы

struct superblock {
    u32 magic, block_size, total_blocks;
    u32 bitmap_start, bitmap_blocks;
    u32 table_start, table_blocks;
    u32 data_start, max_entries, mounts;
};

struct fs_entry {
    char name[NAME_LEN + 1];
    u32  mtime;                         // время изменения, секунды Unix
    u32  size;
    u32  parent;
    u32  flags;
    u32  direct[NDIRECT];
    u32  ind;                           // косвенный блок
    u32  dind;                          // двойной косвенный
};

static struct superblock sb;
static struct fs_entry* dir;            // таблица записей (kmalloc)
static u8* bitmap;                      // bitmap (kmalloc)
static u16* opens;                      // сколько раз открыта запись
static u8* doomed;                      // удалена, пока была открыта: освободить при закрытии
static int fs_num = -1;                 // верхняя граница занятых записей (для перебора)
static u64 table_dirty, bitmap_dirty;   // какие блоки таблицы и bitmap изменены
static u32 alloc_hint;
static u32 free_blocks;
static u32 last_sync;

// --- мелочи ---

static void zero(void* p, u32 n) {
    u8* d = (u8*)p;
    for (u32 i = 0; i < n; i++)
        d[i] = 0;
}

static void copy(void* d, const void* s, u32 n) {
    u8* dd = (u8*)d;
    const u8* ss = (const u8*)s;
    for (u32 i = 0; i < n; i++)
        dd[i] = ss[i];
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

static void mark_entry(int id) {
    table_dirty |= 1ull << ((u32)id / PER_BLOCK);
}

// --- битовая карта ---

static int bit(u32 b) {
    return (bitmap[b / 8] >> (b % 8)) & 1;
}

static void set_bit(u32 b, int v) {
    if (v)
        bitmap[b / 8] |= (u8)(1 << (b % 8));
    else
        bitmap[b / 8] &= (u8)~(1 << (b % 8));
    bitmap_dirty |= 1ull << (b / (BLOCK_SIZE * 8));
}

// свободный блок (поиск от последнего выделенного); 0 — диск полон
static u32 balloc(void) {
    u32 n = sb.total_blocks;
    for (u32 k = 0; k < n; k++) {
        u32 b = alloc_hint + k;
        if (b >= n)
            b -= n - sb.data_start;
        if (b < sb.data_start)
            continue;
        if (!bit(b)) {
            set_bit(b, 1);
            alloc_hint = b + 1 < n ? b + 1 : sb.data_start;
            free_blocks--;
            return b;
        }
    }
    return 0;
}

static void bfree(u32 b) {
    if (b < sb.data_start || b >= sb.total_blocks || !bit(b))
        return;
    set_bit(b, 0);
    bforget(b);
    free_blocks++;
}

// новый блок, заполненный нулями (для косвенных)
static u32 balloc_zero(void) {
    u32 b = balloc();
    if (!b)
        return 0;
    u8* d = bget(b, 0);
    if (!d) {
        bfree(b);
        return 0;
    }
    zero(d, BLOCK_SIZE);
    bdirty(b);
    return b;
}

// --- монтирование и запись метаданных ---

int fs_init(void) {
    static u8 first[BLOCK_SIZE];
    if (ata_read(FS_LBA, BLOCK_SIZE / 512, first) != 0)
        return -1;
    copy(&sb, first, sizeof(sb));
    if (sb.magic != FS_MAGIC)
        return -2;                      // не BFS4 (старый образ — пересоберите build.sh)
    if (sb.block_size != BLOCK_SIZE || sb.max_entries == 0 ||
        sb.table_blocks * PER_BLOCK < sb.max_entries || sb.table_blocks > 64 || sb.bitmap_blocks > 64 ||
        sb.data_start >= sb.total_blocks || sb.bitmap_blocks * BLOCK_SIZE * 8 < sb.total_blocks)
        return -3;
    if (bcache_init(FS_LBA) != 0)
        return -4;
    dir = (struct fs_entry*)kmalloc(sb.table_blocks * BLOCK_SIZE);
    bitmap = (u8*)kmalloc(sb.bitmap_blocks * BLOCK_SIZE);
    opens = (u16*)kmalloc(sb.max_entries * 2);
    doomed = (u8*)kmalloc(sb.max_entries);
    if (!dir || !bitmap || !opens || !doomed)
        return -4;
    for (u32 i = 0; i < sb.table_blocks; i++)
        if (bread_raw(sb.table_start + i, (u8*)dir + i * BLOCK_SIZE) != 0)
            return -1;
    for (u32 i = 0; i < sb.bitmap_blocks; i++)
        if (bread_raw(sb.bitmap_start + i, bitmap + i * BLOCK_SIZE) != 0)
            return -1;
    zero(opens, sb.max_entries * 2);
    zero(doomed, sb.max_entries);
    fs_num = 0;
    for (u32 i = 0; i < sb.max_entries; i++)
        if (dir[i].name[0])
            fs_num = (int)i + 1;
    free_blocks = 0;
    for (u32 b = sb.data_start; b < sb.total_blocks; b++)
        if (!bit(b))
            free_blocks++;
    alloc_hint = sb.data_start;
    sb.mounts++;
    copy(first, &sb, sizeof(sb));
    ata_write(FS_LBA, BLOCK_SIZE / 512, first);
    table_dirty = bitmap_dirty = 0;
    last_sync = pit_ticks();
    return 0;
}

// всё изменённое — на диск: данные (кэш), затем bitmap и таблица записей
int fs_sync(void) {
    if (fs_num < 0)
        return FS_E_IO;
    int rc = bsync();
    for (u32 i = 0; i < sb.bitmap_blocks; i++)
        if (bitmap_dirty & (1ull << i))
            if (bwrite_raw(sb.bitmap_start + i, bitmap + i * BLOCK_SIZE) != 0)
                rc = -1;
    for (u32 i = 0; i < sb.table_blocks; i++)
        if (table_dirty & (1ull << i))
            if (bwrite_raw(sb.table_start + i, (u8*)dir + i * BLOCK_SIZE) != 0)
                rc = -1;
    bitmap_dirty = table_dirty = 0;
    last_sync = pit_ticks();
    return rc == 0 ? 0 : FS_E_IO;
}

// из главного цикла задачи 0: раз в секунду — на диск
void fs_sync_tick(void) {
    if (fs_num >= 0 && (pit_ticks() - last_sync) >= PIT_FREQ)
        fs_sync();
}

// --- блоки файла ---

// n-й блок файла; create — выделить, если нет (*fresh = 1: новый, на диске мусор)
static u32 bmap(int id, u32 n, int create, int* fresh) {
    struct fs_entry* e = &dir[id];
    if (fresh)
        *fresh = 0;
    if (n < NDIRECT) {
        if (!e->direct[n] && create) {
            e->direct[n] = balloc();
            mark_entry(id);
            if (fresh)
                *fresh = 1;
        }
        return e->direct[n];
    }
    n -= NDIRECT;
    u32 table;                          // косвенный блок, в котором лежит номер
    u32 idx;
    if (n < PPB) {
        if (!e->ind) {
            if (!create || !(e->ind = balloc_zero()))
                return 0;
            mark_entry(id);
        }
        table = e->ind;
        idx = n;
    } else {
        n -= PPB;
        if (n >= PPB * PPB)
            return 0;
        if (!e->dind) {
            if (!create || !(e->dind = balloc_zero()))
                return 0;
            mark_entry(id);
        }
        u32* t1 = (u32*)bget(e->dind, 1);
        if (!t1)
            return 0;
        table = t1[n / PPB];
        if (!table) {
            if (!create || !(table = balloc_zero()))
                return 0;
            t1 = (u32*)bget(e->dind, 1);
            t1[n / PPB] = table;
            bdirty(e->dind);
        }
        idx = n % PPB;
    }
    u32* t = (u32*)bget(table, 1);
    if (!t)
        return 0;
    u32 b = t[idx];
    if (!b && create) {
        b = balloc();
        if (!b)
            return 0;
        t = (u32*)bget(table, 1);
        t[idx] = b;
        bdirty(table);
        if (fresh)
            *fresh = 1;
    }
    return b;
}

// освободить блоки файла с номера keep и дальше (и ставшие пустыми косвенные)
static void free_from(int id, u32 keep) {
    struct fs_entry* e = &dir[id];
    for (u32 i = keep; i < NDIRECT; i++)
        if (e->direct[i]) {
            bfree(e->direct[i]);
            e->direct[i] = 0;
        }
    if (e->ind) {
        u32* t = (u32*)bget(e->ind, 1);
        if (t) {
            for (u32 i = 0; i < PPB; i++)
                if (NDIRECT + i >= keep && t[i]) {
                    bfree(t[i]);
                    t = (u32*)bget(e->ind, 1);
                    t[i] = 0;
                }
            bdirty(e->ind);
        }
        if (keep <= NDIRECT) {
            bfree(e->ind);
            e->ind = 0;
        }
    }
    if (e->dind) {
        for (u32 j = 0; j < PPB; j++) {
            u32* t1 = (u32*)bget(e->dind, 1);
            if (!t1)
                break;
            u32 tb = t1[j];
            if (!tb)
                continue;
            u32 base = NDIRECT + PPB + j * PPB;
            if (base + PPB <= keep)
                continue;
            u32* t2 = (u32*)bget(tb, 1);
            if (t2) {
                for (u32 i = 0; i < PPB; i++)
                    if (base + i >= keep && t2[i]) {
                        bfree(t2[i]);
                        t2 = (u32*)bget(tb, 1);
                        t2[i] = 0;
                    }
                bdirty(tb);
            }
            if (keep <= base) {
                bfree(tb);
                t1 = (u32*)bget(e->dind, 1);
                t1[j] = 0;
                bdirty(e->dind);
            }
        }
        if (keep <= NDIRECT + PPB) {
            bfree(e->dind);
            e->dind = 0;
        }
    }
    mark_entry(id);
}

static void truncate_to(int id, u32 size) {
    if (size < dir[id].size)
        free_from(id, (size + BLOCK_SIZE - 1) / BLOCK_SIZE);
    dir[id].size = size;
    mark_entry(id);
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
    if (n == 0 && len > 1)
        buf[pos++] = '/';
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

// --- создание и удаление записей ---

static int new_entry(int parent, const char* name, u32 flags) {
    int slot = -1;
    for (int i = 0; i < fs_num; i++)
        if (!dir[i].name[0] && !opens[i]) {
            slot = i;
            break;
        }
    if (slot < 0) {
        if (fs_num >= (int)sb.max_entries)
            return FS_E_FULL;
        slot = fs_num++;
    }
    struct fs_entry* e = &dir[slot];
    zero(e, sizeof(*e));
    for (int i = 0; name[i] && i < NAME_LEN; i++)
        e->name[i] = name[i];
    e->mtime = time_now();
    e->parent = parent_id(parent);
    e->flags = flags;
    mark_entry(slot);
    return slot;
}

// удалить запись файла: блоки сразу или, если файл открыт, при закрытии
static void drop_file(int id) {
    dir[id].name[0] = 0;
    mark_entry(id);
    if (opens[id]) {
        doomed[id] = 1;
        return;
    }
    truncate_to(id, 0);
    zero(&dir[id], sizeof(dir[id]));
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
    return fs_sync();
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
    zero(&dir[id], sizeof(dir[id]));
    mark_entry(id);
    return fs_sync();
}

int fs_unlink(const char* path, int cwd) {
    int id = fs_resolve(path, cwd);
    if (id == FS_ROOT)
        return FS_E_ISDIR;
    if (id < 0)
        return id;
    if (is_dir(id))
        return FS_E_ISDIR;
    drop_file(id);
    return fs_sync();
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
        drop_file(existing);            // заменить файл
    }
    for (int i = 0; i <= NAME_LEN; i++)
        dir[id].name[i] = 0;
    for (int i = 0; name[i] && i < NAME_LEN; i++)
        dir[id].name[i] = name[i];
    dir[id].parent = parent_id(parent);
    mark_entry(id);
    return fs_sync();
}

// --- файлы: открыть, читать и писать по блокам ---

int fs_exists(const char* path, int cwd) {
    int id = fs_resolve(path, cwd);
    return id >= 0 && !is_dir(id);
}

// открыть файл: индекс записи или FS_E_*. create — создать при отсутствии,
// trunc — обрезать до 0. Пара — fs_close_entry.
int fs_open_entry(const char* path, int cwd, int create, int trunc) {
    char name[32];
    int parent = walk(path, cwd, name);
    int id;
    if (parent == FS_E_NAME && name[0] == 0)
        return FS_E_ISDIR;              // "/" или "."
    if (parent < 0 && parent != FS_ROOT)
        return parent;
    if (!is_dir(parent))
        return FS_E_NOTDIR;
    id = find_child(parent, name, (int)str_len(name));
    if (id >= 0 && is_dir(id))
        return FS_E_ISDIR;
    if (id < 0) {
        if (!create)
            return FS_E_NOENT;
        id = new_entry(parent, name, 0);
        if (id < 0)
            return id;
    } else if (trunc) {
        truncate_to(id, 0);
        dir[id].mtime = time_now();
    }
    opens[id]++;
    return id;
}

// ещё одна ссылка на уже открытую запись (mmap держит файл после close)
void fs_ref_entry(int id) {
    if (id >= 0 && id < fs_num && opens[id])
        opens[id]++;
}

void fs_close_entry(int id) {
    if (id < 0 || id >= fs_num || !opens[id])
        return;
    if (--opens[id] == 0 && doomed[id]) {   // удалён, пока был открыт
        doomed[id] = 0;
        truncate_to(id, 0);
        zero(&dir[id], sizeof(dir[id]));
        mark_entry(id);
    }
    fs_sync();
}

u32 fs_entry_size(int id) {
    return dir[id].size;
}

u32 fs_entry_mtime(int id) {
    return id == FS_ROOT ? time_boot() : dir[id].mtime;
}

int fs_truncate_entry(int id, u32 size) {
    if (id < 0 || id >= fs_num || is_dir(id))
        return FS_E_ISDIR;
    if (size <= dir[id].size) {
        truncate_to(id, size);
    } else {                            // дополнить нулями (блоки выделит fs_pwrite)
        static const u8 zeros[512];
        while (dir[id].size < size) {
            u32 n = size - dir[id].size > sizeof(zeros) ? (u32)sizeof(zeros) : size - dir[id].size;
            long w = fs_pwrite(id, dir[id].size, zeros, n);
            if (w <= 0)
                return w < 0 ? (int)w : FS_E_FULL;
        }
    }
    dir[id].mtime = time_now();
    mark_entry(id);
    return 0;
}

long fs_pread(int id, u32 off, void* buf, u32 len) {
    struct fs_entry* e = &dir[id];
    if (off >= e->size)
        return 0;
    if (len > e->size - off)
        len = e->size - off;
    u8* out = (u8*)buf;
    u32 done = 0;
    while (done < len) {
        u32 pos = off + done;
        u32 in = pos % BLOCK_SIZE, n = BLOCK_SIZE - in;
        if (n > len - done)
            n = len - done;
        u32 b = bmap(id, pos / BLOCK_SIZE, 0, 0);
        if (!b) {
            zero(out + done, n);        // «дыра»: блок не выделен
        } else {
            u8* d = bget(b, 1);
            if (!d)
                return done ? (long)done : FS_E_IO;
            copy(out + done, d + in, n);
        }
        done += n;
    }
    return (long)done;
}

long fs_pwrite(int id, u32 off, const void* buf, u32 len) {
    struct fs_entry* e = &dir[id];
    if ((u64)off + len > FS_MAX_SIZE)
        return FS_E_TOO_BIG;
    const u8* in = (const u8*)buf;
    u32 done = 0;
    while (done < len) {
        u32 pos = off + done;
        u32 at = pos % BLOCK_SIZE, n = BLOCK_SIZE - at;
        if (n > len - done)
            n = len - done;
        int fresh = 0;
        u32 b = bmap(id, pos / BLOCK_SIZE, 1, &fresh);
        if (!b)
            break;                      // диск полон
        int whole = at == 0 && n == BLOCK_SIZE;
        u8* d = bget(b, !fresh && !whole);
        if (!d)
            break;
        if (fresh && !whole)
            zero(d, BLOCK_SIZE);
        copy(d + at, in + done, n);
        bdirty(b);
        done += n;
        if (pos + n > e->size)
            e->size = pos + n;
    }
    if (done) {
        e->mtime = time_now();
        mark_entry(id);
    }
    if (!done && len)
        return FS_E_FULL;
    return (long)done;
}

// прочитать файл целиком в kmalloc-буфер (освобождает вызывающий); 0 — ошибка.
// Пустой файл: буфер на 1 байт и *size = 0. (Загрузчик ELF, cat шелла ядра.)
void* fs_read(const char* path, int cwd, u32* size) {
    int id = fs_resolve(path, cwd);
    if (id < 0 || is_dir(id))
        return (void*)0;
    u32 n = dir[id].size;
    char* buf = (char*)kmalloc(n ? n : 1);
    if (!buf)
        return (void*)0;
    if (n && fs_pread(id, 0, buf, n) != (long)n) {
        kfree(buf);
        return (void*)0;
    }
    *size = n;
    return buf;
}

// записать len байт data в файл (создать при отсутствии, заменить содержимое)
int fs_store(const char* path, int cwd, const void* data, u32 len) {
    if (fs_num < 0)
        return FS_E_IO;
    if (len > FS_MAX_SIZE)
        return FS_E_TOO_BIG;
    int id = fs_open_entry(path, cwd, 1, 1);
    if (id < 0)
        return id;
    long w = len ? fs_pwrite(id, 0, data, len) : 0;
    fs_close_entry(id);
    if (w < 0)
        return (int)w;
    return (u32)w == len ? 0 : FS_E_FULL;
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

// --- df и fsck ---

// файлы, каталоги, макс. записей, КБ занято, КБ всего (данные), размер блока, макс. файл (КБ)
int fs_info(u32 out[7]) {
    if (fs_num < 0)
        return -1;
    u32 files = 0, dirs = 0;
    for (int i = 0; i < fs_num; i++)
        if (dir[i].name[0]) {
            if (dir[i].flags & FLAG_DIR)
                dirs++;
            else
                files++;
        }
    u32 data_blocks = sb.total_blocks - sb.data_start;
    out[0] = files;
    out[1] = dirs;
    out[2] = sb.max_entries;
    out[3] = (data_blocks - free_blocks) * (BLOCK_SIZE / 1024);
    out[4] = data_blocks * (BLOCK_SIZE / 1024);
    out[5] = BLOCK_SIZE;
    out[6] = FS_MAX_SIZE / 1024;
    return 0;
}

// текст отчёта fsck
static char* rep;
static u32 rep_len, rep_max;

static void rep_str(const char* s) {
    while (*s && rep_len + 1 < rep_max)
        rep[rep_len++] = *s++;
    rep[rep_len] = 0;
}

static void rep_num(u32 v) {
    char t[12];
    int n = 0;
    do {
        t[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n--) {
        char c[2] = { t[n], 0 };
        rep_str(c);
    }
}

static int errors;
static u8* seen;                        // блоки, на которые кто-то ссылается

static void problem(const char* what, int id, u32 val) {
    errors++;
    if (errors > 20)
        return;                         // хватит подробностей
    rep_str("  ");
    rep_str(what);
    if (id >= 0) {
        rep_str(" (entry ");
        rep_num((u32)id);
        if (dir[id].name[0]) {
            rep_str(" ");
            rep_str(dir[id].name);
        }
        rep_str(")");
    }
    if (val) {
        rep_str(": ");
        rep_num(val);
    }
    rep_str("\n");
}

// отметить блок как используемый; 0 — ссылка плохая (fix её обнулит)
static int claim(u32 b, int id) {
    if (b < sb.data_start || b >= sb.total_blocks) {
        problem("block number out of range", id, b);
        return 0;
    }
    if ((seen[b / 8] >> (b % 8)) & 1) {
        problem("block used twice", id, b);
        return 0;
    }
    seen[b / 8] |= (u8)(1 << (b % 8));
    return 1;
}

// пройти указатели файла; *last — номер последнего блока с данными + 1
static void check_file(int id, int fix) {
    struct fs_entry* e = &dir[id];
    u32 last = 0;
    for (u32 i = 0; i < NDIRECT; i++)
        if (e->direct[i]) {
            if (claim(e->direct[i], id))
                last = i + 1;
            else if (fix) {
                e->direct[i] = 0;
                mark_entry(id);
            }
        }
    if (e->ind) {
        if (!claim(e->ind, id)) {
            if (fix) { e->ind = 0; mark_entry(id); }
        } else {
            u32* t = (u32*)bget(e->ind, 1);
            for (u32 i = 0; t && i < PPB; i++) {
                if (!t[i])
                    continue;
                if (claim(t[i], id))
                    last = NDIRECT + i + 1;
                else if (fix) {
                    t[i] = 0;
                    bdirty(e->ind);
                }
                t = (u32*)bget(e->ind, 1);
            }
        }
    }
    if (e->dind) {
        if (!claim(e->dind, id)) {
            if (fix) { e->dind = 0; mark_entry(id); }
        } else {
            for (u32 j = 0; j < PPB; j++) {
                u32* t1 = (u32*)bget(e->dind, 1);
                if (!t1 || !t1[j])
                    continue;
                u32 tb = t1[j];
                if (!claim(tb, id)) {
                    if (fix) { t1[j] = 0; bdirty(e->dind); }
                    continue;
                }
                for (u32 i = 0; i < PPB; i++) {
                    u32* t2 = (u32*)bget(tb, 1);
                    if (!t2 || !t2[i])
                        continue;
                    if (claim(t2[i], id))
                        last = NDIRECT + PPB + j * PPB + i + 1;
                    else if (fix) {
                        t2[i] = 0;
                        bdirty(tb);
                    }
                }
            }
        }
    }
    u32 need = (e->size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    if (last > need) {
        problem("blocks beyond file size", id, last - need);
        if (fix)
            e->size = last * BLOCK_SIZE < FS_MAX_SIZE ? last * BLOCK_SIZE : FS_MAX_SIZE;
        mark_entry(id);
    }
}

static int lost_dir(void) {
    int id = find_child(FS_ROOT, "LOST", 4);
    if (id >= 0)
        return id;
    return new_entry(FS_ROOT, "LOST", FLAG_DIR);
}

int fs_check(int fix, char* out, u32 max) {
    rep = out;
    rep_len = 0;
    rep_max = max;
    if (max)
        out[0] = 0;
    errors = 0;
    if (fs_num < 0) {
        rep_str("fs not mounted\n");
        return 1;
    }
    fs_sync();
    u32 bm_bytes = (sb.total_blocks + 7) / 8;
    seen = (u8*)kmalloc(bm_bytes);
    if (!seen) {
        rep_str("out of memory\n");
        return 1;
    }
    zero(seen, bm_bytes);
    for (u32 b = 0; b < sb.data_start; b++)
        seen[b / 8] |= (u8)(1 << (b % 8));

    u32 files = 0, dirs = 0;
    for (int i = 0; i < fs_num; i++) {
        struct fs_entry* e = &dir[i];
        int has_blocks = e->direct[0] || e->direct[1] || e->direct[2] || e->ind || e->dind;
        if (!e->name[0]) {
            if (doomed[i])
                check_file(i, 0);       // удалён, но ещё открыт — блоки живые
            else if (has_blocks || e->size) {
                problem("free entry still holds blocks", i, 0);
                if (fix) {
                    zero(e, sizeof(*e));
                    mark_entry(i);
                }
            }
            continue;
        }
        if (e->flags & FLAG_DIR) {
            dirs++;
            if (has_blocks || e->size) {
                problem("directory with data blocks", i, 0);
                if (fix) {                  // у каталога данных нет: указатели обнулить
                    e->size = 0;
                    for (u32 k = 0; k < NDIRECT; k++)
                        e->direct[k] = 0;
                    e->ind = e->dind = 0;
                    mark_entry(i);
                }
            }
        } else {
            files++;
            check_file(i, fix);
        }
        // родитель — существующий каталог, без циклов
        u32 p = e->parent;
        int bad = 0, depth = 0;
        while (p != FS_ROOT_ID) {
            if (p >= (u32)fs_num || !dir[p].name[0] || !(dir[p].flags & FLAG_DIR) || ++depth > 64) {
                bad = 1;
                break;
            }
            p = dir[p].parent;
        }
        if (bad) {
            problem("lost entry (bad parent or loop)", i, 0);
            if (fix) {
                int l = lost_dir();
                if (l >= 0 && l != i) {
                    e->parent = (u32)l;
                    mark_entry(i);
                }
            }
        }
    }
    // одинаковые имена в одном каталоге
    for (int i = 0; i < fs_num; i++) {
        if (!dir[i].name[0])
            continue;
        for (int k = i + 1; k < fs_num; k++)
            if (dir[k].name[0] && dir[k].parent == dir[i].parent &&
                name_eq(dir[k].name, dir[i].name, (int)str_len(dir[i].name))) {
                problem("duplicate name", k, 0);
                if (fix) {
                    dir[k].name[str_len(dir[k].name) > 24 ? 24 : str_len(dir[k].name)] = 0;
                    u32 l = str_len(dir[k].name);
                    dir[k].name[l] = '~';
                    dir[k].name[l + 1] = (char)('0' + k % 10);
                    dir[k].name[l + 2] = 0;
                    mark_entry(k);
                }
            }
    }
    // bitmap против реальных ссылок
    u32 leaked = 0, unmarked = 0, used = 0;
    for (u32 b = sb.data_start; b < sb.total_blocks; b++) {
        int s = (seen[b / 8] >> (b % 8)) & 1;
        used += (u32)s;
        if (s && !bit(b))
            unmarked++;
        if (!s && bit(b))
            leaked++;
    }
    if (unmarked)
        problem("blocks in use but free in bitmap", -1, unmarked);
    if (leaked)
        problem("lost blocks (marked used, owned by nobody)", -1, leaked);
    if (fix && (unmarked || leaked)) {
        for (u32 b = sb.data_start; b < sb.total_blocks; b++)
            set_bit(b, (seen[b / 8] >> (b % 8)) & 1);
        free_blocks = (sb.total_blocks - sb.data_start) - used;
    }
    kfree(seen);
    if (fix)
        fs_sync();

    rep_str("BFS4: ");
    rep_num(files);
    rep_str(" files, ");
    rep_num(dirs);
    rep_str(" dirs, ");
    rep_num(used);
    rep_str(" of ");
    rep_num(sb.total_blocks - sb.data_start);
    rep_str(" data blocks in use; ");
    if (!errors)
        rep_str("clean\n");
    else {
        rep_num((u32)errors);
        rep_str(fix ? " problem(s) fixed\n" : " problem(s) found (fsck -f to fix)\n");
    }
    return errors;
}

// --- команды шелла ядра (печатают результат) ---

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
    int id = fs_resolve(path, cwd);
    if (id < 0 || is_dir(id)) {
        report("cat", path, id >= 0 || id == FS_ROOT ? FS_E_ISDIR : id);
        return;
    }
    char buf[512];
    u32 off = 0;
    long n;
    char lastc = '\n';
    while ((n = fs_pread(id, off, buf, sizeof(buf))) > 0) {
        for (long i = 0; i < n; i++)
            vga_put_char(buf[i] ? buf[i] : ' ', attr);
        lastc = buf[n - 1];
        off += (u32)n;
    }
    if (lastc != '\n')
        vga_put_char('\n', attr);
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

void fs_df(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 num = vga_attr(VGA_YELLOW, VGA_BLACK);
    u32 o[7];
    if (fs_info(o) != 0) {
        vga_print("fs not mounted\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        return;
    }
    vga_print("BFS4: ", attr);
    vga_print_dec(o[0], num);
    vga_print(" files, ", attr);
    vga_print_dec(o[1], num);
    vga_print(" dirs (max ", attr);
    vga_print_dec(o[2], attr);
    vga_print(" entries), used ", attr);
    vga_print_dec(o[3], num);
    vga_print(" KB of ", attr);
    vga_print_dec(o[4], num);
    vga_print(" KB, free ", attr);
    vga_print_dec(o[4] - o[3], num);
    vga_print(" KB\nblock 4 KB, max file ", attr);
    vga_print_dec(o[6] / 1024, attr);
    vga_print(" MB\n", attr);
}

void fs_check_cmd(int fix) {
    char* buf = (char*)kmalloc(4096);
    if (!buf)
        return;
    fs_check(fix, buf, 4096);
    vga_print(buf, vga_attr(VGA_LIGHT_GRAY, VGA_BLACK));
    kfree(buf);
}
