#include "ReadingStatsStore.h"

#include <Arduino.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <JsonSettingsIO.h>
#include <KOReaderDocumentId.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <cstring>
#include <ctime>

#include "CrossInkStatsMirror.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "ReadingStatsSidecar.h"
#include "ReadingStatsSlotFile.h"
#include "sync/SessionJournal.h"
#include "util/BookIdentity.h"
#include "util/HardcoverSync.h"
#include "util/ReadingStreaks.h"
#include "util/TimeUtils.h"

uint64_t getDailyReadingGoalMs() { return SETTINGS.getDailyGoalMs(); }

namespace {
// The history lives in Witchhunt's slot file plus our sidecar (ReadingStatsSlotFile.h,
// ReadingStatsSidecar.h): fixed size, one record rewritten per save, shared with Witchhunt
// firmware on the same card. reading_stats.json is what this firmware wrote before 2026-11:
// imported once into the slot files and renamed .imported, and still the export format.
constexpr const char* READING_STATS_SLOT_FILE = ReadingStatsSlotFile::kPath;
constexpr const char* READING_STATS_SIDECAR_FILE = ReadingStatsSidecar::kPath;
constexpr char READING_STATS_FILE_JSON[] = "/.crosspoint/reading_stats.json";
constexpr unsigned long MAX_READING_GAP_MS = 30UL * 60UL * 1000UL;
constexpr unsigned long SESSION_HEARTBEAT_MS = 60UL * 1000UL;
// While a reader session is active the store is only written from
// tickActiveSession(), and then at most this often: the whole JSON file is
// rewritten each time (tens of KB on a long-lived device), which costs SD time
// and wear. Up to this much reading can be lost to a crash or battery death;
// reader exit and sleep still save immediately via endSession().
constexpr unsigned long DEFERRED_SAVE_INTERVAL_MS = 5UL * 60UL * 1000UL;
// ...and only when the reader reports it is quiet (ReadingStatsStore::
// DEFERRED_SAVE_QUIET_MS without input, last page on the panel).
constexpr size_t MAX_SESSION_LOG_ENTRIES = ReadingStatsSidecar::kSessionCapacity;
constexpr size_t BOOK_CAP = ReadingStatsSlotFile::kEntryCount;
constexpr uint32_t STATS_RETENTION_DAYS = 366;
// How many days PAST the reference day a bucket may sit before the future-side
// prune treats it as bogus-clock garbage. Timezone presets span UTC-12..UTC+14,
// so a legitimate bucket can be up to 2 ordinals ahead of the reference.
constexpr uint32_t STATS_FUTURE_GRACE_DAYS = 2;

bool isLeapYear(const int year) { return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0); }

unsigned getDaysInMonth(const int year, const unsigned month) {
  static constexpr unsigned DAYS_PER_MONTH[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month == 2) {
    return isLeapYear(year) ? 29U : 28U;
  }
  if (month < 1 || month > 12) {
    return 30U;
  }
  return DAYS_PER_MONTH[month - 1];
}

uint8_t clampPercent(const uint8_t percent) { return std::min<uint8_t>(percent, 100); }

bool countsForStreak(const ReadingDayStats& day) { return day.readingMs >= getDailyReadingGoalMs(); }

std::string toLowerAscii(std::string value) {
  for (char& c : value) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return value;
}

bool isRootIfFoundPath(const std::string& normalizedPath) {
  if (normalizedPath.size() <= 1 || normalizedPath.front() != '/') {
    return false;
  }
  if (normalizedPath.find('/', 1) != std::string::npos) {
    return false;
  }

  const std::string lowerName = toLowerAscii(normalizedPath.substr(1));
  return lowerName == "if_found.txt" || lowerName == "if_found.txt.txt";
}

bool isIgnoredStatsPath(const std::string& path) {
  if (path.empty()) {
    return false;
  }

  std::string normalized = FsHelpers::normalisePath(path);
  if (normalized.empty()) {
    return false;
  }

  if (normalized.front() != '/') {
    normalized.insert(normalized.begin(), '/');
  }

  return normalized == "/ignore_stats" || normalized.rfind("/ignore_stats/", 0) == 0 || isRootIfFoundPath(normalized);
}

void normalizeReadingDays(std::vector<ReadingDayStats>& readingDays) {
  std::sort(readingDays.begin(), readingDays.end(), [](const ReadingDayStats& left, const ReadingDayStats& right) {
    return left.dayOrdinal < right.dayOrdinal;
  });

  std::vector<ReadingDayStats> mergedDays;
  mergedDays.reserve(readingDays.size());
  for (const auto& day : readingDays) {
    if (!mergedDays.empty() && mergedDays.back().dayOrdinal == day.dayOrdinal) {
      mergedDays.back().readingMs += day.readingMs;
    } else {
      mergedDays.push_back(day);
    }
  }

  readingDays = std::move(mergedDays);
}

void addReadingToDays(std::vector<ReadingDayStats>& days, const uint32_t dayOrdinal, const uint64_t readingMs) {
  if (dayOrdinal == 0 || readingMs == 0) {
    return;
  }

  auto it =
      std::lower_bound(days.begin(), days.end(), dayOrdinal,
                       [](const ReadingDayStats& day, const uint32_t ordinal) { return day.dayOrdinal < ordinal; });
  if (it == days.end() || it->dayOrdinal != dayOrdinal) {
    days.insert(it, ReadingDayStats{dayOrdinal, readingMs});
  } else {
    it->readingMs += readingMs;
  }
}

// Inverse of addReadingToDays: subtracts a previously-added amount, clamping at
// zero and dropping the day entry if it empties. Used when the active session's
// provisional day changes (async NTP lands mid-session) so we can move its time
// off the old day without double-counting.
void removeReadingFromDays(std::vector<ReadingDayStats>& days, const uint32_t dayOrdinal, const uint64_t readingMs) {
  if (dayOrdinal == 0 || readingMs == 0) {
    return;
  }

  auto it =
      std::lower_bound(days.begin(), days.end(), dayOrdinal,
                       [](const ReadingDayStats& day, const uint32_t ordinal) { return day.dayOrdinal < ordinal; });
  if (it == days.end() || it->dayOrdinal != dayOrdinal) {
    return;
  }
  it->readingMs -= std::min<uint64_t>(readingMs, it->readingMs);
  if (it->readingMs == 0) {
    days.erase(it);
  }
}

using ReadingStatsSlotFile::DocKey;

// The slot file's key for a book: the MD5 of the file's basename, as Witchhunt keys its history.
std::string docIdForPath(const std::string& path) {
  if (path.empty()) return "";
  return KOReaderDocumentId::calculateFromFilename(path);
}

bool keyOf(const ReadingBookStats& book, DocKey& key) { return ReadingStatsSlotFile::parseDocId(book.docId, key); }

// The newest `cap` days of a sorted vector.
void capDays(std::vector<ReadingDayStats>& days, const size_t cap) {
  if (days.size() > cap) days.erase(days.begin(), days.begin() + static_cast<std::ptrdiff_t>(days.size() - cap));
}

// Witchhunt's longest run of consecutive reading days (any reading counts), or `record` when longer.
uint16_t longestRunIn(const std::vector<ReadingDayStats>& days, const uint16_t record) {
  if (days.empty()) return record;
  uint16_t longest = std::max<uint16_t>(1, record);
  uint16_t run = 1;
  for (size_t i = 1; i < days.size(); ++i) {
    if (days[i].dayOrdinal == days[i - 1].dayOrdinal + 1) {
      run += 1;
      if (run > longest) longest = run;
    } else {
      run = 1;
    }
  }
  return longest;
}

// reading-stats.bin -> reading-stats.corrupt.bin: an unreadable file is kept for repair, never
// written over (see the 2026-11-26 loss in loadFromFile()).
std::string asidePathFor(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  const size_t dot = path.find_last_of('.');
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return path + ".corrupt";
  return path.substr(0, dot) + ".corrupt" + path.substr(dot);
}

bool setAside(const std::string& path) {
  if (!Storage.exists(path.c_str())) return true;
  const std::string aside = asidePathFor(path);
  Storage.remove(aside.c_str());
  if (!Storage.rename(path.c_str(), aside.c_str())) {
    LOG_ERR("RST", "%s unreadable and could not be set aside; left as is", path.c_str());
    return false;
  }
  LOG_ERR("RST", "%s unreadable; set aside as %s", path.c_str(), aside.c_str());
  return true;
}

// Our record into the slot's: milliseconds to seconds, the day ordinals narrowed to 16 bits, and
// the slot keeps only the newest 60 days (encodeSlot cuts).
void toSlotBook(const ReadingBookStats& book, BookReadingStats& out) {
  out = BookReadingStats{};
  out.docId = book.docId;
  out.title = book.title;
  out.author = book.author;
  out.totalSeconds = static_cast<uint32_t>(std::min<uint64_t>(book.totalReadingMs / 1000ULL, UINT32_MAX));
  out.pagesTurned = book.pagesTurned;
  out.sessions = book.sessions;
  out.firstReadEpoch = static_cast<time_t>(book.firstReadAt);
  out.lastReadEpoch = static_cast<time_t>(book.lastReadAt);
  out.progress = std::min<uint8_t>(book.lastProgressPercent, 100);
  out.finishedCount = book.completed ? std::max<uint16_t>(1, book.finishedCount) : book.finishedCount;
  out.lastFinishedEpoch = static_cast<time_t>(book.completedAt);
  out.days.reserve(book.readingDays.size());
  for (const auto& day : book.readingDays) {
    if (day.dayOrdinal == 0 || day.dayOrdinal > UINT16_MAX || day.readingMs == 0) continue;
    out.days.push_back({static_cast<uint16_t>(day.dayOrdinal),
                        static_cast<uint32_t>(std::min<uint64_t>(day.readingMs / 1000ULL, UINT32_MAX))});
  }
}

// The slot's record into ours. The fields the slot has no place for stay at their defaults for
// the sidecar to fill in.
void fromSlotBook(const BookReadingStats& in, ReadingBookStats& out) {
  out.docId = in.docId;
  out.title = in.title;
  out.author = in.author;
  out.totalReadingMs = static_cast<uint64_t>(in.totalSeconds) * 1000ULL;
  out.pagesTurned = in.pagesTurned;
  out.sessions = in.sessions;
  out.firstReadAt = in.firstReadEpoch > 0 ? static_cast<uint32_t>(in.firstReadEpoch) : 0;
  out.lastReadAt = in.lastReadEpoch > 0 ? static_cast<uint32_t>(in.lastReadEpoch) : 0;
  out.lastProgressPercent = in.progress;
  out.finishedCount = in.finishedCount;
  out.completed = in.finishedCount > 0;
  out.completedAt = in.lastFinishedEpoch > 0 ? static_cast<uint32_t>(in.lastFinishedEpoch) : 0;
  out.readingDays.clear();
  out.readingDays.reserve(in.days.size());
  for (const auto& day : in.days) {
    out.readingDays.push_back({day.dayIndex, static_cast<uint64_t>(day.seconds) * 1000ULL});
  }
}

ReadingStatsSidecar::Extras extrasOf(const ReadingBookStats& book, const DocKey& key) {
  ReadingStatsSidecar::Extras extras;
  extras.key = key;
  extras.legacyId = BookIdentity::isLegacyBookId(book.bookId);
  extras.contentBookId = extras.legacyId ? std::string() : book.bookId;
  extras.path = book.path;
  extras.coverBmpPath = book.coverBmpPath;
  extras.chapterTitle = book.chapterTitle;
  extras.chapterProgressPercent = book.chapterProgressPercent;
  extras.lastSessionMs = book.lastSessionMs;
  extras.completedAt = book.completedAt;
  return extras;
}

void applyExtras(const ReadingStatsSidecar::Extras& extras, ReadingBookStats& book) {
  book.path = extras.path;
  if (!book.path.empty()) book.knownPaths.push_back(book.path);
  book.bookId = extras.legacyId ? (book.path.empty() ? std::string() : "legacy:" + book.path) : extras.contentBookId;
  book.coverBmpPath = extras.coverBmpPath;
  book.chapterTitle = extras.chapterTitle;
  book.chapterProgressPercent = extras.chapterProgressPercent;
  book.lastSessionMs = extras.lastSessionMs;
  if (extras.completedAt != 0) book.completedAt = extras.completedAt;
}

bool containsString(const std::vector<std::string>& values, const std::string& value) {
  return !value.empty() && std::find(values.begin(), values.end(), value) != values.end();
}

void dedupeStrings(std::vector<std::string>& values) {
  values.erase(std::remove_if(values.begin(), values.end(), [](const std::string& value) { return value.empty(); }),
               values.end());
  std::sort(values.begin(), values.end());
  values.erase(std::unique(values.begin(), values.end()), values.end());
}
}  // namespace

ReadingTimeBucket readingTimeBucketForHour(const uint8_t hour) {
  if (hour >= 5 && hour < 12) {
    return ReadingTimeBucket::Morning;
  }
  if (hour >= 12 && hour < 17) {
    return ReadingTimeBucket::Afternoon;
  }
  if (hour >= 17 && hour < 21) {
    return ReadingTimeBucket::Evening;
  }
  return ReadingTimeBucket::Night;
}

ReadingStatsStore ReadingStatsStore::instance;

bool ReadingStatsStore::hasTimeOfDayData() const {
  for (const uint64_t bucket : timeOfDayMs) {
    if (bucket > 0) {
      return true;
    }
  }
  return false;
}

void ReadingStatsStore::refreshLegacyCounters() {
  totalReadingTimeSeconds = static_cast<uint32_t>(std::min<uint64_t>(getTotalReadingMs() / 1000ULL, UINT32_MAX));
  booksFinished = getBooksFinishedCount();
  totalSessions = static_cast<uint32_t>(std::min<size_t>(sessionLog.size(), static_cast<size_t>(UINT32_MAX)));
}

