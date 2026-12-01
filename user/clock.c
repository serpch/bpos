// CLOCK.ELF — стрелочные часы в окне: настоящее время из RTC (UTC) и дата
#include "gui.h"

#define W 180
#define H 214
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

static void draw(window* win, u32 now) {
    tm_t tm;
    gmtime_lite(now, &tm);
    int s = (int)tm.sec, m = (int)tm.min, h = (int)tm.hour % 12;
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
    char t[20];
    format_date(now, t);                // "YYYY-MM-DD HH:MM:SS"
    t[10] = 0;
    draw_text(win, CX - 40, H - 34, t, RGB(90, 95, 110), NO_BG);        // дата
    draw_text(win, CX - 32, H - 18, t + 11, RGB(30, 35, 50), NO_BG);   // время
    win_present(win);
}

int main(void) {
    window* win = win_open(W, H, "Clock");
    if (!win) {
        print("clock: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    u32 last = 0;
    for (;;) {
        win_event ev;
        while (poll_event(&ev))
            if (ev.type == WE_CLOSE || (ev.type == WE_KEY && ev.key == 'q'))
                return 0;
        u32 now = time();
        if (now != last) {
            draw(win, now);
            last = now;
        }
        sleep_ms(200);
    }
}
