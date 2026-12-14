// The firmware update session (lib/tsync_core/src/update_session.h,
// docs/lua-link.md §7.2): chunks in order, the head check before any flash
// write, 4 KB sectors, the hash, and above all that nothing but a complete,
// checked image is ever activated, whatever goes wrong.
#include <unity.h>

#include <string.h>

#include <memory>
#include <vector>

#include "sha256.h"
#include "update_session.h"

using namespace tsync;
using namespace tsync::update;
using Bytes = std::vector<uint8_t>;

void setUp() {}
void tearDown() {}

// ------------------------------------------------------------------ fakes --

class FakeFlash : public Flash {
 public:
  uint32_t cap = 1310720;
  int begins = 0, finishes = 0, activates = 0, aborts = 0;
  int failBegin = 0;     // begin() fails
  int failWriteAt = 0;   // the Nth write() (1-based) fails; 0 = never
  bool failFinish = false;
  bool failActivate = false;
  bool open = false;
  bool activated = false;
  uint32_t beginSize = 0;
  Bytes data;                     // what was written, in order
  std::vector<size_t> writeSizes;
  uint32_t capacity() override { return cap; }
  bool begin(uint32_t size) override {
    ++begins;
    if (failBegin) return false;
    open = true;
    beginSize = size;
    data.clear();
    writeSizes.clear();
    return true;
  }
  bool write(const uint8_t* d, size_t n) override {
    TEST_ASSERT_TRUE_MESSAGE(open, "write without begin");
    TEST_ASSERT_TRUE(n >= 1 && n <= kSector);
    writeSizes.push_back(n);
    if (failWriteAt != 0 && static_cast<int>(writeSizes.size()) == failWriteAt) return false;
    data.insert(data.end(), d, d + n);
    return true;
  }
  bool finish() override {
    ++finishes;
    TEST_ASSERT_TRUE(open);
    open = false;
    return !failFinish;
  }
  bool activate() override {
    ++activates;
    if (failActivate) return false;
    activated = true;
    return true;
  }
  void abort() override {
    ++aborts;
    open = false;
  }
};

// ------------------------------------------------------------------ image --

static void put32(Bytes& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

static void sha(const uint8_t* d, size_t n, uint8_t out[32]) {
  Sha256 h;
  h.update(d, n);
  h.finish(out);
}

// A synthetic app image of size bytes with the real head layout, the
// descriptor given, and its own SHA-256 appended.
static Bytes makeImage(uint32_t size, const char* desc = "TSYNC-IMAGE 1 XIAO NMEA 1.1.0") {
  Bytes b(size);
  for (uint32_t i = 0; i < size; ++i) b[i] = static_cast<uint8_t>(i * 31 + (i >> 8));
  memset(b.data(), 0, image::kHeadLen);
  b[0] = 0xE9;
  b[1] = 5;
  b[12] = 0x05;
  b[23] = 1;
  put32(b, 24, 0x3C0B0020);
  put32(b, 28, 0x2C3A8);
  put32(b, 32, 0xABCD5432);
  memcpy(&b[image::kDescOffset], desc, strlen(desc));
  sha(b.data(), size - 32, &b[size - 32]);
  return b;
}

static const uint8_t* tailOf(const Bytes& img) { return img.data() + img.size() - 32; }

static size_t chunkLen(const Bytes& img, uint32_t seq) {
  const size_t off = kChunk * seq;
  return img.size() - off < kChunk ? img.size() - off : kChunk;
}

static Result send(Session& s, const Bytes& img, uint32_t seq, uint32_t now = 0) {
  return s.data(seq, img.data() + kChunk * seq, chunkLen(img, seq), now);
}

struct Rig {
  FakeFlash flash;
  Session s;
  Rig() : s(&flash, "XIAO", "NMEA") {}
};

// Every chunk in order; checks flushed() against sectorChunk() on the way.
static void sendAll(Session& s, const Bytes& img) {
  const uint32_t n = Session::chunkCount(static_cast<uint32_t>(img.size()));
  for (uint32_t k = 0; k < n; ++k) {
    TEST_ASSERT_TRUE(send(s, img, k) == Result::Ok);
    TEST_ASSERT_EQUAL_UINT32(k + 1, s.next());
    TEST_ASSERT_EQUAL(Session::sectorChunk(k, static_cast<uint32_t>(img.size())), s.flushed());
  }
}

// ------------------------------------------------------------------ tests --

static void happyPath(uint32_t size) {
  Rig r;
  const Bytes img = makeImage(size);
  TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
  TEST_ASSERT_TRUE(r.s.state() == State::Receiving);
  TEST_ASSERT_TRUE(r.s.active());
  TEST_ASSERT_EQUAL_UINT32((size + 155) / 156, r.s.chunks());
  TEST_ASSERT_EQUAL_UINT32(size, r.flash.beginSize);
  TEST_ASSERT_EQUAL_UINT32(0, r.flash.writeSizes.size());  // nothing at UBEGIN
  sendAll(r.s, img);
  // Whole sectors, then the rest.
  TEST_ASSERT_EQUAL_UINT32((size + kSector - 1) / kSector, r.flash.writeSizes.size());
  for (size_t i = 0; i + 1 < r.flash.writeSizes.size(); ++i) TEST_ASSERT_EQUAL_UINT32(kSector, r.flash.writeSizes[i]);
  TEST_ASSERT_EQUAL_UINT32(size, r.flash.data.size());
  TEST_ASSERT_EQUAL_MEMORY(img.data(), r.flash.data.data(), size);
  TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);
  TEST_ASSERT_TRUE(r.s.state() == State::Ready);
  TEST_ASSERT_EQUAL_INT(1, r.flash.finishes);
  TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);  // again: OK, nothing redone
  TEST_ASSERT_EQUAL_INT(1, r.flash.finishes);
  TEST_ASSERT_EQUAL_INT(0, r.flash.activates);
  TEST_ASSERT_TRUE(r.s.apply(0) == Result::Ok);
  TEST_ASSERT_EQUAL_INT(1, r.flash.activates);
  TEST_ASSERT_TRUE(r.flash.activated);
  TEST_ASSERT_FALSE(r.s.active());
  TEST_ASSERT_EQUAL_INT(0, r.flash.aborts);
  TEST_ASSERT_TRUE(r.s.apply(0) == Result::NoSession);
  TEST_ASSERT_EQUAL_INT(1, r.flash.activates);
}

