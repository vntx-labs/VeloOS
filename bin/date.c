#include <stdio.h>
#include <string.h>
#include <velo/syscall.h>

int main(int argc, char **argv) {
    int utc = 0, rfc = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-u") || !strcmp(argv[i], "--utc")) utc = 1;
        else if (!strcmp(argv[i], "-R") || !strcmp(argv[i], "--rfc-2822")) rfc = 1;
        else {
            printf("date: unrecognized option: %s\n", argv[i]);
            return 2;
        }
    }

    VeloDateTime now;
    int result = utc ? velo_get_datetime_utc(&now) : velo_get_datetime(&now);
    if (result != 0) {
        printf("date: hardware clock could not be read\n");
        return 1;
    }

    static const char *weekdays[] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
    };
    static const char *months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };

    if (rfc) {
        int offset = now.utc_offset_minutes;
        char sign = offset < 0 ? '-' : '+';
        if (offset < 0) offset = -offset;
        printf("%s, %02u %s %04u %02u:%02u:%02u %c%02d%02d\n",
               weekdays[now.weekday % 7], now.day,
               months[(now.month - 1) % 12], now.year,
               now.hour, now.minute, now.second,
               sign, offset / 60, offset % 60);
    } else {
        printf("%s %s %02u %02u:%02u:%02u %s %04u\n",
               weekdays[now.weekday % 7],
               months[(now.month - 1) % 12], now.day,
               now.hour, now.minute, now.second,
               velo_datetime_timezone(&now), now.year);
    }
    return 0;
}
