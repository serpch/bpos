#ifndef BPOS_KEYS_H
#define BPOS_KEYS_H

// Коды клавиш BpOS (байт в событии EV_KEY и в потоке ввода программ).
// 1..26 — Ctrl+буква, 8 — Backspace, 9 — Tab, 10 — Enter, 27 — Esc,
// 32..126 — печатные ASCII, 0x80+ — служебные клавиши.
// Копия kernel/keys.h для программ (держать одинаковыми).

#define KEY_CTRL(c)  ((c) & 0x1F)       // KEY_CTRL('C') == 3
#define KEY_BACKSPACE 8
#define KEY_TAB       9
#define KEY_ENTER     10
#define KEY_ESC       27

#define KEY_UP    0x80
#define KEY_DOWN  0x81
#define KEY_LEFT  0x82
#define KEY_RIGHT 0x83
#define KEY_HOME  0x84
#define KEY_END   0x85
#define KEY_DEL   0x86
#define KEY_REDRAW 0x8F                 // терминал: фоновый вывод испортил строку — перерисовать

#endif
