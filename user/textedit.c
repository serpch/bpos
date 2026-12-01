// TEXTEDIT.ELF — Текст: textedit [ФАЙЛ]. Моноширинный сглаженный шрифт, курсор,
// правка, стрелки, Home/End, Del; прокрутка колесом. Панель: имя файла, отметка
// «изменён», «Save» (или Ctrl+S). Без файла — новый /UNTITLED.TXT.
#include "gui.h"
#include "keys.h"

#define TB 44
#define PAD 10

static window* win;
static char* text;
static int len, cap, caret, top;        // top — первая видимая строка
static int modified, close_armed, pressed;
static char path[64] = "/UNTITLED.TXT";
static char status[48];
static int cw = 8, lh = 18;             // ячейка моноширинного шрифта 8x16 + интервал

static void grow(int need) {
    if (need <= cap)
        return;
    int n = cap ? cap : 1024;
    while (n < need)
        n *= 2;
    char* t = (char*)realloc(text, (u64)n);
    if (!t)
        return;
    text = t;
    cap = n;
}

static void load(void) {
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    for (;;) {
        grow(len + 4096);
        if (cap < len + 4096)
            break;
        long n = read(fd, text + len, 4096);
        if (n <= 0)
            break;
        len += (int)n;
    }
    close(fd);
}

static void save(void) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0 || (len && write(fd, text, (u64)len) != len)) {
        strcpy(status, "Save failed");
        if (fd >= 0)
            close(fd);
        return;
    }
    close(fd);
    modified = 0;
    strcpy(status, "Saved");
}

// начало строки, содержащей позицию p, и номер строки
static int line_start(int p) {
    while (p > 0 && text[p - 1] != '\n')
        p--;
    return p;
}
static int line_end(int p) {
    while (p < len && text[p] != '\n')
        p++;
    return p;
}
static int line_of(int p) {
    int n = 0;
    for (int i = 0; i < p; i++)
        n += text[i] == '\n';
    return n;
}
static int lines_total(void) { return line_of(len) + 1; }
static int pos_of_line(int line) {
    int p = 0;
    while (line > 0 && p < len) {
        if (text[p++] == '\n')
            line--;
    }
    return p;
}
static int rows(void) { return (win->h - TB - 2 * PAD) / lh; }

static void insert(char ch) {
    grow(len + 1);
    if (cap < len + 1)
        return;
    memmove(text + caret + 1, text + caret, (u64)(len - caret));
    text[caret++] = ch;
    len++;
    modified = 1;
}

static void erase(int p) {
    if (p < 0 || p >= len)
        return;
    memmove(text + p, text + p + 1, (u64)(len - p - 1));
    len--;
    modified = 1;
}

static void vmove(int d) {
    int col = caret - line_start(caret);
    int ln = line_of(caret) + d;
    if (ln < 0 || ln >= lines_total())
        return;
    int s = pos_of_line(ln), e = line_end(s);
    caret = s + col < e ? s + col : e;
}

static void keep_visible(void) {
    int ln = line_of(caret);
    if (ln < top)
        top = ln;
    if (ln >= top + rows())
        top = ln - rows() + 1;
}

static ui_rect save_rect(void) { ui_rect r = { win->w - 82, 8, 70, 28 }; return r; }

