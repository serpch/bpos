// play [ФАЙЛ | НОТЫ...] — мелодия на PC speaker.
// Нотация: НОТА[#]ОКТАВА/ДЛИТЕЛЬНОСТЬ, например C4/4 D#4/8 R/2 (R — пауза).
// Длительность — доля целой: 1 — целая, 2 — половинная, 4 — четверть, 8, 16;
// точка после неё удлиняет в 1.5 раза (C4/4.). Строка "T=140" задаёт темп,
// '#' в начале строки файла — комментарий. Без аргументов — гамма.
// Чтобы услышать звук в QEMU: -audiodev sdl,id=snd -machine pcspk-audiodev=snd
#include "libbp.h"

static int tempo = 120;                 // четвертей в минуту

// частоты октавы 4 (C4..B4), Гц * 100 — без плавающей точки
static const u32 base4[12] = {
    26163, 27718, 29366, 31113, 32963, 34923, 36999, 39200, 41530, 44000, 46616, 49388,
};

static int note_index(char n) {
    switch (n) {
    case 'C': return 0; case 'D': return 2; case 'E': return 4; case 'F': return 5;
    case 'G': return 7; case 'A': return 9; case 'B': return 11;
    }
    return -1;
}

// сыграть одну ноту; 0 — ок, -1 — непонятная запись
static int play_token(const char* t) {
    if (t[0] == 'T' && t[1] == '=') {
        int v = atoi(t + 2);
        if (v >= 20 && v <= 400)
            tempo = v;
        return 0;
    }
    char n = t[0];
    if (n >= 'a' && n <= 'z')
        n = (char)(n - 32);
    int i = 1, idx = -1;
    u32 freq = 0;
    if (n != 'R') {
        idx = note_index(n);
        if (idx < 0)
            return -1;
        if (t[i] == '#') { idx++; i++; }
        else if (t[i] == 'b') { idx--; i++; }
        int oct = 4;
        if (t[i] >= '0' && t[i] <= '8')
            oct = t[i++] - '0';
        while (idx < 0) { idx += 12; oct--; }
        while (idx > 11) { idx -= 12; oct++; }
        u32 f = base4[idx];
        for (int o = oct; o > 4; o--) f *= 2;
        for (int o = oct; o < 4; o++) f /= 2;
        freq = (f + 50) / 100;
    }
    int div = 4, dotted = 0;
    if (t[i] == '/') {
        div = atoi(t + i + 1);
        while (t[i] && t[i] != '.')
            i++;
        dotted = t[i] == '.';
    }
    if (div <= 0)
        div = 4;
    u32 ms = (u32)(60000 * 4 / tempo / div);    // целая = 4 четверти
    if (dotted)
        ms = ms * 3 / 2;
    if (freq)
        beep(freq, ms * 9 / 10);        // небольшой зазор между нотами
    sleep_ms(ms);
    return 0;
}

static void play_line(char* s) {
    while (*s) {
        while (*s == ' ' || *s == '\t')
            s++;
        if (!*s || *s == '#')
            return;
        char* tok = s;
        while (*s && *s != ' ' && *s != '\t')
            s++;
        if (*s)
            *s++ = 0;
        if (play_token(tok) != 0)
            printf("play: skip '%s'\n", tok);
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        char scale[] = "T=160 C4/8 D4/8 E4/8 F4/8 G4/8 A4/8 B4/8 C5/4";
        print("play: C major scale\n");
        play_line(scale);
        return 0;
    }
    stat_t st;
    if (argc == 2 && stat(argv[1], &st) == 0 && !st.is_dir) {
        int fd = open(argv[1], O_RDONLY);
        reader r;
        reader_init(&r, fd);
        char line[256];
        printf("play: %s\n", argv[1]);
        while (reader_line(&r, line, sizeof(line)) >= 0)
            play_line(line);
        close(fd);
        return 0;
    }
    for (int i = 1; i < argc; i++)
        play_line(argv[i]);
    return 0;
}