static void test_happy_paths() {
  const uint32_t sizes[] = {384,   385,    467,    468,    469,    4095,   4096,   4097,   156 * 27, 8192,
                            12288, 159744, 159745, 159743, 200003, 935000, 1310720};
  for (uint32_t s : sizes) happyPath(s);
}

static void test_repeats_and_gaps() {
  Rig r;
  const Bytes img = makeImage(10000);
  TEST_ASSERT_TRUE(r.s.begin(10000, tailOf(img), 0) == Result::Ok);
  TEST_ASSERT_TRUE(send(r.s, img, 1) == Result::Gap);
  TEST_ASSERT_EQUAL_UINT32(0, r.s.next());
  TEST_ASSERT_TRUE(send(r.s, img, 0) == Result::Ok);
  TEST_ASSERT_TRUE(send(r.s, img, 0) == Result::Ok);  // the first repeat possible
  TEST_ASSERT_EQUAL_UINT32(1, r.s.next());
  TEST_ASSERT_TRUE(send(r.s, img, 2) == Result::Gap);
  TEST_ASSERT_TRUE(send(r.s, img, 1) == Result::Ok);
  for (uint32_t k = 2; k < r.s.chunks(); ++k) {
    TEST_ASSERT_TRUE(send(r.s, img, k) == Result::Ok);
    const size_t writes = r.flash.writeSizes.size();
    // Every earlier chunk is now a repeat: OK, next unchanged, no write.
    for (uint32_t j = 0; j <= k; j += (k / 5) + 1) {
      TEST_ASSERT_TRUE(send(r.s, img, j) == Result::Ok);
      TEST_ASSERT_FALSE(r.s.flushed());
      TEST_ASSERT_EQUAL_UINT32(k + 1, r.s.next());
    }
    TEST_ASSERT_TRUE(send(r.s, img, k) == Result::Ok);
    TEST_ASSERT_FALSE(r.s.flushed());
    if (k + 2 < r.s.chunks()) TEST_ASSERT_TRUE(send(r.s, img, k + 2) == Result::Gap);
    TEST_ASSERT_EQUAL_UINT32(writes, r.flash.writeSizes.size());
  }
  TEST_ASSERT_EQUAL_MEMORY(img.data(), r.flash.data.data(), img.size());
  TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);
  // Repeats are still fine in Ready; past the end is not.
  TEST_ASSERT_TRUE(send(r.s, img, 0) == Result::Ok);
  TEST_ASSERT_TRUE(r.s.data(r.s.chunks(), img.data(), 1, 0) == Result::Args);
  TEST_ASSERT_TRUE(r.s.state() == State::Ready);
  TEST_ASSERT_TRUE(r.s.apply(0) == Result::Ok);
}

