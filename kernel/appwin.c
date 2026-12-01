// ============================================
// BpOS — окна программ (ring 3)
// win_create выделяет непрерывные физические страницы под пиксели
// (32 бита на точку) и отображает их в процесс по WIN_VADDR(id) с
// битом «чужая страница» — программа рисует прямо в память. win_present
// помечает окно грязным, а композитор (gui.c, задача 0) копирует буфер
// на экран. События мыши и клавиатуры GUI кладёт в очередь процесса,
// win_event их забирает (или ждёт, как read с клавиатуры).
// ============================================

#include "appwin.h"
#include "gui.h"
#include "mem.h"
#include "vmm.h"
#include "task.h"

#define EVQ 32

struct appwin {
    int  used;
    int  owner_pid, owner_slot, id;
    int  w, h;
    u32  pixels;                        // физический адрес буфера
    u32  pages;
    int  dirty;
    u32  flags;
    char title[24];
};

static struct appwin wins[APPWIN_MAX];
static struct win_event queue[MAX_TASKS][EVQ];
static u32 q_head[MAX_TASKS], q_tail[MAX_TASKS];
static int any_dirty = 0;

static struct appwin* find(int slot, int id) {
    for (int i = 0; i < APPWIN_MAX; i++)
        if (wins[i].used && wins[i].owner_slot == slot && wins[i].id == id)
            return &wins[i];
    return 0;
}

// отобразить буфер окна в процесс по WIN_VADDR(id); 0 или -1 (всё снято)
static int map_buffer(u64 cr3, int id, u32 buf, u32 pages) {
    for (u32 p = 0; p < pages; p++)
        if (vmm_map_shared(cr3, WIN_VADDR(id) + p * 4096ull, buf + p * 4096, 1) != 0) {
            for (u32 q = 0; q < p; q++)
                vmm_unmap_shared(cr3, WIN_VADDR(id) + q * 4096ull);
            return -1;
        }
    return 0;
}

int appwin_create(int slot, int pid, u64 cr3, int w, int h, const char* title, u32 flags) {
    if (!gui_active())
        return -1;                      // окна живут только в графической оболочке
    if (w < 16 || h < 16 || w > APPWIN_MAX_W || h > APPWIN_MAX_H)
        return -2;
    int id = -1;
    for (int k = 0; k < APPWIN_PER_PROC && id < 0; k++)
        if (!find(slot, k))
            id = k;
    int aw = -1;
    for (int i = 0; i < APPWIN_MAX && aw < 0; i++)
        if (!wins[i].used)
            aw = i;
    if (id < 0 || aw < 0)
        return -3;                      // лимит окон

    u32 bytes = (u32)w * (u32)h * 4;
    u32 pages = (bytes + 4095) / 4096;
    u32 buf = pmm_alloc_pages(pages);
    if (!buf)
        return -4;                      // нет памяти
    u32* px = (u32*)(uptr)buf;
    for (u32 i = 0; i < pages * 1024; i++)
        px[i] = 0x00FFFFFF;             // белый холст
    for (u32 p = 0; p < pages; p++)
        if (vmm_map_shared(cr3, WIN_VADDR(id) + p * 4096ull, buf + p * 4096, 1) != 0) {
            for (u32 q = 0; q < p; q++)
                vmm_unmap_shared(cr3, WIN_VADDR(id) + q * 4096ull);
            pmm_free_pages(buf, pages);
            return -4;
        }

    struct appwin* a = &wins[aw];
    a->used = 1;
    a->owner_pid = pid;
    a->owner_slot = slot;
    a->id = id;
    a->w = w;
    a->h = h;
    a->pixels = buf;
    a->pages = pages;
    a->dirty = 1;
    a->flags = flags;
    int n = 0;
    for (; title[n] && n < 23; n++)
        a->title[n] = title[n];
    a->title[n] = 0;
    if (q_head[slot] == q_tail[slot])   // первое окно процесса: чистая очередь
        q_head[slot] = q_tail[slot] = 0;
    gui_app_open(aw, w, h, a->title);
    any_dirty = 1;
    return id;
}

