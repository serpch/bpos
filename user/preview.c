// PREVIEW.ELF — Просмотр: preview [ФАЙЛ.BMP]. BMP 24/32 бита, вписывается в окно
// с сохранением пропорций (крупнее 100% не растягивает), размер и масштаб — на
// панели. Без аргумента — /DOCS/SUNSET.BMP. Окно тянется за угол.
#include "gui.h"

#define TB 40

static window* win;
static struct dr_img im;
static int iw, ih;
static const char* path = "/DOCS/SUNSET.BMP";

static void draw(void) {
    struct canvas* c = &win->cv;
    dr_fill(c, 0, TB, win->w, win->h - TB, RGB(40, 40, 44));
    int aw = win->w - 24, ah = win->h - TB - 24;
    int pct = 100;
    if (im.px && aw > 0 && ah > 0) {
        int w = iw, h = ih;
        if (w > aw || h > ah) {
            if ((u64)iw * ah > (u64)ih * aw) { w = aw; h = (int)((u64)ih * aw / iw); }
            else { h = ah; w = (int)((u64)iw * ah / ih); }
        }
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        pct = w * 100 / iw;
        int x = (win->w - w) / 2, y = TB + (win->h - TB - h) / 2;
        dr_shadow(c, x, y, w, h, 12, 90);
        dr_image_scaled(c, x, y, w, h, &im);
    }
    ui_toolbar(win, TB);
    ui_icon(win, 10, 6, 28, "PREVIEW");
    const char* nm = path;
    for (const char* s = path; *s; s++)
        if (*s == '/')
            nm = s + 1;
    int x = 46 + ui_text(win, 46, 11, nm, UI_TEXT, FONT_BOLD);
    char info[48];
    if (im.px)
        snprintf(info, sizeof(info), "%d x %d   %d%%", iw, ih, pct);
    else
        snprintf(info, sizeof(info), "cannot open (BMP 24/32-bit only)");
    ui_text(win, x + 14, 11, info, UI_TEXT2, FONT_UI);
    win_present(win);
}

int main(int argc, char** argv) {
    if (argc > 1)
        path = argv[1];
    u32* px = 0;
    if (bmp_load(path, &px, &iw, &ih) == 0) {
        // dr_image_scaled учитывает альфу: делаем пиксели непрозрачными
        for (int i = 0; i < iw * ih; i++)
            px[i] |= 0xFF000000u;
        im.w = iw;
        im.h = ih;
        im.px = px;
    }
    int w = 480, h = 360;
    if (im.px) {
        w = iw + 24 < 360 ? 360 : (iw + 24 > 900 ? 900 : iw + 24);
        h = ih + TB + 24 < 240 ? 240 : (ih + TB + 24 > 640 ? 640 : ih + TB + 24);
    }
    win = win_open_ex(w, h, "Preview", WIN_RESIZABLE);
    if (!win) {
        print("preview: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    draw();
    for (;;) {
        win_event ev;
        wait_event(&ev);
        if (ev.type == WE_CLOSE || (ev.type == WE_KEY && ev.key == 'q'))
            return 0;
        if (ev.type == WE_RESIZE && win_resize(win, ev.x, ev.y) == 0)
            draw();
    }
}