static void test_bad_chunks() {
  Rig r;
  const Bytes img = makeImage(1000);  // 7 chunks: 6 x 156 + 64
  TEST_ASSERT_TRUE(r.s.begin(1000, tailOf(img), 0) == Result::Ok);
  TEST_ASSERT_EQUAL_UINT32(7, r.s.chunks());
  TEST_ASSERT_TRUE(r.s.data(7, img.data(), 64, 0) == Result::Args);
  TEST_ASSERT_TRUE(r.s.data(0xFFFFFFFF, img.data(), 156, 0) == Result::Args);
  TEST_ASSERT_TRUE(r.s.data(0, img.data(), 155, 0) == Result::Args);
  TEST_ASSERT_TRUE(r.s.data(0, img.data(), 157, 0) == Result::Args);
  TEST_ASSERT_TRUE(r.s.data(0, img.data(), 0, 0) == Result::Args);
  TEST_ASSERT_TRUE(r.s.data(0, nullptr, 156, 0) == Result::Args);
  TEST_ASSERT_TRUE(r.s.active());  // a bad chunk doesn't end the session
  TEST_ASSERT_EQUAL_UINT32(0, r.s.next());
  for (uint32_t k = 0; k < 6; ++k) TEST_ASSERT_TRUE(send(r.s, img, k) == Result::Ok);
  TEST_ASSERT_TRUE(r.s.data(6, img.data() + 936, 63, 0) == Result::Args);
  TEST_ASSERT_TRUE(r.s.data(6, img.data() + 936, 65, 0) == Result::Args);
  TEST_ASSERT_TRUE(r.s.data(6, img.data() + 936, 156, 0) == Result::Args);
  TEST_ASSERT_EQUAL_UINT32(0, r.flash.writeSizes.size());
  TEST_ASSERT_TRUE(send(r.s, img, 6) == Result::Ok);
  TEST_ASSERT_EQUAL_UINT32(1, r.flash.writeSizes.size());
  TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);
}

static void test_no_session() {
  FakeFlash f;
  Session s(&f, "XIAO", "NMEA");
  const Bytes img = makeImage(1000);
  TEST_ASSERT_TRUE(send(s, img, 0) == Result::NoSession);
  TEST_ASSERT_FALSE(s.flushed());
  TEST_ASSERT_TRUE(s.end(0) == Result::NoSession);
  TEST_ASSERT_TRUE(s.apply(0) == Result::NoSession);
  s.abort();
  s.tick(999999);
  TEST_ASSERT_EQUAL_INT(0, f.aborts + f.begins + f.finishes + f.activates);
  TEST_ASSERT_TRUE(s.state() == State::Idle);
}