size_t ReadingStatsStore::findBookIndexByPath(const std::string& path) const {
  if (path.empty()) {
    return books.size();
  }

  const std::string normalizedPath = BookIdentity::normalizePath(path);
  for (size_t index = 0; index < books.size(); ++index) {
    const auto& book = books[index];
    if (book.path == normalizedPath || containsString(book.knownPaths, normalizedPath)) {
      return index;
    }
  }
  return books.size();
}

size_t ReadingStatsStore::findBookIndexByBookId(const std::string& bookId) const {
  if (bookId.empty()) {
    return books.size();
  }

  for (size_t index = 0; index < books.size(); ++index) {
    if (books[index].bookId == bookId) {
      return index;
    }
  }
  return books.size();
}

size_t ReadingStatsStore::findLegacyMergeCandidate(const std::string& path, const std::string& title,
                                                   const std::string& author) const {
  const std::string extension = BookIdentity::getFileExtensionLower(path);
  size_t candidateIndex = books.size();

  for (size_t index = 0; index < books.size(); ++index) {
    const auto& book = books[index];
    if (!BookIdentity::isLegacyBookId(book.bookId) && Storage.exists(book.path.c_str())) {
      continue;
    }
    if (title.empty() || book.title.empty() || book.title != title) {
      continue;
    }
    if (!author.empty() && !book.author.empty() && book.author != author) {
      continue;
    }
    if (!extension.empty() && BookIdentity::getFileExtensionLower(book.path) != extension) {
      continue;
    }

    if (candidateIndex != books.size()) {
      return books.size();
    }
    candidateIndex = index;
  }

  return candidateIndex;
}

void ReadingStatsStore::rememberBookPath(ReadingBookStats& book, const std::string& path) {
  const std::string normalizedPath = BookIdentity::normalizePath(path);
  if (normalizedPath.empty()) {
    return;
  }

  if (!containsString(book.knownPaths, normalizedPath)) {
    book.knownPaths.push_back(normalizedPath);
  }
  book.path = normalizedPath;
  dedupeStrings(book.knownPaths);

  // The slot key is the basename's hash: a renamed file moves the book to a new key, and the
  // old directory entry has to go at the next save or the book would be in the file twice.
  const std::string docId = docIdForPath(normalizedPath);
  if (docId != book.docId) {
    DocKey oldKey{};
    if (keyOf(book, oldKey)) removedKeys.push_back(oldKey);
    book.docId = docId;
    book.dirty = true;
  }
}

void ReadingStatsStore::rememberBookIdAlias(ReadingBookStats&, const std::string&) {}

void ReadingStatsStore::mergeBookInto(ReadingBookStats& primary, const ReadingBookStats& duplicate) {
  const uint32_t primaryLastReadAtBefore = primary.lastReadAt;

  if (primary.bookId.empty() ||
      (BookIdentity::isLegacyBookId(primary.bookId) && !BookIdentity::isLegacyBookId(duplicate.bookId))) {
    primary.bookId = duplicate.bookId;
  }

  if (!duplicate.path.empty() && !containsString(primary.knownPaths, duplicate.path)) {
    primary.knownPaths.push_back(duplicate.path);
  }
  for (const auto& knownPath : duplicate.knownPaths) {
    if (!containsString(primary.knownPaths, knownPath)) {
      primary.knownPaths.push_back(knownPath);
    }
  }
  dedupeStrings(primary.knownPaths);

  if ((!primary.path.empty() && !Storage.exists(primary.path.c_str()) && !duplicate.path.empty() &&
       Storage.exists(duplicate.path.c_str())) ||
      (!duplicate.path.empty() && duplicate.lastReadAt > primaryLastReadAtBefore)) {
    primary.path = duplicate.path;
  }

  if (primary.title.empty() || (!duplicate.title.empty() && duplicate.lastReadAt >= primary.lastReadAt)) {
    primary.title = duplicate.title;
  }
  if (primary.author.empty() || (!duplicate.author.empty() && duplicate.lastReadAt >= primary.lastReadAt)) {
    primary.author = duplicate.author;
  }
  if (primary.coverBmpPath.empty() || (!duplicate.coverBmpPath.empty() && duplicate.lastReadAt >= primary.lastReadAt)) {
    primary.coverBmpPath = duplicate.coverBmpPath;
  }
  if (primary.chapterTitle.empty() || (!duplicate.chapterTitle.empty() && duplicate.lastReadAt >= primary.lastReadAt)) {
    primary.chapterTitle = duplicate.chapterTitle;
  }

  primary.totalReadingMs += duplicate.totalReadingMs;
  primary.sessions += duplicate.sessions;
  primary.lastSessionMs = std::max(primary.lastSessionMs, duplicate.lastSessionMs);
  if (primary.firstReadAt == 0 || (duplicate.firstReadAt != 0 && duplicate.firstReadAt < primary.firstReadAt)) {
    primary.firstReadAt = duplicate.firstReadAt;
  }
  primary.lastReadAt = std::max(primary.lastReadAt, duplicate.lastReadAt);
  if (primary.completedAt == 0) {
    primary.completedAt = duplicate.completedAt;
  } else if (duplicate.completedAt != 0) {
    primary.completedAt = std::min(primary.completedAt, duplicate.completedAt);
  }
  if (duplicate.lastReadAt >= primary.lastReadAt) {
    primary.lastProgressPercent = duplicate.lastProgressPercent;
    primary.chapterProgressPercent = duplicate.chapterProgressPercent;
  } else {
    primary.lastProgressPercent = std::max(primary.lastProgressPercent, duplicate.lastProgressPercent);
    primary.chapterProgressPercent = std::max(primary.chapterProgressPercent, duplicate.chapterProgressPercent);
  }
  primary.completed = primary.completed || duplicate.completed;
  primary.pagesTurned += duplicate.pagesTurned;
  primary.finishedCount = static_cast<uint16_t>(
      std::min<uint32_t>(UINT16_MAX, static_cast<uint32_t>(primary.finishedCount) + duplicate.finishedCount));
  primary.readingDays.insert(primary.readingDays.end(), duplicate.readingDays.begin(), duplicate.readingDays.end());
  normalizeReadingDays(primary.readingDays);
  // The duplicate's slot entry goes; the merged book keeps the primary's key.
  if (!duplicate.docId.empty() && duplicate.docId != primary.docId) {
    DocKey key{};
    if (ReadingStatsSlotFile::parseDocId(duplicate.docId, key)) removedKeys.push_back(key);
  }
  if (primary.docId.empty()) primary.docId = duplicate.docId;
  primary.dirty = true;
}

void ReadingStatsStore::normalizeBook(ReadingBookStats& book) {
  if (book.bookId.empty()) {
    book.bookId = BookIdentity::resolveStableBookId(book.path);
  }
  if (book.path.empty() && !book.knownPaths.empty()) {
    book.path = book.knownPaths.front();
  }
  rememberBookPath(book, book.path);
  if (book.docId.empty()) book.docId = docIdForPath(book.path);
  normalizeReadingDays(book.readingDays);
}

void ReadingStatsStore::normalizeBooks() {
  for (auto& book : books) {
    normalizeBook(book);
  }

  for (size_t primaryIndex = 0; primaryIndex < books.size(); ++primaryIndex) {
    size_t duplicateIndex = primaryIndex + 1;
    while (duplicateIndex < books.size()) {
      if (!books[primaryIndex].bookId.empty() && books[primaryIndex].bookId == books[duplicateIndex].bookId) {
        mergeBookInto(books[primaryIndex], books[duplicateIndex]);
        books.erase(books.begin() + static_cast<std::ptrdiff_t>(duplicateIndex));
        continue;
      }
      ++duplicateIndex;
    }
  }
}

size_t ReadingStatsStore::getOrCreateBookIndex(const std::string& path, const std::string& title,
                                               const std::string& author, const std::string& coverBmpPath,
                                               const std::string& preferredBookId) {
  const std::string normalizedPath = BookIdentity::normalizePath(path);
  const std::string resolvedBookId =
      !preferredBookId.empty() ? preferredBookId : BookIdentity::resolveStableBookId(normalizedPath);

  size_t index = findBookIndexByPath(normalizedPath);
  if (index == books.size() && !resolvedBookId.empty()) {
    index = findBookIndexByBookId(resolvedBookId);
  }
  if (index == books.size()) {
    index = findLegacyMergeCandidate(normalizedPath, title, author);
  }

  if (index == books.size()) {
    ReadingBookStats book;
    book.bookId = resolvedBookId;
    book.path = normalizedPath;
    if (!normalizedPath.empty()) {
      book.knownPaths.push_back(normalizedPath);
    }
    book.title = title;
    book.author = author;
    book.coverBmpPath = coverBmpPath;
    book.docId = docIdForPath(normalizedPath);
    book.dirty = true;
    books.insert(books.begin(), std::move(book));
    evictPastBookCap();
    return 0;
  }

  auto& book = books[index];
  if (book.bookId.empty() ||
      (BookIdentity::isLegacyBookId(book.bookId) && !BookIdentity::isLegacyBookId(resolvedBookId))) {
    book.bookId = resolvedBookId;
    book.dirty = true;
  }
  rememberBookPath(book, normalizedPath);
  if (!title.empty() && book.title != title) {
    book.title = title;
    book.dirty = true;
  }
  if (!author.empty() && book.author != author) {
    book.author = author;
    book.dirty = true;
  }
  if (!coverBmpPath.empty() && book.coverBmpPath != coverBmpPath) {
    book.coverBmpPath = coverBmpPath;
    book.dirty = true;
  }
  return index;
}

const ReadingBookStats* ReadingStatsStore::findBook(const std::string& key) const {
  if (shouldIgnorePath(key)) {
    return nullptr;
  }

  const size_t pathIndex = findBookIndexByPath(key);
  if (pathIndex < books.size()) {
    return &books[pathIndex];
  }

  const size_t bookIdIndex = findBookIndexByBookId(key);
  return bookIdIndex < books.size() ? &books[bookIdIndex] : nullptr;
}

const ReadingBookStats* ReadingStatsStore::findMatchingBookForPath(const std::string& path, const std::string& title,
                                                                   const std::string& author) const {
  if (shouldIgnorePath(path)) {
    return nullptr;
  }

  if (const auto* exactBook = findBook(path)) {
    return exactBook;
  }

  const std::string resolvedBookId = BookIdentity::calculateContentBookId(path);
  if (!resolvedBookId.empty()) {
    const size_t bookIdIndex = findBookIndexByBookId(resolvedBookId);
    if (bookIdIndex < books.size()) {
      return &books[bookIdIndex];
    }
  }

  const size_t legacyIndex = findLegacyMergeCandidate(path, title, author);
  return legacyIndex < books.size() ? &books[legacyIndex] : nullptr;
}

ReadingDayStats& ReadingStatsStore::getOrCreateReadingDay(const uint32_t epochSeconds) {
  const uint32_t dayOrdinal = TimeUtils::getLocalDayOrdinal(epochSeconds);
  auto it =
      std::lower_bound(readingDays.begin(), readingDays.end(), dayOrdinal,
                       [](const ReadingDayStats& day, const uint32_t ordinal) { return day.dayOrdinal < ordinal; });
  if (it == readingDays.end() || it->dayOrdinal != dayOrdinal) {
    it = readingDays.insert(it, ReadingDayStats{dayOrdinal, 0});
  }
  return *it;
}

uint32_t ReadingStatsStore::getLatestKnownTimestamp() const {
  uint32_t latestTimestamp = APP_STATE.lastKnownValidTimestamp;
  for (const auto& book : books) {
    if (isClockValid(book.lastReadAt)) {
      latestTimestamp = std::max(latestTimestamp, book.lastReadAt);
    }
    if (isClockValid(book.completedAt)) {
      latestTimestamp = std::max(latestTimestamp, book.completedAt);
    }
    if (isClockValid(book.firstReadAt)) {
      latestTimestamp = std::max(latestTimestamp, book.firstReadAt);
    }
  }
  return latestTimestamp;
}

uint32_t ReadingStatsStore::getReferenceTimestamp(const uint32_t preferredTimestamp,
                                                  const uint32_t bookTimestamp) const {
  if (isClockValid(preferredTimestamp)) {
    return preferredTimestamp;
  }

  const uint32_t currentValidTimestamp = TimeUtils::getCurrentValidTimestamp();
  if (isClockValid(currentValidTimestamp)) {
    return currentValidTimestamp;
  }

  if (isClockValid(APP_STATE.lastKnownValidTimestamp)) {
    return APP_STATE.lastKnownValidTimestamp;
  }

  const uint32_t latestKnownTimestamp = getLatestKnownTimestamp();
  if (isClockValid(latestKnownTimestamp)) {
    return latestKnownTimestamp;
  }

  return isClockValid(bookTimestamp) ? bookTimestamp : 0;
}

uint32_t ReadingStatsStore::getReferenceDayOrdinal() const {
  const uint32_t referenceTimestamp = getReferenceTimestamp(TimeUtils::getAuthoritativeTimestamp());
  if (isClockValid(referenceTimestamp)) {
    return TimeUtils::getLocalDayOrdinal(referenceTimestamp);
  }
  if (!readingDays.empty()) {
    return readingDays.back().dayOrdinal;
  }
  return 0;
}

void ReadingStatsStore::updateBookReadTimestamp(ReadingBookStats& book, const uint32_t preferredTimestamp) {
  const uint32_t referenceTimestamp = getReferenceTimestamp(preferredTimestamp, book.lastReadAt);
  if (!isClockValid(referenceTimestamp)) {
    return;
  }

  if (book.firstReadAt == 0) {
    book.firstReadAt = referenceTimestamp;
  }
  book.lastReadAt = referenceTimestamp;
}

