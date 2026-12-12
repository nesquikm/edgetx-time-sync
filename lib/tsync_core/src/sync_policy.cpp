#include "sync_policy.h"

namespace tsync {

bool inRadioSkipMinute(const UtcTime& t) {
  return (t.hour == 0 && t.minute == 0) || (t.hour == 23 && t.minute == 59);
}

bool yearIsReportable(int32_t year) { return year >= kMinValidYear && year <= kMaxValidYear; }

FixStatus decideStatus(bool clockSynced, const UtcTime& t) {
  if (!clockSynced) return FixStatus::Void;
  if (!yearIsReportable(t.year)) return FixStatus::Void;
  if (inRadioSkipMinute(t)) return FixStatus::Void;
  return FixStatus::Active;
}

}  // namespace tsync
