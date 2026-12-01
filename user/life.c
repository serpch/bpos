// LIFE.ELF — «Жизнь» Конвея на торе. Панель: Play/Pause, Step, Random, Glider gun,
// Clear и счётчик поколений. Поле растёт вместе с окном (тянуть за угол).
// Клавиши: пробел — пауза, r — случайно, g — ружьё Госпера, c — очистить; клик — клетка.
#include "gui.h"

#define CELL 6
#define TB 46
#define MAXW (1000 / CELL)
#define MAXH (700 / CELL)

static u8 grid[MAXH][MAXW], next[MAXH][MAXW];
static int gw = 80, gh = 56;
static window* win;
static int paused = 0, pressed = -1;
static u32 generation = 0;
static u64 seed;

static u64 rnd(void) {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return seed >> 33;
}

static void clear(void) {
    memset(grid, 0, sizeof(grid));
    generation = 0;
}

static void randomize(void) {
    clear();
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++)
            grid[y][x] = rnd() % 4 == 0;
}

static void gosper(void) {
    static const char* const gun[9] = {
        "........................O...........",
        "......................O.O...........",
        "............OO......OO............OO",
        "...........O...O....OO............OO",
        "OO........O.....O...OO..............",
        "OO........O...O.OO....O.O...........",
        "..........O.....O.......O...........",
        "...........O...O....................",
        "............OO......................",
    };
    clear();
    for (int y = 0; y < 9 && y + 3 < gh; y++)
        for (int x = 0; gun[y][x] && x + 3 < gw; x++)
            grid[y + 3][x + 3] = gun[y][x] == 'O';
}

static void step(void) {
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++) {
            int n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    if (dx || dy)
                        n += grid[(y + dy + gh) % gh][(x + dx + gw) % gw];
            next[y][x] = n == 3 || (n == 2 && grid[y][x]);
        }
    for (int y = 0; y < gh; y++)
        memcpy(grid[y], next[y], (u64)gw);
    generation++;
}

// кнопки панели
static const char* const labels[5] = { "Pause", "Step", "Random", "Gun", "Clear" };
static const int widths[5] = { 70, 56, 70, 52, 58 };

static ui_rect btn(int i) {
    int x = 12;
    for (int k = 0; k < i; k++)
        x += widths[k] + 8;
    ui_rect r = { x, 9, widths[i], 28 };
    return r;
}

static void draw(void) {
    struct canvas* c = &win->cv;
    int oy = TB;
    dr_fill(c, 0, oy, win->w, win->h - oy, RGB(24, 26, 32));
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++)
            if (grid[y][x])
                dr_round_rect(c, x * CELL + 1, oy + y * CELL + 1, CELL - 1, CELL - 1, 2, RGB(52, 199, 89), 255);
            else if (((x ^ y) & 7) == 0)
                dr_fill(c, x * CELL + CELL / 2, oy + y * CELL + CELL / 2, 1, 1, RGB(48, 52, 62));
    ui_toolbar(win, TB);
    for (int i = 0; i < 5; i++)
        ui_button(win, btn(i), i == 0 ? (paused ? "Play" : "Pause") : labels[i],
                  i == 0 ? UI_PRIMARY : UI_NORMAL, pressed == i);
    char gen[32];
    snprintf(gen, sizeof(gen), "Generation %u", generation);
    int gx = win->w - 12 - ui_text_width(gen, FONT_UI);
    if (gx > btn(4).x + btn(4).w + 8)
        ui_text(win, gx, 15, gen, UI_TEXT2, FONT_UI);
    win_present(win);
}

static void fit(void) {
    gw = win->w / CELL;
    gh = (win->h - TB) / CELL;
    if (gw > MAXW) gw = MAXW;
    if (gh > MAXH) gh = MAXH;
}

int main(void) {
    win = win_open_ex(80 * CELL, 56 * CELL + TB, "Life", WIN_RESIZABLE);
    if (!win) {
        print("life: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    seed = uptime_ticks() * 2654435761ull + 7;
    fit();
    gosper();
    for (;;) {
        win_event ev;
        while (poll_event(&ev)) {
            switch (ev.type) {
            case WE_CLOSE:
                return 0;
            case WE_RESIZE:
                if (win_resize(win, ev.x, ev.y) == 0)
                    fit();
                break;
            case WE_KEY:
                if (ev.key == ' ') paused = !paused;
                if (ev.key == 'r') randomize();
                if (ev.key == 'g') gosper();
                if (ev.key == 'c') clear();
                if (ev.key == 'q') return 0;
                break;
            case WE_MOUSE_DOWN:
                if (ev.y >= TB) {
                    int x = ev.x / CELL, y = (ev.y - TB) / CELL;
                    if (x >= 0 && x < gw && y >= 0 && y < gh)
                        grid[y][x] = !grid[y][x];
                    break;
                }
                for (int i = 0; i < 5; i++)
                    if (ui_inside(btn(i), ev.x, ev.y)) {
                        pressed = i;
                        if (i == 0) paused = !paused;
                        if (i == 1) { paused = 1; step(); }
                        if (i == 2) randomize();
                        if (i == 3) gosper();
                        if (i == 4) clear();
                    }
                break;
            case WE_MOUSE_UP:
                pressed = -1;
                break;
            }
        }
        if (!paused)
            step();
        draw();
        sleep_ms(paused ? 50 : 90);
    }
}