static void test_begin_errors() {
  const Bytes img = makeImage(1000);
  {
    Session s(nullptr, "XIAO", "NMEA");
    TEST_ASSERT_EQUAL_UINT32(0, s.capacity());
    TEST_ASSERT_TRUE(s.begin(1000, tailOf(img), 0) == Result::NoOta);
    TEST_ASSERT_FALSE(s.active());
    TEST_ASSERT_TRUE(send(s, img, 0) == Result::NoSession);
  }
  {
    Rig r;
    r.flash.cap = 0;
    TEST_ASSERT_TRUE(r.s.begin(1000, tailOf(img), 0) == Result::NoOta);
    TEST_ASSERT_EQUAL_INT(0, r.flash.begins);
  }
  {
    Rig r;
    r.flash.cap = 5000;
    TEST_ASSERT_EQUAL_UINT32(5000, r.s.capacity());
    TEST_ASSERT_TRUE(r.s.begin(383, tailOf(img), 0) == Result::Size);
    TEST_ASSERT_TRUE(r.s.begin(0, tailOf(img), 0) == Result::Size);
    TEST_ASSERT_TRUE(r.s.begin(5001, tailOf(img), 0) == Result::Size);
    TEST_ASSERT_TRUE(r.s.begin(0xFFFFFFFF, tailOf(img), 0) == Result::Size);
    TEST_ASSERT_TRUE(r.s.begin(1000, nullptr, 0) == Result::Size);
    TEST_ASSERT_EQUAL_INT(0, r.flash.begins);
    TEST_ASSERT_FALSE(r.s.active());
    TEST_ASSERT_TRUE(r.s.begin(384, tailOf(img), 0) == Result::Ok);
    TEST_ASSERT_TRUE(r.s.begin(5000, tailOf(img), 0) == Result::Ok);
    TEST_ASSERT_EQUAL_UINT32(33, r.s.chunks());
  }
  {
    // At most kMaxChunks chunks (seq has 4 digits), whatever the slot holds.
    Rig r;
    r.flash.cap = 4000000;
    TEST_ASSERT_EQUAL_UINT32(1559844, r.s.capacity());  // = kMaxChunks * kChunk, not the slot's size
    r.flash.cap = 1559845;
    TEST_ASSERT_EQUAL_UINT32(1559844, r.s.capacity());
    r.flash.cap = 1559843;
    TEST_ASSERT_EQUAL_UINT32(1559843, r.s.capacity());
    r.flash.cap = 4000000;
    TEST_ASSERT_TRUE(r.s.begin(kMaxChunks * kChunk, tailOf(img), 0) == Result::Ok);
    TEST_ASSERT_EQUAL_UINT32(kMaxChunks, r.s.chunks());
    TEST_ASSERT_TRUE(r.s.begin(kMaxChunks * kChunk + 1, tailOf(img), 0) == Result::Size);
  }
  {
    Rig r;
    r.flash.failBegin = 1;
    TEST_ASSERT_TRUE(r.s.begin(1000, tailOf(img), 0) == Result::FlashFail);
    TEST_ASSERT_FALSE(r.s.active());
    TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
    TEST_ASSERT_TRUE(send(r.s, img, 0) == Result::NoSession);
  }
}

// A head that fails the check ends the session at the chunk that completes
// it (chunk 2: bytes 312..467), before anything is written, also for the
// smallest image, whose last chunk that is.
static void test_bad_head_never_written() {
  const char* descs[] = {"TSYNC-IMAGE 1 SUPERMINI NMEA 1.1.0", "TSYNC-IMAGE 1 XIAO CRSF 1.1.0",
                         "TSYNC-IMAGE 1 XIAO NMEA", "NOT-A-TIMESYNC-IMAGE"};
  const image::Check want[] = {image::Check::Board, image::Check::Variant, image::Check::Desc, image::Check::Desc};
  for (uint32_t size : {384u, 1000u, 300000u}) {
    for (int d = 0; d < 4 + 4; ++d) {
      Bytes img = d < 4 ? makeImage(size, descs[d]) : makeImage(size);
      image::Check w = want[d % 4];
      if (d == 4) {
        img[12] = 0x09;  // another chip
        w = image::Check::Chip;
      } else if (d == 5) {
        img[23] = 0;
        w = image::Check::NoHash;
      } else if (d == 6) {
        img[0] = 0xEA;
        w = image::Check::Magic;
      } else if (d == 7) {
        img[27] = 0x40;  // first segment in IROM
        w = image::Check::Segment;
      }
      Rig r;
      TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
      TEST_ASSERT_TRUE(send(r.s, img, 0) == Result::Ok);
      TEST_ASSERT_TRUE(send(r.s, img, 1) == Result::Ok);
      TEST_ASSERT_TRUE(r.s.imageError() == image::Check::Ok);
      TEST_ASSERT_TRUE(send(r.s, img, 2) == Result::Image);
      TEST_ASSERT_TRUE(r.s.imageError() == w);
      TEST_ASSERT_FALSE(r.s.flushed());
      TEST_ASSERT_FALSE(r.s.active());
      TEST_ASSERT_EQUAL_UINT32(0, r.flash.writeSizes.size());
      TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
      TEST_ASSERT_TRUE(send(r.s, img, 3) == Result::NoSession);
      TEST_ASSERT_EQUAL_INT(0, r.flash.activates);
      // A new begin clears the reason.
      TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
      TEST_ASSERT_TRUE(r.s.imageError() == image::Check::Ok);
    }
  }
}