void ReadingStatsStore::touchBook(const size_t index) {
  if (index == 0 || index >= books.size()) {
    return;
  }

  ReadingBookStats book = books[index];
  books.erase(books.begin() + static_cast<std::ptrdiff_t>(index));
  books.insert(books.begin(), std::move(book));

  if (activeSession.active) {
    if (activeSession.bookIndex == index) {
      activeSession.bookIndex = 0;
    } else if (activeSession.bookIndex < index) {
      activeSession.bookIndex++;
    }
  }
}

bool ReadingStatsStore::isClockValid(const uint32_t epochSeconds) { return TimeUtils::isClockValid(epochSeconds); }

bool ReadingStatsStore::shouldIgnorePath(const std::string& path) { return isIgnoredStatsPath(path); }

void ReadingStatsStore::appendSessionLogEntry(const uint32_t dayOrdinal, const uint32_t sessionMs,
                                              const std::string& bookId, const uint8_t endProgressPercent) {
  // dayOrdinal == 0 is a valid "no date yet" sentinel since v7 — the user can
  // assign a date from the Sessions UI later. Reject only zero-length entries.
  if (sessionMs == 0) {
    return;
  }

  ReadingSessionLogEntry entry;
  entry.dayOrdinal = dayOrdinal;
  entry.sessionMs = sessionMs;
  entry.bookId = bookId;
  entry.endProgressPercent = endProgressPercent;
  sessionLog.push_back(std::move(entry));
  if (sessionLog.size() > MAX_SESSION_LOG_ENTRIES) {
    sessionLog.erase(sessionLog.begin(),
                     sessionLog.begin() + static_cast<std::ptrdiff_t>(sessionLog.size() - MAX_SESSION_LOG_ENTRIES));
  }
}

bool ReadingStatsStore::convertLegacyReadingDaysToUnassigned() {
  std::vector<ReadingDayStats> bookTotals;
  for (const auto& book : books) {
    for (const auto& day : book.readingDays) {
      addReadingToDays(bookTotals, day.dayOrdinal, day.readingMs);
    }
  }

  std::vector<ReadingDayStats> legacyTotals = legacyReadingDays;
  normalizeReadingDays(legacyTotals);

  std::vector<ReadingDayStats> unassignedDays;
  unassignedDays.reserve(legacyTotals.size());
  for (const auto& legacyDay : legacyTotals) {
    if (legacyDay.dayOrdinal == 0 || legacyDay.readingMs == 0) {
      continue;
    }

    uint64_t assignedMs = 0;
    auto it =
        std::lower_bound(bookTotals.begin(), bookTotals.end(), legacyDay.dayOrdinal,
                         [](const ReadingDayStats& day, const uint32_t ordinal) { return day.dayOrdinal < ordinal; });
    if (it != bookTotals.end() && it->dayOrdinal == legacyDay.dayOrdinal) {
      assignedMs = it->readingMs;
    }

    if (legacyDay.readingMs > assignedMs) {
      unassignedDays.push_back(ReadingDayStats{legacyDay.dayOrdinal, legacyDay.readingMs - assignedMs});
    }
  }

  const auto sameDays = [](const std::vector<ReadingDayStats>& left, const std::vector<ReadingDayStats>& right) {
    if (left.size() != right.size()) {
      return false;
    }
    for (size_t index = 0; index < left.size(); ++index) {
      if (left[index].dayOrdinal != right[index].dayOrdinal || left[index].readingMs != right[index].readingMs) {
        return false;
      }
    }
    return true;
  };

  const bool changed = !sameDays(legacyReadingDays, unassignedDays);
  legacyReadingDays = std::move(unassignedDays);
  return changed;
}

uint32_t ReadingStatsStore::resolveCurrentMonthReferenceDayOrdinal() const {
  // Do not attempt NTP sync here: loadFromFile() runs during boot before
  // lwIP/tcpip is guaranteed to be initialized, which can trigger
  // `tcpip_callback ... (Invalid mbox)` assert and reboot loops.
  return getReferenceDayOrdinal();
}

bool ReadingStatsStore::pruneToCurrentMonth(const uint32_t referenceDayOrdinal) {
  if (referenceDayOrdinal == 0) {
    return false;
  }

  const uint32_t retentionStartOrdinal =
      (referenceDayOrdinal >= (STATS_RETENTION_DAYS - 1)) ? (referenceDayOrdinal - (STATS_RETENTION_DAYS - 1)) : 1;

  // Days are only ever bucketed from a live valid clock (flushActiveSessionToBuckets),
  // but referenceDayOrdinal can come from a stale fallback (APP_STATE.lastKnownValidTimestamp,
  // book timestamps) on a boot where the clock hasn't synced yet. A session that crossed
  // local midnight just before such a boot then sits one day "in the future" relative to
  // the stale reference, and pruning it destroys legitimately-recorded reading time.
  // Only prune future-dated days when the clock is valid RIGHT NOW, and even then keep a
  // grace window for timezone changes; otherwise leave the future side alone (it gets
  // re-checked on the next prune after the clock syncs).
  const uint32_t futureLimitOrdinal =
      isClockValid(TimeUtils::getCurrentValidTimestamp()) ? referenceDayOrdinal + STATS_FUTURE_GRACE_DAYS : UINT32_MAX;

  auto keepDay = [retentionStartOrdinal, futureLimitOrdinal](const ReadingDayStats& stats) {
    return stats.dayOrdinal >= retentionStartOrdinal && stats.dayOrdinal <= futureLimitOrdinal;
  };

  bool changed = false;

  // The window, then the slot file's cap: the newest `cap` days stay. Totals are their own
  // record and are never recomputed from what is left.
  auto pruneDaysVector = [&keepDay](std::vector<ReadingDayStats>& days, const size_t cap) {
    const size_t before = days.size();
    days.erase(
        std::remove_if(days.begin(), days.end(),
                       [&keepDay](const ReadingDayStats& stats) { return !keepDay(stats) || stats.readingMs == 0; }),
        days.end());
    capDays(days, cap);
    return days.size() != before;
  };

  if (pruneDaysVector(legacyReadingDays, SIZE_MAX)) changed = true;
  for (auto& book : books) {
    if (pruneDaysVector(book.readingDays, ReadingStatsSlotFile::kBookDayCapacity)) {
      book.dirty = true;
      changed = true;
    }
  }
  // The record streak may live in the aggregate days about to go: measure before trimming.
  if (readingDays.size() > ReadingStatsSlotFile::kGlobalDayCapacity) {
    longestStreakRecord = longestRunIn(readingDays, longestStreakRecord);
  }
  if (pruneDaysVector(readingDays, ReadingStatsSlotFile::kGlobalDayCapacity)) changed = true;

  const size_t sessionLogBefore = sessionLog.size();
  sessionLog.erase(std::remove_if(sessionLog.begin(), sessionLog.end(),
                                  [retentionStartOrdinal, futureLimitOrdinal](const ReadingSessionLogEntry& entry) {
                                    // dayOrdinal == 0 is the "no date yet" sentinel: keep these regardless of the
                                    // retention window so the user can still assign them a date from the Sessions UI.
                                    // (Total count is still bounded by MAX_SESSION_LOG_ENTRIES in
                                    // appendSessionLogEntry.)
                                    return entry.dayOrdinal != 0 && (entry.dayOrdinal < retentionStartOrdinal ||
                                                                     entry.dayOrdinal > futureLimitOrdinal);
                                  }),
                   sessionLog.end());
  if (sessionLogBefore != sessionLog.size()) {
    changed = true;
  }

  if (changed) {
    invalidateSummaryCache();
    refreshLegacyCounters();
  }

  return changed;
}
void ReadingStatsStore::rebuildAggregatedReadingDays() {
  readingDays = legacyReadingDays;
  normalizeReadingDays(readingDays);

  for (const auto& book : books) {
    for (const auto& day : book.readingDays) {
      addReadingToDays(readingDays, day.dayOrdinal, day.readingMs);
    }
  }
}

bool ReadingStatsStore::removeIgnoredBooks() {
  const size_t originalCount = books.size();
  books.erase(std::remove_if(books.begin(), books.end(),
                             [](const ReadingBookStats& book) { return shouldIgnorePath(book.path); }),
              books.end());
  return books.size() != originalCount;
}

void ReadingStatsStore::invalidateSummaryCache() { summaryCache.valid = false; }

void ReadingStatsStore::markDirty() {
  dirty = true;
  invalidateSummaryCache();
}

bool ReadingStatsStore::shouldSaveDeferred() const {
  if (!dirty) {
    return false;
  }
  if (!activeSession.active) {
    return true;
  }
  return lastSaveMs == 0 || (millis() - lastSaveMs) >= DEFERRED_SAVE_INTERVAL_MS;
}

bool ReadingStatsStore::persistToFile() const {
  Storage.mkdir("/.crosspoint");
  const bool whole = rewriteAll || !Storage.exists(READING_STATS_SLOT_FILE);
  std::vector<size_t> changed;
  changed.reserve(whole ? books.size() : 4);
  for (size_t i = 0; i < books.size(); ++i) {
    if (whole || books[i].dirty) changed.push_back(i);
  }
  // The sidecar head remembers the figures the mirror will carry, so the next boot can tell
  // CrossInk's reading from ours. The mirror itself is written later (flushCrossInkMirror, at
  // sleep), so until then the head may be ahead of CrossInk's file. That direction is safe: the
  // boot absorb only counts a CrossInk total *above* the head, so our own reading is never
  // counted twice. With the setting off neither moves, and the two stay in step.
  const bool mirrorOn = SETTINGS.crossInkStatsSync != 0;
  if (mirrorOn) {
    crossInkMirroredSeconds = static_cast<uint32_t>(std::min<uint64_t>(lifetimeReadingMs / 1000ULL, UINT32_MAX));
    crossInkMirroredDay = readingDays.empty() ? 0 : readingDays.back().dayOrdinal;
  }
  const unsigned long tmW = millis();  // GOHOME-TIMING
  const bool saved = whole ? writeFreshSlotFiles() : writeChangedSlots();
  const unsigned long tmM = millis();  // GOHOME-TIMING
  if (saved) {
    dirty = false;
    lastSaveMs = millis();
    if (mirrorOn) {
      crossInkPending = true;
      if (whole) crossInkPendingAll = true;
      for (const size_t i : changed) {
        if (crossInkPendingAll) break;
        const std::string& path = books[i].path;
        if (std::find(crossInkPendingPaths.begin(), crossInkPendingPaths.end(), path) == crossInkPendingPaths.end()) {
          if (crossInkPendingPaths.empty()) crossInkPendingPaths.reserve(4);  // usually the one open book
          crossInkPendingPaths.push_back(path);
        }
      }
    }
  }
  LOG_INF("TIMING", "persist %s slots %lu ms (%u books)", whole ? "whole" : "changed", tmM - tmW,
          (unsigned)changed.size());  // GOHOME-TIMING
  return saved;
}

void ReadingStatsStore::mirrorToCrossInk(const std::vector<size_t>& bookIndices) const {
  CrossInkStatsMirror::GlobalRecord existing;
  if (CrossInkStatsMirror::readGlobal(existing) == CrossInkStatsMirror::ReadResult::NewerFormat) {
    LOG_ERR("RST", "CrossInk stats are from a newer build; not mirrored");
    return;
  }
  CrossInkStatsMirror::GlobalRecord global;
  global.totalSessions = lifetimeSessions;
  global.totalReadingSeconds = crossInkMirroredSeconds;
  global.totalPagesTurned = totalPagesRead;
  for (size_t i = 0; i < READING_TIME_BUCKET_COUNT; ++i) {
    global.timeOfDaySeconds[i] = static_cast<uint32_t>(std::min<uint64_t>(timeOfDayMs[i] / 1000ULL, UINT32_MAX));
  }
  for (const auto& book : books) {
    if (book.completed) global.completedBooks++;
  }
  for (const auto& day : readingDays) {
    if (day.dayOrdinal == 0 || day.readingMs == 0) continue;
    // Monday = 0, as CrossInk's readingStatsDayOfWeekIndex counts; day ordinal 0 was a Thursday.
    global.dayOfWeekSeconds[(day.dayOrdinal + 3) % 7] +=
        static_cast<uint32_t>(std::min<uint64_t>(day.readingMs / 1000ULL, UINT32_MAX));
    if (day.dayOrdinal > CrossInkStatsMirror::kDayIndexOffset) {
      global.markHistory(day.dayOrdinal - CrossInkStatsMirror::kDayIndexOffset);
    }
  }
  global.longestStreak = longestRunIn(readingDays, longestStreakRecord);
  if (!CrossInkStatsMirror::writeGlobal(global)) {
    LOG_ERR("RST", "Could not write %s", CrossInkStatsMirror::kGlobalPath);
  }

  for (const size_t index : bookIndices) {
    if (index >= books.size()) continue;
    const ReadingBookStats& book = books[index];
    const std::string cacheDir = CrossInkStatsMirror::bookCacheDir(book.path);
    if (cacheDir.empty()) continue;  // no folder on the card to keep it in
    CrossInkStatsMirror::BookRecord theirs;
    if (CrossInkStatsMirror::readBook(cacheDir, theirs) == CrossInkStatsMirror::ReadResult::NewerFormat) continue;
    CrossInkStatsMirror::BookRecord record;
    record.sessionCount = static_cast<uint16_t>(std::min<uint32_t>(book.sessions, UINT16_MAX));
    record.totalReadingSeconds = static_cast<uint32_t>(std::min<uint64_t>(book.totalReadingMs / 1000ULL, UINT32_MAX));
    record.totalPagesTurned = book.pagesTurned;
    record.isCompleted = book.completed;
    // CrossInk's own pace figures and manual dates survive a round trip untouched.
    record.avgSecondsPerForwardPage = theirs.avgSecondsPerForwardPage;
    record.paceSampleCount = theirs.paceSampleCount;
    record.estimatedTimeLeftSeconds = theirs.estimatedTimeLeftSeconds;
    record.startDateManual = theirs.startDateManual;
    record.finishedDateManual = theirs.finishedDateManual;
    record.startDay = theirs.startDateManual
                          ? theirs.startDay
                          : (book.firstReadAt != 0 ? TimeUtils::getLocalDayOrdinal(book.firstReadAt) : 0);
    record.finishedDay = theirs.finishedDateManual
                             ? theirs.finishedDay
                             : (book.completedAt != 0 ? TimeUtils::getLocalDayOrdinal(book.completedAt) : 0);
    record.timeOfDaySeconds = theirs.timeOfDaySeconds;  // we keep no per-book split; theirs stays
    for (const auto& day : book.readingDays) {
      if (day.dayOrdinal == 0) continue;
      record.dayOfWeekSeconds[(day.dayOrdinal + 3) % 7] +=
          static_cast<uint32_t>(std::min<uint64_t>(day.readingMs / 1000ULL, UINT32_MAX));
    }
    if (!CrossInkStatsMirror::writeBook(cacheDir, record)) {
      LOG_ERR("RST", "Could not write CrossInk stats for %s", book.title.c_str());
    }
  }
}

