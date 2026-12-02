// ============================================
// BpOS — mmap: файлы и анонимная память в адресном пространстве процесса
// Область (vma) — диапазон адресов в окне MMAP_BASE..MMAP_END с правами и
// источником. mmap только записывает область; страницы появляются при
// первом обращении (mm_fault из обработчика #PF):
//   анонимная         — обнулённая страница;
//   файл, MAP_PRIVATE — своя страница, заполненная из файла (fs_pread);
//   файл, MAP_SHARED  — страница из кэша страниц файлов: ключ
//                       {запись ФС, номер страницы}, одна физическая
//                       страница у всех, кто отобразил файл.
// MAP_SHARED-страницы помечаются битом PTE_MSHARED: после fork они остаются
// общими, а не копируются при записи. При снятии отображения (munmap,
// выход, exec) бит Dirty отмечает страницу кэша изменённой; когда на неё
// не остаётся ссылок, кроме самого кэша, она пишется в файл.
// ============================================

#include "mmap.h"
#include "vmm.h"
#include "mem.h"
#include "fs.h"
#include "klog.h"

#define PCACHE 256

struct cpage {
    int  file;                          // -1 — свободно
    u32  index;                         // номер страницы в файле
    u32  phys;
    int  dirty;
};

static struct cpage cache[PCACHE];
static int cache_ready;

static void cache_init(void) {
    if (cache_ready)
        return;
    for (int i = 0; i < PCACHE; i++)
        cache[i].file = -1;
    cache_ready = 1;
}

static void zero_page(u32 phys) {
    u8* p = (u8*)(uptr)phys;
    for (int i = 0; i < 4096; i++)
        p[i] = 0;
}

static void fill_from_file(u32 phys, int file, u32 off) {
    zero_page(phys);
    u32 size = fs_entry_size(file);
    if (off < size)
        fs_pread(file, off, (void*)(uptr)phys, size - off < 4096 ? size - off : 4096);
}

// записать изменённые страницы кэша, у которых не осталось отображений, и освободить их
static void cache_trim(void) {
    for (int i = 0; i < PCACHE; i++) {
        struct cpage* c = &cache[i];
        if (c->file < 0 || pmm_refcount(c->phys) > 1)
            continue;
        if (c->dirty) {
            u32 off = c->index * 4096, size = fs_entry_size(c->file);
            if (off < size)
                fs_pwrite(c->file, off, (const void*)(uptr)c->phys, size - off < 4096 ? size - off : 4096);
        }
        pmm_free_page(c->phys);
        fs_close_entry(c->file);        // ссылка кэша на файл
        c->file = -1;
    }
}

// страница кэша для {file, index}: физический адрес (ещё +1 ссылка) или 0
static u32 cache_get(int file, u32 index) {
    cache_init();
    for (int i = 0; i < PCACHE; i++)
        if (cache[i].file == file && cache[i].index == index) {
            pmm_ref(cache[i].phys);
            return cache[i].phys;
        }
    int slot = -1;
    for (int i = 0; i < PCACHE && slot < 0; i++)
        if (cache[i].file < 0)
            slot = i;
    if (slot < 0) {
        cache_trim();
        for (int i = 0; i < PCACHE && slot < 0; i++)
            if (cache[i].file < 0)
                slot = i;
        if (slot < 0)
            return 0;
    }
    u32 phys = pmm_alloc_page();
    if (!phys)
        return 0;
    fill_from_file(phys, file, index * 4096);
    fs_ref_entry(file);                 // кэш держит файл, пока держит страницу
    cache[slot].file = file;
    cache[slot].index = index;
    cache[slot].phys = phys;
    cache[slot].dirty = 0;
    pmm_ref(phys);                      // одна ссылка — кэша, вторая — отображения
    return phys;
}

static void cache_mark_dirty(u32 phys) {
    for (int i = 0; i < PCACHE; i++)
        if (cache[i].file >= 0 && cache[i].phys == phys)
            cache[i].dirty = 1;
}

// --- области ---

void mm_init(struct mm* m) {
    for (int i = 0; i < MAX_VMA; i++)
        m->v[i].len = 0;
}

static struct vma* find(struct mm* m, u64 va) {
    for (int i = 0; i < MAX_VMA; i++)
        if (m->v[i].len && va >= m->v[i].start && va < m->v[i].start + m->v[i].len)
            return &m->v[i];
    return 0;
}

long mm_map(struct mm* m, u64 len, u32 prot, u32 flags, int file, u32 off) {
    if (!len || (off & 0xFFF) || !(flags & (MAP_SHARED | MAP_PRIVATE)))
        return -1;
    len = (len + 4095) & ~0xFFFull;
    // первое свободное место в окне (области не пересекаются)
    u64 at = MMAP_BASE;
    for (int moved = 1; moved;) {
        moved = 0;
        for (int i = 0; i < MAX_VMA; i++) {
            struct vma* v = &m->v[i];
            if (v->len && at < v->start + v->len && v->start < at + len) {
                at = v->start + v->len;
                moved = 1;
            }
        }
    }
    if (at + len > MMAP_END)
        return -3;
    for (int i = 0; i < MAX_VMA; i++)
        if (!m->v[i].len) {
            struct vma* v = &m->v[i];
            v->start = at;
            v->len = len;
            v->prot = prot;
            v->flags = flags;
            v->file = (flags & MAP_ANON) ? -1 : file;
            v->off = off;
            if (v->file >= 0)
                fs_ref_entry(v->file);
            return (long)at;
        }
    return -3;                          // областей больше нет
}