static void test_hash_mismatches() {
  const uint32_t size = 5000;
  {
    // Announced hash differs from the data.
    Rig r;
    const Bytes img = makeImage(size);
    uint8_t other[32];
    memcpy(other, tailOf(img), 32);
    other[31] ^= 1;
    TEST_ASSERT_TRUE(r.s.begin(size, other, 0) == Result::Ok);
    sendAll(r.s, img);
    TEST_ASSERT_TRUE(r.s.end(0) == Result::Hash);
    TEST_ASSERT_FALSE(r.s.active());
    TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
    TEST_ASSERT_EQUAL_INT(0, r.flash.finishes);
    TEST_ASSERT_TRUE(r.s.apply(0) == Result::NoSession);
    TEST_ASSERT_EQUAL_INT(0, r.flash.activates);
  }
  {
    // A byte damaged in transit (the first, a middle one, the last hashed).
    for (uint32_t at : {0u, 400u, 2500u, size - 33}) {
      Rig r;
      const Bytes img = makeImage(size);
      Bytes bad = img;
      bad[at] ^= 0x40;
      if (at < image::kHeadLen) bad[at] = img[at];  // keep the head valid: tested elsewhere
      if (at < image::kHeadLen) bad[100] ^= 1;      // a byte the head check ignores
      TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
      sendAll(r.s, bad);
      TEST_ASSERT_TRUE(r.s.end(0) == Result::Hash);
      TEST_ASSERT_EQUAL_INT(0, r.flash.activates);
    }
  }
  {
    // The data hashes to the announced value, but its last 32 bytes aren't
    // that hash (an image without its digest, or a different one).
    for (uint32_t at : {size - 32, size - 17, size - 1}) {
      Rig r;
      Bytes img = makeImage(size);
      uint8_t announced[32];
      memcpy(announced, tailOf(img), 32);
      img[at] ^= 0x01;
      TEST_ASSERT_TRUE(r.s.begin(size, announced, 0) == Result::Ok);
      sendAll(r.s, img);
      TEST_ASSERT_TRUE(r.s.end(0) == Result::Hash);
      TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
      TEST_ASSERT_EQUAL_INT(0, r.flash.activates);
    }
  }
  {
    // The announced hash and the tail agree, but the data is something else.
    Rig r;
    Bytes img = makeImage(size);
    img[1000] ^= 0x01;
    TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
    sendAll(r.s, img);
    TEST_ASSERT_TRUE(r.s.end(0) == Result::Hash);
  }
}

// The digest straddles the last two chunks for most sizes: every split.
static void test_tail_capture_all_splits() {
  for (uint32_t size = 156 * 3; size <= 156 * 4 + 1; ++size) {
    Rig r;
    const Bytes img = makeImage(size);
    TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
    sendAll(r.s, img);
    TEST_ASSERT_TRUE_MESSAGE(r.s.end(0) == Result::Ok, "tail split");
  }
}

static void test_flash_failures() {
  const uint32_t size = 20000;  // 5 sector writes
  for (int failAt = 1; failAt <= 5; ++failAt) {
    Rig r;
    const Bytes img = makeImage(size);
    r.flash.failWriteAt = failAt;
    TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
    Result last = Result::Ok;
    uint32_t k = 0;
    for (; k < r.s.chunks(); ++k) {
      last = send(r.s, img, k);
      if (last != Result::Ok) break;
    }
    TEST_ASSERT_TRUE(last == Result::FlashFail);
    TEST_ASSERT_TRUE(r.s.flushed());
    TEST_ASSERT_TRUE(Session::sectorChunk(k, size));
    TEST_ASSERT_FALSE(r.s.active());
    TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
    TEST_ASSERT_TRUE(send(r.s, img, k + 1) == Result::NoSession);
    TEST_ASSERT_TRUE(r.s.end(0) == Result::NoSession);
    TEST_ASSERT_EQUAL_INT(0, r.flash.activates);
  }
  {
    Rig r;
    const Bytes img = makeImage(size);
    r.flash.failFinish = true;
    TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
    sendAll(r.s, img);
    TEST_ASSERT_TRUE(r.s.end(0) == Result::Verify);
    TEST_ASSERT_FALSE(r.s.active());
    TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
    TEST_ASSERT_TRUE(r.s.apply(0) == Result::NoSession);
    TEST_ASSERT_EQUAL_INT(0, r.flash.activates);
  }
  {
    Rig r;
    const Bytes img = makeImage(size);
    r.flash.failActivate = true;
    TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
    sendAll(r.s, img);
    TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);
    TEST_ASSERT_TRUE(r.s.apply(0) == Result::Store);
    TEST_ASSERT_FALSE(r.s.active());
    TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
    TEST_ASSERT_FALSE(r.flash.activated);
    TEST_ASSERT_TRUE(r.s.apply(0) == Result::NoSession);
    TEST_ASSERT_EQUAL_INT(1, r.flash.activates);
  }
}

