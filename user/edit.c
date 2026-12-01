// EDIT.ELF — полноэкранный текстовый редактор: run EDIT.ELF NOTES.TXT
// Стрелки, Home/End — курсор; символы, Tab, Enter, Backspace, Delete —
// правка; Ctrl+S — сохранить; Ctrl+Q — выйти (с несохранёнными
// изменениями — нажать дважды). Строки 0..23 — текст, 24 — статус.
#include "libbp.h"

#define TEXT_ROWS (SCREEN_H - 1)
#define MAX_LINES 4000

typedef struct {
    char* s;
    int len, cap;
} line_t;

static line_t* lines;
static int nlines = 0;
static int cx = 0, cy = 0;              // курсор в тексте
static int top = 0, left = 0;           // прокрутка
static int modified = 0;
static const char* filename;
static char message[80];

static void line_reserve(line_t* l, int need) {
    if (need <= l->cap)
        return;
    int cap = l->cap ? l->cap : 16;
    while (cap < need)
        cap *= 2;
    l->s = (char*)realloc(l->s, (u64)cap);
    l->cap = cap;
}

static int insert_line(int at, const char* s, int len) {
    if (nlines >= MAX_LINES)
        return -1;
    memmove(&lines[at + 1], &lines[at], (u64)(nlines - at) * sizeof(line_t));
    nlines++;
    line_t* l = &lines[at];
    l->s = 0;
    l->len = l->cap = 0;
    line_reserve(l, len + 1);
    memcpy(l->s, s, (u64)len);
    l->len = len;
    return 0;
}

static void delete_line(int at) {
    free(lines[at].s);
    memmove(&lines[at], &lines[at + 1], (u64)(nlines - at - 1) * sizeof(line_t));
    nlines--;
}

static void load(void) {
    lines = (line_t*)malloc(sizeof(line_t) * MAX_LINES);
    int fd = open(filename, O_RDONLY);
    if (fd >= 0) {
        char buf[512];
        char cur[1024];
        int clen = 0;
        long n;
        while ((n = read(fd, buf, sizeof(buf))) > 0)
            for (long i = 0; i < n; i++) {
                if (buf[i] == '\n') {
                    insert_line(nlines, cur, clen);
                    clen = 0;
                } else if (buf[i] != '\r' && clen < (int)sizeof(cur)) {
                    cur[clen++] = buf[i] == '\t' ? ' ' : buf[i];
                }
            }
        if (clen || nlines == 0)
            insert_line(nlines, cur, clen);
        close(fd);
        strcpy(message, "opened");
    } else {
        insert_line(0, "", 0);
        strcpy(message, "new file");
    }
}

