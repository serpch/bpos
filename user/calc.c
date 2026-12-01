// CALC.ELF — калькулятор: мышью и с клавиатуры (цифры, + - * /, Enter, Backspace, Esc).
// Целые 64-битные со знаком; деление на ноль — Error. Тёмное окно, круглые кнопки:
// цифры серые, действия оранжевые, верхний ряд светлый.
#include "gui.h"

#define BTN  50                         // диаметр кнопки
#define GAP  10
#define PAD  12
#define DISP 92                         // высота дисплея
#define W (PAD * 2 + 4 * BTN + 3 * GAP)
#define H (DISP + 5 * BTN + 4 * GAP + PAD)

typedef long long i64;

// кнопки: подпись и код действия (символ, как с клавиатуры)
static const struct { const char* label; char code; int col, row, span; } buttons[] = {
    { "C", 'C', 0, 0, 1 }, { "<-", 'B', 1, 0, 1 }, { "+/-", 'N', 2, 0, 1 }, { "/", '/', 3, 0, 1 },
    { "7", '7', 0, 1, 1 }, { "8", '8', 1, 1, 1 },  { "9", '9', 2, 1, 1 },    { "x", '*', 3, 1, 1 },
    { "4", '4', 0, 2, 1 }, { "5", '5', 1, 2, 1 },  { "6", '6', 2, 2, 1 },    { "-", '-', 3, 2, 1 },
    { "1", '1', 0, 3, 1 }, { "2", '2', 1, 3, 1 },  { "3", '3', 2, 3, 1 },    { "+", '+', 3, 3, 1 },
    { "0", '0', 0, 4, 3 }, { "=", '=', 3, 4, 1 },
};
#define NBUTTONS ((int)(sizeof(buttons) / sizeof(buttons[0])))

static window* win;
static i64 acc = 0, cur = 0;
static char op = 0;
static int entering = 0, error = 0, pressed = -1;

static void fmt(i64 v, char* out) {
    char t[24];
    int n = 0, neg = v < 0;
    unsigned long long u = neg ? (unsigned long long)(-(v + 1)) + 1 : (unsigned long long)v;
    do {
        t[n++] = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    if (neg)
        *out++ = '-';
    while (n)
        *out++ = t[--n];
    *out = 0;
}

static int apply(void) {
    switch (op) {
    case '+': acc += cur; break;
    case '-': acc -= cur; break;
    case '*': acc *= cur; break;
    case '/':
        if (cur == 0)
            return -1;
        acc /= cur;
        break;
    default: acc = cur;
    }
    return 0;
}

static void press(char c) {
    if (c == 'C') {
        acc = cur = 0;
        op = 0;
        entering = error = 0;
        return;
    }
    if (error)
        return;
    if (c >= '0' && c <= '9') {
        if (!entering) {
            cur = 0;
            entering = 1;
        }
        if (cur < 100000000000000000LL && cur > -100000000000000000LL)
            cur = cur * 10 + (cur < 0 ? -(c - '0') : (c - '0'));
    } else if (c == 'B') {
        if (entering)
            cur /= 10;
    } else if (c == 'N') {
        if (entering)
            cur = -cur;
        else
            acc = -acc;
    } else if (c == '+' || c == '-' || c == '*' || c == '/' || c == '=') {
        if (entering || op == 0) {
            if (!entering)
                cur = acc;
            if (apply() != 0) {
                error = 1;
                return;
            }
        }
        op = c == '=' ? 0 : c;
        entering = 0;
    }
}

static void button_rect(int i, int* x, int* y, int* w, int* h) {
    *x = PAD + buttons[i].col * (BTN + GAP);
    *y = DISP + buttons[i].row * (BTN + GAP);
    *w = BTN * buttons[i].span + GAP * (buttons[i].span - 1);
    *h = BTN;
}

static void draw(void) {
    struct canvas* c = &win->cv;
    dr_fill(c, 0, 0, W, H, RGB(30, 30, 32));
    char text[32];
    if (error)
        strcpy(text, "Error");
    else
        fmt(entering ? cur : acc, text);
    int tw = ui_text_width(text, FONT_BIG);
    ui_text(win, W - PAD - 6 - tw, DISP - 44, text, RGB(255, 255, 255), FONT_BIG);
    if (op) {
        char o[2] = { op == '*' ? 'x' : op, 0 };
        ui_text(win, PAD + 6, DISP - 40, o, RGB(255, 159, 10), FONT_BOLD);
    }
    for (int i = 0; i < NBUTTONS; i++) {
        int x, y, w, h;
        button_rect(i, &x, &y, &w, &h);
        char k = buttons[i].code;
        int is_op = k == '/' || k == '*' || k == '-' || k == '+' || k == '=';
        int top = buttons[i].row == 0 && !is_op;
        u32 bg = is_op ? RGB(255, 159, 10) : top ? RGB(165, 165, 168) : RGB(62, 62, 66);
        u32 fg = top ? RGB(20, 20, 22) : RGB(255, 255, 255);
        if (is_op && op == k && !entering && k != '=') {    // выбранное действие — светлое
            bg = RGB(255, 255, 255);
            fg = RGB(255, 159, 10);
        }
        if (i == pressed)
            bg = dr_mix(bg, RGB(255, 255, 255), 90);
        dr_round_rect(c, x, y, w, h, BTN / 2, bg, 255);
        ui_rect r = { x, y, w, h };
        if (buttons[i].span > 1)
            r.w = BTN;                  // «0» — подпись слева, как у широкой кнопки
        ui_text_center(win, r, buttons[i].label, fg, FONT_BIG);
    }
    win_present(win);
}

static char key_to_code(u32 k) {
    if ((k >= '0' && k <= '9') || k == '+' || k == '-' || k == '*' || k == '/' || k == '=')
        return (char)k;
    if (k == KEY_ENTER) return '=';
    if (k == KEY_BACKSPACE) return 'B';
    if (k == KEY_ESC || k == 'c' || k == 'C') return 'C';
    return 0;
}

int main(void) {
    win = win_open(W, H, "Calculator");
    if (!win) {
        print("calc: needs the graphical shell, run 'gui' first\n");
        return 1;
    }
    draw();
    for (;;) {
        win_event ev;
        wait_event(&ev);
        if (ev.type == WE_CLOSE)
            return 0;
        if (ev.type == WE_KEY) {
            char c = key_to_code(ev.key);
            if (c)
                press(c);
        } else if (ev.type == WE_MOUSE_DOWN) {
            for (int i = 0; i < NBUTTONS; i++) {
                int x, y, w, h;
                button_rect(i, &x, &y, &w, &h);
                if (ev.x >= x && ev.x < x + w && ev.y >= y && ev.y < y + h) {
                    pressed = i;
                    press(buttons[i].code);
                }
            }
        } else if (ev.type == WE_MOUSE_UP) {
            pressed = -1;
        }
        draw();
    }
}