// end() before every chunk is in: Gap, the session goes on; apply() before
// end(): NotReady, the session goes on.
static void test_end_and_apply_too_early() {
  Rig r;
  const Bytes img = makeImage(1000);
  TEST_ASSERT_TRUE(r.s.begin(1000, tailOf(img), 0) == Result::Ok);
  TEST_ASSERT_TRUE(r.s.end(0) == Result::Gap);
  TEST_ASSERT_TRUE(r.s.apply(0) == Result::NotReady);
  for (uint32_t k = 0; k + 1 < r.s.chunks(); ++k) {
    TEST_ASSERT_TRUE(send(r.s, img, k) == Result::Ok);
    TEST_ASSERT_TRUE(r.s.end(0) == Result::Gap);
    TEST_ASSERT_EQUAL_UINT32(k + 1, r.s.next());
    TEST_ASSERT_TRUE(r.s.apply(0) == Result::NotReady);
    TEST_ASSERT_TRUE(r.s.state() == State::Receiving);
  }
  TEST_ASSERT_EQUAL_INT(0, r.flash.finishes + r.flash.activates + r.flash.aborts);
  TEST_ASSERT_TRUE(send(r.s, img, r.s.chunks() - 1) == Result::Ok);
  TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);
  TEST_ASSERT_TRUE(r.s.apply(0) == Result::Ok);
}

// Cancel at every point: the slot is dropped, never activated.
static void test_abort_everywhere() {
  const uint32_t size = 5000;
  const Bytes img = makeImage(size);
  const uint32_t n = Session::chunkCount(size);
  for (uint32_t stop = 0; stop <= n + 1; ++stop) {
    Rig r;
    TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
    for (uint32_t k = 0; k < stop && k < n; ++k) TEST_ASSERT_TRUE(send(r.s, img, k) == Result::Ok);
    if (stop == n + 1) TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);  // even when Ready
    r.s.abort();
    TEST_ASSERT_FALSE(r.s.active());
    TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
    TEST_ASSERT_TRUE(send(r.s, img, stop < n ? stop : 0) == Result::NoSession);
    TEST_ASSERT_TRUE(r.s.end(0) == Result::NoSession);
    TEST_ASSERT_TRUE(r.s.apply(0) == Result::NoSession);
    TEST_ASSERT_EQUAL_INT(0, r.flash.activates);
    r.s.abort();  // twice: harmless
    TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
  }
}

// "Power loss" at any point: the session object is gone; nothing ever
// called activate().
static void test_power_loss_never_activates() {
  const uint32_t size = 5000;
  const Bytes img = makeImage(size);
  const uint32_t n = Session::chunkCount(size);
  for (uint32_t stop = 0; stop <= n + 1; ++stop) {
    FakeFlash f;
    {
      std::unique_ptr<Session> s(new Session(&f, "XIAO", "NMEA"));
      TEST_ASSERT_TRUE(s->begin(size, tailOf(img), 0) == Result::Ok);
      for (uint32_t k = 0; k < stop && k < n; ++k) send(*s, img, k);
      if (stop == n + 1) TEST_ASSERT_TRUE(s->end(0) == Result::Ok);
    }
    TEST_ASSERT_EQUAL_INT(0, f.activates);
    TEST_ASSERT_FALSE(f.activated);
  }
}