static void save(void) {
    int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        strcpy(message, "cannot open for writing!");
        return;
    }
    u64 total = 0;
    for (int i = 0; i < nlines; i++) {
        write(fd, lines[i].s, (u64)lines[i].len);
        total += (u64)lines[i].len;
        if (i + 1 < nlines || lines[i].len) {
            write(fd, "\n", 1);
            total++;
        }
    }
    if (close(fd) != 0) {
        strcpy(message, "SAVE FAILED (disk full or file too large)");
        return;
    }
    modified = 0;
    char num[24];
    int k = 0;
    u64 v = total;
    do {
        num[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    char* m = message;
    m += 0;
    strcpy(m, "saved ");
    int p = 6;
    while (k)
        m[p++] = num[--k];
    strcpy(m + p, " bytes");
}

static void clamp_cursor(void) {
    if (cy < 0) cy = 0;
    if (cy >= nlines) cy = nlines - 1;
    if (cx < 0) cx = 0;
    if (cx > lines[cy].len) cx = lines[cy].len;
    if (cy < top) top = cy;
    if (cy >= top + TEXT_ROWS) top = cy - TEXT_ROWS + 1;
    if (cx < left) left = cx;
    if (cx >= left + SCREEN_W) left = cx - SCREEN_W + 1;
}

static void draw(void) {
    show_cursor(0);
    reset_color();
    for (int r = 0; r < TEXT_ROWS; r++) {
        goto_xy(0, r);
        int ln = top + r;
        if (ln < nlines) {
            line_t* l = &lines[ln];
            int n = l->len - left;
            if (n > SCREEN_W)
                n = SCREEN_W;
            if (n > 0)
                write(STDOUT, l->s + left, (u64)n);
            if (n < SCREEN_W)
                print("\x1b[K");
        } else {
            set_color(BLUE, BLACK, 1);
            print("~\x1b[K");
            reset_color();
        }
    }
    // строка статуса
    goto_xy(0, SCREEN_H - 1);
    set_color(BLACK, CYAN, 0);
    char status[SCREEN_W + 1];
    memset(status, ' ', SCREEN_W);
    status[SCREEN_W] = 0;
    char left_part[80];
    int n = 0;
    const char* parts[] = { " ", filename, modified ? " [modified]" : "", "  ", message };
    for (int i = 0; i < 5; i++)
        for (const char* s = parts[i]; *s && n < 60; s++)
            left_part[n++] = *s;
    memcpy(status, left_part, (u64)n);
    const char* help = "^S save  ^Q quit ";
    u64 hl = strlen(help);
    memcpy(status + SCREEN_W - hl - 12, help, hl);
    // позиция строка:столбец справа
    char pos[12];
    int pl = 0;
    int vals[2] = { cy + 1, cx + 1 };
    for (int k = 0; k < 2; k++) {
        char d[8];
        int dn = 0, v = vals[k];
        do {
            d[dn++] = (char)('0' + v % 10);
            v /= 10;
        } while (v);
        while (dn)
            pos[pl++] = d[--dn];
        if (k == 0)
            pos[pl++] = ':';
    }
    memcpy(status + SCREEN_W - 11, pos, (u64)pl);
    write(STDOUT, status, SCREEN_W);
    reset_color();
    goto_xy(cx - left, cy - top);
    show_cursor(1);
}

static void insert_char(char c) {
    line_t* l = &lines[cy];
    line_reserve(l, l->len + 2);
    memmove(l->s + cx + 1, l->s + cx, (u64)(l->len - cx));
    l->s[cx] = c;
    l->len++;
    cx++;
    modified = 1;
}

static void enter(void) {
    line_t* l = &lines[cy];
    if (insert_line(cy + 1, l->s + cx, l->len - cx) != 0)
        return;
    lines[cy].len = cx;
    cy++;
    cx = 0;
    modified = 1;
}

static void backspace(void) {
    if (cx > 0) {
        line_t* l = &lines[cy];
        memmove(l->s + cx - 1, l->s + cx, (u64)(l->len - cx));
        l->len--;
        cx--;
    } else if (cy > 0) {                // склеить с предыдущей строкой
        line_t* prev = &lines[cy - 1];
        line_t* l = &lines[cy];
        int plen = prev->len;
        line_reserve(prev, plen + l->len + 1);
        memcpy(prev->s + plen, l->s, (u64)l->len);
        prev->len += l->len;
        delete_line(cy);
        cy--;
        cx = plen;
    } else {
        return;
    }
    modified = 1;
}

static void del(void) {
    line_t* l = &lines[cy];
    if (cx < l->len) {
        cx++;
        backspace();
    } else if (cy + 1 < nlines) {
        cy++;
        cx = 0;
        backspace();
    }
}

static volatile int got_int = 0;

static void on_int(int sig) {
    (void)sig;
    got_int = 1;                        // спросим в главном цикле
}

static int leave(void) {
    reset_color();
    clear_screen();
    show_cursor(1);
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        print("usage: edit <file>\n");
        return 1;
    }
    filename = argv[1];
    load();
    signal(SIGINT, on_int);             // Ctrl+C — не смерть, а вопрос о сохранении
    clear_screen();
    int quit_armed = 0;
    for (;;) {
        clamp_cursor();
        draw();
        int k = getkey();
        if (k == 0 && got_int) {        // getkey прерван сигналом
            got_int = 0;
            if (!modified)
                return leave();
            strcpy(message, "save changes? y/n/Esc");
            for (;;) {
                draw();
                int a = getkey();
                if (a == 'y' || a == 'Y') {
                    save();
                    return leave();
                }
                if (a == 'n' || a == 'N')
                    return leave();
                if (a == KEY_ESC || a < 0)
                    break;
            }
            message[0] = 0;
            continue;
        }
        if (k <= 0)
            continue;
        if (k != KEY_CTRL('Q'))
            quit_armed = 0;
        message[0] = 0;
        switch (k) {
        case KEY_UP:    cy--; break;
        case KEY_DOWN:  cy++; break;
        case KEY_LEFT:
            if (cx > 0) cx--;
            else if (cy > 0) { cy--; cx = lines[cy].len; }
            break;
        case KEY_RIGHT:
            if (cx < lines[cy].len) cx++;
            else if (cy + 1 < nlines) { cy++; cx = 0; }
            break;
        case KEY_HOME:  cx = 0; break;
        case KEY_END:   cx = lines[cy].len; break;
        case KEY_ENTER: enter(); break;
        case KEY_BACKSPACE: backspace(); break;
        case KEY_DEL:   del(); break;
        case KEY_TAB:
            for (int i = 0; i < 4; i++)
                insert_char(' ');
            break;
        case KEY_CTRL('S'):
            save();
            break;
        case KEY_CTRL('Q'):
            if (modified && !quit_armed) {
                strcpy(message, "unsaved changes! ^Q again to quit, ^S to save");
                quit_armed = 1;
                break;
            }
            return leave();
        default:
            if (k >= 32 && k < 127)
                insert_char((char)k);
        }
    }
}
