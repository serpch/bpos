#ifndef BPOS_UTIL_H
#define BPOS_UTIL_H

// минимальные строковые функции (libc нет)

static inline int str_eq(const char* a, const char* b) {
    while (*a && *b) {
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static inline int str_starts(const char* s, const char* prefix) {
    while (*prefix) {
        if (*s++ != *prefix++)
            return 0;
    }
    return 1;
}

static inline unsigned str_len(const char* s) {
    unsigned n = 0;
    while (s[n])
        n++;
    return n;
}

#endif
