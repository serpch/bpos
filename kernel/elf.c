// ============================================
// BpOS — загрузка программ: ELF64 из BFS -> новый процесс
// Программа линкуется на адреса пространства пользователя
// (0x40000000.., см. user/link.ld). Для каждого сегмента PT_LOAD
// выделяются обнулённые страницы, копируется filesz байт, остаток
// до memsz остаётся нулями (.bss). Стек — одна страница под USER_STACK_TOP,
// дальше он растёт сам: ошибка страницы ниже — task_demand_page (до 8 МБ).
// ============================================

#include "types.h"
#include "fs.h"
#include "mem.h"
#include "vmm.h"
#include "task.h"

struct elf64_ehdr {
    u8  ident[16];
    u16 type, machine;
    u32 version;
    u64 entry, phoff, shoff;
    u32 flags;
    u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} __attribute__((packed));

struct elf64_phdr {
    u32 type, flags;
    u64 offset, vaddr, paddr, filesz, memsz, align;
} __attribute__((packed));

#define PT_LOAD 1
#define ET_EXEC 2
#define EM_X86_64 62

static int load_segment(u64 cr3, const u8* file, u32 file_size, const struct elf64_phdr* ph) {
    if (ph->memsz == 0)
        return 0;
    if (ph->vaddr < USER_BASE || ph->memsz > USER_STACK_TOP - USER_STACK_MAX - ph->vaddr)
        return -1;                      // сегмент вне пространства пользователя
    if (ph->filesz > ph->memsz || ph->offset > file_size || ph->filesz > file_size - ph->offset)
        return -1;
    for (u64 va = ph->vaddr & ~0xFFFull; va < ph->vaddr + ph->memsz; va += 4096)
        if (vmm_map_user(cr3, va) != 0)
            return -1;
    // копируем по байту через физические адреса страниц (они в identity-map)
    for (u64 i = 0; i < ph->filesz; i++) {
        u8* dst = (u8*)(uptr)vmm_lookup(cr3, ph->vaddr + i);
        *dst = file[ph->offset + i];
    }
    return 0;
}

// положить байт в память процесса (страница уже отображена)
static void poke(u64 cr3, u64 va, u8 v) {
    *(u8*)(uptr)vmm_lookup(cr3, va) = v;
}

// argv на стек процесса: строки, затем массив указателей (с завершающим 0).
// Возвращает rsp (выровнен на 16) и адрес массива argv в *argv_out.
static u64 push_args(u64 cr3, int argc, char** argv, u64* argv_out) {
    u64 sp = USER_STACK_TOP;
    u64 ptrs[9];
    for (int i = argc - 1; i >= 0; i--) {
        u64 len = 0;
        while (argv[i][len])
            len++;
        sp -= len + 1;
        for (u64 k = 0; k <= len; k++)
            poke(cr3, sp + k, (u8)argv[i][k]);
        ptrs[i] = sp;
    }
    ptrs[argc] = 0;
    sp = (sp - 8 * (u64)(argc + 1)) & ~0xFull;
    for (int i = 0; i <= argc; i++)
        for (int b = 0; b < 8; b++)
            poke(cr3, sp + (u64)i * 8 + b, (u8)(ptrs[i] >> (8 * b)));
    *argv_out = sp;
    return sp;                          // _start: rsp кратен 16, main получит обычный кадр
}

// загрузить программу в новое адресное пространство (не создавая задачи):
// 0 или <0: -1 нет файла, -2 не ELF, -3 нет памяти/плохой сегмент.
// Общая часть proc_spawn и exec.
int elf_load(const char* path, int cwd, int argc, char** argv, struct elf_image* out) {
    u32 size = 0;
    u8* file = (u8*)fs_read(path, cwd, &size);
    if (!file)
        return -1;
    const char* name = path;            // имя задачи — последний компонент пути
    for (const char* p = path; *p; p++)
        if (*p == '/')
            name = p + 1;
    int k = 0;
    for (; name[k] && k < 15; k++)
        out->name[k] = name[k];
    out->name[k] = 0;

    const struct elf64_ehdr* eh = (const struct elf64_ehdr*)file;
    int rc = -2;
    if (size < sizeof(*eh) || eh->ident[0] != 0x7F || eh->ident[1] != 'E' ||
        eh->ident[2] != 'L' || eh->ident[3] != 'F' || eh->ident[4] != 2 ||
        eh->type != ET_EXEC || eh->machine != EM_X86_64 ||
        eh->phentsize != sizeof(struct elf64_phdr) ||
        eh->phoff > size || (u64)eh->phnum * sizeof(struct elf64_phdr) > size - eh->phoff)
        goto out;

    rc = -3;
    u64 cr3 = vmm_create();
    if (!cr3)
        goto out;
    const struct elf64_phdr* ph = (const struct elf64_phdr*)(file + eh->phoff);
    u64 image_end = USER_BASE;
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type != PT_LOAD)
            continue;
        if (load_segment(cr3, file, size, &ph[i]) != 0) {
            vmm_destroy(cr3);
            goto out;
        }
        if (ph[i].vaddr + ph[i].memsz > image_end)
            image_end = ph[i].vaddr + ph[i].memsz;
    }
    if (vmm_map_user(cr3, USER_STACK_TOP - 4096) != 0) {   // верх стека: тут argv
        vmm_destroy(cr3);
        goto out;
    }
    // шрифт BIOS 8x16 (страница 0x1000) — только для чтения, для libgui
    if (vmm_map_shared(cr3, FONT_VADDR, 0x1000, 0) != 0) {
        vmm_destroy(cr3);
        goto out;
    }
    if (eh->entry < USER_BASE || !vmm_lookup(cr3, eh->entry)) {
        vmm_destroy(cr3);
        rc = -2;
        goto out;
    }
    out->cr3 = cr3;
    out->entry = eh->entry;
    out->brk = (image_end + 4095) & ~0xFFFull;     // куча начинается за образом
    out->rsp = push_args(cr3, argc, argv, &out->argv);
    rc = 0;
out:
    kfree(file);
    return rc;
}

// 0+ — pid, <0 — ошибка: -1 нет файла, -2 не ELF, -3 нет памяти/плохой сегмент, -4 нет слота
// path — путь к ELF (от cwd), cwd станет текущим каталогом процесса;
// argv[0] — имя программы, argc <= 8, суммарно строки короче строки шелла
int proc_spawn(const char* path, int cwd, int argc, char** argv) {
    struct elf_image im;
    int rc = elf_load(path, cwd, argc, argv, &im);
    if (rc < 0)
        return rc;
    rc = task_spawn_user(im.name, im.cr3, im.entry, im.rsp, (u64)argc, im.argv, im.brk);
    if (rc < 0) {
        vmm_destroy(im.cr3);
        return -4;
    }
    task_set_cwd(task_slot_of_pid(rc), cwd);
    return rc;
}
