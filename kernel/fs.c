// ============================================
// BpOS — файловая система BFS (BpFS), read-write
// Раскладка в образе (bpos.img):
//   LBA 64: суперблок  [magic u32, num_slots u32]
//   LBA 65..70: директория, 64 записи по 48 байт
//   LBA 71+:  данные файлов, по секторам выровнены
// Запись: данные всегда дописываются в конец FS
// (старые секторы осиротевшие — toy FS, GC не делаем),
// директория и суперблок сохраняются на диск.
// Образ FS собирается tools/mkfs.py из каталога fsroot/.
// ============================================

#include "types.h"
#include "ata.h"
#include "mem.h"
#include "vga.h"
#include "util.h"

#define FS_SUPER_LBA 64
#define FS_DIR_LBA   65
#define FS_DIR_SECTORS 6
#define FS_DATA_LBA  71
#define FS_MAX_FILES 64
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
    return 0;
}

// --- сохраняем суперблок и директорию на диск ---
static int fs_persist(void) {
    static u16 sb[256];
    for (int i = 0; i < 256; i++)
        sb[i] = 0;
    *(u32*)sb = FS_MAGIC;
    *(u32*)(sb + 2) = (u32)fs_num;
    if (ata_write_sectors(FS_SUPER_LBA, 1, sb) != 0)
        return -1;
    return ata_write_sectors(FS_DIR_LBA, FS_DIR_SECTORS, dir);
}

// --- первый LBA за последним файлом (куда дописывать) ---
static u32 fs_end_lba(void) {
    u32 end = FS_DATA_LBA;
    for (int i = 0; i < fs_num; i++) {
        if (!dir[i].name[0])
            continue;
        u32 e = dir[i].lba + (dir[i].size + 511) / 512;
        if (e > end)
            end = e;
    }
    return end;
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
    e->lba  = fs_end_lba();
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

// записать text в файл (создать при отсутствии)
void fs_write(const char* name, const char* text) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    u32 len = 0;
    while (text[len])
        len++;
    struct fs_entry* e = fs_find(name);
    if (!e) {
        if (fs_create(name) != 0) {
            vga_print("cannot create file\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
            return;
        }
        e = fs_find(name);
    }

    u32 sectors = (len + 511) / 512;
    if (sectors == 0)
        sectors = 1;
    u32 lba = fs_end_lba();             // данные дописываем в конец FS

    char* buf = (char*)kmalloc(sectors * 512);
    if (!buf) {
        vga_print("out of memory\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        return;
    }
    for (u32 i = 0; i < sectors * 512; i++)
        buf[i] = 0;
    for (u32 i = 0; i < len; i++)
        buf[i] = text[i];

    if (ata_write_sectors(lba, (u8)sectors, buf) != 0) {
        vga_print("disk write error\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        kfree(buf);
        return;
    }
    kfree(buf);

    e->lba  = lba;
    e->size = len;
    fs_persist();

    vga_print("written ", attr);
    vga_print_dec(len, vga_attr(VGA_YELLOW, VGA_BLACK));
    vga_print(" bytes to ", attr);
    vga_print(name, vga_attr(VGA_YELLOW, VGA_BLACK));
    vga_put_char('\n', attr);
}

// удалить файл (данные не затираем — осиротевшие секторы)
void fs_rm(const char* name) {
    u8 attr = vga_attr(VGA_LIGHT_GRAY, VGA_BLACK);
    struct fs_entry* e = fs_find(name);
    if (!e) {
        vga_print("no such file: ", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        vga_print(name, attr);
        vga_put_char('\n', attr);
        return;
    }
    e->name[0] = 0;
    e->size = 0;
    fs_persist();
    vga_print("removed: ", attr);
    vga_print(name, vga_attr(VGA_YELLOW, VGA_BLACK));
    vga_put_char('\n', attr);
}
