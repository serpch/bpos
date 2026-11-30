// ============================================
// BpOS — загрузка программ: ELF64 из BFS -> новый процесс
// Программа линкуется на адреса пространства пользователя
// (0x40000000.., см. user/link.ld). Для каждого сегмента PT_LOAD
// выделяются обнулённые страницы, копируется filesz байт, остаток
// до memsz остаётся нулями (.bss). Стек — USER_STACK_SIZE под
// USER_STACK_TOP.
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
    if (ph->vaddr < USER_BASE || ph->memsz > USER_STACK_TOP - USER_STACK_SIZE - ph->vaddr)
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

// 0+ — pid, <0 — ошибка: -1 нет файла, -2 не ELF, -3 нет памяти/плохой сегмент, -4 нет слота
int proc_spawn(const char* name) {
    u32 size = 0;
    u8* file = (u8*)fs_read(name, &size);
    if (!file)
        return -1;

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
    for (int i = 0; i < eh->phnum; i++)
        if (ph[i].type == PT_LOAD && load_segment(cr3, file, size, &ph[i]) != 0) {
            vmm_destroy(cr3);
            goto out;
        }
    for (u64 va = USER_STACK_TOP - USER_STACK_SIZE; va < USER_STACK_TOP; va += 4096)
        if (vmm_map_user(cr3, va) != 0) {
            vmm_destroy(cr3);
            goto out;
        }
    if (eh->entry < USER_BASE || !vmm_lookup(cr3, eh->entry)) {
        vmm_destroy(cr3);
        rc = -2;
        goto out;
    }

    rc = task_spawn_user(name, cr3, eh->entry, USER_STACK_TOP);
    if (rc < 0) {
        vmm_destroy(cr3);
        rc = -4;
    }
out:
    kfree(file);
    return rc;
}
