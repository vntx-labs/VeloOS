#ifndef VELO_RTC_H
#define VELO_RTC_H

#include <velo/datetime.h>

int rtc_get_datetime(VeloDateTime *out, uint32_t timezone_idx,
                     uint32_t dst_auto, int utc);

#endif
