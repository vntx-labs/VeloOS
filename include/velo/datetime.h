#ifndef VELO_DATETIME_H
#define VELO_DATETIME_H

#include <stdint.h>

typedef struct {
    uint32_t year;
    uint32_t month;
    uint32_t day;
    uint32_t hour;
    uint32_t minute;
    uint32_t second;
    uint32_t weekday;
    uint32_t timezone_idx;
    int32_t utc_offset_minutes;
    uint32_t dst_active;
    uint32_t is_utc;
} VeloDateTime;

static inline const char *velo_datetime_timezone(const VeloDateTime *time) {
    if (!time || time->is_utc) return "UTC";
    switch (time->timezone_idx) {
        case 0: return time->dst_active ? "CEST" : "CET";
        case 1: return time->dst_active ? "IST" : "GMT";
        case 2: return time->dst_active ? "EDT" : "EST";
        case 3: return "JST";
        default: return "UTC";
    }
}

#endif
