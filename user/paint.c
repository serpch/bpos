// PAINT.ELF — рисование: палитра-кружки, толщина кисти (сегменты S/M/L), «Clear»,
// «Save». Холст растёт вместе с окном (тянуть за угол). Картинка — /PAINT.BMP
// (24 бита): открывается при запуске и в Просмотре. Клавиши: 1-3 кисть, c, s.
#include "gui.h"

#define TB 46                           // панель инструментов
#define FILE_NAME "/PAINT.BMP"

static const u32 colors[12] = {
    RGB(28, 28, 32),    RGB(142, 142, 147), RGB(255, 255, 255), RGB(255, 59, 48),
    RGB(255, 149, 0),   RGB(255, 204, 0),   RGB(52, 199, 89),   RGB(0, 199, 190),
    RGB(10, 122, 255),  RGB(88, 86, 214),   RGB(175, 82, 222),  RGB(162, 132, 94),
};
static const char* const sizes[3] = { "S", "M", "L" };
static const int brush_px[3] = { 2, 5, 11 };

static window* win;
static u32* img;                        // холст cw x ch
static int cw, ch;
static int color = 0, brush = 1, modified = 0, close_armed = 0;
static char status[48];
static int pressed_btn = -1;

#define SW 24                           // шаг кружков палитры
static ui_rect seg_rect(void) { ui_rect r = { 20 + 11 * SW + 22, 9, 90, 28 }; return r; }
static ui_rect clear_rect(void) { ui_rect r = { win->w - 160 < 400 ? 400 : win->w - 160, 9, 70, 28 }; return r; }
static ui_rect save_rect(void) { ui_rect r = { win->w - 82 < 478 ? 478 : win->w - 82, 9, 70, 28 }; return r; }

static void canvas_alloc(int w, int h) {
    u32* n = (u32*)malloc((u64)w * (u64)h * 4);
    if (!n)
        return;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            n[y * w + x] = (img && x < cw && y < ch) ? img[y * cw + x] : RGB(255, 255, 255);
    free(img);
    img = n;
    cw = w;
    ch = h;
}

static void stamp(int x, int y) {
    int r = brush_px[brush] / 2;
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r) {
                int px = x + dx, py = y + dy;
                if (px >= 0 && py >= 0 && px < cw && py < ch)
                    img[py * cw + px] = colors[color];
            }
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

static void draw(void) {
    dr_blit(&win->cv, 0, TB, cw, ch, img);
    ui_toolbar(win, TB);
    for (int i = 0; i < 12; i++)
        ui_swatch(win, 20 + i * SW, TB / 2, 8, colors[i], i == color);
    ui_segments(win, seg_rect(), sizes, 3, brush);
    ui_button(win, clear_rect(), "Clear", UI_NORMAL, pressed_btn == 0);
    ui_button(win, save_rect(), "Save", UI_PRIMARY, pressed_btn == 1);
    if (status[0]) {                    // подсказка-«пилюля» в углу холста
        int tw = ui_text_width(status, FONT_UI);
        dr_round_rect(&win->cv, 10, win->h - 34, tw + 20, 24, 12, RGB(30, 30, 34), 190);
        ui_text(win, 20, win->h - 30, status, RGB(255, 255, 255), FONT_UI);
    }
    win_present(win);
}

static void save(void) {
    if (bmp_save(FILE_NAME, img, cw, ch) != 0) {
        strcpy(status, "Save failed");
        return;
    }
    modified = 0;
    snprintf(status, sizeof(status), "Saved %s", FILE_NAME);
}

int main(void) {
    int w = 640, h = 400 + TB;
    u32* loaded = 0;
    int lw = 0, lh = 0;
    if (bmp_load(FILE_NAME, &loaded, &lw, &lh) == 0) {
        w = lw < 640 ? 640 : (lw > 1000 ? 1000 : lw);
        h = (lh > 650 ? 650 : lh) + TB;
    }
    win = win_open_ex(w, h, "Paint", WIN_RESIZABLE);
    if (!win) {
        print("paint: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    canvas_alloc(w, h - TB);
    if (loaded) {
        for (int y = 0; y < ch && y < lh; y++)
            for (int x = 0; x < cw && x < lw; x++)
                img[y * cw + x] = loaded[y * lw + x];
        free(loaded);
        snprintf(status, sizeof(status), "Opened %s", FILE_NAME);
    }
    draw();

    int drawing = 0, lx = 0, ly = 0;
    for (;;) {
        win_event ev;
        wait_event(&ev);
        if (ev.type != WE_CLOSE)
            close_armed = 0;
        switch (ev.type) {
        case WE_RESIZE:
            if (win_resize(win, ev.x, ev.y) == 0)
                canvas_alloc(ev.x, ev.y - TB);
            break;
        case WE_MOUSE_DOWN:
            status[0] = 0;
            if (ev.y >= TB) {
                drawing = 1;
                lx = ev.x;
                ly = ev.y - TB;
                stroke(lx, ly, lx, ly);
            } else if (ui_inside(clear_rect(), ev.x, ev.y)) {
                pressed_btn = 0;
                for (int i = 0; i < cw * ch; i++)
                    img[i] = RGB(255, 255, 255);
                modified = 1;
            } else if (ui_inside(save_rect(), ev.x, ev.y)) {
                pressed_btn = 1;
                save();
            } else if (ui_segment_at(seg_rect(), 3, ev.x, ev.y) >= 0) {
                brush = ui_segment_at(seg_rect(), 3, ev.x, ev.y);
            } else {
                for (int i = 0; i < 12; i++) {
                    int dx = ev.x - (20 + i * SW), dy = ev.y - TB / 2;
                    if (dx * dx + dy * dy <= 11 * 11)
                        color = i;
                }
            }
            break;
        case WE_MOUSE_MOVE:
            if (drawing && (ev.buttons & 1)) {
                int x = ev.x, y = ev.y - TB;
                stroke(lx, ly, x, y);
                lx = x;
                ly = y;
            }
            break;
        case WE_MOUSE_UP:
            drawing = 0;
            pressed_btn = -1;
            break;
        case WE_KEY:
            if (ev.key >= '1' && ev.key <= '3')
                brush = (int)(ev.key - '1');
            else if (ev.key == 'c') {
                for (int i = 0; i < cw * ch; i++)
                    img[i] = RGB(255, 255, 255);
                modified = 1;
            } else if (ev.key == 's')
                save();
            break;
        case WE_CLOSE:
            if (modified && !close_armed) {
                strcpy(status, "Unsaved! Close again to discard");
                close_armed = 1;
                break;
            }
            return 0;
        }
        draw();
    }
}
