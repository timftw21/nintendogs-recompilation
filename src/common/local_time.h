#pragma once
// The host's local time, which a DS's clock holds (the player sets it to the time where they are): play's RTC (system/arm7.cpp) and the overlay's clock page read it.

#include <chrono>
#include <ctime>

#include "common/bytes.h"

namespace ndogs {

// Seconds since 2000-01-01 00:00:00 of the host's local time now.
inline s64 host_local_seconds_since_2000() {
    const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &t);
    const std::time_t as_utc = _mkgmtime(&local);
#else
    localtime_r(&t, &local);
    const std::time_t as_utc = timegm(&local);
#endif
    return static_cast<s64>(as_utc) - 946684800ll;
}

// The DS stores a two-digit BCD year. There are 25 leap days from 2000 through 2099.
inline bool valid_clock_offset(s64 offset) {
    const s64 host = host_local_seconds_since_2000();
    return offset >= -host && offset < 36525ll * 86400 - host;
}

// A time in seconds since 2000-01-01 as its civil date and time (the proleptic Gregorian calendar; no zone).
struct CivilTime {
    int year, month, day, hour, minute, second, weekday;   // weekday 0 Sunday
};
inline CivilTime civil_from_seconds_since_2000(s64 seconds) {
    s64 days = seconds / 86400, rest = seconds % 86400;
    if (rest < 0) rest += 86400, --days;
    // days since 1970-01-01, then Howard Hinnant's civil_from_days
    const s64 z = days + 10957 + 719468;
    const s64 era = (z >= 0 ? z : z - 146096) / 146097;
    const s64 doe = z - era * 146097;
    const s64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const s64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const s64 mp = (5 * doy + 2) / 153;
    const s64 d = doy - (153 * mp + 2) / 5 + 1;
    const s64 m = mp < 10 ? mp + 3 : mp - 9;
    const s64 y = yoe + era * 400 + (m <= 2 ? 1 : 0);
    const s64 wd = ((days + 10957) % 7 + 7 + 4) % 7;   // 1970-01-01 was a Thursday
    return {static_cast<int>(y), static_cast<int>(m), static_cast<int>(d), static_cast<int>(rest / 3600), static_cast<int>(rest / 60 % 60), static_cast<int>(rest % 60), static_cast<int>(wd)};
}

}  // namespace ndogs
