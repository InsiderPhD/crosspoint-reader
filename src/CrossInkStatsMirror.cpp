#include "CrossInkStatsMirror.h"

#include <Epub.h>
#include <HalStorage.h>
#include <Logging.h>
#include <ZipFile.h>

#include <cstring>

#include "util/TimeUtils.h"

namespace CrossInkStatsMirror {
namespace {

constexpr uint8_t kFlagStartDateManual = 0x01;
constexpr uint8_t kFlagFinishedDateManual = 0x02;

void put16(uint8_t* p, const uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

void put32(uint8_t* p, const uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

uint32_t get32(const uint8_t* p) {
  uint32_t v = 0;
  for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}

// CrossInk's dates are year/month/day; ours are day ordinals.
void putDate(uint8_t* p, const uint32_t dayOrdinal) {
  int year = 0;
  unsigned month = 0;
  unsigned day = 0;
  if (dayOrdinal == 0 || !TimeUtils::getDateFromDayOrdinal(dayOrdinal, year, month, day) || year < 2000 ||
      year > 2099) {
    put16(p, 0);
    p[2] = 0;
    p[3] = 0;
    return;
  }
  put16(p, static_cast<uint16_t>(year));
  p[2] = static_cast<uint8_t>(month);
  p[3] = static_cast<uint8_t>(day);
}

uint32_t getDate(const uint8_t* p) {
  const uint16_t year = get16(p);
  const uint8_t month = p[2];
  const uint8_t day = p[3];
  if (year < 2000 || year > 2099 || month < 1 || month > 12 || day < 1 || day > 31) return 0;
  return TimeUtils::getDayOrdinalForDate(year, month, day);
}

// Write beside the target and swap in only a complete copy, keeping the previous file as the
// backup CrossInk falls back to (its own save does the same dance).
bool replaceFile(const char* path, const char* backupPath, const uint8_t* data, const size_t size) {
  const std::string tmpPath = std::string(path) + ".tmp";
  Storage.remove(tmpPath.c_str());
  {
    FsFile f;
    if (!Storage.openFileForWrite("CIM", tmpPath.c_str(), f)) return false;
    const bool complete = f.write(data, size) == size;
    f.flush();
    if (!f.close() || !complete) {
      Storage.remove(tmpPath.c_str());
      return false;
    }
  }
  if (backupPath != nullptr) {
    Storage.remove(backupPath);
    if (Storage.exists(path) && !Storage.rename(path, backupPath)) {
      Storage.remove(tmpPath.c_str());
      return false;
    }
  } else {
    Storage.remove(path);
  }
  if (!Storage.rename(tmpPath.c_str(), path)) {
    if (backupPath != nullptr) Storage.rename(backupPath, path);
    Storage.remove(tmpPath.c_str());
    return false;
  }
  return true;
}

}  // namespace

bool GlobalRecord::historyHas(const uint32_t crossInkDay) const {
  if (historyAnchorDay == 0 || crossInkDay > historyAnchorDay) return false;
  const uint32_t delta = historyAnchorDay - crossInkDay;
  if (delta >= kHistoryDays) return false;
  return (historyBits[delta / 8] & static_cast<uint8_t>(1u << (delta % 8))) != 0;
}

void GlobalRecord::markHistory(const uint32_t crossInkDay) {
  if (crossInkDay == 0) return;
  if (historyAnchorDay == 0) {
    historyAnchorDay = crossInkDay;
    historyBits.fill(0);
  } else if (crossInkDay > historyAnchorDay) {
    // The bitmap is anchored on the newest day: shift the old days further back.
    const uint32_t shift = crossInkDay - historyAnchorDay;
    std::array<uint8_t, kHistoryBytes> shifted{};
    if (shift < kHistoryDays) {
      for (size_t bit = 0; bit + shift < kHistoryDays; ++bit) {
        if ((historyBits[bit / 8] & static_cast<uint8_t>(1u << (bit % 8))) != 0) {
          const size_t to = bit + shift;
          shifted[to / 8] |= static_cast<uint8_t>(1u << (to % 8));
        }
      }
    }
    historyBits = shifted;
    historyAnchorDay = crossInkDay;
  }
  const uint32_t delta = historyAnchorDay - crossInkDay;
  if (delta >= kHistoryDays) return;
  historyBits[delta / 8] |= static_cast<uint8_t>(1u << (delta % 8));
}

ReadResult readGlobal(GlobalRecord& out) {
  out = GlobalRecord{};
  if (!Storage.exists(kGlobalPath)) return ReadResult::Missing;
  FsFile f;
  if (!Storage.openFileForRead("CIM", kGlobalPath, f)) return ReadResult::Invalid;
  uint8_t data[kGlobalSize] = {};
  const size_t size = f.fileSize();
  const int n = f.read(data, size < kGlobalSize ? size : kGlobalSize);
  f.close();
  if (n <= 0) return ReadResult::Invalid;
  if (size > kGlobalSize || data[0] > kGlobalVersion) return ReadResult::NewerFormat;
  // Older layouts (v1 13 bytes, v2 17 bytes) carry the totals in the same first bytes.
  if (size != kGlobalSize && size != 13 && size != 17) return ReadResult::Invalid;
  out.totalSessions = get32(data + 1);
  out.totalReadingSeconds = get32(data + 5);
  out.totalPagesTurned = get32(data + 9);
  if (size >= 17) out.completedBooks = get32(data + 13);
  if (size == kGlobalSize) {
    for (size_t i = 0; i < kTimeOfDayBuckets; ++i) out.timeOfDaySeconds[i] = get32(data + 17 + 4 * i);
    for (size_t i = 0; i < kDaysOfWeek; ++i) out.dayOfWeekSeconds[i] = get32(data + 33 + 4 * i);
    out.historyAnchorDay = get32(data + 61);
    std::memcpy(out.historyBits.data(), data + 65, kHistoryBytes);
    out.longestStreak = get16(data + 157);
  }
  return ReadResult::Ok;
}

bool writeGlobal(const GlobalRecord& record) {
  uint8_t data[kGlobalSize] = {};
  data[0] = kGlobalVersion;
  put32(data + 1, record.totalSessions);
  put32(data + 5, record.totalReadingSeconds);
  put32(data + 9, record.totalPagesTurned);
  put32(data + 13, record.completedBooks);
  for (size_t i = 0; i < kTimeOfDayBuckets; ++i) put32(data + 17 + 4 * i, record.timeOfDaySeconds[i]);
  for (size_t i = 0; i < kDaysOfWeek; ++i) put32(data + 33 + 4 * i, record.dayOfWeekSeconds[i]);
  put32(data + 61, record.historyAnchorDay);
  std::memcpy(data + 65, record.historyBits.data(), kHistoryBytes);
  put16(data + 157, record.longestStreak);
  return replaceFile(kGlobalPath, kGlobalBackupPath, data, sizeof(data));
}

ReadResult readBook(const std::string& cacheDir, BookRecord& out) {
  out = BookRecord{};
  if (cacheDir.empty()) return ReadResult::Missing;
  const std::string path = cacheDir + "/" + kBookFileName;
  if (!Storage.exists(path.c_str())) return ReadResult::Missing;
  FsFile f;
  if (!Storage.openFileForRead("CIM", path, f)) return ReadResult::Invalid;
  uint8_t data[kBookSize] = {};
  const size_t size = f.fileSize();
  const int n = f.read(data, size < kBookSize ? size : kBookSize);
  f.close();
  if (n <= 0) return ReadResult::Invalid;
  if (size > kBookSize || data[0] > kBookVersion) return ReadResult::NewerFormat;
  // v4 is the same layout without the estimate (69 bytes).
  if (size != kBookSize && size != 69) return ReadResult::Invalid;
  out.sessionCount = get16(data + 1);
  out.totalReadingSeconds = get32(data + 3);
  out.totalPagesTurned = get32(data + 7);
  out.isCompleted = data[11] != 0;
  out.avgSecondsPerForwardPage = get16(data + 12);
  out.paceSampleCount = get16(data + 14);
  out.startDateManual = (data[16] & kFlagStartDateManual) != 0;
  out.finishedDateManual = (data[16] & kFlagFinishedDateManual) != 0;
  out.startDay = getDate(data + 17);
  out.finishedDay = getDate(data + 21);
  for (size_t i = 0; i < kTimeOfDayBuckets; ++i) out.timeOfDaySeconds[i] = get32(data + 25 + 4 * i);
  for (size_t i = 0; i < kDaysOfWeek; ++i) out.dayOfWeekSeconds[i] = get32(data + 41 + 4 * i);
  if (size == kBookSize) out.estimatedTimeLeftSeconds = get32(data + 69);
  return ReadResult::Ok;
}

bool writeBook(const std::string& cacheDir, const BookRecord& record) {
  if (cacheDir.empty()) return false;
  uint8_t data[kBookSize] = {};
  data[0] = kBookVersion;
  put16(data + 1, record.sessionCount);
  put32(data + 3, record.totalReadingSeconds);
  put32(data + 7, record.totalPagesTurned);
  data[11] = record.isCompleted ? 1 : 0;
  put16(data + 12, record.avgSecondsPerForwardPage);
  put16(data + 14, record.paceSampleCount);
  data[16] =
      (record.startDateManual ? kFlagStartDateManual : 0u) | (record.finishedDateManual ? kFlagFinishedDateManual : 0u);
  putDate(data + 17, record.startDay);
  putDate(data + 21, record.finishedDay);
  for (size_t i = 0; i < kTimeOfDayBuckets; ++i) put32(data + 25 + 4 * i, record.timeOfDaySeconds[i]);
  for (size_t i = 0; i < kDaysOfWeek; ++i) put32(data + 41 + 4 * i, record.dayOfWeekSeconds[i]);
  put32(data + 69, record.estimatedTimeLeftSeconds);
  const std::string path = cacheDir + "/" + kBookFileName;
  const std::string backup = path + ".bak";
  return replaceFile(path.c_str(), backup.c_str(), data, sizeof(data));
}

std::string bookCacheDir(const std::string& bookPath) {
  if (bookPath.size() < 5 || bookPath.compare(bookPath.size() - 5, 5, ".epub") != 0) return "";
  // Our name for the folder first; CrossInk renames it to its FNV name when it opens the book,
  // and Epub::resolveCachePath() renames it back when we do.
  const std::string ours = Epub::cachePathFor(bookPath, "/.crosspoint");
  if (Storage.exists(ours.c_str())) return ours;
  const std::string theirs =
      "/.crosspoint/epub_" + std::to_string(ZipFile::fnvHash64(bookPath.c_str(), bookPath.size()));
  if (Storage.exists(theirs.c_str())) return theirs;
  return "";
}

}  // namespace CrossInkStatsMirror