void ReadingStatsStore::flushCrossInkMirror() const {
  if (!crossInkPending) return;
  if (SETTINGS.crossInkStatsSync == 0) {  // switched off since the save: drop what was owed
    crossInkPending = crossInkPendingAll = false;
    crossInkPendingPaths.clear();
    return;
  }
  const unsigned long started = millis();
  std::vector<size_t> indices;
  indices.reserve(crossInkPendingAll ? books.size() : crossInkPendingPaths.size());
  for (size_t i = 0; i < books.size(); ++i) {
    if (crossInkPendingAll || std::find(crossInkPendingPaths.begin(), crossInkPendingPaths.end(), books[i].path) !=
                                  crossInkPendingPaths.end()) {
      indices.push_back(i);
    }
  }
  mirrorToCrossInk(indices);
  crossInkPending = crossInkPendingAll = false;
  crossInkPendingPaths.clear();
  crossInkPendingPaths.shrink_to_fit();
  LOG_INF("RST", "CrossInk mirror written: %u book(s), %lu ms", static_cast<unsigned>(indices.size()),
          millis() - started);
}

bool ReadingStatsStore::absorbCrossInkMirror() {
  CrossInkStatsMirror::GlobalRecord global;
  if (CrossInkStatsMirror::readGlobal(global) != CrossInkStatsMirror::ReadResult::Ok) return false;
  if (global.totalReadingSeconds <= crossInkMirroredSeconds) return false;  // nothing read under CrossInk

  // The days CrossInk marked after the mirror's last day are where its reading went; it keeps
  // no seconds per day, so the time is split evenly across them.
  std::vector<uint32_t> days;
  for (uint32_t bit = 0; bit < CrossInkStatsMirror::kHistoryDays && bit <= global.historyAnchorDay; ++bit) {
    const uint32_t crossInkDay = global.historyAnchorDay - bit;
    if (!global.historyHas(crossInkDay)) continue;
    const uint32_t ordinal = crossInkDay + CrossInkStatsMirror::kDayIndexOffset;
    if (ordinal > crossInkMirroredDay) days.push_back(ordinal);
  }
  if (days.empty()) {
    const uint32_t today = getReferenceDayOrdinal();
    if (today != 0) days.push_back(today);
  }
  std::sort(days.begin(), days.end());
  const uint32_t lastDay = days.empty() ? 0 : days.back();
  const uint32_t lastDayEpoch = lastDay == 0 ? 0 : lastDay * 86400U + 43200U;

  uint64_t creditedMs = 0;
  auto credit = [&](ReadingBookStats* book, const uint64_t ms) {
    if (ms == 0) return;
    creditedMs += ms;
    lifetimeReadingMs += ms;
    if (book != nullptr) {
      book->totalReadingMs += ms;
      book->dirty = true;
    }
    const uint64_t perDay = days.empty() ? 0 : ms / days.size();
    uint64_t left = ms;
    for (size_t i = 0; i < days.size(); ++i) {
      const uint64_t share = i + 1 == days.size() ? left : perDay;
      left -= share;
      addReadingToDays(readingDays, days[i], share);
      if (book != nullptr) addReadingToDays(book->readingDays, days[i], share);
    }
  };

  const uint64_t deltaGlobalMs = static_cast<uint64_t>(global.totalReadingSeconds - crossInkMirroredSeconds) * 1000ULL;
  uint32_t sessionsSeen = 0;
  for (auto& book : books) {
    const std::string cacheDir = CrossInkStatsMirror::bookCacheDir(book.path);
    CrossInkStatsMirror::BookRecord theirs;
    if (CrossInkStatsMirror::readBook(cacheDir, theirs) != CrossInkStatsMirror::ReadResult::Ok) continue;
    const uint64_t oursMs = book.totalReadingMs;
    const uint64_t theirsMs = static_cast<uint64_t>(theirs.totalReadingSeconds) * 1000ULL;
    if (theirsMs > oursMs + 999ULL) {
      const uint64_t delta = std::min(theirsMs - oursMs, deltaGlobalMs - std::min(deltaGlobalMs, creditedMs));
      credit(&book, delta);
      if (lastDayEpoch != 0 && book.lastReadAt < lastDayEpoch) book.lastReadAt = lastDayEpoch;
      if (book.firstReadAt == 0 && lastDayEpoch != 0) book.firstReadAt = lastDayEpoch;
    }
    if (theirs.sessionCount > book.sessions) {
      const uint32_t more = theirs.sessionCount - book.sessions;
      book.sessions += more;
      sessionsSeen += more;
      book.dirty = true;
    }
    if (theirs.isCompleted && !book.completed) {
      book.completed = true;
      if (book.finishedCount == 0) book.finishedCount = 1;
      if (book.completedAt == 0) {
        book.completedAt = theirs.finishedDay != 0 ? theirs.finishedDay * 86400U + 43200U : lastDayEpoch;
      }
      book.dirty = true;
    }
  }
  // Reading in books we have no record of (started under CrossInk): the time still counts for
  // the days and the totals, just under no book.
  if (creditedMs < deltaGlobalMs) credit(nullptr, deltaGlobalMs - creditedMs);
  if (global.totalSessions > lifetimeSessions + sessionsSeen) {
    sessionsSeen += global.totalSessions - (lifetimeSessions + sessionsSeen);
  }
  lifetimeSessions += sessionsSeen;
  for (size_t i = 0; i < READING_TIME_BUCKET_COUNT; ++i) {
    const uint64_t theirs = static_cast<uint64_t>(global.timeOfDaySeconds[i]) * 1000ULL;
    if (theirs > timeOfDayMs[i]) timeOfDayMs[i] = theirs;
  }
  LOG_INF("RST", "Absorbed %lu s read under CrossInk across %u day(s)",
          static_cast<unsigned long>(creditedMs / 1000ULL), static_cast<unsigned>(days.size()));
  invalidateSummaryCache();
  markDirty();
  return true;
}
void ReadingStatsStore::rebuildSummaryCache() const {
  SummaryCache cache;
  cache.referenceDayOrdinal = getReferenceDayOrdinal();
  cache.goalReadingMs = getDailyReadingGoalMs();

  // The lifetime total is its own record (an evicted book's time stays in it), not the sum of
  // the books the cap still holds.
  cache.totalReadingMs = lifetimeReadingMs;
  for (const auto& book : books) {
    if (book.completed) {
      cache.booksFinishedCount++;
    }
  }
  if (cache.referenceDayOrdinal != 0) {
    const uint32_t start7DayOrdinal = (cache.referenceDayOrdinal >= 6) ? (cache.referenceDayOrdinal - 6) : 0;
    const uint32_t start30DayOrdinal = (cache.referenceDayOrdinal >= 29) ? (cache.referenceDayOrdinal - 29) : 0;

    std::vector<uint32_t> eligibleDays;
    eligibleDays.reserve(readingDays.size());

    for (const auto& day : readingDays) {
      if (day.dayOrdinal == cache.referenceDayOrdinal) {
        cache.todayReadingMs = day.readingMs;
      }
      if (day.dayOrdinal >= start7DayOrdinal && day.dayOrdinal <= cache.referenceDayOrdinal) {
        cache.recent7ReadingMs += day.readingMs;
      }
      if (day.dayOrdinal >= start30DayOrdinal && day.dayOrdinal <= cache.referenceDayOrdinal) {
        cache.recent30ReadingMs += day.readingMs;
      }
      if (countsForStreak(day)) {
        eligibleDays.push_back(day.dayOrdinal);
      }
    }

    const ReadingStreaks::Result streaks =
        ReadingStreaks::compute(eligibleDays.data(), eligibleDays.size(), cache.referenceDayOrdinal);
    cache.maxStreakDays = streaks.maxDays;
    cache.currentStreakDays = streaks.currentDays;
  }

  cache.valid = true;
  summaryCache = cache;
}

void ReadingStatsStore::beginSession(const std::string& path, const std::string& title, const std::string& author,
                                     const std::string& coverBmpPath, const uint8_t progressPercent,
                                     const std::string& chapterTitle, const uint8_t chapterProgressPercent) {
  ensureLoaded();  // first stats user after a boot that resumed straight into the reader
  if (path.empty()) {
    return;
  }

  if (activeSession.active) {
    endSession();
  }

  // Tracking switched off is handled exactly like an ignored path: no active
  // session, so noteActivity / updateProgress / endSession all fall through
  // their "no session" guards and nothing is recorded, saved or pushed.
  if (!SETTINGS.trackReadingStats || shouldIgnorePath(path)) {
    activeSession = {};
    lastSessionSnapshot = {};
    return;
  }

  if (pruneToCurrentMonth(resolveCurrentMonthReferenceDayOrdinal())) {
    markDirty();
  }

  const std::string resolvedBookId = BookIdentity::resolveStableBookId(path);
  size_t index = getOrCreateBookIndex(path, title, author, coverBmpPath, resolvedBookId);
  touchBook(index);

  auto& book = books[0];
  activeSession.startProgressPercent = book.lastProgressPercent;
  activeSession.startCompleted = book.completed;
  // Wall-clock start for the CrossPoint Sync session journal; 0 = no clock.
  {
    const uint32_t now = TimeUtils::getCurrentValidTimestamp();
    activeSession.startedAtTimestamp = TimeUtils::isClockValid(now) ? now : 0;
  }
  if (progressPercent > 0) {
    book.lastProgressPercent = clampPercent(progressPercent);
    if (book.lastProgressPercent >= 100) {
      book.completed = true;
    }
  }
  if (!chapterTitle.empty()) {
    book.chapterTitle = chapterTitle;
  }
  if (chapterProgressPercent > 0) {
    book.chapterProgressPercent = clampPercent(chapterProgressPercent);
  }

  updateBookReadTimestamp(book, TimeUtils::getAuthoritativeTimestamp());

  activeSession.active = true;
  activeSession.bookIndex = 0;
  activeSession.lastInteractionMs = millis();
  activeSession.accumulatedMs = 0;
  activeSession.bucketedDay = 0;
  activeSession.bucketedMs = 0;
  activeSession.bucketedDayMs = 0;
  activeSession.bucketedAtTimestamp = 0;
  activeSession.bucketedAtMillis = 0;
  activeSession.startProgressRebased = false;

  markDirty();
}

void ReadingStatsStore::noteActivity() {
  if (!activeSession.active || activeSession.bookIndex >= books.size()) {
    return;
  }

  const unsigned long nowMs = millis();
  const unsigned long elapsedMs = nowMs - activeSession.lastInteractionMs;
  const unsigned long creditedMs = std::min(elapsedMs, MAX_READING_GAP_MS);

  if (creditedMs > 0) {
    auto& book = books[activeSession.bookIndex];
    book.totalReadingMs += creditedMs;
    lifetimeReadingMs += creditedMs;
    book.dirty = true;
    activeSession.accumulatedMs += creditedMs;
    updateBookReadTimestamp(book, getReferenceTimestamp(TimeUtils::getAuthoritativeTimestamp(), book.lastReadAt));
    // Checkpoint the session into the per-day buckets as it accrues, so an
    // ungraceful shutdown (battery death / crash before endSession) loses at most
    // what the deferred save had not yet written.
    // Reading across local midnight is split between the two days; a resolved
    // day that changes because the clock was corrected moves the session
    // instead, so a mid-session NTP sync can't scatter it across days.
    flushActiveSessionToBuckets();
    markDirty();
  }

  activeSession.lastInteractionMs = nowMs;
  // No save here: this runs on the page-turn path, ahead of the render.
  // tickActiveSession() persists it once the page is drawn.
}

