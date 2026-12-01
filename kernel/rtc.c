// ============================================
// BpOS — часы реального времени (CMOS RTC, порты 0x70/0x71)
// Дата читается один раз при загрузке: ждём, пока RTC не обновляет
// регистры (UIP, регистр 0x0A бит 7), читаем дважды до совпадения,
// учитываем BCD/двоичный формат и 12/24 часа (регистр 0x0B).
// Дальше время считается тиками PIT: time_now() = загрузка + тики/100.
// QEMU отдаёт RTC в UTC (если не задан -rtc base=localtime).
// ============================================

#include "rtc.h"
#include "io.h"
#include "pit.h"

static u32 boot_epoch = 0;
static u32 boot_ticks = 0;

static u8 cmos(u8 reg) {
    outb(0x70, reg);
    return inb(0x71);
}

static u32 bcd(u8 v) {
    return (u32)(v & 0x0F) + (u32)(v >> 4) * 10;
}

static void read_raw(u8 r[6]) {
    for (int i = 0; i < 100000 && (cmos(0x0A) & 0x80); i++) {}
    r[0] = cmos(0x00);                  // секунды
    r[1] = cmos(0x02);                  // минуты
    r[2] = cmos(0x04);                  // часы
    r[3] = cmos(0x07);                  // день
    r[4] = cmos(0x08);                  // месяц
    r[5] = cmos(0x09);                  // год (две цифры)
}

void rtc_init(void) {
    u8 a[6], b[6];
    read_raw(a);
    for (int tries = 0; tries < 10; tries++) {
        read_raw(b);
        int same = 1;
        for (int i = 0; i < 6; i++)
            if (a[i] != b[i])
                same = 0;
        if (same)
            break;
        for (int i = 0; i < 6; i++)
            a[i] = b[i];
    }
    u8 regb = cmos(0x0B);
    int binary = regb & 0x04, h24 = regb & 0x02;
    u8 pm = a[2] & 0x80;
    a[2] &= 0x7F;
    struct rtc_date d;
    d.sec   = binary ? a[0] : bcd(a[0]);
    d.min   = binary ? a[1] : bcd(a[1]);
    d.hour  = binary ? a[2] : bcd(a[2]);
    d.day   = binary ? a[3] : bcd(a[3]);
    d.month = binary ? a[4] : bcd(a[4]);
    d.year  = (binary ? a[5] : bcd(a[5])) + 2000;
    if (!h24 && pm)
        d.hour = (d.hour % 12) + 12;
    else if (!h24 && d.hour == 12)
        d.hour = 0;
    boot_epoch = epoch_from_date(&d);
    boot_ticks = pit_ticks();
}

u32 time_now(void) {
    return boot_epoch + (pit_ticks() - boot_ticks) / PIT_FREQ;
}

u32 time_boot(void) {
    return boot_epoch;
}

// дни от 1970-01-01 (алгоритм «days from civil», только целые числа)
u32 epoch_from_date(const struct rtc_date* d) {
    int y = (int)d->year, m = (int)d->month;
    y -= m <= 2;
    int era = y / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + (int)d->day - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int days = era * 146097 + doe - 719468;
    return (u32)days * 86400u + d->hour * 3600u + d->min * 60u + d->sec;
}

void date_from_epoch(u32 t, struct rtc_date* d) {
    u32 days = t / 86400, rem = t % 86400;
    d->hour = rem / 3600;
    d->min = rem / 60 % 60;
    d->sec = rem % 60;
    int z = (int)days + 719468;
    int era = z / 146097;
    int doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y = yoe + era * 400;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    d->day = (u32)(doy - (153 * mp + 2) / 5 + 1);
    d->month = (u32)(mp < 10 ? mp + 3 : mp - 9);
    d->year = (u32)(y + (d->month <= 2));
}

static void two(char* p, u32 v) {
    p[0] = (char)('0' + v / 10 % 10);
    p[1] = (char)('0' + v % 10);
}

int format_time(u32 t, char* buf) {
    struct rtc_date d;
    date_from_epoch(t, &d);
    two(buf, d.year / 100);
    two(buf + 2, d.year % 100);
    buf[4] = '-';
    two(buf + 5, d.month);
    buf[7] = '-';
    two(buf + 8, d.day);
    buf[10] = ' ';
    two(buf + 11, d.hour);
    buf[13] = ':';
    two(buf + 14, d.min);
    buf[16] = ':';
    two(buf + 17, d.sec);
    buf[19] = 0;
    return 19;
}
