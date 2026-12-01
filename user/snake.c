// SNAKE.ELF — «змейка» в текстовом режиме: snake
// Стрелки — направление, q или Ctrl+C — выход, r — заново после проигрыша.
// Клавиши читаются без ожидания (READ_NONBLOCK), темп задаёт sleep.
// Ctrl+Z останавливает игру (SIGTSTP), fg продолжает: обработчик SIGCONT
// просит перерисовать поле — шелл за это время мог исписать экран.
#include "libbp.h"

#define FX 1                            // поле внутри рамки: x 1..78, y 2..22
#define FY 2
#define FW 78
#define FH 21
#define MAXLEN (FW * FH)

static int sx[MAXLEN], sy[MAXLEN];      // кольцевой буфер тела, head — голова
static int head, len;
static int dx, dy;
static int food_x, food_y;
static int score;
static u8 occupied[FH][FW];
static u64 seed;
static volatile int need_redraw = 0;

static void on_cont(int sig) {
    (void)sig;
    need_redraw = 1;                    // рисуем не в обработчике, а в главном цикле
}

static u64 rnd(void) {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return seed >> 33;
}

static void put(int x, int y, char c, int color, int bright) {
    goto_xy(x, y);
    set_color(color, BLACK, bright);
    char s[2] = { c, 0 };
    print(s);
}

static void draw_status(void) {
    goto_xy(0, 24);
    set_color(BLACK, GREEN, 0);
    printf(" BpOS SNAKE   score: %-5d   arrows: move   q: quit                          ", score);
    reset_color();
}

static void place_food(void) {
    do {
        food_x = (int)(rnd() % FW);
        food_y = (int)(rnd() % FH);
    } while (occupied[food_y][food_x]);
    put(FX + food_x, FY + food_y, '*', RED, 1);
}

static void draw_frame(void) {
    clear_screen();
    show_cursor(0);
    goto_xy(0, 0);
    set_color(YELLOW, BLACK, 1);
    print("  S N A K E   (BpOS v2.1 user program, ring 3)");
    set_color(BLUE, BLACK, 1);
    for (int x = 0; x < FW + 2; x++) {
        put(x, FY - 1, '#', BLUE, 1);
        put(x, FY + FH, '#', BLUE, 1);
    }
    for (int y = FY; y < FY + FH; y++) {
        put(0, y, '#', BLUE, 1);
        put(FW + 1, y, '#', BLUE, 1);
    }
}

// всё поле заново: рамка, змейка, еда, счёт (после fg)
static void redraw_all(void) {
    draw_frame();
    for (int i = 0; i < len; i++) {
        int k = (head - i + MAXLEN) % MAXLEN;
        put(FX + sx[k], FY + sy[k], i == 0 ? '@' : 'o', GREEN, 1);
    }
    put(FX + food_x, FY + food_y, '*', RED, 1);
    draw_status();
}

static void new_game(void) {
    draw_frame();
    memset(occupied, 0, sizeof(occupied));
    len = 4;
    head = len - 1;
    for (int i = 0; i < len; i++) {
        sx[i] = FW / 2 - len + 1 + i;
        sy[i] = FH / 2;
        occupied[sy[i]][sx[i]] = 1;
        put(FX + sx[i], FY + sy[i], i == head ? '@' : 'o', GREEN, 1);
    }
    dx = 1;
    dy = 0;
    score = 0;
    place_food();
    draw_status();
}

// 1 — продолжаем, 0 — проигрыш
static int step(void) {
    int nx = sx[head] + dx, ny = sy[head] + dy;
    if (nx < 0 || nx >= FW || ny < 0 || ny >= FH)
        return 0;
    int grow = (nx == food_x && ny == food_y);
    if (!grow) {                        // хвост уходит
        int tail = (head - len + 1 + MAXLEN) % MAXLEN;
        occupied[sy[tail]][sx[tail]] = 0;
        put(FX + sx[tail], FY + sy[tail], ' ', BLACK, 0);
    }
    if (occupied[ny][nx])
        return 0;
    put(FX + sx[head], FY + sy[head], 'o', GREEN, 1);
    head = (head + 1) % MAXLEN;
    sx[head] = nx;
    sy[head] = ny;
    occupied[ny][nx] = 1;
    put(FX + nx, FY + ny, '@', GREEN, 1);
    if (grow) {
        len++;
        score += 10;
        beep(1200, 60);                 // съели
        draw_status();
        if (len < MAXLEN)
            place_food();
    }
    return 1;
}

static void quit(void) {
    reset_color();
    clear_screen();
    show_cursor(1);
    printf("snake: final score %d\n", score);
    exit(0);
}

int main(void) {
    seed = uptime_ticks() * 2654435761ull + 1;
    signal(SIGCONT, on_cont);
    new_game();
    for (;;) {
        int k;
        if (need_redraw) {
            need_redraw = 0;
            redraw_all();
        }
        while ((k = poll_key()) >= 0) {
            if (k == 'q' || k == 'Q' || k == KEY_ESC)
                quit();
            if (k == KEY_UP && dy == 0)    { dx = 0; dy = -1; }
            if (k == KEY_DOWN && dy == 0)  { dx = 0; dy = 1; }
            if (k == KEY_LEFT && dx == 0)  { dx = -1; dy = 0; }
            if (k == KEY_RIGHT && dx == 0) { dx = 1; dy = 0; }
        }
        if (!step()) {
            for (int f = 600; f >= 200; f -= 100) {     // нисходящий «проигрыш»
                beep((u32)f, 90);
                sleep_ms(100);
            }
            goto_xy(FX + FW / 2 - 10, FY + FH / 2);
            set_color(WHITE, RED, 1);
            print("  GAME OVER  r/q  ");
            reset_color();
            for (;;) {
                k = getkey();
                if (k == 'r' || k == 'R') {
                    new_game();
                    break;
                }
                if (k == 'q' || k == 'Q' || k == KEY_ESC || k < 0)
                    quit();
            }
            continue;
        }
        sleep_ms(dy ? 160 : 110);       // символы выше, чем шире: по вертикали медленнее
    }
}
