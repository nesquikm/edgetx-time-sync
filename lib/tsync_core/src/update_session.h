// A firmware update over the Lua link (docs/lua-link.md §7), as a pure state
// machine: chunks in order, the head check before any flash write, 4 KB
// sectors collected in RAM and written one at a time, the SHA-256 of the
// received bytes against the announced hash, then the platform's own image
// check, and only then the switch of the boot slot. The platform (esp_ota_*)
// is behind Flash, so all of it runs in native tests.
//
// Whatever happens (a cancel, a timeout, a bad chunk, a failed write, power
// loss at any point), Flash::activate() is called only from apply(), and
// apply() only from the Ready state, which only end() reaches after every
// check passed.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "image_check.h"
#include "sha256.h"

namespace tsync {
namespace update {

constexpr size_t kChunk = 156;     // bytes per UDATA (208 base64 characters)
constexpr size_t kSector = 4096;   // flash sector: written as a whole
constexpr uint32_t kIdleMs = 15000;  // a session without an update request this long ends
constexpr size_t kMaxChunks = 9999;  // seq has at most 4 digits

// The inactive OTA slot. Sequential: begin(), write() in order, finish().
class Flash {
 public:
  virtual ~Flash() = default;
  // The largest image the slot holds, bytes; 0 = no OTA slot (no updates).
  virtual uint32_t capacity() = 0;
  // Opens the slot for an image of size bytes (esp_ota_begin, sequential
  // mode: nothing erased yet). False: it couldn't.
  virtual bool begin(uint32_t size) = 0;
  // The next n (1..kSector) bytes: erases what they need and programs them
  // (esp_ota_write). False: the write failed.
  virtual bool write(const uint8_t* data, size_t n) = 0;
  // All written: the platform's own check of the whole slot (esp_ota_end).
  virtual bool finish() = 0;
  // Makes the checked slot the boot slot (esp_ota_set_boot_partition).
  virtual bool activate() = 0;
  // Drops an open slot (esp_ota_abort); never makes it bootable. Safe to
  // call when nothing is open.
  virtual void abort() = 0;
};

enum class State : uint8_t { Idle, Receiving, Ready };

enum class Result : uint8_t {
  Ok,
  NoOta,      // no OTA slot (Flash::capacity() == 0)
  Size,       // size < image::kMinImage or > capacity
  NoSession,  // no session (or it ended)
  Gap,        // a chunk beyond next(): send again from next()
  Args,       // bad chunk: seq >= chunks(), or the wrong length
  Image,      // the head check failed: imageError() says why; session ended
  FlashFail,  // Flash::begin/write failed; session ended
  Hash,       // the received bytes don't match the announced hash; session ended
  Verify,     // Flash::finish failed; session ended
  NotReady,   // apply() before end() succeeded
  Store,      // Flash::activate failed; session ended
};

class Session {
 public:
  // board, variant: the running firmware's (checked against the image's
  // descriptor). flash may be nullptr: no updates.
  Session(Flash* flash, const char* board, const char* variant);

  // Starts a session (discarding any running one): size bytes, sha = the
  // announced hash (32 bytes).
  Result begin(uint32_t size, const uint8_t* sha, uint32_t now);
  // Chunk seq, n bytes. Ok: taken, or a repeat (seq < next()); next() then
  // says what comes next. flushed() says whether this call wrote flash.
  Result data(uint32_t seq, const uint8_t* bytes, size_t n, uint32_t now);
  // Every chunk in: hash check, then Flash::finish(). Ok again once Ready.
  Result end(uint32_t now);
  // Ready only: Flash::activate(). Ok: restart now. The session is over
  // either way.
  Result apply(uint32_t now);
  // Ends any session; the slot is never activated.
  void abort();
  // Ends a session idle for kIdleMs (no begin/data/end/apply).
  void tick(uint32_t now);

  State state() const { return state_; }
  bool active() const { return state_ != State::Idle; }
  uint32_t next() const { return next_; }
  uint32_t chunks() const { return chunks_; }
  // The largest image begin() takes: Flash::capacity(), but at most
  // kMaxChunks chunks (UINFO max, ER SIZE's detail).
  uint32_t capacity() const;
  bool flushed() const { return flushed_; }
  image::Check imageError() const { return imageError_; }
  // Whether chunk seq of an image of size bytes is a sector chunk: the
  // ESP32 writes flash while handling it (the sender sends nothing after it
  // before its reply). The last chunk always is.
  static bool sectorChunk(uint32_t seq, uint32_t size);
  static uint32_t chunkCount(uint32_t size) { return static_cast<uint32_t>((size + kChunk - 1) / kChunk); }

 private:
  void end_(bool callAbort);
  bool flush();

  Flash* flash_;
  const char* board_;
  const char* variant_;
  State state_;
  uint32_t size_;
  uint32_t chunks_;
  uint32_t next_;
  uint32_t received_;  // bytes taken so far (= next_ * kChunk, except at the end)
  uint32_t lastMs_;
  bool flushed_;
  bool headChecked_;
  image::Check imageError_;
  uint8_t sha_[Sha256::kDigestLen];
  uint8_t tail_[image::kHashLen];  // the last 32 bytes received (the appended digest)
  Sha256 hash_;
  uint8_t sector_[kSector];
  size_t fill_;
};

}  // namespace update
}  // namespace tsync