void ReadingStatsStore::flushActiveSessionToBuckets() {
  if (!activeSession.active || activeSession.bookIndex >= books.size()) {
    return;
  }

  // Only a genuinely valid wall clock (freshly synced this boot, or preserved in
  // the RTC across deep sleep) gets a day. While it's invalid the time stays in
  // book.totalReadingMs / accumulatedMs and is finalized as an "unknown session"
  // at endSession — we never guess a day from stale timestamps.
  const uint32_t sessionTimestamp = TimeUtils::getCurrentValidTimestamp();
  const uint32_t day = isClockValid(sessionTimestamp) ? TimeUtils::getLocalDayOrdinal(sessionTimestamp) : 0;
  if (day == 0) {
    return;
  }

  // Time-of-day is credited to the bucket the clock is in right now, for
  // whatever accrued since the last checkpoint. Heartbeats are a minute apart,
  // so a session that spans a boundary splits across the two buckets within a
  // minute of the real crossing. Done before the accumulated == bucketed early
  // return below so it tracks its own watermark.
  uint8_t localHour = 0;
  if (activeSession.accumulatedMs > activeSession.todBucketedMs &&
      TimeUtils::getLocalHour(sessionTimestamp, localHour)) {
    const size_t bucket = static_cast<size_t>(readingTimeBucketForHour(localHour));
    timeOfDayMs[bucket] += activeSession.accumulatedMs - activeSession.todBucketedMs;
    activeSession.todBucketedMs = activeSession.accumulatedMs;
  }

  if (activeSession.accumulatedMs == activeSession.bucketedMs) {
    return;
  }

  auto& book = books[activeSession.bookIndex];
  const unsigned long nowMs = millis();
  const uint64_t deltaMs = activeSession.accumulatedMs - activeSession.bucketedMs;
  const auto addToDay = [&](const uint32_t toDay, const uint64_t ms) {
    addReadingToDays(book.readingDays, toDay, ms);
    addReadingToDays(readingDays, toDay, ms);
  };

  // The wall clock moved forward by the same amount as the uptime counter since
  // the last checkpoint: the day changed because time passed, not because the
  // clock was set or corrected. Two minutes of slack for RTC/NTP drift.
  const bool clockAdvancedWithUptime = [&] {
    if (activeSession.bucketedDay == 0 || sessionTimestamp < activeSession.bucketedAtTimestamp) {
      return false;
    }
    const uint64_t wallMs = static_cast<uint64_t>(sessionTimestamp - activeSession.bucketedAtTimestamp) * 1000ULL;
    const uint64_t uptimeMs = nowMs - activeSession.bucketedAtMillis;
    const uint64_t driftMs = wallMs > uptimeMs ? wallMs - uptimeMs : uptimeMs - wallMs;
    return driftMs <= 2UL * 60UL * 1000UL;
  }();

  if (day == activeSession.bucketedDay) {
    // Same day as last checkpoint — just add what accrued since.
    addToDay(day, deltaMs);
    activeSession.bucketedDayMs += deltaMs;
  } else if (day == activeSession.bucketedDay + 1 && clockAdvancedWithUptime) {
    // Read across local midnight: what accrued since the last checkpoint ends
    // now, so the part after midnight (at most the time elapsed since it) goes
    // to the new day and the rest stays on the old one. Earlier checkpoints are
    // left where they are. Heartbeats are a minute apart, so the split lands
    // within a minute of the real crossing.
    uint64_t afterMidnightMs = deltaMs;
    uint32_t secondsSinceMidnight = 0;
    if (TimeUtils::getSecondsSinceLocalMidnight(sessionTimestamp, secondsSinceMidnight)) {
      afterMidnightMs = std::min<uint64_t>(deltaMs, static_cast<uint64_t>(secondsSinceMidnight) * 1000ULL);
    }
    addToDay(activeSession.bucketedDay, deltaMs - afterMidnightMs);
    addToDay(day, afterMidnightMs);
    activeSession.bucketedDayMs = afterMidnightMs;
  } else {
    // Resolved day changed because the clock did (NTP landed, the date was set,
    // or this is the first valid checkpoint): move the time filed under the old
    // day onto the new one, so a correction can't scatter the session.
    removeReadingFromDays(book.readingDays, activeSession.bucketedDay, activeSession.bucketedDayMs);
    removeReadingFromDays(readingDays, activeSession.bucketedDay, activeSession.bucketedDayMs);
    activeSession.bucketedDayMs += deltaMs;
    addToDay(day, activeSession.bucketedDayMs);
  }

  activeSession.bucketedDay = day;
  activeSession.bucketedMs = activeSession.accumulatedMs;
  activeSession.bucketedAtTimestamp = sessionTimestamp;
  activeSession.bucketedAtMillis = nowMs;
}

void ReadingStatsStore::tickActiveSession(const bool quiet) {
  if (!activeSession.active || activeSession.bookIndex >= books.size()) {
    return;
  }

  const unsigned long nowMs = millis();
  if ((nowMs - activeSession.lastInteractionMs) >= SESSION_HEARTBEAT_MS) {
    noteActivity();
  }

  if (quiet && shouldSaveDeferred()) {
    saveToFile();
  }
}

void ReadingStatsStore::resumeSession() {
  if (!activeSession.active) {
    return;
  }
  activeSession.lastInteractionMs = millis();
}

void ReadingStatsStore::updateProgress(const uint8_t progressPercent, const bool completed,
                                       const std::string& chapterTitle, const uint8_t chapterProgressPercent) {
  if (!activeSession.active || activeSession.bookIndex >= books.size()) {
    return;
  }

  auto& book = books[activeSession.bookIndex];
  const uint8_t clampedBookProgress = clampPercent(progressPercent);
  const uint8_t clampedChapterProgress = clampPercent(chapterProgressPercent);

  // The session's first progress report is the reader announcing its restored
  // position (sent right after the opening render), not reading progress.
  // Rebase the session start to it, so a stale startProgressPercent — e.g. a
  // fresh stats entry after a wipe reads 0% while the book resumes at 30% —
  // doesn't turn the restore jump into an absurdly fast pace in the session
  // snapshot (which the sleep-screen / stats-detail time-left estimates use).
  // Must run before the no-change early return below: in the normal case the
  // restored position equals lastProgressPercent and we'd otherwise bail first.
  if (!activeSession.startProgressRebased) {
    activeSession.startProgressRebased = true;
    activeSession.startProgressPercent = clampedBookProgress;
  }

  const bool progressChanged = book.lastProgressPercent != clampedBookProgress;
  const bool chapterTitleChanged = !chapterTitle.empty() && book.chapterTitle != chapterTitle;
  const bool chapterProgressChanged = book.chapterProgressPercent != clampedChapterProgress;
  const bool completionChanged = !book.completed && (completed || clampedBookProgress >= 100);

  if (!progressChanged && !chapterTitleChanged && !chapterProgressChanged && !completionChanged) {
    return;
  }

  book.lastProgressPercent = clampedBookProgress;
  if (!chapterTitle.empty()) {
    book.chapterTitle = chapterTitle;
  }
  book.chapterProgressPercent = clampedChapterProgress;
  if (completed || clampedBookProgress >= 100) {
    book.completed = true;
    if (book.finishedCount == 0) book.finishedCount = 1;
  }

  updateBookReadTimestamp(book, TimeUtils::getAuthoritativeTimestamp());
  if (completionChanged && book.completedAt == 0) {
    book.completedAt = book.lastReadAt;
  }

  book.dirty = true;
  markDirty();
  // No save here: readers report progress around page turns. tickActiveSession()
  // persists it once the page is drawn; endSession() always does.
}

bool ReadingStatsStore::updateBookMetadata(const std::string& path, const std::string& title, const std::string& author,
                                           const std::string& coverBmpPath) {
  if (shouldIgnorePath(path)) {
    return false;
  }

  const size_t index = findBookIndexByPath(path);
  if (index >= books.size()) {
    return false;
  }
  auto it = books.begin() + static_cast<std::ptrdiff_t>(index);

  bool changed = false;
  if (!title.empty() && it->title != title) {
    it->title = title;
    changed = true;
  }
  if (!author.empty() && it->author != author) {
    it->author = author;
    changed = true;
  }
  if (!coverBmpPath.empty() && it->coverBmpPath != coverBmpPath) {
    it->coverBmpPath = coverBmpPath;
    changed = true;
  }

  if (changed) {
    it->dirty = true;
    markDirty();
    if (shouldSaveDeferred()) {
      saveToFile();
    }
  }
  return changed;
}

bool ReadingStatsStore::updateBookPath(const std::string& oldKey, const std::string& newPath, const std::string& title,
                                       const std::string& author, const std::string& coverBmpPath,
                                       const std::string& bookId) {
  const std::string normalizedNewPath = BookIdentity::normalizePath(newPath);
  if (normalizedNewPath.empty() || shouldIgnorePath(normalizedNewPath)) {
    return false;
  }

  size_t index = findBookIndexByPath(oldKey);
  if (index >= books.size() && !bookId.empty()) {
    index = findBookIndexByBookId(bookId);
  }
  if (index >= books.size()) {
    return false;
  }

  auto& book = books[index];
  if (!bookId.empty() &&
      (book.bookId.empty() || (BookIdentity::isLegacyBookId(book.bookId) && !BookIdentity::isLegacyBookId(bookId)))) {
    book.bookId = bookId;
  }

  rememberBookPath(book, oldKey);
  rememberBookPath(book, normalizedNewPath);
  // Keep the just-ended session pointing at the book (the sleep screen matches it by path).
  if (lastSessionSnapshot.valid && lastSessionSnapshot.bookId == book.bookId) {
    lastSessionSnapshot.path = book.path;
  }
  if (!title.empty()) {
    book.title = title;
  }
  if (!author.empty()) {
    book.author = author;
  }
  if (!coverBmpPath.empty()) {
    book.coverBmpPath = coverBmpPath;
  }

  book.dirty = true;
  markDirty();
  saveToFile();
  return true;
}

bool ReadingStatsStore::removeBook(const std::string& path) {
  const size_t index = findBookIndexByPath(path);
  if (index >= books.size()) {
    return false;
  }

  auto it = books.begin() + static_cast<std::ptrdiff_t>(index);
  const size_t removedIndex = index;
  // As if the book had never been read: its figures come back out of the lifetime totals and
  // the aggregate days, and its directory entry is cleared at the next save.
  takeBookOutOfAggregate(*it);
  lifetimeReadingMs -= std::min(lifetimeReadingMs, it->totalReadingMs);
  lifetimeSessions -= std::min(lifetimeSessions, it->sessions);
  lifetimePagesTurned -= std::min(lifetimePagesTurned, it->pagesTurned);
  DocKey key{};
  if (keyOf(*it, key)) removedKeys.push_back(key);
  books.erase(it);

  if (activeSession.active) {
    if (activeSession.bookIndex == removedIndex) {
      activeSession = {};
    } else if (activeSession.bookIndex > removedIndex) {
      activeSession.bookIndex--;
    }
  }

  markDirty();
  saveToFile();
  return true;
}

void ReadingStatsStore::endSession(const bool allowBackgroundSync) {
  if (!activeSession.active || activeSession.bookIndex >= books.size()) {
    lastSessionSnapshot = {};
    activeSession = {};
    return;
  }

  noteActivity();
  unsigned long tmLast = millis();         // GOHOME-TIMING
  auto tm = [&tmLast](const char* step) {  // GOHOME-TIMING
    const unsigned long now = millis();
    LOG_INF("TIMING", "endSession %-12s %4lu ms", step, now - tmLast);
    tmLast = now;
  };

  auto& book = books[activeSession.bookIndex];
  const bool countedSession = activeSession.accumulatedMs >= SETTINGS.getMinSessionMs();
  const uint32_t sessionMs = (activeSession.accumulatedMs > static_cast<uint64_t>(UINT32_MAX))
                                 ? UINT32_MAX
                                 : static_cast<uint32_t>(activeSession.accumulatedMs);

  // Final checkpoint: settle any remainder into the per-day bucket and read back
  // the day the session ended on (a session read across midnight has its time
  // split between the days, but is logged once, under the day it ended), or 0
  // if the clock never became valid this session
  // — in which case it's an "unknown session" the user dates later from the
  // Sessions UI (its time stays in book.totalReadingMs until then).
  flushActiveSessionToBuckets();
  const uint32_t dayOrdinal = activeSession.bucketedDay;
  markDirty();
  tm("buckets");  // GOHOME-TIMING

  book.dirty = true;
  if (countedSession) {
    book.sessions++;
    lifetimeSessions++;
    book.lastSessionMs = sessionMs;
    // Always record the session — even with an invalid clock. dayOrdinal=0 is
    // the "no date yet" sentinel; bookId pins which book it was so the editor
    // can apply the credit to the right book's per-day bucket once dated.
    appendSessionLogEntry(dayOrdinal, sessionMs, book.bookId, book.lastProgressPercent);
    tm("sessionLog");  // GOHOME-TIMING
    // Queued on the card for the next Sync Books (no-op unless Sync Reading
    // Stats is on); one small append per counted session, never a network call.
    // Positions in permille from the whole-percent figures the store keeps: the
    // start is the session's rebased first position (the reader's restored
    // place, see updateProgress), the end the book's latest.
    const auto permille = [](const uint8_t percent) {
      return percent <= 100 ? static_cast<int16_t>(percent * 10) : SessionJournal::UNKNOWN_PROGRESS;
    };
    SessionJournal::record(book.path, activeSession.startedAtTimestamp, sessionMs,
                           activeSession.startProgressRebased ? permille(activeSession.startProgressPercent)
                                                              : SessionJournal::UNKNOWN_PROGRESS,
                           permille(book.lastProgressPercent));
    tm("journal");  // GOHOME-TIMING
  }

  lastSessionSnapshot.valid = true;
  lastSessionSnapshot.serial = ++sessionSerialCounter;
  lastSessionSnapshot.bookId = book.bookId;
  lastSessionSnapshot.path = book.path;
  lastSessionSnapshot.sessionMs = sessionMs;
  lastSessionSnapshot.counted = countedSession;
  lastSessionSnapshot.completedThisSession = !activeSession.startCompleted && book.completed;
  lastSessionSnapshot.startProgressPercent = activeSession.startProgressPercent;
  lastSessionSnapshot.endProgressPercent = book.lastProgressPercent;

  activeSession = {};
  if (pruneToCurrentMonth(resolveCurrentMonthReferenceDayOrdinal())) {
    markDirty();
  }
  refreshLegacyCounters();
  tm("prune");  // GOHOME-TIMING
  saveToFile();
  tm("save");  // GOHOME-TIMING

#if CROSSPOINT_HARDCOVER_AUTO_SYNC
  // The session is on SD; mirror the book's progress to Hardcover in the
  // background. Skipped for a glance too short to count, unless it finished the
  // book. Looked up by path because the prune above may have rewritten `books`.
  if (allowBackgroundSync && (lastSessionSnapshot.counted || lastSessionSnapshot.completedThisSession)) {
    if (const ReadingBookStats* synced = findBook(lastSessionSnapshot.path)) {
      HardcoverSync::onSessionWritten(*synced);
    }
  }
#endif
  tm("hardcover");  // GOHOME-TIMING
}

