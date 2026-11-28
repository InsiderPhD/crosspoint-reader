#pragma once

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

// The plain data of a book as Witchhunt's reading-stats.bin holds it (ReadingStatsSlotFile.h).
// Ported from witchhunt-reader src/ReadingStatsTypes.h unchanged, so the two firmwares share the
// file: our store (ReadingStatsStore) converts its own ReadingBookStats to and from these at the
// card. Everything ours that the slot has no field for lives in the sidecar (ReadingStatsSidecar.h).
//
// Day buckets are keyed by the local day ordinal (days since 1970-01-01 in local time), the same
// number TimeUtils::getLocalDayOrdinal() gives, narrowed to 16 bits (good until 2149).
struct DayBucket {
  uint16_t dayIndex = 0;
  uint32_t seconds = 0;
};

struct BookReadingStats {
  std::string docId;  // 32 lowercase hex: the MD5 of the file's basename (KOReaderDocumentId::calculateFromFilename)
  std::string title;
  std::string author;
  uint32_t totalSeconds = 0;
  uint32_t pagesTurned = 0;
  uint32_t sessions = 0;
  // 0 when the clock was never valid while the book was read.
  time_t firstReadEpoch = 0;
  time_t lastReadEpoch = 0;
  uint8_t progress = 0;          // 0-100
  uint16_t finishedCount = 0;    // times marked finished
  time_t lastFinishedEpoch = 0;  // 0 when unknown
  std::vector<DayBucket> days;   // sorted ascending, only days with reading
};

// The history's global figures: what every book adds to, and what a removal takes back.
struct ReadingTotals {
  uint32_t totalSeconds = 0;
  uint32_t totalSessions = 0;
  uint32_t totalPagesTurned = 0;
  // Longest run of consecutive reading days ever seen, persisted: globalDays keeps only the newest
  // kGlobalDayCapacity buckets, so a record older than that window lives on as this number.
  uint16_t longestStreak = 0;
  std::vector<DayBucket> globalDays;  // sorted ascending
};
