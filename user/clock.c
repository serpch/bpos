// CLOCK.ELF — стрелочные часы: время RTC (UTC) и дата. Окно тянется за угол —
// циферблат растёт вместе с ним. Стрелки и деления сглаженные (dr_line).
#include "gui.h"

static window* win;

static void hand(int cx, int cy, int pos60, int len, int width, u32 color) {
    int x = cx + len * isin60(pos60) / 1024;
    int y = cy - len * icos60(pos60) / 1024;
    dr_line(&win->cv, cx, cy, x, y, width, color, 255);
}

static void draw(u32 now) {
    struct canvas* c = &win->cv;
    tm_t tm;
    gmtime_lite(now, &tm);
    dr_fill(c, 0, 0, win->w, win->h, UI_BG);
    int date_h = 34;
    int size = win->w < win->h - date_h ? win->w : win->h - date_h;
    int r = size / 2 - 14;
    int cx = win->w / 2, cy = 12 + r + (win->h - date_h - size) / 2;
    // циферблат: тень, ободок, белое поле
    dr_circle(c, cx, cy + 3, r + 4, RGB(0, 0, 0), 40);
    dr_circle(c, cx, cy, r + 4, RGB(205, 205, 212), 255);
    dr_circle(c, cx, cy, r, RGB(255, 255, 255), 255);
    for (int k = 0; k < 60; k++) {
        int big = k % 5 == 0;
        int r1 = r - (big ? r / 8 : r / 18), r2 = r - r / 30 - 2;
        dr_line(c, cx + r1 * isin60(k) / 1024, cy - r1 * icos60(k) / 1024,
                cx + r2 * isin60(k) / 1024, cy - r2 * icos60(k) / 1024,
                big ? 3 : 1, big ? RGB(40, 40, 46) : RGB(150, 150, 158), 255);
    }
    if (r > 60) {                       // цифры 12, 3, 6, 9
        static const char* const num[4] = { "12", "3", "6", "9" };
        for (int q = 0; q < 4; q++) {
            int rr = r - r / 8 - 16;
            int x = cx + rr * isin60(q * 15) / 1024, y = cy - rr * icos60(q * 15) / 1024;
            int w = ui_text_width(num[q], FONT_BOLD);
            ui_text(win, x - w / 2, y - 8, num[q], RGB(40, 40, 46), FONT_BOLD);
        }
    }
    int h12 = tm.hour % 12;
    hand(cx, cy, h12 * 5 + tm.min / 12, r * 52 / 100, r > 70 ? 5 : 4, RGB(30, 30, 34));
    hand(cx, cy, tm.min, r * 78 / 100, r > 70 ? 4 : 3, RGB(30, 30, 34));
    hand(cx, cy, tm.sec, r * 86 / 100, 1, RGB(235, 70, 50));
    dr_circle(c, cx, cy, 5, RGB(235, 70, 50), 255);
    dr_circle(c, cx, cy, 2, RGB(255, 255, 255), 255);
    static const char* const wd[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char* const mon[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    char date[48];
    snprintf(date, sizeof(date), "%s %u %s %u   %02u:%02u:%02u UTC", wd[tm.wday], tm.day,
             mon[(tm.month + 11) % 12], tm.year, tm.hour, tm.min, tm.sec);
    ui_rect dr = { 0, win->h - date_h, win->w, date_h - 6 };
    ui_text_center(win, dr, date, UI_TEXT2, FONT_UI);
    win_present(win);
}

int main(void) {
    win = win_open_ex(240, 270, "Clock", WIN_RESIZABLE);
    if (!win) {
        print("clock: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    u32 shown = 0;
    for (;;) {
        win_event ev;
        int redraw = 0;
        while (poll_event(&ev)) {
            if (ev.type == WE_CLOSE)
                return 0;
            if (ev.type == WE_RESIZE && win_resize(win, ev.x, ev.y) == 0)
                redraw = 1;
        }
        u32 now = time();
        if (now != shown || redraw) {
            shown = now;
            draw(now);
        }
        sleep_ms(100);
    }
}