bool ReadingStatsStore::adjustBookReadingTime(const std::string& path, const uint32_t dayOrdinal,
                                              const int32_t deltaMs) {
  if (dayOrdinal == 0 || deltaMs == 0) {
    return false;
  }

  const size_t index = findBookIndexByPath(path);
  if (index >= books.size()) {
    return false;
  }

  auto& book = books[index];
  if (deltaMs > 0) {
    const uint64_t addedMs = static_cast<uint64_t>(deltaMs);
    addReadingToDays(book.readingDays, dayOrdinal, addedMs);
    addReadingToDays(readingDays, dayOrdinal, addedMs);
    book.totalReadingMs += addedMs;
    lifetimeReadingMs += addedMs;
  } else {
    const uint64_t requestedRemoveMs = static_cast<uint64_t>(-deltaMs);
    auto it =
        std::lower_bound(book.readingDays.begin(), book.readingDays.end(), dayOrdinal,
                         [](const ReadingDayStats& day, const uint32_t ordinal) { return day.dayOrdinal < ordinal; });
    if (it == book.readingDays.end() || it->dayOrdinal != dayOrdinal || it->readingMs < requestedRemoveMs ||
        book.totalReadingMs < requestedRemoveMs) {
      return false;
    }
    it->readingMs -= requestedRemoveMs;
    if (it->readingMs == 0) {
      book.readingDays.erase(it);
    }
    book.totalReadingMs -= requestedRemoveMs;
    removeReadingFromDays(readingDays, dayOrdinal, requestedRemoveMs);
    lifetimeReadingMs -= std::min(lifetimeReadingMs, requestedRemoveMs);
  }

  book.dirty = true;
  markDirty();
  return saveToFile();
}

bool ReadingStatsStore::editSessionDate(const size_t index, const uint32_t newDayOrdinal) {
  // newDayOrdinal == 0 (unassign) isn't supported — the user always picks a
  // real date in the editor.
  if (newDayOrdinal == 0 || index >= sessionLog.size()) {
    return false;
  }
  auto& session = sessionLog[index];
  if (session.dayOrdinal == newDayOrdinal) {
    return false;
  }

  // Sessions migrated from v6 may have no bookId if no book had reading on
  // that day. Without a bookId we can't move per-book reading time, so the
  // edit would only relabel the session without affecting any stats — refuse
  // and let the UI surface that.
  if (session.bookId.empty()) {
    return false;
  }

  ReadingBookStats* book = nullptr;
  for (auto& candidate : books) {
    if (candidate.bookId == session.bookId) {
      book = &candidate;
      break;
    }
  }
  if (book == nullptr) {
    return false;
  }

  const uint64_t sessionMs = session.sessionMs;
  const uint32_t oldDay = session.dayOrdinal;

  // Subtract from the old day. For sessions that came in with dayOrdinal=0
  // (clock invalid at endSession), the day-bucket was never populated, so
  // there is nothing to subtract — only the add-side runs.
  if (oldDay != 0) {
    auto it =
        std::lower_bound(book->readingDays.begin(), book->readingDays.end(), oldDay,
                         [](const ReadingDayStats& day, const uint32_t ordinal) { return day.dayOrdinal < ordinal; });
    if (it != book->readingDays.end() && it->dayOrdinal == oldDay) {
      const uint64_t removeMs = std::min(sessionMs, it->readingMs);
      it->readingMs -= removeMs;
      if (it->readingMs == 0) {
        book->readingDays.erase(it);
      }
    }
  }

  // Add to the new day. When the old day was 0, this also closes the gap
  // between book.totalReadingMs (which already credited the session via
  // noteActivity) and sum(book.readingDays).
  addReadingToDays(book->readingDays, newDayOrdinal, sessionMs);

  // If we were previously un-dated, the session's time wasn't reflected in
  // book.totalReadingMs's day-sum either — but it WAS in book.totalReadingMs
  // itself, so the sum now catches up without us touching totalReadingMs.
  // For reassignment between two real days, totalReadingMs is unchanged.

  session.dayOrdinal = newDayOrdinal;
  updateBookReadTimestamp(*book, getReferenceTimestamp(TimeUtils::getAuthoritativeTimestamp(), book->lastReadAt));

  // The aggregate moves with it; an undated session was never in a day, so only the add runs.
  if (oldDay != 0) removeReadingFromDays(readingDays, oldDay, sessionMs);
  addReadingToDays(readingDays, newDayOrdinal, sessionMs);
  book->dirty = true;
  markDirty();
  invalidateSummaryCache();
  refreshLegacyCounters();
  return saveToFile();
}

uint32_t ReadingStatsStore::getBooksFinishedCount() const {
  if (!summaryCache.valid || summaryCache.goalReadingMs != getDailyReadingGoalMs()) {
    rebuildSummaryCache();
  }
  return summaryCache.booksFinishedCount;
}

uint64_t ReadingStatsStore::getTotalReadingMs() const {
  if (!summaryCache.valid || summaryCache.goalReadingMs != getDailyReadingGoalMs()) {
    rebuildSummaryCache();
  }
  return summaryCache.totalReadingMs;
}

uint64_t ReadingStatsStore::getTodayReadingMs() const {
  if (!summaryCache.valid || summaryCache.referenceDayOrdinal != getReferenceDayOrdinal() ||
      summaryCache.goalReadingMs != getDailyReadingGoalMs()) {
    rebuildSummaryCache();
  }
  return summaryCache.todayReadingMs;
}

uint64_t ReadingStatsStore::getRecentReadingMs(const uint32_t days) const {
  if (days == 0) {
    return 0;
  }
  if (!summaryCache.valid || summaryCache.referenceDayOrdinal != getReferenceDayOrdinal() ||
      summaryCache.goalReadingMs != getDailyReadingGoalMs()) {
    rebuildSummaryCache();
  }
  if (days <= 7) {
    return summaryCache.recent7ReadingMs;
  }
  if (days <= 30) {
    return summaryCache.recent30ReadingMs;
  }

  if (readingDays.empty() || summaryCache.referenceDayOrdinal == 0) {
    return 0;
  }

  const uint32_t startDayOrdinal =
      (summaryCache.referenceDayOrdinal >= days - 1) ? (summaryCache.referenceDayOrdinal - (days - 1)) : 0;
  uint64_t totalMs = 0;
  for (const auto& day : readingDays) {
    if (day.dayOrdinal >= startDayOrdinal && day.dayOrdinal <= summaryCache.referenceDayOrdinal) {
      totalMs += day.readingMs;
    }
  }
  return totalMs;
}

uint32_t ReadingStatsStore::getCurrentStreakDays() const {
  if (!summaryCache.valid || summaryCache.referenceDayOrdinal != getReferenceDayOrdinal() ||
      summaryCache.goalReadingMs != getDailyReadingGoalMs()) {
    rebuildSummaryCache();
  }
  return summaryCache.currentStreakDays;
}

uint32_t ReadingStatsStore::getMaxStreakDays() const {
  if (!summaryCache.valid || summaryCache.goalReadingMs != getDailyReadingGoalMs()) {
    rebuildSummaryCache();
  }
  return summaryCache.maxStreakDays;
}

uint32_t ReadingStatsStore::getTotalSessionCount() const { return lifetimeSessions; }

uint64_t ReadingStatsStore::getAverageSessionMs() const {
  const uint32_t count = getTotalSessionCount();
  return count == 0 ? 0 : getTotalReadingMs() / count;
}

uint64_t ReadingStatsStore::getLongestSessionMs() const {
  uint64_t longest = 0;
  for (const auto& entry : sessionLog) {
    if (entry.sessionMs > longest) {
      longest = entry.sessionMs;
    }
  }
  return longest;
}

uint32_t ReadingStatsStore::getSessionsToday() const {
  const uint32_t today = getReferenceDayOrdinal();
  if (today == 0) {
    return 0;
  }
  uint32_t count = 0;
  for (const auto& entry : sessionLog) {
    if (entry.dayOrdinal == today) {
      ++count;
    }
  }
  return count;
}

uint32_t ReadingStatsStore::getDisplayTimestamp(bool* usedFallback) const {
  const uint32_t authoritativeTimestamp = TimeUtils::getAuthoritativeTimestamp();
  if (isClockValid(authoritativeTimestamp)) {
    if (usedFallback) {
      *usedFallback = false;
    }
    return authoritativeTimestamp;
  }

  const uint32_t currentValidTimestamp = TimeUtils::getCurrentValidTimestamp();
  if (isClockValid(currentValidTimestamp)) {
    if (usedFallback) {
      *usedFallback = true;
    }
    return currentValidTimestamp;
  }

  const uint32_t latestKnownTimestamp = getLatestKnownTimestamp();
  if (usedFallback) {
    *usedFallback = isClockValid(latestKnownTimestamp);
  }
  return latestKnownTimestamp;
}

void ReadingStatsStore::reset() {
  books.clear();
  legacyReadingDays.clear();
  readingDays.clear();
  sessionLog.clear();
  for (uint64_t& bucket : timeOfDayMs) {
    bucket = 0;
  }
  activeSession = {};
  lastSessionSnapshot = {};
  totalReadingTimeSeconds = 0;
  totalPagesRead = 0;
  booksFinished = 0;
  totalSessions = 0;
  lifetimeReadingMs = 0;
  lifetimeSessions = 0;
  lifetimePagesTurned = 0;
  longestStreakRecord = 0;
  removedKeys.clear();
  rewriteAll = true;
  markDirty();
  saveToFile();
}

bool ReadingStatsStore::exportToFile(const std::string& path) const {
  if (path.empty()) {
    return false;
  }
  return JsonSettingsIO::saveReadingStats(*this, path.c_str());
}

bool ReadingStatsStore::importFromFile(const std::string& path) {
  if (path.empty() || !Storage.exists(path.c_str())) {
    return false;
  }

  const bool loaded = JsonSettingsIO::loadReadingStatsFromFile(*this, path.c_str());
  if (!loaded) {
    return false;
  }

  adoptJsonHistory();
  const uint32_t latestKnownTimestamp = getLatestKnownTimestamp();
  if (!isClockValid(APP_STATE.lastKnownValidTimestamp) && isClockValid(latestKnownTimestamp)) {
    APP_STATE.lastKnownValidTimestamp = latestKnownTimestamp;
    APP_STATE.saveToFile();
  }
  markDirty();
  return saveToFile();
}

// A history that came in as JSON (the pre-slot-file reading_stats.json, or an export): the
// aggregate and the lifetime figures are what the file adds up to, every book gets its slot key,
// and both slot files go out fresh at the next save.
void ReadingStatsStore::adoptJsonHistory() {
  normalizeReadingDays(readingDays);
  normalizeBooks();
  removeIgnoredBooks();
  rebuildAggregatedReadingDays();
  lifetimeReadingMs = 0;
  lifetimeSessions = 0;
  lifetimePagesTurned = totalPagesRead;
  for (auto& book : books) {
    if (book.docId.empty()) book.docId = docIdForPath(book.path);
    lifetimeReadingMs += book.totalReadingMs;
    lifetimeSessions += book.sessions;
    lifetimePagesTurned += book.pagesTurned;
  }
  longestStreakRecord = longestRunIn(readingDays, 0);
  activeSession = {};
  lastSessionSnapshot = {};
  sessionSerialCounter = 0;
  if (sessionLog.size() > MAX_SESSION_LOG_ENTRIES) {
    sessionLog.erase(sessionLog.begin(),
                     sessionLog.begin() + static_cast<std::ptrdiff_t>(sessionLog.size() - MAX_SESSION_LOG_ENTRIES));
  }
  pruneToCurrentMonth(resolveCurrentMonthReferenceDayOrdinal());
  evictPastBookCap();
  removedKeys.clear();
  rewriteAll = true;
  invalidateSummaryCache();
  refreshLegacyCounters();
}

bool ReadingStatsStore::saveToFile() const {
  if (!dirty && Storage.exists(READING_STATS_SLOT_FILE)) {
    return true;
  }
  if (activeSession.active && !shouldSaveDeferred()) {
    return true;
  }
  return persistToFile();
}
void ReadingStatsStore::ensureLoaded() {
  if (!loadedThisBoot) loadFromFile();
}

bool ReadingStatsStore::loadFromFile() {
  loadedThisBoot = true;  // a missing or unreadable file is still "loaded": no retry per call
  // A create or an import cut short leaves only its temporary files, never half a history.
  for (const char* path : {READING_STATS_SLOT_FILE, READING_STATS_SIDECAR_FILE}) {
    const std::string tmpPath = std::string(path) + ".tmp";
    if (Storage.exists(tmpPath.c_str())) Storage.remove(tmpPath.c_str());
  }

  if (!Storage.exists(READING_STATS_SLOT_FILE)) {
    // The first boot after the slot files replaced the JSON: bring the history over once.
    return Storage.exists(READING_STATS_FILE_JSON) ? importLegacyJson() : false;
  }

  if (!loadSlotFiles()) {
    return false;
  }
  if (SETTINGS.crossInkStatsSync) absorbCrossInkMirror();

  normalizeBooks();
  for (auto& book : books) {
    if (shouldIgnorePath(book.path)) {
      takeBookOutOfAggregate(book);
      DocKey key{};
      if (keyOf(book, key)) removedKeys.push_back(key);
      markDirty();
    }
  }
  removeIgnoredBooks();
  if (pruneToCurrentMonth(resolveCurrentMonthReferenceDayOrdinal())) {
    markDirty();
  }
  const uint32_t latestKnownTimestamp = getLatestKnownTimestamp();
  if (!isClockValid(APP_STATE.lastKnownValidTimestamp) && isClockValid(latestKnownTimestamp)) {
    APP_STATE.lastKnownValidTimestamp = latestKnownTimestamp;
  }
  activeSession = {};
  lastSessionSnapshot = {};
  sessionSerialCounter = 0;
  invalidateSummaryCache();
  refreshLegacyCounters();
  if (dirty) {
    saveToFile();
  } else {
    lastSaveMs = millis();
  }
  return true;
}

