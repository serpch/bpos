// ============================================
// BpOS — загрузка программ: ELF64 из BFS -> новый процесс
// Свои программы линкуются на адреса пространства пользователя
// (0x40000000.., см. user/link.ld) — ET_EXEC. Программы Linux собираются
// как static-pie (ET_DYN) и грузятся со сдвигом на 0x40000000;
// динамические (PT_INTERP) пока не поддерживаются. Для каждого сегмента
// PT_LOAD выделяются обнулённые страницы, копируется filesz байт, остаток
// до memsz остаётся нулями (.bss). Стек — одна страница под USER_STACK_TOP,
// дальше он растёт сам: ошибка страницы ниже — task_demand_page (до 8 МБ).
// Стек при запуске — по правилам Linux: argc, argv[], 0, envp[], 0, auxv;
// своим программам crt0 берёт argc и argv ещё и из rdi/rsi.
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

#define PT_LOAD   1
#define PT_INTERP 3
#define ET_EXEC   2
#define ET_DYN    3
#define EM_X86_64 62

#define PIE_BASE  USER_BASE             // static-pie: сдвиг образа

// вспомогательный вектор Linux (auxv)
#define AT_NULL   0
#define AT_PHDR   3
#define AT_PHENT  4
#define AT_PHNUM  5
#define AT_PAGESZ 6
#define AT_BASE   7
#define AT_FLAGS  8
#define AT_ENTRY  9
#define AT_UID    11
#define AT_EUID   12
#define AT_GID    13
#define AT_EGID   14
#define AT_PLATFORM 15
#define AT_HWCAP  16
#define AT_CLKTCK 17
#define AT_SECURE 23
#define AT_RANDOM 25
#define AT_EXECFN 31

#define MAX_ARGS 64

u64 cpu_rdtsc(void);

static int load_segment(u64 cr3, const u8* file, u32 file_size, const struct elf64_phdr* ph, u64 bias) {
    if (ph->memsz == 0)
        return 0;
    u64 vaddr = ph->vaddr + bias;
    if (vaddr < USER_BASE || ph->memsz > USER_STACK_TOP - USER_STACK_MAX - vaddr)
        return -1;                      // сегмент вне пространства пользователя
    if (ph->filesz > ph->memsz || ph->offset > file_size || ph->filesz > file_size - ph->offset)
        return -1;
    for (u64 va = vaddr & ~0xFFFull; va < vaddr + ph->memsz; va += 4096)
        if (vmm_map_user(cr3, va) != 0)
            return -1;
    // копируем кусками до конца страницы через физические адреса (они в identity-map)
    u64 i = 0;
    while (i < ph->filesz) {
        u64 va = vaddr + i;
        u64 chunk = 4096 - (va & 0xFFF);
        if (chunk > ph->filesz - i)
            chunk = ph->filesz - i;
        u8* dst = (u8*)(uptr)vmm_lookup(cr3, va);
        const u8* src = file + ph->offset + i;
        for (u64 k = 0; k < chunk; k++)
            dst[k] = src[k];
        i += chunk;
    }
    return 0;
}

// положить байт / слово в память процесса (страницы уже отображены)
static void poke(u64 cr3, u64 va, u8 v) {
    *(u8*)(uptr)vmm_lookup(cr3, va) = v;
}

static void poke64(u64 cr3, u64 va, u64 v) {
    for (int b = 0; b < 8; b++)
        poke(cr3, va + (u64)b, (u8)(v >> (8 * b)));
}

static u64 push_str(u64 cr3, u64* sp, const char* s) {
    u64 len = 0;
    while (s[len])
        len++;
    *sp -= len + 1;
    for (u64 k = 0; k <= len; k++)
        poke(cr3, *sp + k, (u8)s[k]);
    return *sp;
}

// окружение по умолчанию (программам BpOS, шеллу, Dock)
static const char* const default_env[] = {
    "PATH=/BIN", "HOME=/", "TERM=linux", "USER=root", "LOGNAME=root",
    "SHELL=/BIN/BUSYBOX.ELF", "PS1=\\w # ", 0,
};

struct auxinfo {
    u64 phdr, phnum, entry, base;
};

