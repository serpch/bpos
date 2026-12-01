// MONITOR.ELF — Монитор системы: таблица процессов (PID, имя, состояние, CPU % за
// последнюю секунду, память), «Quit Process» для выбранного, графики занятой памяти
// и сетевого трафика за минуту. Окно тянется за угол, список крутится колесом.
#include "gui.h"

#define TB 46
#define ROW 22
#define GRAPH_H 120
#define HIST 60
#define MAXP 64

typedef struct { proc_info p; int cpu; } row_t;

static window* win;
static row_t procs[MAXP];
static int nprocs, selected_pid = -1, scroll, pressed;
static u32 prev_ticks[MAXP];
static int prev_pid[MAXP];
static u64 prev_time;
static int mem_hist[HIST], net_hist[HIST];
static u32 prev_net;
static u32 mem_total_kb, mem_used_kb;
static int cpu_total;

static void sample(void) {
    u64 now = uptime_ticks();
    u64 dt = now - prev_time;
    if (dt == 0)
        dt = 1;
    nprocs = 0;
    cpu_total = 0;
    proc_info p;
    for (int i = 0; nprocs < MAXP; i++) {
        long r = sysinfo(SI_PROC, (u64)i, &p, sizeof(p));
        if (r == -2)
            break;
        if (r != 0)
            continue;
        row_t* rw = &procs[nprocs];
        rw->p = p;
        rw->cpu = 0;
        for (int k = 0; k < MAXP; k++)
            if (prev_pid[k] == p.pid && prev_time && p.ticks >= prev_ticks[k]) {
                rw->cpu = (int)((p.ticks - prev_ticks[k]) * 100 / dt);
                break;
            }
        if (rw->cpu > 100)
            rw->cpu = 100;
        if (p.pid != 0)
            cpu_total += rw->cpu;
        nprocs++;
    }
    for (int k = 0; k < MAXP; k++) {
        prev_pid[k] = k < nprocs ? procs[k].p.pid : -1;
        prev_ticks[k] = k < nprocs ? procs[k].p.ticks : 0;
    }
    if (cpu_total > 100)
        cpu_total = 100;
    u32 m[3] = { 0, 0, 4096 };
    if (sysinfo(SI_MEM, 0, m, sizeof(m)) >= 0) {
        mem_total_kb = m[0] * (m[2] / 1024);
        mem_used_kb = (m[0] - m[1]) * (m[2] / 1024);
    }
    net_info ni;
    u32 net = 0;
    if (netinfo(&ni) == 0)
        net = ni.rx_bytes + ni.tx_bytes;
    int rate = prev_time && net >= prev_net ? (int)((u64)(net - prev_net) * 100 / dt) : 0;
    prev_net = net;
    for (int i = 0; i < HIST - 1; i++) {
        mem_hist[i] = mem_hist[i + 1];
        net_hist[i] = net_hist[i + 1];
    }
    mem_hist[HIST - 1] = mem_total_kb ? (int)((u64)mem_used_kb * 1000 / mem_total_kb) : 0;
    net_hist[HIST - 1] = rate;
    prev_time = now;
}

static int list_rows(void) { return (win->h - TB - ROW - GRAPH_H - 16) / ROW; }
static ui_rect quit_rect(void) { ui_rect r = { win->w - 122, 9, 110, 28 }; return r; }

static void fmt_kb(char* out, int size, u32 kb) {
    if (kb >= 10240)
        snprintf(out, (u64)size, "%u MB", kb / 1024);
    else
        snprintf(out, (u64)size, "%u KB", kb);
}