bool ReadingStatsStore::importLegacyJson() {
  if (!JsonSettingsIO::loadReadingStatsFromFile(*this, READING_STATS_FILE_JSON)) {
    // As the JSON loader always did for a malformed file: set it aside, the history starts
    // afresh. Never written over: the previous loader's empty store overwrote a year of history
    // when the file outgrew the SD read ceiling (2026-11-26).
    setAside(READING_STATS_FILE_JSON);
    books.clear();
    readingDays.clear();
    legacyReadingDays.clear();
    sessionLog.clear();
    return false;
  }
  adoptJsonHistory();
  const uint32_t latestKnownTimestamp = getLatestKnownTimestamp();
  if (!isClockValid(APP_STATE.lastKnownValidTimestamp) && isClockValid(latestKnownTimestamp)) {
    APP_STATE.lastKnownValidTimestamp = latestKnownTimestamp;
  }
  markDirty();
  if (!writeFreshSlotFiles()) {
    LOG_ERR("RST", "Import of %s did not write; it is tried again at the next save", READING_STATS_FILE_JSON);
    return true;  // the history is in memory; the JSON stays until the slot files exist
  }
  dirty = false;
  lastSaveMs = millis();
  const std::string done = std::string(READING_STATS_FILE_JSON) + ".imported";
  Storage.remove(done.c_str());
  if (!Storage.rename(READING_STATS_FILE_JSON, done.c_str())) {
    LOG_ERR("RST", "Imported, but %s could not be renamed; it is ignored from now on", READING_STATS_FILE_JSON);
  }
  LOG_INF("RST", "Imported %s into %s (%u books)", READING_STATS_FILE_JSON, READING_STATS_SLOT_FILE,
          static_cast<unsigned>(books.size()));
  return true;
}

// ---- The slot files ---------------------------------------------------------------------------

void ReadingStatsStore::evictPastBookCap() {
  while (books.size() > BOOK_CAP) {
    // The least recently read goes, ties to less time; never the book just added (index 0, not yet
    // read) or the one being read.
    size_t victim = books.size();
    for (size_t i = 1; i < books.size(); ++i) {
      if (activeSession.active && i == activeSession.bookIndex) continue;
      if (victim == books.size() || books[i].lastReadAt < books[victim].lastReadAt ||
          (books[i].lastReadAt == books[victim].lastReadAt && books[i].totalReadingMs < books[victim].totalReadingMs)) {
        victim = i;
      }
    }
    if (victim == books.size()) break;
    LOG_INF("RST", "Book cap (%u) reached; dropping the least recently read: %s", static_cast<unsigned>(BOOK_CAP),
            books[victim].title.c_str());
    // Witchhunt leaves an evicted book's time in the totals: the history is capped, not rewritten.
    DocKey key{};
    if (keyOf(books[victim], key)) removedKeys.push_back(key);
    books.erase(books.begin() + static_cast<std::ptrdiff_t>(victim));
    if (activeSession.active && activeSession.bookIndex > victim) activeSession.bookIndex--;
  }
}

void ReadingStatsStore::takeBookOutOfAggregate(const ReadingBookStats& book) {
  for (const auto& day : book.readingDays) removeReadingFromDays(readingDays, day.dayOrdinal, day.readingMs);
}

namespace {

// The meta's totals from the store's figures: milliseconds to seconds, the newest 400 days.
void fillTotals(ReadingTotals& totals, const uint64_t lifetimeMs, const uint32_t sessions, const uint32_t pages,
                const uint16_t record, const std::vector<ReadingDayStats>& days) {
  totals.totalSeconds = static_cast<uint32_t>(std::min<uint64_t>(lifetimeMs / 1000ULL, UINT32_MAX));
  totals.totalSessions = sessions;
  totals.totalPagesTurned = pages;
  totals.longestStreak = longestRunIn(days, record);
  totals.globalDays.clear();
  const size_t first = days.size() > ReadingStatsSlotFile::kGlobalDayCapacity
                           ? days.size() - ReadingStatsSlotFile::kGlobalDayCapacity
                           : 0;
  totals.globalDays.reserve(days.size() - first);
  for (size_t i = first; i < days.size(); ++i) {
    if (days[i].dayOrdinal == 0 || days[i].dayOrdinal > UINT16_MAX || days[i].readingMs == 0) continue;
    totals.globalDays.push_back({static_cast<uint16_t>(days[i].dayOrdinal),
                                 static_cast<uint32_t>(std::min<uint64_t>(days[i].readingMs / 1000ULL, UINT32_MAX))});
  }
}

// The session log as the sidecar keeps it: the book named by its slot key.
void fillSessions(const std::vector<ReadingSessionLogEntry>& log, const std::vector<ReadingBookStats>& books,
                  std::vector<ReadingStatsSidecar::Session>& out) {
  out.clear();
  out.reserve(log.size());
  for (const auto& entry : log) {
    ReadingStatsSidecar::Session s;
    s.dayOrdinal = entry.dayOrdinal;
    s.sessionMs = entry.sessionMs;
    s.endProgress = entry.endProgressPercent;
    if (!entry.bookId.empty()) {
      for (const auto& book : books) {
        if (book.bookId == entry.bookId) {
          ReadingStatsSlotFile::parseDocId(book.docId, s.key);
          break;
        }
      }
    }
    out.push_back(s);
  }
}

bool isZeroKey(const DocKey& key) {
  for (const uint8_t b : key) {
    if (b != 0) return false;
  }
  return true;
}

// The two images every write needs: a book slot and its extras record. 1.6 KB, on the heap.
struct SlotImages {
  std::unique_ptr<uint8_t[]> book = makeUniqueNoThrow<uint8_t[]>(ReadingStatsSlotFile::kSlotSize);
  std::unique_ptr<uint8_t[]> extras = makeUniqueNoThrow<uint8_t[]>(ReadingStatsSidecar::kSlotSize);
  bool ok() const { return book && extras; }
};

// One book into slot `slot` of both files. No flush.
bool writeBookRecords(HalFile& main, HalFile& side, const ReadingBookStats& book, const DocKey& key, const uint8_t slot,
                      SlotImages& images) {
  BookReadingStats record;
  toSlotBook(book, record);
  ReadingStatsSlotFile::encodeSlot(key, record, images.book.get());
  if (!ReadingStatsSlotFile::writeSlot(main, slot, images.book.get())) return false;
  ReadingStatsSidecar::encodeExtras(extrasOf(book, key), images.extras.get());
  return ReadingStatsSidecar::writeSlot(side, slot, images.extras.get());
}

}  // namespace

bool ReadingStatsStore::writeFreshSlotFiles() const {
  [[maybe_unused]] const unsigned long started = millis();
  auto meta = ReadingStatsSlotFile::Meta::create();
  auto head = ReadingStatsSidecar::Head::create();
  SlotImages images;
  if (!meta || !head || !images.ok()) {
    LOG_ERR("RST", "OOM: no room to write the history; left as is");
    return false;
  }
  // The generation carries on from the file being replaced, so a Witchhunt list that cached the
  // old seq sees the change.
  uint32_t seq = 0;
  if (Storage.exists(READING_STATS_SLOT_FILE)) {
    FsFile old;
    uint8_t live = ReadingStatsSlotFile::kNoCopy;
    if (Storage.openFileForRead("RST", READING_STATS_SLOT_FILE, old) &&
        ReadingStatsSlotFile::loadMeta(old, *meta, live) == ReadingStatsSlotFile::Load::Ok) {
      seq = meta->seq();
    }
  }
  meta->clear();

  const std::string tmpMain = std::string(READING_STATS_SLOT_FILE) + ".tmp";
  const std::string tmpSide = std::string(READING_STATS_SIDECAR_FILE) + ".tmp";
  if (!ReadingStatsSlotFile::createZeroed(tmpMain.c_str()) || !ReadingStatsSidecar::createZeroed(tmpSide.c_str())) {
    Storage.remove(tmpMain.c_str());
    Storage.remove(tmpSide.c_str());
    return false;
  }
  bool written = true;
  {
    FsFile main;
    FsFile side;
    if (!Storage.openFileForUpdate("RST", tmpMain.c_str(), main) ||
        !Storage.openFileForUpdate("RST", tmpSide.c_str(), side)) {
      written = false;
    }
    for (size_t i = 0; written && i < books.size(); ++i) {
      DocKey key{};
      if (!keyOf(books[i], key)) {
        LOG_ERR("RST", "'%s' has no slot key; not written", books[i].title.c_str());
        continue;
      }
      if (meta->find(key) != ReadingStatsSlotFile::kEntryCount) {
        LOG_ERR("RST", "%s appears twice; the first kept", books[i].docId.c_str());
        continue;
      }
      const size_t index = meta->freeEntry();
      const uint8_t slot = meta->freeSlot();
      if (index == ReadingStatsSlotFile::kEntryCount || slot == ReadingStatsSlotFile::kNoSlot) break;  // past the cap
      written = writeBookRecords(main, side, books[i], key, slot, images);
      if (!written) break;
      BookReadingStats record;
      toSlotBook(books[i], record);
      meta->setEntry(index, ReadingStatsSlotFile::entryFor(key, record, slot));
    }
    if (written) {
      ReadingTotals totals;
      fillTotals(totals, lifetimeReadingMs, lifetimeSessions, totalPagesRead, longestStreakRecord, readingDays);
      written = meta->writeTotals(totals);
    }
    if (written) {
      meta->setSeq(seq + 1);
      meta->seal();
      written = ReadingStatsSlotFile::writeMeta(main, *meta, 0);
      main.flush();
      uint8_t live = ReadingStatsSlotFile::kNoCopy;
      const size_t count = meta->bookCount();
      written = written && ReadingStatsSlotFile::loadMeta(main, *meta, live) == ReadingStatsSlotFile::Load::Ok &&
                meta->bookCount() == count;
    }
    if (written) {
      head->clear();
      head->setSeq(1);
      head->setMainSeq(seq + 1);
      head->setMirrored(crossInkMirroredSeconds, crossInkMirroredDay);
      head->writeTimeOfDay(timeOfDayMs);
      std::vector<ReadingStatsSidecar::Session> sessions;
      fillSessions(sessionLog, books, sessions);
      head->writeSessions(sessions);
      head->seal();
      written = ReadingStatsSidecar::writeHead(side, *head, 0);
      side.flush();
    }
  }
  if (!written) {
    LOG_ERR("RST", "Could not write the history; %s left as is", READING_STATS_SLOT_FILE);
    Storage.remove(tmpMain.c_str());
    Storage.remove(tmpSide.c_str());
    return false;
  }
  Storage.remove(READING_STATS_SLOT_FILE);
  Storage.remove(READING_STATS_SIDECAR_FILE);
  if (!Storage.rename(tmpMain.c_str(), READING_STATS_SLOT_FILE) ||
      !Storage.rename(tmpSide.c_str(), READING_STATS_SIDECAR_FILE)) {
    LOG_ERR("RST", "Could not put the new history in place");
    return false;
  }
  for (const auto& book : books) book.dirty = false;
  removedKeys.clear();
  rewriteAll = false;
  rewriteSidecar = false;
  LOG_INF("RST", "History written fresh: %u books in %lu ms", static_cast<unsigned>(meta->bookCount()),
          static_cast<unsigned long>(millis() - started));
  return true;
}

