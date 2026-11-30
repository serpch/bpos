// ============================================
// BpOS — файловая система BFS (BpFS), read-write
// Раскладка в образе (bpos.img):
//   LBA 128: суперблок [magic u32, num_slots u32, total_sectors u32]
//   LBA 129..134: директория, 64 записи по 48 байт
//   LBA 135+: данные файлов, по секторам выровнены
// Каждый файл занимает непрерывный участок секторов. Место для
// новых данных ищется first-fit в промежутках между файлами
// (fs_alloc), поэтому после rm и перезаписи секторы сразу
// переиспользуются, а размер FS (total_sectors) не превышается.
// Директория и суперблок сохраняются на диск после изменений.
// Образ FS собирается tools/mkfs.py из каталога fsroot/.
// ============================================

#include "types.h"
#include "ata.h"
#include "mem.h"
#include "vga.h"
#include "util.h"
#include "fs.h"

#define FS_SUPER_LBA 128
#define FS_DIR_LBA   (FS_SUPER_LBA + 1)
#define FS_DIR_SECTORS 6
#define FS_DATA_LBA  (FS_DIR_LBA + FS_DIR_SECTORS)
#define FS_MAX_FILES 64
#define FS_MAX_FILE_SECTORS 255     // ata_*_sectors принимает u8 count
#define FS_LEGACY_FREE 64           // старый образ без total_sectors: запас за последним файлом
#define FS_MAGIC     0x42465331     // "BFS1"

struct fs_entry {
    char name[32];
    u32  lba;
    u32  size;
    u32  res1;
    u32  res2;
};

static struct fs_entry dir[FS_MAX_FILES];
static int fs_num = -1;             // число слотов; слот свободен, если name[0]==0
static u32 fs_total = 0;            // размер FS в секторах, начиная с суперблока

static u32 sectors_of(const struct fs_entry* e) {
    return (e->size + 511) / 512;
}

// --- первый LBA за последним файлом ---
static u32 fs_end_lba(void) {
    u32 end = FS_DATA_LBA;
    for (int i = 0; i < fs_num; i++) {
        if (!dir[i].name[0] || dir[i].size == 0)
            continue;
        u32 e = dir[i].lba + sectors_of(&dir[i]);
        if (e > end)
            end = e;
    }
    return end;
}

int fs_init(void) {
    static u16 sb[256];             // выровнена на 2 байта для insw
    if (ata_read_sectors(FS_SUPER_LBA, 1, sb) != 0)
        return -1;
    u32 magic = *(u32*)sb;
    if (magic != FS_MAGIC)
        return -2;
    fs_num = *(u32*)(sb + 2);
    if (fs_num < 0 || fs_num > FS_MAX_FILES)
        return -3;
    if (ata_read_sectors(FS_DIR_LBA, FS_DIR_SECTORS, dir) != 0)
        return -1;
    fs_total = *(u32*)(sb + 4);
    if (fs_total <= 1 + FS_DIR_SECTORS)     // старый суперблок без размера
        fs_total = fs_end_lba() - FS_SUPER_LBA + FS_LEGACY_FREE;
    return 0;
}

// --- сохраняем суперблок и директорию на диск ---
static int fs_persist(void) {
    static u16 sb[256];
    for (int i = 0; i < 256; i++)
        sb[i] = 0;
    *(u32*)sb = FS_MAGIC;
    *(u32*)(sb + 2) = (u32)fs_num;
    *(u32*)(sb + 4) = fs_total;
    if (ata_write_sectors(FS_SUPER_LBA, 1, sb) != 0)
        return -1;
    return ata_write_sectors(FS_DIR_LBA, FS_DIR_SECTORS, dir);
}

// --- найти место под count секторов (first-fit) ---
// skip — файл, чьи старые секторы можно занять (перезапись).
// Кандидат стартует с начала области данных и сдвигается за конец
// каждого файла, с которым пересекается, пока пересечений не останется:
// так находится самый низкий свободный промежуток нужного размера.
// Возвращает 0, если места нет.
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

static struct fs_entry* fs_find(const char* name) {
    for (int i = 0; i < fs_num; i++)
        if (dir[i].name[0] && str_eq(dir[i].name, name))
            return &dir[i];
    return (void*)0;
}