// новый размер: новый буфер (старое содержимое — в левый верхний угол), то же место в процессе
int appwin_resize(int slot, u64 cr3, int id, int w, int h) {
    struct appwin* a = find(slot, id);
    if (!a)
        return -1;
    if (w < 16 || h < 16 || w > APPWIN_MAX_W || h > APPWIN_MAX_H)
        return -2;
    u32 pages = ((u32)w * (u32)h * 4 + 4095) / 4096;
    u32 buf = pmm_alloc_pages(pages);
    if (!buf)
        return -4;
    u32* np = (u32*)(uptr)buf;
    const u32* op = (const u32*)(uptr)a->pixels;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            np[y * w + x] = (x < a->w && y < a->h) ? op[y * a->w + x] : 0x00ECECEC;
    for (u32 p = 0; p < a->pages; p++)
        vmm_unmap_shared(cr3, WIN_VADDR(id) + p * 4096ull);
    if (map_buffer(cr3, id, buf, pages) != 0) {     // вернуть старый
        map_buffer(cr3, id, a->pixels, a->pages);
        pmm_free_pages(buf, pages);
        return -4;
    }
    pmm_free_pages(a->pixels, a->pages);
    a->pixels = buf;
    a->pages = pages;
    a->w = w;
    a->h = h;
    a->dirty = 1;
    any_dirty = 1;
    gui_app_resized((int)(a - wins), w, h);
    return 0;
}

int appwin_present(int slot, int id) {
    struct appwin* a = find(slot, id);
    if (!a)
        return -1;
    a->dirty = 1;
    any_dirty = 1;
    return 0;
}

static void release(struct appwin* a, u64 cr3) {
    int aw = (int)(a - wins);
    if (cr3)
        for (u32 p = 0; p < a->pages; p++)
            vmm_unmap_shared(cr3, WIN_VADDR(a->id) + p * 4096ull);
    gui_app_close(aw);
    pmm_free_pages(a->pixels, a->pages);
    a->used = 0;
    any_dirty = 1;
}

int appwin_destroy(int slot, u64 cr3, int id) {
    struct appwin* a = find(slot, id);
    if (!a)
        return -1;
    release(a, cr3);
    return 0;
}

void appwin_destroy_all(int slot) {
    // процесс умер: его таблицы страниц vmm_destroy снесёт сам (общие страницы
    // он не освобождает), поэтому отображения не трогаем
    for (int i = 0; i < APPWIN_MAX; i++)
        if (wins[i].used && wins[i].owner_slot == slot)
            release(&wins[i], 0);
    q_head[slot] = q_tail[slot] = 0;
}

int appwin_next_event(int slot, struct win_event* out) {
    if (q_tail[slot] == q_head[slot])
        return 0;
    *out = queue[slot][q_tail[slot] % EVQ];
    q_tail[slot]++;
    return 1;
}

void appwin_post(int aw, const struct win_event* e) {
    if (aw < 0 || aw >= APPWIN_MAX || !wins[aw].used)
        return;
    struct appwin* a = &wins[aw];
    int slot = a->owner_slot;
    u32 h = q_head[slot], t = q_tail[slot];
    // движение мыши склеиваем с предыдущим движением того же окна
    if (e->type == WE_MOUSE_MOVE && h != t) {
        struct win_event* last = &queue[slot][(h - 1) % EVQ];
        if (last->type == WE_MOUSE_MOVE && last->win == a->id) {
            last->x = e->x;
            last->y = e->y;
            last->buttons = e->buttons;
            task_wake_input();
            return;
        }
    }
    if (h - t >= EVQ)
        return;                         // очередь полна — событие теряется
    struct win_event* d = &queue[slot][h % EVQ];
    *d = *e;
    d->win = a->id;
    q_head[slot] = h + 1;
    task_wake_input();
}

const u32* appwin_pixels(int aw, int* w, int* h) {
    if (aw < 0 || aw >= APPWIN_MAX || !wins[aw].used)
        return 0;
    *w = wins[aw].w;
    *h = wins[aw].h;
    return (const u32*)(uptr)wins[aw].pixels;
}

int appwin_take_dirty(void) {
    int d = any_dirty;
    any_dirty = 0;
    for (int i = 0; i < APPWIN_MAX; i++)
        wins[i].dirty = 0;
    return d;
}

void appwin_kill_all(void) {
    for (int i = 0; i < APPWIN_MAX; i++)
        if (wins[i].used)
            task_kill(wins[i].owner_pid);       // окна уберёт task_reap
}

// pid владельца окна aw или 0 (Dock: запущена ли программа)
int appwin_owner(int aw) {
    if (aw < 0 || aw >= APPWIN_MAX || !wins[aw].used)
        return 0;
    return wins[aw].owner_pid;
}

int appwin_flags(int aw) {
    if (aw < 0 || aw >= APPWIN_MAX || !wins[aw].used)
        return 0;
    return (int)wins[aw].flags;
}
