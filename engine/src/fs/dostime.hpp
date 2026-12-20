#pragma once
#include <cstdint>
namespace arsh {
// DOS/FAT date+time (local time, treated as UTC) to Unix seconds. 0 = unknown.
inline int64_t dos_time(uint16_t date, uint16_t time) {
    if (date == 0) return 0;
    int y = 1980 + (date >> 9), m = (date >> 5) & 15, d = date & 31;
    int hh = time >> 11, mm = (time >> 5) & 63, ss = (time & 31) * 2;
    if (m < 1 || m > 12 || d < 1) return 0;
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = unsigned(y - era * 400);
    unsigned doy = (153 * unsigned(m + (m > 2 ? -3 : 9)) + 2) / 5 + unsigned(d) - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = int64_t(era) * 146097 + int64_t(doe) - 719468;
    return days * 86400 + hh * 3600 + mm * 60 + ss;
}
} // namespace arsh
