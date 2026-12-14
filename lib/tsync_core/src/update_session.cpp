#include "update_session.h"

#include <string.h>

namespace tsync {
namespace update {

// The head is checked before the first sector is written: it must be in
// the RAM sector by then, and the chunk that completes it can't also fill
// the sector.
static_assert(image::kHeadLen + kChunk < kSector, "the head check comes before the first flash write");
static_assert(image::kHashLen < kChunk, "the appended digest spans at most two chunks");

Session::Session(Flash* flash, const char* board, const char* variant)
    : flash_(flash),
      board_(board),
      variant_(variant),
      state_(State::Idle),
      size_(0),
      chunks_(0),
      next_(0),
      received_(0),
      lastMs_(0),
      flushed_(false),
      headChecked_(false),
      imageError_(image::Check::Ok),
      fill_(0) {
  memset(sha_, 0, sizeof sha_);
  memset(tail_, 0, sizeof tail_);
  memset(sector_, 0, sizeof sector_);
}

uint32_t Session::capacity() const {
  const uint32_t cap = flash_ != nullptr ? flash_->capacity() : 0;
  const uint32_t most = static_cast<uint32_t>(kMaxChunks * kChunk);  // seq has at most 4 digits
  return cap < most ? cap : most;
}

bool Session::sectorChunk(uint32_t seq, uint32_t size) {
  const uint32_t count = chunkCount(size);
  if (count == 0 || seq >= count) return false;
  if (seq == count - 1) return true;
  return (kChunk * (static_cast<uint64_t>(seq) + 1)) / kSector > (kChunk * static_cast<uint64_t>(seq)) / kSector;
}

void Session::end_(bool callAbort) {
  state_ = State::Idle;
  size_ = 0;
  chunks_ = 0;
  next_ = 0;
  received_ = 0;
  headChecked_ = false;
  fill_ = 0;
  hash_.reset();
  memset(sha_, 0, sizeof sha_);
  memset(tail_, 0, sizeof tail_);
  if (callAbort && flash_ != nullptr) flash_->abort();
}

void Session::abort() {
  if (active()) end_(true);
}

void Session::tick(uint32_t now) {
  if (active() && now - lastMs_ >= kIdleMs) end_(true);
}

Result Session::begin(uint32_t size, const uint8_t* sha, uint32_t now) {
  flushed_ = false;
  abort();  // a new UBEGIN discards whatever ran
  imageError_ = image::Check::Ok;
  const uint32_t cap = capacity();
  if (cap == 0) return Result::NoOta;
  if (size < image::kMinImage || size > cap || chunkCount(size) > kMaxChunks || sha == nullptr) return Result::Size;
  if (!flash_->begin(size)) {
    flash_->abort();
    return Result::FlashFail;
  }
  state_ = State::Receiving;
  size_ = size;
  chunks_ = chunkCount(size);
  next_ = 0;
  received_ = 0;
  headChecked_ = false;
  fill_ = 0;
  hash_.reset();
  memcpy(sha_, sha, sizeof sha_);
  memset(tail_, 0, sizeof tail_);
  lastMs_ = now;
  return Result::Ok;
}

bool Session::flush() {
  flushed_ = true;
  const bool ok = flash_->write(sector_, fill_);
  fill_ = 0;
  return ok;
}

Result Session::data(uint32_t seq, const uint8_t* bytes, size_t n, uint32_t now) {
  flushed_ = false;
  if (!active()) return Result::NoSession;
  // Only a well-formed chunk keeps the session alive (docs/lua-link.md
  // §7.2): ER ARGS doesn't (until 0.2.0 it did).
  if (seq >= chunks_) return Result::Args;
  if (seq < next_) {  // a repeat: already taken
    lastMs_ = now;
    return Result::Ok;
  }
  if (seq > next_) {
    lastMs_ = now;
    return Result::Gap;
  }
  const bool last = seq == chunks_ - 1;
  const size_t want = last ? size_ - kChunk * seq : kChunk;
  if (n != want || bytes == nullptr) return Result::Args;
  lastMs_ = now;
  // The SHA covers every byte but the appended digest (the last kHashLen).
  const uint32_t hashEnd = size_ - static_cast<uint32_t>(image::kHashLen);
  size_t done = 0;
  while (done < n) {
    size_t k = kSector - fill_;
    if (k > n - done) k = n - done;
    const uint8_t* p = bytes + done;
    memcpy(sector_ + fill_, p, k);
    fill_ += k;
    for (size_t i = 0; i < k; ++i) {
      const uint32_t at = received_ + static_cast<uint32_t>(i);
      if (at >= hashEnd) tail_[at - hashEnd] = p[i];
    }
    if (received_ < hashEnd) hash_.update(p, received_ + k <= hashEnd ? k : hashEnd - received_);
    received_ += static_cast<uint32_t>(k);
    done += k;
    if (!headChecked_ && received_ >= image::kHeadLen) {
      // Still in the first RAM sector: nothing is written yet.
      headChecked_ = true;
      imageError_ = image::checkHead(sector_, image::kHeadLen, board_, variant_, nullptr);
      if (imageError_ != image::Check::Ok) {
        end_(true);
        return Result::Image;
      }
    }
    if (fill_ == kSector || (last && done == n)) {
      if (!flush()) {
        end_(true);
        return Result::FlashFail;
      }
    }
  }
  next_ = seq + 1;
  return Result::Ok;
}

Result Session::end(uint32_t now) {
  flushed_ = false;
  if (!active()) return Result::NoSession;
  lastMs_ = now;
  if (state_ == State::Ready) return Result::Ok;
  if (next_ < chunks_) return Result::Gap;
  uint8_t got[Sha256::kDigestLen];
  hash_.finish(got);
  const bool match = memcmp(got, sha_, sizeof got) == 0 && memcmp(tail_, sha_, sizeof tail_) == 0;
  if (!match) {
    end_(true);
    return Result::Hash;
  }
  if (!flash_->finish()) {
    end_(true);
    return Result::Verify;
  }
  state_ = State::Ready;
  return Result::Ok;
}

Result Session::apply(uint32_t now) {
  flushed_ = false;
  if (!active()) return Result::NoSession;
  lastMs_ = now;
  if (state_ != State::Ready) return Result::NotReady;
  if (!flash_->activate()) {
    end_(true);
    return Result::Store;
  }
  end_(false);
  return Result::Ok;
}

}  // namespace update
}  // namespace tsync
