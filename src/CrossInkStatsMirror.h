#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

// CrossInk's reading-stats files, so a card moved to CrossInk shows the history read here and a
// card moved back carries the reading done there. Layouts copied from CrossInk
// src/activities/reader/GlobalReadingStats.cpp (v3, 159 bytes) and BookReadingStats.cpp
// (stats_v5.bin, 73 bytes, in the book's cache folder). CrossInk keeps no per-day time, only a
// bitmap of days read, so the mirror is lossless this way and approximate on the way back.
//
// ReadingStatsStore writes both after each save (mirror) and reads them at boot (absorb):
// a global total above what was last mirrored means CrossInk recorded reading in between.
namespace CrossInkStatsMirror {

constexpr char kGlobalPath[] = "/.crosspoint/global_stats.bin";
constexpr char kGlobalBackupPath[] = "/.crosspoint/global_stats.bin.bak";
constexpr char kBookFileName[] = "stats_v5.bin";
constexpr size_t kTimeOfDayBuckets = 4;
constexpr size_t kDaysOfWeek = 7;
constexpr size_t kHistoryDays = 730;
constexpr size_t kHistoryBytes = (kHistoryDays + 7) / 8;
constexpr uint8_t kGlobalVersion = 3;
constexpr size_t kGlobalSize = 159;
constexpr uint8_t kBookVersion = 5;
constexpr size_t kBookSize = 73;
// CrossInk counts days from 2000-01-01; our day ordinals from 1970-01-01.
constexpr uint32_t kDayIndexOffset = 10957;

struct GlobalRecord {
  uint32_t totalSessions = 0;
  uint32_t totalReadingSeconds = 0;
  uint32_t totalPagesTurned = 0;
  uint32_t completedBooks = 0;
  std::array<uint32_t, kTimeOfDayBuckets> timeOfDaySeconds{};
  std::array<uint32_t, kDaysOfWeek> dayOfWeekSeconds{};
  uint32_t historyAnchorDay = 0;  // CrossInk day index of the newest day read; bit i = anchor - i
  std::array<uint8_t, kHistoryBytes> historyBits{};
  uint16_t longestStreak = 0;

  bool historyHas(uint32_t crossInkDay) const;
  void markHistory(uint32_t crossInkDay);
};

struct BookRecord {
  uint16_t sessionCount = 0;
  uint32_t totalReadingSeconds = 0;
  uint32_t totalPagesTurned = 0;
  bool isCompleted = false;
  uint16_t avgSecondsPerForwardPage = 0;
  uint16_t paceSampleCount = 0;
  uint32_t estimatedTimeLeftSeconds = 0;
  bool startDateManual = false;
  bool finishedDateManual = false;
  uint32_t startDay = 0;     // our day ordinal, 0 = none
  uint32_t finishedDay = 0;  // our day ordinal, 0 = none
  std::array<uint32_t, kTimeOfDayBuckets> timeOfDaySeconds{};
  std::array<uint32_t, kDaysOfWeek> dayOfWeekSeconds{};
};

enum class ReadResult : uint8_t { Ok, Missing, NewerFormat, Invalid };

ReadResult readGlobal(GlobalRecord& out);
// Written beside the target and swapped in, the previous file kept as .bak, as CrossInk does.
bool writeGlobal(const GlobalRecord& record);
ReadResult readBook(const std::string& cacheDir, BookRecord& out);
bool writeBook(const std::string& cacheDir, const BookRecord& record);

// The cache folder holding a book's CrossInk record, ours or CrossInk's name for it, or empty
// when neither exists (a book never opened on this card has no folder to put a record in).
std::string bookCacheDir(const std::string& bookPath);

}  // namespace CrossInkStatsMirror
