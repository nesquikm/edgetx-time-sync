#include "late_retry.h"
#include "portal_networks.h"

namespace tsync {

namespace {
constexpr size_t kBody = kLateRetryBlobLen - 4;
}  // namespace

void serializeLateRetry(const LateRetry& r, uint8_t (&out)[kLateRetryBlobLen]) {
  out[0] = 'T';
  out[1] = 'R';
  out[2] = kLateRetryBlobVersion;
  out[3] = r.on ? 1 : 0;
  out[4] = r.minutes;
  out[5] = r.capS;
  const uint32_t crc = crc32(out, kBody);
  for (size_t k = 0; k < 4; ++k) out[kBody + k] = static_cast<uint8_t>(crc >> (8 * k));
}

bool deserializeLateRetry(const uint8_t* in, size_t len, LateRetry& r) {
  if (in == nullptr || len != kLateRetryBlobLen || in[0] != 'T' || in[1] != 'R') return false;
  uint32_t stored = 0;
  for (size_t k = 0; k < 4; ++k) stored |= static_cast<uint32_t>(in[kBody + k]) << (8 * k);
  if (crc32(in, kBody) != stored || in[2] != kLateRetryBlobVersion || in[3] > 1) return false;
  const LateRetry v(in[3] == 1, in[4], in[5]);
  if (!v.valid()) return false;
  r = v;
  return true;
}

}  // namespace tsync