static void test_idle_timeout() {
  for (uint32_t start : {1000u, 0xFFFFF000u}) {
    Rig r;
    const Bytes img = makeImage(5000);
    TEST_ASSERT_TRUE(r.s.begin(5000, tailOf(img), start) == Result::Ok);
    r.s.tick(start + kIdleMs - 1);
    TEST_ASSERT_TRUE(r.s.active());
    // Each update call restarts the clock: data, a repeat, a gap, end, apply.
    uint32_t t = start + kIdleMs - 1;
    TEST_ASSERT_TRUE(send(r.s, img, 0, t) == Result::Ok);
    r.s.tick(t + kIdleMs - 1);
    TEST_ASSERT_TRUE(r.s.active());
    t += kIdleMs - 1;
    TEST_ASSERT_TRUE(send(r.s, img, 0, t) == Result::Ok);  // repeat
    r.s.tick(t + kIdleMs - 1);
    TEST_ASSERT_TRUE(r.s.active());
    t += kIdleMs - 1;
    TEST_ASSERT_TRUE(send(r.s, img, 5, t) == Result::Gap);
    r.s.tick(t + kIdleMs - 1);
    TEST_ASSERT_TRUE(r.s.active());
    t += kIdleMs - 1;
    TEST_ASSERT_TRUE(r.s.end(t) == Result::Gap);
    r.s.tick(t + kIdleMs - 1);
    TEST_ASSERT_TRUE(r.s.active());
    t += kIdleMs - 1;
    TEST_ASSERT_TRUE(r.s.apply(t) == Result::NotReady);
    r.s.tick(t + kIdleMs - 1);
    TEST_ASSERT_TRUE(r.s.active());
    TEST_ASSERT_EQUAL_INT(0, r.flash.aborts);
    r.s.tick(t + kIdleMs);
    TEST_ASSERT_FALSE(r.s.active());
    TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
    TEST_ASSERT_TRUE(send(r.s, img, 1, t + kIdleMs) == Result::NoSession);
  }
  // Ready times out too: never activated.
  Rig r;
  const Bytes img = makeImage(1000);
  TEST_ASSERT_TRUE(r.s.begin(1000, tailOf(img), 0) == Result::Ok);
  sendAll(r.s, img);
  TEST_ASSERT_TRUE(r.s.end(100) == Result::Ok);
  r.s.tick(100 + kIdleMs - 1);
  TEST_ASSERT_TRUE(r.s.state() == State::Ready);
  r.s.tick(100 + kIdleMs);
  TEST_ASSERT_FALSE(r.s.active());
  TEST_ASSERT_TRUE(r.s.apply(100 + kIdleMs) == Result::NoSession);
  TEST_ASSERT_EQUAL_INT(0, r.flash.activates);
}

// A UDATA answered ER ARGS (seq >= count, a wrong length) doesn't restart
// the 15 s clock: only a well-formed chunk does (§7.2; until 0.2.0 any did).
static void test_bad_udata_does_not_keep_alive() {
  Rig r;
  const Bytes img = makeImage(5000);
  const uint32_t n = Session::chunkCount(5000);
  TEST_ASSERT_TRUE(r.s.begin(5000, tailOf(img), 1000) == Result::Ok);
  uint32_t t = 1000 + kIdleMs - 1;
  TEST_ASSERT_TRUE(r.s.data(n, img.data(), kChunk, t) == Result::Args);  // seq past the end
  const uint8_t shortChunk[3] = {1, 2, 3};
  TEST_ASSERT_TRUE(r.s.data(0, shortChunk, sizeof shortChunk, t) == Result::Args);  // wrong length
  r.s.tick(1000 + kIdleMs);
  TEST_ASSERT_FALSE(r.s.active());
  TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
}

// A new begin() discards the running session (the slot is dropped first)
// and starts at chunk 0.
static void test_begin_restarts() {
  Rig r;
  const Bytes img = makeImage(10000);
  TEST_ASSERT_TRUE(r.s.begin(10000, tailOf(img), 0) == Result::Ok);
  for (uint32_t k = 0; k < 40; ++k) TEST_ASSERT_TRUE(send(r.s, img, k) == Result::Ok);
  TEST_ASSERT_TRUE(r.s.begin(10000, tailOf(img), 0) == Result::Ok);
  TEST_ASSERT_EQUAL_INT(1, r.flash.aborts);
  TEST_ASSERT_EQUAL_INT(2, r.flash.begins);
  TEST_ASSERT_EQUAL_UINT32(0, r.s.next());
  TEST_ASSERT_TRUE(send(r.s, img, 40) == Result::Gap);
  sendAll(r.s, img);
  TEST_ASSERT_EQUAL_UINT32(10000, r.flash.data.size());
  TEST_ASSERT_EQUAL_MEMORY(img.data(), r.flash.data.data(), 10000);
  TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);
  // From Ready too; and a refused begin still discards the old session.
  const Bytes small = makeImage(2000);
  TEST_ASSERT_TRUE(r.s.begin(2000, tailOf(small), 0) == Result::Ok);
  TEST_ASSERT_EQUAL_INT(2, r.flash.aborts);
  TEST_ASSERT_TRUE(r.s.state() == State::Receiving);
  TEST_ASSERT_TRUE(r.s.begin(100, tailOf(small), 0) == Result::Size);
  TEST_ASSERT_EQUAL_INT(3, r.flash.aborts);
  TEST_ASSERT_FALSE(r.s.active());
  // Another image after a restart: its own hash, not the old one's.
  TEST_ASSERT_TRUE(r.s.begin(2000, tailOf(small), 0) == Result::Ok);
  for (uint32_t k = 0; k < 5; ++k) send(r.s, small, k);
  TEST_ASSERT_TRUE(r.s.begin(2000, tailOf(small), 0) == Result::Ok);
  sendAll(r.s, small);
  TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);
  TEST_ASSERT_TRUE(r.s.apply(0) == Result::Ok);
  TEST_ASSERT_EQUAL_MEMORY(small.data(), r.flash.data.data(), 2000);
}