void fs_list(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 name_attr = vga_attr(VGA_YELLOW, VGA_BLACK);
    if (fs_num < 0) {
        vga_print("fs not mounted\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        return;
    }
    int any = 0;
    for (int i = 0; i < fs_num; i++) {
        if (!dir[i].name[0])
            continue;
        any = 1;
        vga_print(dir[i].name, name_attr);
        vga_print("  ", attr);
        vga_print_dec(dir[i].size, attr);
        vga_print(" bytes\n", attr);
    }
    if (!any)
        vga_print("(no files)\n", attr);
}

int fs_slots(void) {
    return fs_num < 0 ? 0 : fs_num;
}

const char* fs_get(int i, u32* size) {
    if (i < 0 || i >= fs_num || !dir[i].name[0])
        return (const char*)0;
    *size = dir[i].size;
    return dir[i].name;
}

int fs_exists(const char* name) {
    return fs_find(name) != (void*)0;
}

// прочитать файл целиком в kmalloc-буфер (освобождает вызывающий); 0 — ошибка
void* fs_read(const char* name, u32* size) {
    struct fs_entry* e = fs_find(name);
    if (!e || e->size == 0)
        return (void*)0;
    u32 sectors = sectors_of(e);
    if (sectors > FS_MAX_FILE_SECTORS)
        return (void*)0;
    char* buf = (char*)kmalloc(sectors * 512);
    if (!buf)
        return (void*)0;
    if (ata_read_sectors(e->lba, (u8)sectors, buf) != 0) {
        kfree(buf);
        return (void*)0;
    }
    *size = e->size;
    return buf;
}

void fs_cat(const char* name) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    struct fs_entry* e = fs_find(name);
    if (!e) {
        vga_print("no such file: ", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        vga_print(name, attr);
        vga_put_char('\n', attr);
        return;
    }
    u32 sectors = (e->size + 511) / 512;
    char* buf = (char*)kmalloc(sectors * 512);
    if (!buf) {
        vga_print("out of memory\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        return;
    }
    if (sectors > 0 && ata_read_sectors(e->lba, (u8)sectors, buf) != 0) {
        vga_print("disk read error\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        kfree(buf);
        return;
    }
    for (u32 i = 0; i < e->size && buf[i]; i++)
        vga_put_char(buf[i], attr);
    vga_put_char('\n', attr);
    kfree(buf);
}

// создать пустой файл
int fs_create(const char* name) {
    int len = 0;
    while (name[len] && len < 32)
        len++;
    if (len == 0 || len >= 32)
        return -1;
    if (fs_find(name))
        return -2;
    int slot = -1;
    for (int i = 0; i < fs_num; i++)
        if (!dir[i].name[0]) {
            slot = i;
            break;
        }
    if (slot < 0) {
        if (fs_num >= FS_MAX_FILES)
            return -3;
        slot = fs_num++;
    }
    struct fs_entry* e = &dir[slot];
    for (int i = 0; i < 32; i++)
        e->name[i] = 0;
    for (int i = 0; i < len; i++)
        e->name[i] = name[i];
    e->lba  = 0;                        // пустой файл секторов не занимает
    e->size = 0;
    return fs_persist();
}

void fs_touch(const char* name) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    int r = fs_create(name);
    if (r == 0) {
        vga_print("created: ", attr);
        vga_print(name, vga_attr(VGA_YELLOW, VGA_BLACK));
        vga_put_char('\n', attr);
    } else if (r == -2) {
        vga_print("file exists: ", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        vga_print(name, attr);
        vga_put_char('\n', attr);
    } else {
        vga_print("cannot create file\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
    }
}

// записать len байт data в файл (создать при отсутствии, заменить содержимое).
// 0 — успех; FS_E_TOO_BIG, FS_E_FULL, FS_E_NAME, FS_E_NOMEM, FS_E_IO — ошибка.
int fs_store(const char* name, const void* data, u32 len) {
    if (fs_num < 0)
        return FS_E_IO;
    u32 sectors = (len + 511) / 512;
    if (sectors > FS_MAX_FILE_SECTORS)
        return FS_E_TOO_BIG;

    // место ищем среди свободных промежутков; старые секторы
    // самого файла тоже считаются свободными. Проверяем до
    // создания записи, чтобы при нехватке места не остался пустой файл.
    struct fs_entry* e = fs_find(name);
    u32 lba = 0;
    if (sectors) {
        lba = fs_alloc(sectors, e);
        if (!lba)
            return FS_E_FULL;
    }
    if (!e) {
        if (fs_create(name) != 0)
            return FS_E_NAME;
        e = fs_find(name);
    }

    if (sectors) {
        char* buf = (char*)kmalloc(sectors * 512);
        if (!buf)
            return FS_E_NOMEM;
        const char* src = (const char*)data;
        for (u32 i = 0; i < sectors * 512; i++)
            buf[i] = i < len ? src[i] : 0;
        int rc = ata_write_sectors(lba, (u8)sectors, buf);
        kfree(buf);
        if (rc != 0)
            return FS_E_IO;
    }
    e->lba  = lba;
    e->size = len;
    return fs_persist() == 0 ? 0 : FS_E_IO;
}

const char* fs_strerror(int err) {
    switch (err) {
    case FS_E_TOO_BIG: return "file too large";
    case FS_E_FULL:    return "disk full";
    case FS_E_NAME:    return "cannot create file";
    case FS_E_NOMEM:   return "out of memory";
    case FS_E_NOENT:   return "no such file";
    default:           return "disk I/O error";
    }
}

// шелл: write <file> <text>
void fs_write(const char* name, const char* text) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u32 len = 0;
    while (text[len])
        len++;
    int rc = fs_store(name, text, len);
    if (rc != 0) {
        vga_print(fs_strerror(rc), vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        vga_put_char('\n', attr);
        return;
    }
    vga_print("written ", attr);
    vga_print_dec(len, vga_attr(VGA_YELLOW, VGA_BLACK));
    vga_print(" bytes to ", attr);
    vga_print(name, vga_attr(VGA_YELLOW, VGA_BLACK));
    vga_put_char('\n', attr);
}

// удалить файл: запись в директории освобождается, его секторы
// становятся свободным промежутком для fs_alloc (данные не затираем)
int fs_unlink(const char* name) {
    struct fs_entry* e = fs_find(name);
    if (!e)
        return FS_E_NOENT;
    e->name[0] = 0;
    e->size = 0;
    return fs_persist() == 0 ? 0 : FS_E_IO;
}

// шелл: rm <file>
void fs_rm(const char* name) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    if (fs_unlink(name) != 0) {
        vga_print("no such file: ", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        vga_print(name, attr);
        vga_put_char('\n', attr);
        return;
    }
    vga_print("removed: ", attr);
    vga_print(name, vga_attr(VGA_YELLOW, VGA_BLACK));
    vga_put_char('\n', attr);
}

// статистика: занято/свободно секторов, крупнейший свободный промежуток
void fs_df(void) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u8 num = vga_attr(VGA_YELLOW, VGA_BLACK);
    if (fs_num < 0) {
        vga_print("fs not mounted\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        return;
    }
    u32 data_total = fs_total - 1 - FS_DIR_SECTORS;
    u32 used = 0;
    int files = 0;
    for (int i = 0; i < fs_num; i++)
        if (dir[i].name[0]) {
            files++;
            used += sectors_of(&dir[i]);
        }
    // крупнейший промежуток: самый большой count, для которого fs_alloc находит место
    u32 lo = 0, hi = data_total;
    while (lo < hi) {
        u32 mid = (lo + hi + 1) / 2;
        if (fs_alloc(mid, (void*)0))
            lo = mid;
        else
            hi = mid - 1;
    }
    vga_print("BFS: ", attr);
    vga_print_dec(files, num);
    vga_print(" files (max ", attr);
    vga_print_dec(FS_MAX_FILES, attr);
    vga_print("), sectors used ", attr);
    vga_print_dec(used, num);
    vga_print(" of ", attr);
    vga_print_dec(data_total, num);
    vga_print(", free ", attr);
    vga_print_dec(data_total - used, num);
    vga_print(" (", attr);
    vga_print_dec((data_total - used) / 2, num);
    vga_print(" KB)\nlargest free extent: ", attr);
    vga_print_dec(lo, num);
    vga_print(" sectors, data LBA ", attr);
    vga_print_dec(FS_DATA_LBA, attr);
    vga_print("..", attr);
    vga_print_dec(FS_SUPER_LBA + fs_total - 1, attr);
    vga_put_char('\n', attr);
}
