#ifndef BPOS_RTC_H
#define BPOS_RTC_H

#include "types.h"

struct rtc_date {
    u32 year, month, day;               // 1970.., 1..12, 1..31
    u32 hour, min, sec;
};

void rtc_init(void);                    // прочитать CMOS, запомнить время загрузки
u32  time_now(void);                    // секунды Unix (по RTC при загрузке + тики PIT)
u32  time_boot(void);
u32  epoch_from_date(const struct rtc_date* d);
void date_from_epoch(u32 t, struct rtc_date* d);
int  format_time(u32 t, char* buf);     // "YYYY-MM-DD HH:MM:SS", возвращает длину (19)

#endif