// sectorChunk(): the chunks during which flash is written, by the rule of
// §7.3, for many sizes; and what a sender gets from it.
static void test_sector_chunks() {
  TEST_ASSERT_FALSE(Session::sectorChunk(0, 0));
  TEST_ASSERT_TRUE(Session::sectorChunk(0, 1));
  TEST_ASSERT_FALSE(Session::sectorChunk(1, 156));
  TEST_ASSERT_TRUE(Session::sectorChunk(0, 156));
  TEST_ASSERT_FALSE(Session::sectorChunk(25, 10000));  // 3900..4055
  TEST_ASSERT_TRUE(Session::sectorChunk(26, 10000));   // 4056..4211: crosses 4096
  TEST_ASSERT_FALSE(Session::sectorChunk(27, 10000));
  // At the bound: 4056 bytes are 26 chunks, so 25 is the last (it ends the
  // image) and 26 is past it, although its range would cross 4096.
  TEST_ASSERT_TRUE(Session::sectorChunk(25, 4056));
  TEST_ASSERT_FALSE(Session::sectorChunk(26, 4056));
  TEST_ASSERT_FALSE(Session::sectorChunk(27, 4056));
  TEST_ASSERT_FALSE(Session::sectorChunk(64, 1000000));  // ends at 10140
  TEST_ASSERT_TRUE(Session::sectorChunk(1023, 159744));  // ends exactly at 159744 = 39 sectors
  TEST_ASSERT_TRUE(Session::sectorChunk(1023, 1000000));
  TEST_ASSERT_FALSE(Session::sectorChunk(1024, 1000000));
  TEST_ASSERT_FALSE(Session::sectorChunk(0xFFFFFFFF, 1000000));
  TEST_ASSERT_EQUAL_UINT32(0, Session::chunkCount(0));
  TEST_ASSERT_EQUAL_UINT32(1, Session::chunkCount(156));
  TEST_ASSERT_EQUAL_UINT32(2, Session::chunkCount(157));
  // Against a real session, for sizes around every interesting boundary.
  uint32_t seed = 7;
  std::vector<uint32_t> sizes = {384, 4096, 4097, 8192, 159744, 159744 + 156, 159744 - 1};
  for (int i = 0; i < 40; ++i) {
    seed = seed * 1103515245u + 12345u;
    sizes.push_back(384 + (seed >> 8) % 60000);
  }
  for (uint32_t size : sizes) {
    Rig r;
    const Bytes img = makeImage(size);
    TEST_ASSERT_TRUE(r.s.begin(size, tailOf(img), 0) == Result::Ok);
    uint32_t flushes = 0;
    for (uint32_t k = 0; k < r.s.chunks(); ++k) {
      TEST_ASSERT_TRUE(send(r.s, img, k) == Result::Ok);
      TEST_ASSERT_EQUAL(Session::sectorChunk(k, size), r.s.flushed());
      flushes += r.s.flushed() ? 1 : 0;
    }
    TEST_ASSERT_EQUAL_UINT32((size + kSector - 1) / kSector, r.flash.writeSizes.size());
    // One call can write twice (a last chunk that crosses a boundary).
    TEST_ASSERT_TRUE(flushes == r.flash.writeSizes.size() || flushes + 1 == r.flash.writeSizes.size());
    TEST_ASSERT_TRUE(r.s.end(0) == Result::Ok);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_happy_paths);
  RUN_TEST(test_repeats_and_gaps);
  RUN_TEST(test_bad_chunks);
  RUN_TEST(test_no_session);
  RUN_TEST(test_begin_errors);
  RUN_TEST(test_bad_head_never_written);
  RUN_TEST(test_hash_mismatches);
  RUN_TEST(test_tail_capture_all_splits);
  RUN_TEST(test_flash_failures);
  RUN_TEST(test_end_and_apply_too_early);
  RUN_TEST(test_abort_everywhere);
  RUN_TEST(test_power_loss_never_activates);
  RUN_TEST(test_idle_timeout);
  RUN_TEST(test_bad_udata_does_not_keep_alive);
  RUN_TEST(test_begin_restarts);
  RUN_TEST(test_sector_chunks);
  return UNITY_END();
}
