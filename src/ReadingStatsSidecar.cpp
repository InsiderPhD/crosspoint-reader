#include "ReadingStatsSidecar.h"

#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>

namespace ReadingStatsSidecar {
namespace {

using ReadingStatsSlotFile::crc32;
using ReadingStatsSlotFile::cutLength;

constexpr uint8_t kMagic[4] = {'K', 'P', 'R', 'S'};

// Head: fixed fields, the session ring, CRC.
constexpr size_t kVersionAt = 4;
constexpr size_t kSessionCountAt = 6;
constexpr size_t kSeqAt = 8;
constexpr size_t kMainSeqAt = 12;
constexpr size_t kTimeOfDayAt = 16;  // 4 x u64
constexpr size_t kMirroredSecondsAt = 48;
constexpr size_t kMirroredDayAt = 52;
constexpr size_t kSessionsAt = 64;
constexpr size_t kSessionSize = 32;
constexpr size_t kHeadCrcAt = kSessionsAt + kSessionCapacity * kSessionSize;
static_assert(kHeadCrcAt == 8256, "the head layout moved");
static_assert(kHeadCrcAt + 4 <= kHeadSize, "the head outgrew its copy");

// A session record.
constexpr size_t kSessionDayAt = 0;
constexpr size_t kSessionMsAt = 4;
constexpr size_t kSessionProgressAt = 8;
constexpr size_t kSessionKeyAt = 16;

// An extras record.
constexpr size_t kExFlagsAt = 16;
constexpr size_t kExContentLenAt = 17;
constexpr size_t kExContentAt = 18;
constexpr size_t kExPathLenAt = kExContentAt + kContentIdMax;        // 82
constexpr size_t kExPathAt = kExPathLenAt + 2;                       // 84
constexpr size_t kExCoverLenAt = kExPathAt + kPathMax;               // 340
constexpr size_t kExCoverAt = kExCoverLenAt + 1;                     // 341
constexpr size_t kExChapterLenAt = kExCoverAt + kCoverMax;           // 437
constexpr size_t kExChapterAt = kExChapterLenAt + 1;                 // 438
constexpr size_t kExChapterProgressAt = kExChapterAt + kChapterMax;  // 534
constexpr size_t kExLastSessionAt = kExChapterProgressAt + 1;        // 535
constexpr size_t kExCompletedAt = kExLastSessionAt + 4;              // 539
constexpr size_t kExUsedAt = kExCompletedAt + 4;                     // 543: 1 = a record is here
constexpr size_t kExCrcAt = kSlotSize - 4;
static_assert(kExUsedAt + 1 <= kExCrcAt, "the extras record outgrew its slot");

constexpr uint8_t kFlagLegacyId = 0x01;

void put16(uint8_t* p, const uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

void put32(uint8_t* p, const uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

void put64(uint8_t* p, const uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

uint32_t get32(const uint8_t* p) {
  uint32_t v = 0;
  for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}

uint64_t get64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}

void putString(uint8_t* lenAt, const size_t lenBytes, uint8_t* at, const std::string& text, const size_t max) {
  const size_t n = cutLength(text, max);
  if (lenBytes == 1) {
    *lenAt = static_cast<uint8_t>(n);
  } else {
    put16(lenAt, static_cast<uint16_t>(n));
  }
  std::memcpy(at, text.data(), n);
}

}  // namespace

// ---- Head -------------------------------------------------------------------------------------

std::unique_ptr<Head> Head::create() { return makeUniqueNoThrow<Head>(); }

void Head::clear() { std::memset(image_, 0, sizeof(image_)); }

uint32_t Head::seq() const { return get32(image_ + kSeqAt); }

void Head::setSeq(const uint32_t seq) { put32(image_ + kSeqAt, seq); }

uint32_t Head::mainSeq() const { return get32(image_ + kMainSeqAt); }

void Head::setMainSeq(const uint32_t seq) { put32(image_ + kMainSeqAt, seq); }

uint32_t Head::mirroredSeconds() const { return get32(image_ + kMirroredSecondsAt); }

uint32_t Head::mirroredDay() const { return get32(image_ + kMirroredDayAt); }

void Head::setMirrored(const uint32_t seconds, const uint32_t day) {
  put32(image_ + kMirroredSecondsAt, seconds);
  put32(image_ + kMirroredDayAt, day);
}

void Head::readTimeOfDay(uint64_t out[kTimeOfDayBuckets]) const {
  for (size_t i = 0; i < kTimeOfDayBuckets; ++i) out[i] = get64(image_ + kTimeOfDayAt + 8 * i);
}

void Head::writeTimeOfDay(const uint64_t in[kTimeOfDayBuckets]) {
  for (size_t i = 0; i < kTimeOfDayBuckets; ++i) put64(image_ + kTimeOfDayAt + 8 * i, in[i]);
}

void Head::readSessions(std::vector<Session>& out) const {
  const size_t count = std::min<size_t>(get16(image_ + kSessionCountAt), kSessionCapacity);
  out.clear();
  out.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    const uint8_t* p = image_ + kSessionsAt + i * kSessionSize;
    Session s;
    s.dayOrdinal = get32(p + kSessionDayAt);
    s.sessionMs = get32(p + kSessionMsAt);
    s.endProgress = p[kSessionProgressAt];
    std::memcpy(s.key.data(), p + kSessionKeyAt, s.key.size());
    out.push_back(s);
  }
}

void Head::writeSessions(const std::vector<Session>& sessions) {
  const size_t first = sessions.size() > kSessionCapacity ? sessions.size() - kSessionCapacity : 0;
  const size_t count = sessions.size() - first;
  put16(image_ + kSessionCountAt, static_cast<uint16_t>(count));
  std::memset(image_ + kSessionsAt, 0, kSessionCapacity * kSessionSize);
  for (size_t i = 0; i < count; ++i) {
    uint8_t* p = image_ + kSessionsAt + i * kSessionSize;
    const Session& s = sessions[first + i];
    put32(p + kSessionDayAt, s.dayOrdinal);
    put32(p + kSessionMsAt, s.sessionMs);
    p[kSessionProgressAt] = s.endProgress;
    std::memcpy(p + kSessionKeyAt, s.key.data(), s.key.size());
  }
}

void Head::seal() {
  std::memcpy(image_, kMagic, sizeof(kMagic));
  put16(image_ + kVersionAt, kVersion);
  put32(image_ + kHeadCrcAt, crc32(image_, kHeadCrcAt));
}

bool Head::valid() const {
  if (std::memcmp(image_, kMagic, sizeof(kMagic)) != 0) return false;
  if (get16(image_ + kVersionAt) != kVersion) return false;
  if (get16(image_ + kSessionCountAt) > kSessionCapacity) return false;
  return get32(image_ + kHeadCrcAt) == crc32(image_, kHeadCrcAt);
}

// ---- Extras -----------------------------------------------------------------------------------

void encodeExtras(const Extras& extras, uint8_t* out) {
  std::memset(out, 0, kSlotSize);
  std::memcpy(out, extras.key.data(), extras.key.size());
  out[kExFlagsAt] = extras.legacyId ? kFlagLegacyId : 0;
  putString(out + kExContentLenAt, 1, out + kExContentAt, extras.contentBookId, kContentIdMax);
  putString(out + kExPathLenAt, 2, out + kExPathAt, extras.path, kPathMax);
  putString(out + kExCoverLenAt, 1, out + kExCoverAt, extras.coverBmpPath, kCoverMax);
  putString(out + kExChapterLenAt, 1, out + kExChapterAt, extras.chapterTitle, kChapterMax);
  out[kExChapterProgressAt] = extras.chapterProgressPercent;
  put32(out + kExLastSessionAt, extras.lastSessionMs);
  put32(out + kExCompletedAt, extras.completedAt);
  out[kExUsedAt] = 1;
  put32(out + kExCrcAt, crc32(out, kExCrcAt));
}

bool decodeExtras(const uint8_t* in, Extras& extras) {
  if (in[kExUsedAt] != 1 || get32(in + kExCrcAt) != crc32(in, kExCrcAt)) return false;
  const size_t contentLen = in[kExContentLenAt];
  const size_t pathLen = get16(in + kExPathLenAt);
  const size_t coverLen = in[kExCoverLenAt];
  const size_t chapterLen = in[kExChapterLenAt];
  if (contentLen > kContentIdMax || pathLen > kPathMax || coverLen > kCoverMax || chapterLen > kChapterMax) {
    return false;
  }
  extras = Extras{};
  std::memcpy(extras.key.data(), in, extras.key.size());
  extras.legacyId = (in[kExFlagsAt] & kFlagLegacyId) != 0;
  extras.contentBookId.assign(reinterpret_cast<const char*>(in + kExContentAt), contentLen);
  extras.path.assign(reinterpret_cast<const char*>(in + kExPathAt), pathLen);
  extras.coverBmpPath.assign(reinterpret_cast<const char*>(in + kExCoverAt), coverLen);
  extras.chapterTitle.assign(reinterpret_cast<const char*>(in + kExChapterAt), chapterLen);
  extras.chapterProgressPercent = in[kExChapterProgressAt];
  extras.lastSessionMs = get32(in + kExLastSessionAt);
  extras.completedAt = get32(in + kExCompletedAt);
  return true;
}

// ---- The file ---------------------------------------------------------------------------------

Load loadHead(HalFile& file, Head& head, uint8_t& live) {
  live = ReadingStatsSlotFile::kNoCopy;
  if (file.size() != kFileSize) return Load::Corrupt;
  bool marked[2] = {false, false};
  uint32_t seqs[2] = {0, 0};
  for (uint8_t copy = 0; copy < 2; ++copy) {
    uint8_t h[kSeqAt + 4];
    if (!file.seek(copy * kHeadSize) || file.read(h, sizeof(h)) != static_cast<int>(sizeof(h))) {
      return Load::IoError;
    }
    marked[copy] = std::memcmp(h, kMagic, sizeof(kMagic)) == 0;
    seqs[copy] = get32(h + kSeqAt);
  }
  const uint8_t newer = seqs[1] > seqs[0] ? 1 : 0;
  const uint8_t order[2] = {newer, static_cast<uint8_t>(1 - newer)};
  for (const uint8_t copy : order) {
    if (!marked[copy]) continue;
    if (!file.seek(copy * kHeadSize) || file.read(head.data(), kHeadSize) != static_cast<int>(kHeadSize)) {
      return Load::IoError;
    }
    if (head.valid()) {
      live = copy;
      return Load::Ok;
    }
    LOG_ERR("RST", "Sidecar head copy %c fails its checks", copy == 0 ? 'A' : 'B');
  }
  return Load::Corrupt;
}

bool writeHead(HalFile& file, const Head& head, const uint8_t copy) {
  return copy < 2 && file.seek(copy * kHeadSize) && file.write(head.data(), kHeadSize) == kHeadSize;
}

bool readSlot(HalFile& file, const uint8_t slot, uint8_t* out) {
  return slot < kSlotCount && file.seek(kSlotsOffset + slot * kSlotSize) &&
         file.read(out, kSlotSize) == static_cast<int>(kSlotSize);
}

bool writeSlot(HalFile& file, const uint8_t slot, const uint8_t* in) {
  return slot < kSlotCount && file.seek(kSlotsOffset + slot * kSlotSize) && file.write(in, kSlotSize) == kSlotSize;
}

bool createZeroed(const char* path) {
  auto zeros = makeUniqueNoThrow<uint8_t[]>(kSlotSize);
  if (!zeros) return false;
  FsFile file;
  if (!Storage.openFileForWrite("RST", path, file)) return false;
  for (size_t written = 0; written < kFileSize;) {
    const size_t n = std::min(kSlotSize, kFileSize - written);
    if (file.write(zeros.get(), n) != n) return false;
    written += n;
  }
  file.flush();
  return true;
}

}  // namespace ReadingStatsSidecar
