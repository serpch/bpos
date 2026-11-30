// LIFE.ELF — «Жизнь» Конвея на торе 100x70.
// Пробел — пауза, клик — клетка, r — случайно, g — планерное ружьё Госпера, c — очистить.
#include "gui.h"

#define GW 100
#define GH 70
#define CELL 4
#define W (GW * CELL)
#define H (GH * CELL + 20)

static u8 grid[GH][GW], next[GH][GW];
static window* win;
static int paused = 0;
static u32 generation = 0;
static u64 seed;

static u64 rnd(void) {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return seed >> 33;
}

static void randomize(void) {
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++)
            grid[y][x] = rnd() % 4 == 0;
    generation = 0;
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
    memset(grid, 0, sizeof(grid));
    for (int y = 0; y < 9; y++)
        for (int x = 0; gun[y][x]; x++)
            grid[y + 5][x + 5] = gun[y][x] == 'O';
    generation = 0;
}

static void step(void) {
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++) {
            int n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    if (dx || dy)
                        n += grid[(y + dy + GH) % GH][(x + dx + GW) % GW];
            next[y][x] = n == 3 || (n == 2 && grid[y][x]);
        }
    memcpy(grid, next, sizeof(grid));
    generation++;
}

static void utoa(u32 v, char* out) {
    char t[12];
    int n = 0;
    do {
        t[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        *out++ = t[--n];
    *out = 0;
}

static void draw(void) {
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++)
            fill_rect(win, x * CELL, y * CELL, CELL, CELL,
                      grid[y][x] ? RGB(120, 230, 120) : ((x + y) & 1 ? RGB(14, 20, 30) : RGB(18, 26, 38)));
    fill_rect(win, 0, GH * CELL, W, 20, RGB(40, 45, 60));
    char line[64] = "gen ";
    utoa(generation, line + 4);
    draw_text(win, 6, GH * CELL + 2, line, RGB(230, 230, 240), NO_BG);
    draw_text(win, 110, GH * CELL + 2, paused ? "PAUSED  space r g c" : "space r g c  click",
              paused ? RGB(250, 200, 80) : RGB(170, 175, 190), NO_BG);
    win_present(win);
}

int main(void) {
    win = win_open(W, H, "Life");
    if (!win) {
        print("life: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    seed = uptime_ticks() * 2654435761ull + 7;
    gosper();
    for (;;) {
        win_event ev;
        while (poll_event(&ev)) {
            if (ev.type == WE_CLOSE)
                return 0;
            if (ev.type == WE_KEY) {
                if (ev.key == ' ') paused = !paused;
                if (ev.key == 'r') randomize();
                if (ev.key == 'g') gosper();
                if (ev.key == 'c') { memset(grid, 0, sizeof(grid)); generation = 0; }
                if (ev.key == 'q') return 0;
            }
            if (ev.type == WE_MOUSE_DOWN && ev.y < GH * CELL) {
                int x = ev.x / CELL, y = ev.y / CELL;
                if (x >= 0 && x < GW && y >= 0)
                    grid[y][x] = !grid[y][x];
            }
        }
        if (!paused)
            step();
        draw();
        sleep_ms(paused ? 50 : 100);
    }
}