static void draw(void) {
    struct canvas* c = &win->cv;
    dr_fill(c, 0, TB, win->w, win->h - TB, UI_CONTROL);
    int y = TB + PAD, ln = top, p = pos_of_line(top);
    int cl = line_of(caret);
    int maxc = (win->w - 2 * PAD - 8) / cw;
    for (int r = 0; r < rows() && p <= len; r++, ln++) {
        int e = line_end(p);
        if (ln == cl)
            dr_fill(c, 0, y, win->w, lh, RGB(242, 246, 255));
        int n = e - p < maxc ? e - p : maxc;
        for (int i = 0; i < n; i++)
            if (text[p + i] != '\t' && text[p + i] != '\r')
                dr_mono_char(c, PAD + i * cw, y + 1, text[p + i], UI_TEXT, NO_BG);
        if (ln == cl) {
            int col = caret - p;
            if (col <= maxc)
                dr_fill(c, PAD + col * cw, y + 1, 2, lh - 2, UI_ACCENT);
        }
        y += lh;
        if (e >= len)
            break;
        p = e + 1;
    }
    ui_scrollbar(win, (ui_rect){ win->w - 8, TB + 4, 5, win->h - TB - 8 }, lines_total(), rows(), top);
    ui_toolbar(win, TB);
    ui_icon(win, 12, 8, 28, "TEXT");
    const char* nm = path;
    for (const char* s = path; *s; s++)
        if (*s == '/')
            nm = s + 1;
    int x = 48 + ui_text(win, 48, 13, nm, UI_TEXT, FONT_BOLD);
    if (modified)
        ui_text(win, x + 8, 13, "- Edited", UI_TEXT2, FONT_UI);
    else if (status[0])
        ui_text(win, x + 8, 13, status, UI_TEXT2, FONT_UI);
    char pos[32];
    snprintf(pos, sizeof(pos), "Ln %d, Col %d", cl + 1, caret - line_start(caret) + 1);
    int pw = ui_text_width(pos, FONT_UI);
    if (save_rect().x - pw - 14 > x + 120)
        ui_text(win, save_rect().x - pw - 14, 13, pos, UI_TEXT2, FONT_UI);
    ui_button(win, save_rect(), "Save", UI_PRIMARY, pressed);
    win_present(win);
}

int main(int argc, char** argv) {
    if (argc > 1) {
        int i = 0;
        for (; argv[1][i] && i < (int)sizeof(path) - 1; i++)
            path[i] = argv[1][i];
        path[i] = 0;
    }
    win = win_open_ex(620, 440, "Text Editor", WIN_RESIZABLE);
    if (!win) {
        print("textedit: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    grow(1024);
    load();
    draw();
    for (;;) {
        win_event ev;
        wait_event(&ev);
        if (ev.type != WE_CLOSE)
            close_armed = 0;
        switch (ev.type) {
        case WE_RESIZE:
            if (win_resize(win, ev.x, ev.y) == 0 && top > lines_total() - rows())
                top = lines_total() - rows() > 0 ? lines_total() - rows() : 0;
            break;
        case WE_SCROLL: {
            int maxtop = lines_total() - rows();
            top += ev.y * 3;
            if (top > maxtop) top = maxtop;
            if (top < 0) top = 0;
            break;
        }
        case WE_MOUSE_DOWN:
            if (ui_inside(save_rect(), ev.x, ev.y)) {
                pressed = 1;
                save();
            } else if (ev.y >= TB + PAD) {
                int ln = top + (ev.y - TB - PAD) / lh;
                if (ln >= lines_total())
                    ln = lines_total() - 1;
                int s = pos_of_line(ln), e = line_end(s);
                int col = (ev.x - PAD + cw / 2) / cw;
                if (col < 0) col = 0;
                caret = s + col < e ? s + col : e;
            }
            break;
        case WE_MOUSE_UP:
            pressed = 0;
            break;
        case WE_KEY:
            status[0] = 0;
            switch (ev.key) {
            case KEY_LEFT:  if (caret > 0) caret--; break;
            case KEY_RIGHT: if (caret < len) caret++; break;
            case KEY_UP:    vmove(-1); break;
            case KEY_DOWN:  vmove(1); break;
            case KEY_HOME:  caret = line_start(caret); break;
            case KEY_END:   caret = line_end(caret); break;
            case KEY_DEL:   erase(caret); break;
            case KEY_BACKSPACE:
                if (caret > 0) erase(--caret);
                break;
            case KEY_CTRL('S'): save(); break;
            case KEY_ENTER: insert('\n'); break;
            case KEY_TAB: for (int i = 0; i < 4; i++) insert(' '); break;
            default:
                if (ev.key >= 32 && ev.key < 127)
                    insert((char)ev.key);
            }
            keep_visible();
            break;
        case WE_CLOSE:
            if (modified && !close_armed) {
                strcpy(status, "Unsaved! Close again to discard");
                modified = 0;           // показать статус вместо «Edited»
                draw();
                modified = 1;
                close_armed = 1;
                continue;
            }
            return 0;
        }
        draw();
    }
}
