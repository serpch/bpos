// CLOCK.ELF — стрелочные часы в окне (время = 12:00:00 + uptime)
#include "gui.h"

#define W 180
#define H 200
#define CX 90
#define CY 92
#define R  80

static void hand(window* win, int pos60, int len, int width, u32 c) {
    int x = CX + len * isin60(pos60) / 1024;
    int y = CY - len * icos60(pos60) / 1024;
    for (int d = -width / 2; d <= width / 2; d++) {
        line(win, CX + d, CY, x + d, y, c);
        line(win, CX, CY + d, x, y + d, c);
    }
}

static void two(char* p, int v) {
    p[0] = (char)('0' + v / 10);
    p[1] = (char)('0' + v % 10);
}

static void draw(window* win, u64 secs) {
    int s = (int)(secs % 60), m = (int)(secs / 60 % 60), h = (int)(12 + secs / 3600) % 12;
    fill_rect(win, 0, 0, W, H, RGB(236, 238, 244));
    fill_circle(win, CX, CY, R, RGB(255, 255, 255));
    circle(win, CX, CY, R, RGB(40, 50, 80));
    circle(win, CX, CY, R - 1, RGB(40, 50, 80));
    for (int i = 0; i < 60; i++) {       // риски: часовые длиннее
        int len = i % 5 ? 4 : 10;
        int x0 = CX + (R - 3) * isin60(i) / 1024, y0 = CY - (R - 3) * icos60(i) / 1024;
        int x1 = CX + (R - 3 - len) * isin60(i) / 1024, y1 = CY - (R - 3 - len) * icos60(i) / 1024;
        line(win, x0, y0, x1, y1, i % 5 ? RGB(150, 155, 170) : RGB(40, 50, 80));
    }
    hand(win, h * 5 + m / 12, 42, 4, RGB(30, 35, 50));
    hand(win, m, 62, 2, RGB(30, 35, 50));
    hand(win, s, 68, 0, RGB(210, 40, 40));
    fill_circle(win, CX, CY, 4, RGB(210, 40, 40));
    char t[9] = "00:00:00";
    two(t, h == 0 ? 12 : h);
    two(t + 3, m);
    two(t + 6, s);
    draw_text(win, CX - 32, H - 20, t, RGB(30, 35, 50), NO_BG);
    win_present(win);
}

int main(void) {
    window* win = win_open(W, H, "Clock");
    if (!win) {
        print("clock: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    u64 last = (u64)-1;
    for (;;) {
        win_event ev;
        while (poll_event(&ev))
            if (ev.type == WE_CLOSE || (ev.type == WE_KEY && ev.key == 'q'))
                return 0;
        u64 secs = uptime_ticks() / 100;
        if (secs != last) {
            draw(win, secs);
            last = secs;
        }
        sleep_ms(200);
    }
}
