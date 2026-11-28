#include "rtc.h"

typedef struct {
    unsigned char second;
    unsigned char minute;
    unsigned char hour;
    unsigned char day;
    unsigned char month;
    unsigned char year;
    unsigned char century;
    unsigned char status_b;
} RtcSnapshot;

static inline void rtc_outb(unsigned short port, unsigned char value) {
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline unsigned char rtc_inb(unsigned short port) {
    unsigned char value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static unsigned char rtc_read_register(unsigned char reg) {
    unsigned long flags;
    __asm__ volatile("pushfq; popq %0; cli"
                     : "=r"(flags) : : "memory", "cc");
    rtc_outb(0x70, reg);
    unsigned char value = rtc_inb(0x71);
    __asm__ volatile("pushq %0; popfq" : : "r"(flags) : "memory", "cc");
    return value;
}

static int rtc_wait_update(void) {
    for (unsigned int attempt = 0; attempt < 100000; attempt++) {
        if (!(rtc_read_register(0x0A) & 0x80)) return 1;
        __asm__ volatile("pause");
    }
    return 0;
}

static int rtc_read_snapshot(RtcSnapshot *out) {
    if (!out || !rtc_wait_update()) return 0;
    out->second = rtc_read_register(0x00);
    out->minute = rtc_read_register(0x02);
    out->hour = rtc_read_register(0x04);
    out->day = rtc_read_register(0x07);
    out->month = rtc_read_register(0x08);
    out->year = rtc_read_register(0x09);
    out->century = rtc_read_register(0x32);
    out->status_b = rtc_read_register(0x0B);
    return rtc_wait_update();
}

static int rtc_same_snapshot(const RtcSnapshot *a, const RtcSnapshot *b) {
    return a->second == b->second && a->minute == b->minute &&
           a->hour == b->hour && a->day == b->day &&
           a->month == b->month && a->year == b->year &&
           a->century == b->century && a->status_b == b->status_b;
}

static unsigned int rtc_decode(unsigned char value, int binary) {
    if (binary) return value;
    return (unsigned int)(value & 0x0F) +
           (unsigned int)((value >> 4) & 0x0F) * 10;
}

static int is_leap_year(int year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static int days_in_month(int year, int month) {
    static const unsigned char lengths[] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (month == 2 && is_leap_year(year)) return 29;
    return month >= 1 && month <= 12 ? lengths[month - 1] : 0;
}

static int64_t days_from_epoch(int year, int month, int day) {
    int64_t days = 0;
    for (int y = 1970; y < year; y++) days += is_leap_year(y) ? 366 : 365;
    for (int m = 1; m < month; m++) days += days_in_month(year, m);
    return days + day - 1;
}

static unsigned int weekday_for_date(int year, int month, int day) {
    int64_t days = days_from_epoch(year, month, day);
    int weekday = (int)((days + 4) % 7);
    return (unsigned int)(weekday < 0 ? weekday + 7 : weekday);
}

static void date_from_epoch_days(int64_t days, VeloDateTime *out) {
    int year = 1970;
    while (days < 0) {
        year--;
        days += is_leap_year(year) ? 366 : 365;
    }
    while (days >= (is_leap_year(year) ? 366 : 365)) {
        days -= is_leap_year(year) ? 366 : 365;
        year++;
    }

    int month = 1;
    while (days >= days_in_month(year, month)) {
        days -= days_in_month(year, month);
        month++;
    }
    out->year = (uint32_t)year;
    out->month = (uint32_t)month;
    out->day = (uint32_t)days + 1;
}

static int last_sunday(int year, int month) {
    int last_day = days_in_month(year, month);
    return last_day - (int)weekday_for_date(year, month, last_day);
}

static int second_sunday_march(int year) {
    int first_sunday = 1 + (7 - (int)weekday_for_date(year, 3, 1)) % 7;
    return first_sunday + 7;
}

static int first_sunday_november(int year) {
    return 1 + (7 - (int)weekday_for_date(year, 11, 1)) % 7;
}

static int is_dst_utc(int year, int month, int day, int hour,
                      uint32_t timezone_idx) {
    if (timezone_idx == 0 || timezone_idx == 1) {
        int starts = last_sunday(year, 3);
        int ends = last_sunday(year, 10);
        return (month > 3 && month < 10) ||
               (month == 3 && (day > starts || (day == starts && hour >= 1))) ||
               (month == 10 && (day < ends || (day == ends && hour < 1)));
    }
    if (timezone_idx == 2) {
        int starts = second_sunday_march(year);
        int ends = first_sunday_november(year);
        return (month > 3 && month < 11) ||
               (month == 3 && (day > starts || (day == starts && hour >= 7))) ||
               (month == 11 && (day < ends || (day == ends && hour < 6)));
    }
    return 0;
}

int rtc_get_datetime(VeloDateTime *out, uint32_t timezone_idx,
                     uint32_t dst_auto, int utc) {
    if (!out) return 0;

    RtcSnapshot first, second;
    int stable = 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        if (!rtc_read_snapshot(&first) || !rtc_read_snapshot(&second)) return 0;
        if (rtc_same_snapshot(&first, &second)) {
            stable = 1;
            break;
        }
    }
    if (!stable) return 0;

    int binary = (first.status_b & 0x04) != 0;
    int hour_12 = (first.status_b & 0x02) == 0;
    unsigned int second_value = rtc_decode(first.second, binary);
    unsigned int minute_value = rtc_decode(first.minute, binary);
    unsigned int hour_raw = rtc_decode(first.hour & 0x7F, binary);
    unsigned int day = rtc_decode(first.day, binary);
    unsigned int month = rtc_decode(first.month, binary);
    unsigned int year_short = rtc_decode(first.year, binary);
    unsigned int century = rtc_decode(first.century, binary);
    if (hour_12) {
        int is_pm = (first.hour & 0x80) != 0;
        hour_raw = (hour_raw % 12) + (is_pm ? 12 : 0);
    }

    unsigned int year = (century >= 19 && century <= 99)
        ? century * 100 + year_short
        : (year_short >= 70 ? 1900 + year_short : 2000 + year_short);
    if (year < 1970 || month < 1 || month > 12 ||
        day < 1 || day > (unsigned int)days_in_month((int)year, (int)month) ||
        hour_raw > 23 || minute_value > 59 || second_value > 60)
        return 0;

    uint32_t tz = timezone_idx <= 3 ? timezone_idx : 0;
    /* Treat the hardware clock as UTC; setup supplies the local timezone. */
    int dst = !utc && dst_auto && tz < 3 &&
        is_dst_utc((int)year, (int)month, (int)day, (int)hour_raw, tz);
    int offset = 0;
    if (!utc) {
        static const int standard_offsets[] = { 60, 0, -300, 540 };
        offset = standard_offsets[tz] + (dst ? 60 : 0);
    }

    int64_t day_number = days_from_epoch((int)year, (int)month, (int)day);
    int total_minutes = (int)hour_raw * 60 + (int)minute_value + offset;
    if (total_minutes < 0) {
        day_number--;
        total_minutes += 24 * 60;
    } else if (total_minutes >= 24 * 60) {
        day_number++;
        total_minutes -= 24 * 60;
    }

    date_from_epoch_days(day_number, out);
    out->hour = (uint32_t)(total_minutes / 60);
    out->minute = (uint32_t)(total_minutes % 60);
    out->second = second_value;
    out->weekday = weekday_for_date((int)out->year, (int)out->month,
                                    (int)out->day);
    out->timezone_idx = tz;
    out->utc_offset_minutes = offset;
    out->dst_active = dst != 0;
    out->is_utc = utc != 0;
    return 1;
}
