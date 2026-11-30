// CALC.ELF — калькулятор: мышью и с клавиатуры (цифры, + - * /, Enter, Backspace, Esc).
// Целые 64-битные со знаком; деление на ноль — Error.
#include "gui.h"

#define W 200
#define H 250
#define BW 44
#define BH 34
#define GAP 4
#define BX0 6
#define BY0 62

typedef long long i64;

// кнопки: подпись и код действия (символ, как с клавиатуры)
static const struct { const char* label; char code; int col, row, span; } buttons[] = {
    { "C", 'C', 0, 0, 1 }, { "<-", 'B', 1, 0, 1 }, { "+/-", 'N', 2, 0, 1 }, { "/", '/', 3, 0, 1 },
    { "7", '7', 0, 1, 1 }, { "8", '8', 1, 1, 1 },  { "9", '9', 2, 1, 1 },    { "*", '*', 3, 1, 1 },
    { "4", '4', 0, 2, 1 }, { "5", '5', 1, 2, 1 },  { "6", '6', 2, 2, 1 },    { "-", '-', 3, 2, 1 },
    { "1", '1', 0, 3, 1 }, { "2", '2', 1, 3, 1 },  { "3", '3', 2, 3, 1 },    { "+", '+', 3, 3, 1 },
    { "0", '0', 0, 4, 2 }, { "=", '=', 2, 4, 2 },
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
    *x = BX0 + buttons[i].col * (BW + GAP);
    *y = BY0 + buttons[i].row * (BH + GAP);
    *w = BW * buttons[i].span + GAP * (buttons[i].span - 1);
    *h = BH;
}

static void draw(void) {
    fill_rect(win, 0, 0, W, H, RGB(46, 50, 64));
    fill_rect(win, 6, 6, W - 12, 48, RGB(214, 230, 200));
    rect(win, 6, 6, W - 12, 48, RGB(20, 24, 30));
    char text[32];
    if (error)
        strcpy(text, "Error");
    else
        fmt(entering ? cur : acc, text);
    draw_text(win, W - 14 - text_width(text), 30, text, RGB(20, 30, 20), NO_BG);
    if (op) {
        char o[2] = { op, 0 };
        draw_text(win, 12, 10, o, RGB(80, 100, 80), NO_BG);
    }
    for (int i = 0; i < NBUTTONS; i++) {
        int x, y, w, h;
        button_rect(i, &x, &y, &w, &h);
        char c = buttons[i].code;
        u32 bg = c >= '0' && c <= '9' ? RGB(230, 232, 238)
               : c == '=' ? RGB(240, 150, 40) : RGB(170, 176, 192);
        if (i == pressed)
            bg = RGB(120, 160, 230);
        fill_rect(win, x, y, w, h, bg);
        rect(win, x, y, w, h, RGB(20, 22, 30));
        const char* l = buttons[i].label;
        draw_text(win, x + (w - text_width(l)) / 2, y + (h - 16) / 2, l, RGB(20, 22, 30), NO_BG);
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
    win = win_open(W, H, "Calc");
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