static void draw(void) {
    static const char* const states[] = { "free", "Ready", "Running", "Sleeping", "Zombie", "Input", "Stopped" };
    struct canvas* c = &win->cv;
    dr_fill(c, 0, 0, win->w, win->h, UI_BG);
    // таблица
    int ty = TB, lw = win->w;
    int colx[5] = { 12, 64, lw * 45 / 100, lw * 66 / 100, lw * 80 / 100 };
    static const char* const head[5] = { "PID", "Process", "State", "% CPU", "Memory" };
    dr_fill(c, 0, ty, lw, ROW + list_rows() * ROW, UI_CONTROL);
    for (int i = 0; i < 5; i++)
        ui_text(win, colx[i], ty + 3, head[i], UI_TEXT2, FONT_BOLD);
    dr_fill(c, 0, ty + ROW - 1, lw, 1, RGB(222, 222, 228));
    int y = ty + ROW;
    for (int r = 0; r < list_rows() && scroll + r < nprocs; r++, y += ROW) {
        row_t* rw = &procs[scroll + r];
        int sel = rw->p.pid == selected_pid;
        ui_rect rr = { 4, y, lw - 8, ROW };
        ui_row(win, rr, r, sel);
        u32 fg = sel ? RGB(255, 255, 255) : UI_TEXT;
        char b[24];
        snprintf(b, sizeof(b), "%d", rw->p.pid);
        ui_text(win, colx[0], y + 3, b, fg, FONT_UI);
        ui_text(win, colx[1], y + 3, rw->p.pid == 0 ? "kernel (desktop)" : rw->p.name, fg, FONT_UI);
        int st = rw->p.state;
        ui_text(win, colx[2], y + 3, st >= 0 && st <= 6 ? states[st] : "?", fg, FONT_UI);
        snprintf(b, sizeof(b), "%d.0", rw->cpu);
        ui_text(win, colx[3], y + 3, b, fg, FONT_UI);
        if (rw->p.pid != 0) {
            fmt_kb(b, sizeof(b), rw->p.mem / 1024);
            ui_text(win, colx[4], y + 3, b, fg, FONT_UI);
        }
    }
    ui_scrollbar(win, (ui_rect){ lw - 8, ty + ROW + 2, 5, list_rows() * ROW - 4 }, nprocs, list_rows(), scroll);
    // графики
    int gy = win->h - GRAPH_H - 8, gw = (lw - 36) / 2;
    char cap[64];
    fmt_kb(cap, 24, mem_used_kb);
    int l = (int)strlen(cap);
    snprintf(cap + l, sizeof(cap) - (u64)l, " of %u MB used", mem_total_kb / 1024);
    ui_text(win, 14, gy, "Memory", UI_TEXT, FONT_BOLD);
    ui_text(win, 14 + 70, gy, cap, UI_TEXT2, FONT_UI);
    ui_graph(win, (ui_rect){ 12, gy + 22, gw, GRAPH_H - 26 }, mem_hist, HIST, 1000, UI_ACCENT);
    int maxn = 1024;
    for (int i = 0; i < HIST; i++)
        while (net_hist[i] > maxn)
            maxn *= 2;
    snprintf(cap, sizeof(cap), "%d B/s  (scale %d KB/s)", net_hist[HIST - 1], maxn / 1024);
    ui_text(win, 24 + gw, gy, "Network", UI_TEXT, FONT_BOLD);
    ui_text(win, 24 + gw + 76, gy, cap, UI_TEXT2, FONT_UI);
    ui_graph(win, (ui_rect){ 24 + gw, gy + 22, gw, GRAPH_H - 26 }, net_hist, HIST, maxn, RGB(52, 199, 89));
    // панель
    ui_toolbar(win, TB);
    ui_icon(win, 12, 8, 30, "MONITOR");
    snprintf(cap, sizeof(cap), "%d processes   CPU %d%%", nprocs, cpu_total);
    ui_text(win, 52, 14, cap, UI_TEXT, FONT_UI);
    ui_button(win, quit_rect(), "Quit Process", selected_pid > 0 ? UI_PRIMARY : UI_NORMAL, pressed);
    win_present(win);
}

int main(void) {
    win = win_open_ex(560, 520, "System Monitor", WIN_RESIZABLE);
    if (!win) {
        print("monitor: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    int self = getpid();
    sample();
    draw();
    u64 next = uptime_ticks() + 100;
    for (;;) {
        win_event ev;
        int dirty = 0;
        while (poll_event(&ev)) {
            dirty = 1;
            switch (ev.type) {
            case WE_CLOSE:
                return 0;
            case WE_RESIZE:
                win_resize(win, ev.x, ev.y);
                break;
            case WE_SCROLL:
                scroll += ev.y;
                break;
            case WE_MOUSE_DOWN:
                if (ui_inside(quit_rect(), ev.x, ev.y)) {
                    pressed = 1;
                    if (selected_pid > 0 && selected_pid != self) {
                        kill(selected_pid, SIGKILL);
                        selected_pid = -1;
                        sample();
                    }
                } else if (ev.y >= TB + ROW && ev.y < TB + ROW + list_rows() * ROW) {
                    int i = scroll + (ev.y - TB - ROW) / ROW;
                    selected_pid = i < nprocs ? procs[i].p.pid : -1;
                }
                break;
            case WE_MOUSE_UP:
                pressed = 0;
                break;
            case WE_KEY:
                if (ev.key == 'q')
                    return 0;
                break;
            }
        }
        if (scroll > nprocs - list_rows()) scroll = nprocs - list_rows();
        if (scroll < 0) scroll = 0;
        if (uptime_ticks() >= next) {
            next += 100;
            sample();
            dirty = 1;
        }
        if (dirty)
            draw();
        sleep_ms(50);
    }
}