// стек процесса по правилам Linux:
//   [rsp] argc, argv[0..argc-1], 0, envp[...], 0, auxv (пары), AT_NULL
// выше — строки, 16 случайных байт (AT_RANDOM), имя платформы.
// Возвращает rsp (кратен 16) и адрес argv в *argv_out.
static u64 push_args(u64 cr3, int argc, char** argv, char** envp, const char* path,
                     const struct auxinfo* ax, u64* argv_out) {
    u64 sp = USER_STACK_TOP;
    u64 ptrs[MAX_ARGS + 1], envs[MAX_ARGS + 1];
    const char* const* env = envp ? (const char* const*)envp : default_env;
    int envc = 0;
    while (env[envc] && envc < MAX_ARGS)
        envc++;
    u64 execfn = push_str(cr3, &sp, path);
    u64 platform = push_str(cr3, &sp, "x86_64");
    for (int i = envc - 1; i >= 0; i--)
        envs[i] = push_str(cr3, &sp, env[i]);
    for (int i = argc - 1; i >= 0; i--)
        ptrs[i] = push_str(cr3, &sp, argv[i]);
    sp &= ~0xFull;
    sp -= 16;                           // AT_RANDOM: 16 байт (канарейка стека musl)
    u64 rnd = sp, seed = cpu_rdtsc() ^ 0x9E3779B97F4A7C15ull;
    for (int k = 0; k < 16; k++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        poke(cr3, rnd + (u64)k, (u8)(seed >> 33));
    }
    u64 aux[][2] = {
        { AT_PHDR, ax->phdr }, { AT_PHENT, 56 }, { AT_PHNUM, ax->phnum }, { AT_PAGESZ, 4096 },
        { AT_BASE, ax->base }, { AT_FLAGS, 0 }, { AT_ENTRY, ax->entry }, { AT_UID, 0 },
        { AT_EUID, 0 }, { AT_GID, 0 }, { AT_EGID, 0 }, { AT_HWCAP, 0x078BFBFF },
        { AT_CLKTCK, 100 }, { AT_SECURE, 0 }, { AT_RANDOM, rnd }, { AT_PLATFORM, platform },
        { AT_EXECFN, execfn }, { AT_NULL, 0 },
    };
    u64 naux = sizeof(aux) / sizeof(aux[0]);
    u64 words = 1 + (u64)argc + 1 + (u64)envc + 1 + 2 * naux;
    sp = (sp - words * 8) & ~0xFull;
    u64 w = sp;
    poke64(cr3, w, (u64)argc); w += 8;
    *argv_out = w;
    for (int i = 0; i < argc; i++, w += 8)
        poke64(cr3, w, ptrs[i]);
    poke64(cr3, w, 0); w += 8;
    for (int i = 0; i < envc; i++, w += 8)
        poke64(cr3, w, envs[i]);
    poke64(cr3, w, 0); w += 8;
    for (u64 i = 0; i < naux; i++, w += 16) {
        poke64(cr3, w, aux[i][0]);
        poke64(cr3, w + 8, aux[i][1]);
    }
    return sp;                          // _start: rsp кратен 16, [rsp] = argc
}

// загрузить программу в новое адресное пространство (не создавая задачи):
// 0 или <0: -1 нет файла, -2 не ELF, -3 нет памяти/плохой сегмент,
// -5 динамическая программа (нужен загрузчик .so — пока нет).
// envp — окружение (0 — по умолчанию). Общая часть proc_spawn и exec.
int elf_load(const char* path, int cwd, int argc, char** argv, char** envp, struct elf_image* out) {
    if (argc > MAX_ARGS)
        return -3;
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
        (eh->type != ET_EXEC && eh->type != ET_DYN) || eh->machine != EM_X86_64 ||
        eh->phentsize != sizeof(struct elf64_phdr) ||
        eh->phoff > size || (u64)eh->phnum * sizeof(struct elf64_phdr) > size - eh->phoff)
        goto out;

    const struct elf64_phdr* ph = (const struct elf64_phdr*)(file + eh->phoff);
    for (int i = 0; i < eh->phnum; i++)
        if (ph[i].type == PT_INTERP) {
            rc = -5;                    // динамический ELF: ld.so и .so — в будущей версии
            goto out;
        }
    u64 bias = eh->type == ET_DYN ? PIE_BASE : 0;
    rc = -3;
    u64 cr3 = vmm_create();
    if (!cr3)
        goto out;
    u64 image_end = USER_BASE;
    struct auxinfo ax = { 0, eh->phnum, eh->entry + bias, 0 };
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type != PT_LOAD)
            continue;
        if (load_segment(cr3, file, size, &ph[i], bias) != 0) {
            vmm_destroy(cr3);
            goto out;
        }
        if (ph[i].vaddr + bias + ph[i].memsz > image_end)
            image_end = ph[i].vaddr + bias + ph[i].memsz;
        if (eh->phoff >= ph[i].offset && eh->phoff < ph[i].offset + ph[i].filesz)
            ax.phdr = ph[i].vaddr + bias + (eh->phoff - ph[i].offset);   // таблица заголовков в памяти
    }
    for (u64 pg = 1; pg <= 4; pg++)     // верх стека (16 КБ): argv, окружение, auxv
        if (vmm_map_user(cr3, USER_STACK_TOP - pg * 4096) != 0) {
            vmm_destroy(cr3);
            goto out;
        }
    // шрифт BIOS 8x16 (страница 0x1000) — только для чтения, для libgui
    if (vmm_map_shared(cr3, FONT_VADDR, 0x1000, 0) != 0) {
        vmm_destroy(cr3);
        goto out;
    }
    if (eh->entry + bias < USER_BASE || !vmm_lookup(cr3, eh->entry + bias)) {
        vmm_destroy(cr3);
        rc = -2;
        goto out;
    }
    out->cr3 = cr3;
    out->entry = eh->entry + bias;
    out->brk = (image_end + 4095) & ~0xFFFull;     // куча начинается за образом
    out->rsp = push_args(cr3, argc, argv, envp, path, &ax, &out->argv);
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
    int rc = elf_load(path, cwd, argc, argv, 0, &im);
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
