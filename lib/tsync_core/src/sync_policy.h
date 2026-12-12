// When is it safe to tell the radio "this time is valid"?
//
// EdgeTX v2.12.x rtcAdjust() (radio/src/rtc.cpp) behaviour this mirrors:
//  * NMEA carries a two-digit year; EdgeTX adds 2000. A clock that never
//    synced (1970) would therefore set the radio to 2070. We only claim a
//    valid time after an NTP sync and for years the format can represent.
//  * rtcAdjust() ignores times in the minutes 00:00 and 23:59 (UTC), but it
//    still uses up its once-per-60-s check window. We mark those minutes as
//    invalid so the radio's next check happens as soon as possible.
#pragma once

#include <stdint.h>

#include "civil_time.h"

namespace tsync {

// Earliest year we will ever report as valid. Anything earlier means the
// ESP32 clock is not really set (default epoch is 1970).
constexpr int32_t kMinValidYear = 2024;
// Last year a two-digit NMEA year (+2000 in EdgeTX) can represent.
constexpr int32_t kMaxValidYear = 2099;

enum class FixStatus : uint8_t { Void, Active };

// True for the UTC minutes EdgeTX rtcAdjust() refuses (00:00 and 23:59).
bool inRadioSkipMinute(const UtcTime& t);

// True if the year is within [kMinValidYear, kMaxValidYear].
bool yearIsReportable(int32_t year);

// Active only if the clock has synced via NTP, the year is reportable and the
// time is outside the radio's skip minutes. Otherwise Void.
FixStatus decideStatus(bool clockSynced, const UtcTime& t);

}  // namespace tsync