bool ReadingStatsStore::writeChangedSlots() const {
  [[maybe_unused]] const unsigned long started = millis();
  auto meta = ReadingStatsSlotFile::Meta::create();
  auto head = ReadingStatsSidecar::Head::create();
  SlotImages images;
  if (!meta || !head || !images.ok()) {
    LOG_ERR("RST", "OOM: no room to update the history; left as is");
    return false;
  }

  FsFile main;
  if (!Storage.openFileForUpdate("RST", READING_STATS_SLOT_FILE, main)) return false;
  uint8_t live = ReadingStatsSlotFile::kNoCopy;
  switch (ReadingStatsSlotFile::loadMeta(main, *meta, live)) {
    case ReadingStatsSlotFile::Load::IoError:
      return false;
    case ReadingStatsSlotFile::Load::Corrupt:
      // Nothing to update in place: the unreadable file is set aside and the history in memory
      // goes out whole.
      main.close();
      if (!setAside(READING_STATS_SLOT_FILE)) return false;
      setAside(READING_STATS_SIDECAR_FILE);
      return writeFreshSlotFiles();
    case ReadingStatsSlotFile::Load::Ok:
      break;
  }

  // The sidecar: in place when it reads, rebuilt whole when it does not.
  FsFile side;
  uint8_t sideLive = ReadingStatsSlotFile::kNoCopy;
  bool sideWhole = rewriteSidecar;
  if (!Storage.exists(READING_STATS_SIDECAR_FILE) ||
      !Storage.openFileForUpdate("RST", READING_STATS_SIDECAR_FILE, side) ||
      ReadingStatsSidecar::loadHead(side, *head, sideLive) != ReadingStatsSlotFile::Load::Ok) {
    side.close();
    setAside(READING_STATS_SIDECAR_FILE);
    if (!ReadingStatsSidecar::createZeroed(READING_STATS_SIDECAR_FILE) ||
        !Storage.openFileForUpdate("RST", READING_STATS_SIDECAR_FILE, side)) {
      return false;
    }
    head->clear();
    sideLive = 1;  // so the first head goes to copy 0
    sideWhole = true;
  }

  // Copy-on-write, one book at a time as Witchhunt does it: the book into a slot no entry refers
  // to, then the meta into the copy that is not the live one. Power lost before a meta is whole
  // leaves the live copy, which never referred to the new slot.
  auto commitMeta = [&]() {
    ReadingTotals totals;
    fillTotals(totals, lifetimeReadingMs, lifetimeSessions, totalPagesRead, longestStreakRecord, readingDays);
    if (!meta->writeTotals(totals)) return false;
    meta->setSeq(meta->seq() + 1);
    meta->seal();
    const uint8_t target = live == 0 ? 1 : 0;
    if (!ReadingStatsSlotFile::writeMeta(main, *meta, target)) return false;
    main.flush();
    live = target;
    return true;
  };

  bool metaChanged = false;
  for (const DocKey& key : removedKeys) {
    const size_t index = meta->find(key);
    if (index == ReadingStatsSlotFile::kEntryCount) continue;
    meta->setEntry(index, ReadingStatsSlotFile::Entry{});
    metaChanged = true;
  }

  unsigned booksWritten = 0;
  for (const auto& book : books) {
    if (!book.dirty) continue;
    DocKey key{};
    if (!keyOf(book, key)) {
      LOG_ERR("RST", "'%s' has no slot key; not written", book.title.c_str());
      continue;
    }
    size_t index = meta->find(key);
    const uint8_t slot = meta->freeSlot();
    if (slot == ReadingStatsSlotFile::kNoSlot) {
      LOG_ERR("RST", "No free slot; history left as is");
      return false;
    }
    if (index == ReadingStatsSlotFile::kEntryCount) {
      index = meta->freeEntry();
      if (index == ReadingStatsSlotFile::kEntryCount) {
        // Another firmware filled the directory since we loaded: the least recently read goes.
        ReadingStatsSlotFile::Entry worst;
        for (size_t i = 0; i < ReadingStatsSlotFile::kEntryCount; ++i) {
          const ReadingStatsSlotFile::Entry entry = meta->entry(i);
          if (!entry.used()) continue;
          if (index == ReadingStatsSlotFile::kEntryCount || entry.lastReadEpoch < worst.lastReadEpoch ||
              (entry.lastReadEpoch == worst.lastReadEpoch && entry.totalSeconds < worst.totalSeconds)) {
            index = i;
            worst = entry;
          }
        }
        if (index == ReadingStatsSlotFile::kEntryCount) return false;
      }
    }
    if (!writeBookRecords(main, side, book, key, slot, images)) return false;
    main.flush();  // on the card before any meta refers to it
    side.flush();
    BookReadingStats record;
    toSlotBook(book, record);
    meta->setEntry(index, ReadingStatsSlotFile::entryFor(key, record, slot));
    if (!commitMeta()) return false;
    metaChanged = false;
    ++booksWritten;
  }
  // Totals, days or a removal changed without a book record: the meta alone.
  if (metaChanged || booksWritten == 0) {
    if (!commitMeta()) return false;
  }

  if (sideWhole) {
    // Every book's extras at the slot the main file now holds it in.
    for (const auto& book : books) {
      DocKey key{};
      if (!keyOf(book, key)) continue;
      const size_t index = meta->find(key);
      if (index == ReadingStatsSlotFile::kEntryCount) continue;
      ReadingStatsSidecar::encodeExtras(extrasOf(book, key), images.extras.get());
      if (!ReadingStatsSidecar::writeSlot(side, meta->entry(index).slot, images.extras.get())) return false;
    }
    side.flush();
  }
  head->setSeq(head->seq() + 1);
  head->setMainSeq(meta->seq());
  head->setMirrored(crossInkMirroredSeconds, crossInkMirroredDay);
  head->writeTimeOfDay(timeOfDayMs);
  std::vector<ReadingStatsSidecar::Session> sessions;
  fillSessions(sessionLog, books, sessions);
  head->writeSessions(sessions);
  head->seal();
  if (!ReadingStatsSidecar::writeHead(side, *head, sideLive == 0 ? 1 : 0)) return false;
  side.flush();

  for (const auto& book : books) book.dirty = false;
  removedKeys.clear();
  rewriteSidecar = false;
  LOG_DBG("RST", "History updated: %u book(s) in %lu ms (free=%u largest=%u)", booksWritten,
          static_cast<unsigned long>(millis() - started), ESP.getFreeHeap(),
          heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_DEFAULT));
  return true;
}

bool ReadingStatsStore::loadSlotFiles() {
  books.clear();
  legacyReadingDays.clear();
  readingDays.clear();
  sessionLog.clear();
  for (uint64_t& bucket : timeOfDayMs) bucket = 0;
  removedKeys.clear();
  rewriteAll = false;
  rewriteSidecar = false;
  crossInkMirroredSeconds = 0;
  crossInkMirroredDay = 0;

  auto meta = ReadingStatsSlotFile::Meta::create();
  auto image = makeUniqueNoThrow<uint8_t[]>(std::max(ReadingStatsSlotFile::kSlotSize, ReadingStatsSidecar::kSlotSize));
  if (!meta || !image) {
    LOG_ERR("RST", "OOM: no room to read the history");
    return false;
  }

  {
    FsFile main;
    if (!Storage.openFileForRead("RST", READING_STATS_SLOT_FILE, main)) return false;
    uint8_t live = ReadingStatsSlotFile::kNoCopy;
    switch (ReadingStatsSlotFile::loadMeta(main, *meta, live)) {
      case ReadingStatsSlotFile::Load::IoError:
        LOG_ERR("RST", "Could not read %s", READING_STATS_SLOT_FILE);
        return false;
      case ReadingStatsSlotFile::Load::Corrupt:
        // Both meta copies fail: the file is kept for repair and the history starts empty, as
        // Witchhunt does. Never written over.
        main.close();
        setAside(READING_STATS_SLOT_FILE);
        setAside(READING_STATS_SIDECAR_FILE);
        return false;
      case ReadingStatsSlotFile::Load::Ok:
        break;
    }

    ReadingTotals totals;
    meta->readTotals(totals);
    lifetimeReadingMs = static_cast<uint64_t>(totals.totalSeconds) * 1000ULL;
    lifetimeSessions = totals.totalSessions;
    lifetimePagesTurned = totals.totalPagesTurned;
    totalPagesRead = totals.totalPagesTurned;
    longestStreakRecord = totals.longestStreak;
    readingDays.reserve(totals.globalDays.size());
    for (const auto& day : totals.globalDays) {
      readingDays.push_back({day.dayIndex, static_cast<uint64_t>(day.seconds) * 1000ULL});
    }

    books.reserve(meta->bookCount());
    for (size_t i = 0; i < ReadingStatsSlotFile::kEntryCount; ++i) {
      const ReadingStatsSlotFile::Entry entry = meta->entry(i);
      if (!entry.used()) continue;
      ReadingBookStats book;
      BookReadingStats record;
      DocKey key{};
      if (ReadingStatsSlotFile::readSlot(main, entry.slot, image.get()) &&
          ReadingStatsSlotFile::decodeSlot(image.get(), key, record) && key == entry.key) {
        fromSlotBook(record, book);
      } else {
        // A torn or damaged slot: the directory's figures survive, the rest is lost until the
        // book is next read, which writes a whole slot again.
        LOG_ERR("RST", "Slot %u fails its check; %s keeps only its directory figures",
                static_cast<unsigned>(entry.slot), ReadingStatsSlotFile::formatDocId(entry.key).c_str());
        book.docId = ReadingStatsSlotFile::formatDocId(entry.key);
        book.title = book.docId;
        book.totalReadingMs = static_cast<uint64_t>(entry.totalSeconds) * 1000ULL;
        book.lastProgressPercent = entry.progress;
        book.finishedCount = entry.finishedCount;
        book.completed = entry.finishedCount > 0;
        book.lastReadAt = entry.lastReadEpoch > 0 ? static_cast<uint32_t>(entry.lastReadEpoch) : 0;
        book.dirty = true;
      }
      books.push_back(std::move(book));
    }
  }

  // The sidecar: ours, so a card that came from Witchhunt has none, and one Witchhunt updated
  // may name other slots than ours did. A record counts only when its key is the slot's.
  bool sidecarOk = false;
  {
    FsFile side;
    auto head = ReadingStatsSidecar::Head::create();
    uint8_t live = ReadingStatsSlotFile::kNoCopy;
    if (head && Storage.exists(READING_STATS_SIDECAR_FILE) &&
        Storage.openFileForRead("RST", READING_STATS_SIDECAR_FILE, side)) {
      switch (ReadingStatsSidecar::loadHead(side, *head, live)) {
        case ReadingStatsSlotFile::Load::Ok:
          sidecarOk = true;
          break;
        case ReadingStatsSlotFile::Load::Corrupt:
          side.close();
          setAside(READING_STATS_SIDECAR_FILE);
          break;
        case ReadingStatsSlotFile::Load::IoError:
          break;
      }
    }
    if (sidecarOk) {
      head->readTimeOfDay(timeOfDayMs);
      crossInkMirroredSeconds = head->mirroredSeconds();
      crossInkMirroredDay = head->mirroredDay();
      if (head->mainSeq() != meta->seq()) {
        LOG_INF("RST", "History changed under the sidecar (seq %u vs %u): another firmware wrote it",
                static_cast<unsigned>(meta->seq()), static_cast<unsigned>(head->mainSeq()));
      }
      for (auto& book : books) {
        DocKey key{};
        if (!keyOf(book, key)) continue;
        const size_t index = meta->find(key);
        if (index == ReadingStatsSlotFile::kEntryCount) continue;
        ReadingStatsSidecar::Extras extras;
        if (ReadingStatsSidecar::readSlot(side, meta->entry(index).slot, image.get()) &&
            ReadingStatsSidecar::decodeExtras(image.get(), extras) && extras.key == key) {
          applyExtras(extras, book);
        }
      }
      std::vector<ReadingStatsSidecar::Session> sessions;
      head->readSessions(sessions);
      sessionLog.reserve(sessions.size());
      for (const auto& s : sessions) {
        ReadingSessionLogEntry entry;
        entry.dayOrdinal = s.dayOrdinal;
        entry.sessionMs = s.sessionMs;
        entry.endProgressPercent = s.endProgress;
        if (!isZeroKey(s.key)) {
          const std::string docId = ReadingStatsSlotFile::formatDocId(s.key);
          for (const auto& book : books) {
            if (book.docId == docId) {
              entry.bookId = book.bookId;
              break;
            }
          }
        }
        sessionLog.push_back(std::move(entry));
      }
    }
  }
  if (!sidecarOk) {
    LOG_INF("RST", "No readable sidecar; paths and the session log start empty");
    rewriteSidecar = true;
    markDirty();
  }
  // A book without its extras has no path and no content id: the slot key stands in for the id
  // until the book is opened here again, which fills both in.
  for (auto& book : books) {
    if (book.bookId.empty()) book.bookId = book.docId;
  }
  std::stable_sort(books.begin(), books.end(),
                   [](const ReadingBookStats& a, const ReadingBookStats& b) { return a.lastReadAt > b.lastReadAt; });
  LOG_DBG("RST", "History loaded: %u books, %u days, %u sessions", static_cast<unsigned>(books.size()),
          static_cast<unsigned>(readingDays.size()), static_cast<unsigned>(sessionLog.size()));
  return true;
}
bool ReadingStatsStore::releaseMemoryForNetwork() {
  LOG_DBG("RST", "Before network release: free=%u largest=%u", ESP.getFreeHeap(),
          heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_DEFAULT));

  if (activeSession.active) {
    endSession();
  }

  if (dirty && !saveToFile()) {
    LOG_ERR("RST", "Failed to save reading stats before network memory release");
    return false;
  }

  books.clear();
  shrinkToFit(books);
  legacyReadingDays.clear();
  shrinkToFit(legacyReadingDays);
  readingDays.clear();
  shrinkToFit(readingDays);
  sessionLog.clear();
  shrinkToFit(sessionLog);

  activeSession = {};
  lastSessionSnapshot = {};
  sessionSerialCounter = 0;
  lifetimeReadingMs = 0;
  lifetimeSessions = 0;
  lifetimePagesTurned = 0;
  longestStreakRecord = 0;
  removedKeys.clear();
  invalidateSummaryCache();
  dirty = false;
  lastSaveMs = millis();

  LOG_DBG("RST", "After network release: free=%u largest=%u", ESP.getFreeHeap(),
          heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_DEFAULT));
  return true;
}

bool ReadingStatsStore::reloadAfterNetwork() {
  if (!Storage.exists(READING_STATS_SLOT_FILE) && !Storage.exists(READING_STATS_FILE_JSON)) {
    return true;
  }

  const bool loaded = loadFromFile();
  if (!loaded) {
    LOG_ERR("RST", "Failed to reload reading stats after network operation");
  }
  return loaded;
}

void ReadingStatsStore::addReadingTime(const uint32_t seconds) {
  // Compatibility fallback when old call sites are still present.
  const uint64_t addedMs = static_cast<uint64_t>(seconds) * 1000ULL;
  if (addedMs == 0) {
    return;
  }
  const uint32_t referenceTimestamp = getReferenceTimestamp(TimeUtils::getAuthoritativeTimestamp());
  auto& day = getOrCreateReadingDay(referenceTimestamp);
  day.readingMs += addedMs;
  lifetimeReadingMs += addedMs;
  markDirty();
  refreshLegacyCounters();
}

void ReadingStatsStore::addPageTurns(const uint32_t count) { totalPagesRead += count; }

void ReadingStatsStore::addBookFinished() { booksFinished = std::min<uint32_t>(UINT32_MAX, booksFinished + 1); }

void ReadingStatsStore::addSession() { totalSessions = std::min<uint32_t>(UINT32_MAX, totalSessions + 1); }
