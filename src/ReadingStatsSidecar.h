#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ReadingStatsSlotFile.h"

// What our stats keep that Witchhunt's reading-stats.bin has no field for, in a second fixed-size
// file beside it. Slot n here belongs to slot n there and carries the same document key, so a
// record is trusted only when the keys agree: Witchhunt firmware on the same card moves books
// between slots without knowing this file exists, and a stale record then simply reads as absent
// (the book keeps its history, loses its path until it is opened again here).
//
//   0        head copy A   magic, seq, the main file's seq it was written with, time-of-day split,
//                          the session log (newest kSessionCapacity), CRC
//   8704     head copy B   the same, one generation apart
//   17408    kSlotCount extras records of kSlotSize bytes, one per slot of the main file
//
// Written copy-on-write like the main file: a record goes into the slot the book is moving to
// before the main meta refers to it, the head into the copy that is not the valid newest one.
namespace ReadingStatsSidecar {

using ReadingStatsSlotFile::DocKey;

constexpr char kPath[] = "/.crosspoint/reading-stats.kp.bin";
constexpr uint16_t kVersion = 1;
constexpr size_t kSessionCapacity = 256;
constexpr size_t kSlotCount = ReadingStatsSlotFile::kSlotCount;
constexpr size_t kHeadSize = 8704;  // 17 sectors
constexpr size_t kSlotSize = 640;
constexpr size_t kSlotsOffset = 2 * kHeadSize;
constexpr size_t kFileSize = kSlotsOffset + kSlotCount * kSlotSize;
constexpr size_t kContentIdMax = 64;
constexpr size_t kPathMax = 256;
constexpr size_t kCoverMax = 96;
constexpr size_t kChapterMax = 96;
constexpr size_t kTimeOfDayBuckets = 4;

struct Session {
  uint32_t dayOrdinal = 0;  // 0: not dated yet
  uint32_t sessionMs = 0;
  uint8_t endProgress = 0xFF;  // 0xFF: unknown
  DocKey key{};                // the book's slot key; all zero when unknown
};

// One book's extras. Strings over their limits are cut at a character boundary when written.
struct Extras {
  DocKey key{};
  std::string contentBookId;  // our KOReader content hash; empty when the id is "legacy:" + path
  bool legacyId = false;
  std::string path;
  std::string coverBmpPath;
  std::string chapterTitle;
  uint8_t chapterProgressPercent = 0;
  uint32_t lastSessionMs = 0;
  uint32_t completedAt = 0;
};

// A head copy as its on-card image. 8.5 KB: always on the heap (create()).
class Head {
 public:
  static std::unique_ptr<Head> create();

  void clear();
  uint32_t seq() const;
  void setSeq(uint32_t seq);
  // The reading-stats.bin meta seq this head was written alongside; another firmware's updates
  // since then show as a mismatch, which is informational (records are keyed anyway).
  uint32_t mainSeq() const;
  void setMainSeq(uint32_t seq);
  // What the CrossInk mirror last wrote: the lifetime seconds, and the newest day it knew. A
  // CrossInk global total above the seconds means CrossInk recorded reading since; the days it
  // marks after the day are where that reading goes (ReadingStatsStore::absorbCrossInkMirror).
  uint32_t mirroredSeconds() const;
  uint32_t mirroredDay() const;
  void setMirrored(uint32_t seconds, uint32_t day);
  void readTimeOfDay(uint64_t out[kTimeOfDayBuckets]) const;
  void writeTimeOfDay(const uint64_t in[kTimeOfDayBuckets]);
  void readSessions(std::vector<Session>& out) const;
  // The newest kSessionCapacity of `sessions`, oldest first.
  void writeSessions(const std::vector<Session>& sessions);

  void seal();
  bool valid() const;

  const uint8_t* data() const { return image_; }
  uint8_t* data() { return image_; }

 private:
  uint8_t image_[kHeadSize] = {};
};

void encodeExtras(const Extras& extras, uint8_t* out);
// False when the record fails its check (free, torn or damaged).
bool decodeExtras(const uint8_t* in, Extras& extras);

using ReadingStatsSlotFile::Load;

Load loadHead(HalFile& file, Head& head, uint8_t& live);
bool writeHead(HalFile& file, const Head& head, uint8_t copy);
bool readSlot(HalFile& file, uint8_t slot, uint8_t* out);
bool writeSlot(HalFile& file, uint8_t slot, const uint8_t* in);
bool createZeroed(const char* path);

}  // namespace ReadingStatsSidecar
