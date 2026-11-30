// PAINT.ELF — рисовалка: палитра 16 цветов, кисть 1/3/5 (клавиши 1-3),
// c — очистить, s — сохранить в PAINT.IMG (картинка загрузится при запуске).
#include "gui.h"

#define CW 320                          // холст
#define CH 240
#define PAL_W 40                        // палитра слева
#define W (PAL_W + CW)
#define H (CH + 20)                     // + строка статуса
#define FILE_NAME "PAINT.IMG"

static const u32 palette[16] = {
    RGB(0, 0, 0),       RGB(128, 128, 128), RGB(192, 192, 192), RGB(255, 255, 255),
    RGB(200, 30, 30),   RGB(255, 140, 0),   RGB(250, 220, 40),  RGB(40, 170, 60),
    RGB(30, 110, 40),   RGB(40, 200, 200),  RGB(40, 90, 220),   RGB(20, 30, 120),
    RGB(150, 60, 200),  RGB(240, 120, 200), RGB(120, 70, 30),   RGB(255, 220, 180),
};
#define WHITE_IDX 3

static u8 img[CH][CW];
static window* win;
static int color = 0, brush = 3, modified = 0, close_armed = 0;
static char status[48];

static void set_pixel(int x, int y, int idx) {
    if (x < 0 || y < 0 || x >= CW || y >= CH)
        return;
    img[y][x] = (u8)idx;
    win->px[y * W + PAL_W + x] = palette[idx];
}

static void stamp(int x, int y) {
    int r = brush / 2;
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r)
                set_pixel(x + dx, y + dy, color);
}

static void stroke(int x0, int y0, int x1, int y1) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        stamp(x0, y0);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
    modified = 1;
}

static void draw_canvas(void) {
    for (int y = 0; y < CH; y++)
        for (int x = 0; x < CW; x++)
            win->px[y * W + PAL_W + x] = palette[img[y][x]];
}

static void draw_ui(void) {
    fill_rect(win, 0, 0, PAL_W, CH, RGB(210, 212, 220));
    for (int i = 0; i < 16; i++) {
        int x = 2 + (i % 2) * 18, y = 2 + (i / 2) * 18;
        fill_rect(win, x, y, 16, 16, palette[i]);
        rect(win, x, y, 16, 16, i == color ? RGB(255, 0, 0) : RGB(60, 60, 70));
        if (i == color)
            rect(win, x - 1, y - 1, 18, 18, RGB(255, 0, 0));
    }
    for (int b = 0; b < 3; b++) {        // размеры кисти
        int size = 1 + b * 2, y = 156 + b * 22;
        fill_rect(win, 4, y, 32, 20, brush == size ? RGB(255, 255, 255) : RGB(190, 192, 200));
        fill_circle(win, 20, y + 10, size / 2 + 1, palette[color]);
    }
    fill_rect(win, 0, CH, W, H - CH, RGB(40, 45, 60));
    draw_text(win, 6, CH + 2, status[0] ? status : "1-3 brush  c clear  s save",
              RGB(230, 230, 240), NO_BG);
    draw_text(win, W - 8 * 10, CH + 2, modified ? "[modified]" : "", RGB(250, 200, 80), NO_BG);
}

static void set_status(const char* s) {
    strcpy(status, s);
}

static void load(void) {
    memset(img, WHITE_IDX, sizeof(img));
    int fd = open(FILE_NAME, O_RDONLY);
    if (fd < 0)
        return;
    long got = 0, n;
    while (got < (long)sizeof(img)) {   // ядро отдаёт до 64 КБ за вызов — читаем кусками
        u64 chunk = sizeof(img) - (u64)got;
        if (chunk > 32768)
            chunk = 32768;
        n = read(fd, (u8*)img + got, chunk);
        if (n <= 0)
            break;
        got += n;
    }
    close(fd);
    if (got != (long)sizeof(img)) {
        memset(img, WHITE_IDX, sizeof(img));
        set_status("bad " FILE_NAME ", starting blank");
        return;
    }
    for (int y = 0; y < CH; y++)
        for (int x = 0; x < CW; x++)
            if (img[y][x] > 15)
                img[y][x] = WHITE_IDX;
    set_status("loaded " FILE_NAME);
}

static void save(void) {
    int fd = open(FILE_NAME, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        set_status("cannot save!");
        return;
    }
    const u8* p = (const u8*)img;
    u64 left = sizeof(img);
    while (left) {                       // ядро принимает до 64 КБ за раз
        u64 chunk = left > 32768 ? 32768 : left;
        write(fd, p, chunk);
        p += chunk;
        left -= chunk;
    }
    if (close(fd) != 0) {
        set_status("save failed (disk full?)");
        return;
    }
    modified = 0;
    set_status("saved " FILE_NAME " (76800 bytes)");
}

int main(void) {
    win = win_open(W, H, "Paint");
    if (!win) {
        print("paint: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    load();
    draw_canvas();
    draw_ui();
    win_present(win);

    int drawing = 0, lx = 0, ly = 0;
    for (;;) {
        win_event ev;
        wait_event(&ev);
        int redraw_ui = 0;
        if (ev.type != WE_CLOSE)
            close_armed = 0;
        switch (ev.type) {
        case WE_MOUSE_DOWN:
            if (ev.x >= PAL_W && ev.y < CH) {
                drawing = 1;
                lx = ev.x - PAL_W;
                ly = ev.y;
                stroke(lx, ly, lx, ly);
                redraw_ui = 1;
            } else if (ev.x < PAL_W && ev.y < 146) {
                int i = (ev.y - 2) / 18 * 2 + (ev.x - 2) / 18;
                if (i >= 0 && i < 16)
                    color = i;
                redraw_ui = 1;
            } else if (ev.x < PAL_W && ev.y >= 156 && ev.y < 222) {
                brush = 1 + (ev.y - 156) / 22 * 2;
                redraw_ui = 1;
            }
            break;
        case WE_MOUSE_MOVE:
            if (drawing && (ev.buttons & 1)) {
                int x = ev.x - PAL_W, y = ev.y;
                stroke(lx, ly, x, y);
                lx = x;
                ly = y;
            }
            break;
        case WE_MOUSE_UP:
            drawing = 0;
            redraw_ui = 1;
            break;
        case WE_KEY:
            if (ev.key >= '1' && ev.key <= '3')
                brush = 1 + (int)(ev.key - '1') * 2;
            else if (ev.key == 'c') {
                memset(img, WHITE_IDX, sizeof(img));
                draw_canvas();
                modified = 1;
                set_status("cleared");
            } else if (ev.key == 's')
                save();
            else if (ev.key == 'q')
                ev.type = WE_CLOSE;
            redraw_ui = 1;
            if (ev.type != WE_CLOSE)
                break;
            /* fallthrough */
        case WE_CLOSE:
            if (modified && !close_armed) {
                set_status("unsaved! [x] again = quit, s = save");
                close_armed = 1;
                redraw_ui = 1;
                break;
            }
            return 0;
        }
        if (redraw_ui)
            draw_ui();
        win_present(win);
    }
}