static void unmap_vma(struct vma* v, u64 cr3) {
    for (u64 va = v->start; va < v->start + v->len; va += 4096) {
        int dirty = 0;
        u32 page = vmm_unmap_page(cr3, va, &dirty);
        if (!page)
            continue;
        if (dirty && v->file >= 0 && (v->flags & MAP_SHARED))
            cache_mark_dirty(page);
        pmm_free_page(page);            // ссылка этого отображения
    }
    if (v->file >= 0)
        fs_close_entry(v->file);
    v->len = 0;
    cache_trim();
}

int mm_unmap(struct mm* m, u64 cr3, u64 addr) {
    struct vma* v = find(m, addr);
    if (!v || v->start != addr)
        return -1;                      // снимается область целиком, с её начала
    unmap_vma(v, cr3);
    return 0;
}

// снять страницы [from, to) области (файл области остаётся открытым)
static void unmap_pages(struct vma* v, u64 cr3, u64 from, u64 to) {
    for (u64 va = from; va < to; va += 4096) {
        int dirty = 0;
        u32 page = vmm_unmap_page(cr3, va, &dirty);
        if (!page)
            continue;
        if (dirty && v->file >= 0 && (v->flags & MAP_SHARED))
            cache_mark_dirty(page);
        pmm_free_page(page);
    }
}

// munmap Linux: снять [addr, addr+len) — целые области, их начало, конец или
// середину (тогда область делится на две). 0 или -1 (нет места под половину)
int mm_unmap_range(struct mm* m, u64 cr3, u64 addr, u64 len) {
    if ((addr & 0xFFF) || !len)
        return -1;
    u64 end = addr + ((len + 4095) & ~0xFFFull);
    for (int i = 0; i < MAX_VMA; i++) {
        struct vma* v = &m->v[i];
        if (!v->len)
            continue;
        u64 vs = v->start, ve = v->start + v->len;
        if (end <= vs || addr >= ve)
            continue;
        if (addr <= vs && end >= ve) {              // целиком
            unmap_vma(v, cr3);
        } else if (addr <= vs) {                    // начало
            unmap_pages(v, cr3, vs, end);
            v->off += (u32)(end - vs);
            v->start = end;
            v->len = ve - end;
        } else if (end >= ve) {                     // конец
            unmap_pages(v, cr3, addr, ve);
            v->len = addr - vs;
        } else {                                    // середина: хвост — отдельная область
            int k = 0;
            while (k < MAX_VMA && m->v[k].len)
                k++;
            if (k == MAX_VMA)
                return -1;
            struct vma* t = &m->v[k];
            *t = *v;
            t->start = end;
            t->len = ve - end;
            t->off = v->off + (u32)(end - vs);
            if (t->file >= 0)
                fs_ref_entry(t->file);
            unmap_pages(v, cr3, addr, end);
            v->len = addr - vs;
        }
    }
    cache_trim();
    return 0;
}

void mm_release(struct mm* m, u64 cr3) {
    for (int i = 0; i < MAX_VMA; i++)
        if (m->v[i].len)
            unmap_vma(&m->v[i], cr3);
}

void mm_fork(struct mm* dst, const struct mm* src) {
    for (int i = 0; i < MAX_VMA; i++) {
        dst->v[i] = src->v[i];
        if (dst->v[i].len && dst->v[i].file >= 0)
            fs_ref_entry(dst->v[i].file);
    }
}

int mm_fault(struct mm* m, u64 cr3, u64 vaddr, int write) {
    struct vma* v = find(m, vaddr);
    if (!v)
        return 1;
    if (write && !(v->prot & PROT_WRITE))
        return -2;
    u64 va = vaddr & ~0xFFFull;
    u32 index_off = (u32)(va - v->start) + v->off;
    int w = (v->prot & PROT_WRITE) != 0;
    u32 page;
    if (v->file >= 0 && (v->flags & MAP_SHARED)) {
        page = cache_get(v->file, index_off / 4096);
        if (!page)
            return -1;
        if (vmm_map_page(cr3, va, page, w, 1) != 0) {
            pmm_free_page(page);
            return -1;
        }
        return 0;
    }
    page = pmm_alloc_page();
    if (!page)
        return -1;
    if (v->file >= 0)
        fill_from_file(page, v->file, index_off);
    else
        zero_page(page);
    if (vmm_map_page(cr3, va, page, w, (v->flags & MAP_SHARED) != 0) != 0) {
        pmm_free_page(page);
        return -1;
    }
    return 0;
}
