#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Returns the user-configured daily reading goal in milliseconds.
// Implemented in ReadingStatsStore.cpp; reads from CrossPointSettings.
uint64_t getDailyReadingGoalMs();

// Book progress at which the readers mark a book completed (short of 100% so
// back matter nobody pages through doesn't keep a book "in progress"). Also what
// Hardcover receives as Read.
inline constexpr int READING_COMPLETED_PERCENT = 95;

// Which part of the day a stretch of reading landed in. Boundaries match the
// CrossInk dashboard the "reader type" badge was ported from: Morning 05-12,
// Afternoon 12-17, Evening 17-21, Night otherwise.
enum class ReadingTimeBucket : uint8_t { Morning = 0, Afternoon, Evening, Night };
inline constexpr size_t READING_TIME_BUCKET_COUNT = 4;
ReadingTimeBucket readingTimeBucketForHour(uint8_t hour);

struct ReadingDayStats {
  uint32_t dayOrdinal = 0;
  uint64_t readingMs = 0;
};

struct ReadingBookStats {
  std::string bookId;
  // The book's key in the shared slot file (ReadingStatsSlotFile): the MD5 of the file's
  // basename as 32 lowercase hex, which is what Witchhunt keys its history by. Set from the path
  // when the book is first seen and carried when the file is renamed.
  std::string docId;
  std::string path;
  std::vector<std::string> knownPaths;
  std::string title;
  std::string author;
  std::string coverBmpPath;
  std::string chapterTitle;
  std::vector<ReadingDayStats> readingDays;
  uint64_t totalReadingMs = 0;
  uint32_t sessions = 0;
  uint32_t lastSessionMs = 0;
  uint32_t firstReadAt = 0;
  uint32_t lastReadAt = 0;
  uint32_t completedAt = 0;
  // Witchhunt's figures, carried so a card shared with it keeps them: forward page turns and the
  // number of times the book was marked finished (completed is finishedCount > 0 there).
  uint32_t pagesTurned = 0;
  uint16_t finishedCount = 0;
  uint8_t lastProgressPercent = 0;
  uint8_t chapterProgressPercent = 0;
  bool completed = false;
  // The slot on the card no longer matches: rewritten at the next save. Mutable because the save
  // path is const.
  mutable bool dirty = false;
};

struct ReadingSessionSnapshot {
  bool valid = false;
  uint32_t serial = 0;
  std::string bookId;
  std::string path;
  uint32_t sessionMs = 0;
  bool counted = false;
  bool completedThisSession = false;
  uint8_t startProgressPercent = 0;
  uint8_t endProgressPercent = 0;
};

struct ReadingSessionLogEntry {
  // 0 means "no date yet" — the clock was invalid at session-end and the user
  // hasn't manually assigned a date via the Sessions UI yet. Display this as
  // "Date not set" and let the user pick a date to reattribute the time.
  uint32_t dayOrdinal = 0;
  uint32_t sessionMs = 0;
  // Identifies which book this session belonged to. v6 sessions didn't store
  // this; loadReadingStats fills it in with a best-effort match (the book with
  // the most reading on that day). Empty when even best-effort can't guess.
  std::string bookId;
  // Book progress (0-100) when the session ended, so a day's progress can be
  // replayed to Hardcover. PROGRESS_UNKNOWN for sessions logged before this
  // was recorded. One byte: the entry pads to 36 bytes, ~1KB across the
  // 256-entry log.
  static constexpr uint8_t PROGRESS_UNKNOWN = 0xFF;
  uint8_t endProgressPercent = PROGRESS_UNKNOWN;
};

class ReadingStatsStore;
namespace JsonSettingsIO {
bool saveReadingStats(const ReadingStatsStore& store, const char* path);
bool loadReadingStats(ReadingStatsStore& store, const char* json);
bool loadReadingStatsFromFile(ReadingStatsStore& store, const char* path);
}  // namespace JsonSettingsIO

class ReadingStatsStore {
  static ReadingStatsStore instance;

  struct SummaryCache {
    bool valid = false;
    uint32_t referenceDayOrdinal = 0;
    uint32_t booksFinishedCount = 0;
    uint64_t totalReadingMs = 0;
    uint64_t todayReadingMs = 0;
    uint64_t recent7ReadingMs = 0;
    uint64_t recent30ReadingMs = 0;
    uint32_t currentStreakDays = 0;
    uint32_t maxStreakDays = 0;
    uint64_t goalReadingMs = 0;
  };

  struct SessionState {
    bool active = false;
    size_t bookIndex = 0;
    unsigned long lastInteractionMs = 0;
    uint64_t accumulatedMs = 0;
    uint8_t startProgressPercent = 0;
    bool startCompleted = false;
    // False until the session's first updateProgress(). beginSession captures
    // startProgressPercent from book.lastProgressPercent, which is stale when
    // the stats entry is fresh (e.g. right after a stats wipe) — the reader
    // then restores the real position and reports it, and that jump must
    // rebase the start, not count as progress read this session.
    bool startProgressRebased = false;
    // How much of accumulatedMs is currently written into per-day buckets
    // (bucketedMs), the day of the latest checkpoint and how much of the session
    // sits under that day (bucketedDayMs; less than bucketedMs once a session
    // has been split across midnight). Lets flushActiveSessionToBuckets()
    // checkpoint the session durably mid-read (so an ungraceful shutdown doesn't
    // lose it), split it at local midnight, and move the current day's share if
    // the clock is corrected.
    uint32_t bucketedDay = 0;
    uint64_t bucketedMs = 0;
    uint64_t bucketedDayMs = 0;
    // Wall clock and uptime at the latest checkpoint, to tell a day change from
    // time passing (split) apart from a clock correction (move).
    uint32_t bucketedAtTimestamp = 0;
    unsigned long bucketedAtMillis = 0;
    // Same idea for the time-of-day buckets, tracked separately: those are
    // credited to whichever bucket the clock is in at each checkpoint and are
    // never moved afterwards, so they cannot share bucketedMs.
    uint64_t todBucketedMs = 0;
    // Wall clock when the session began (0 = clock not valid then), for the
    // CrossPoint Sync session journal. Fixed 4 bytes in the singleton.
    uint32_t startedAtTimestamp = 0;
  };

  std::vector<ReadingBookStats> books;
  // JSON-era "unassigned" days, only while a reading_stats.json is being imported.
  std::vector<ReadingDayStats> legacyReadingDays;
  // Every reading day, all books together: the slot file's global days (newest 400). Kept as
  // its own record, not rebuilt from the books, because a book keeps only its newest 60 days
  // and the book cap evicts without taking days back out.
  std::vector<ReadingDayStats> readingDays;
  std::vector<ReadingSessionLogEntry> sessionLog;
  // Lifetime figures, the slot file's meta totals. Apart from the books for the same reason:
  // an evicted book's time stays in them, a removed book's comes back out.
  uint64_t lifetimeReadingMs = 0;
  uint32_t lifetimeSessions = 0;
  uint32_t lifetimePagesTurned = 0;
  uint16_t longestStreakRecord = 0;  // Witchhunt's any-reading longest run, persisted past the day window
  // Slot-file bookkeeping for the next save. Mutable: saveToFile() is const.
  mutable std::vector<std::array<uint8_t, 16>> removedKeys;  // directory entries to clear
  mutable bool rewriteAll = false;                           // write both files out fresh
  mutable bool rewriteSidecar = false;                       // the sidecar was missing or unreadable
  // The CrossInk mirror (CrossInkStatsMirror.h): what its global file held when we last wrote it,
  // persisted in the sidecar head so the next boot can tell CrossInk's reading from ours.
  mutable uint32_t crossInkMirroredSeconds = 0;
  mutable uint32_t crossInkMirroredDay = 0;
  // Books saved since the mirror was last written (paths, not indices: a prune can reorder
  // `books`). Usually one entry; written and cleared by flushCrossInkMirror() at sleep.
  mutable std::vector<std::string> crossInkPendingPaths;
  mutable bool crossInkPending = false;
  mutable bool crossInkPendingAll = false;  // a whole rewrite: every book's file
  // Lifetime reading time split by part of day. Fixed 4-entry array (32 bytes),
  // so no heap and no growth over the device's life.
  uint64_t timeOfDayMs[READING_TIME_BUCKET_COUNT] = {};
  SessionState activeSession;
  ReadingSessionSnapshot lastSessionSnapshot;
  uint32_t sessionSerialCounter = 0;
  mutable SummaryCache summaryCache;
  mutable bool dirty = false;
  mutable unsigned long lastSaveMs = 0;
  bool loadedThisBoot = false;  // set by loadFromFile(), read by ensureLoaded()

  void refreshLegacyCounters();

  friend bool JsonSettingsIO::saveReadingStats(const ReadingStatsStore&, const char*);
  friend bool JsonSettingsIO::loadReadingStats(ReadingStatsStore&, const char*);
  friend bool JsonSettingsIO::loadReadingStatsFromFile(ReadingStatsStore&, const char*);

  size_t findBookIndexByPath(const std::string& path) const;
  size_t findBookIndexByBookId(const std::string& bookId) const;
  size_t findLegacyMergeCandidate(const std::string& path, const std::string& title = "",
                                  const std::string& author = "") const;
  void mergeBookInto(ReadingBookStats& primary, const ReadingBookStats& duplicate);
  void normalizeBook(ReadingBookStats& book);
  void normalizeBooks();
  void rememberBookPath(ReadingBookStats& book, const std::string& path);
  void rememberBookIdAlias(ReadingBookStats& book, const std::string& bookId);
  size_t getOrCreateBookIndex(const std::string& path, const std::string& title, const std::string& author,
                              const std::string& coverBmpPath, const std::string& preferredBookId = "");
  void touchBook(size_t index);
  ReadingDayStats& getOrCreateReadingDay(uint32_t epochSeconds);
  uint32_t getLatestKnownTimestamp() const;
  uint32_t getReferenceTimestamp(uint32_t preferredTimestamp, uint32_t bookTimestamp = 0) const;
  uint32_t getReferenceDayOrdinal() const;
  void updateBookReadTimestamp(ReadingBookStats& book, uint32_t preferredTimestamp);
  // Checkpoint the active session's accumulated time into the per-day buckets,
  // splitting it at local midnight and moving the current day's share if the
  // clock was corrected. No-op while the clock is invalid. Called periodically for
  // crash-safety and once more at endSession().
  void flushActiveSessionToBuckets();
  // bookId may be empty (legacy paths) and dayOrdinal may be 0 (no date yet).
  // The MAX_SESSION_LOG_ENTRIES cap is still applied.
  void appendSessionLogEntry(uint32_t dayOrdinal, uint32_t sessionMs, const std::string& bookId,
                             uint8_t endProgressPercent = ReadingSessionLogEntry::PROGRESS_UNKNOWN);
  bool convertLegacyReadingDaysToUnassigned();
  uint32_t resolveCurrentMonthReferenceDayOrdinal() const;
  // The retention window (366 days, 2 days of future grace), the slot file's caps (60 days per
  // book, 400 global days) and the session log cap. Totals are never recomputed from the days.
  bool pruneToCurrentMonth(uint32_t referenceDayOrdinal);
  // JSON import only: the aggregate as the sum of the legacy days and every book's days.
  void rebuildAggregatedReadingDays();
  // Over the book cap: drop the least recently read (ties to less time), the active book exempt.
  void evictPastBookCap();
  // A removed book's days come back out of the aggregate.
  void takeBookOutOfAggregate(const ReadingBookStats& book);
  bool removeIgnoredBooks();
  void invalidateSummaryCache();
  void rebuildSummaryCache() const;
  bool shouldSaveDeferred() const;
  void markDirty();
  // The slot files (ReadingStatsSlotFile + ReadingStatsSidecar).
  bool loadSlotFiles();
  bool importLegacyJson();
  void adoptJsonHistory();
  bool writeFreshSlotFiles() const;
  bool writeChangedSlots() const;
  bool persistToFile() const;
  // CrossInk's global_stats.bin and the changed books' stats_v5.bin, from the store.
  void mirrorToCrossInk(const std::vector<size_t>& bookIndices) const;
  // Reading CrossInk recorded on this card since the mirror was last written, folded in. True
  // when anything changed.
  bool absorbCrossInkMirror();
  static bool isClockValid(uint32_t epochSeconds);

 public:
  ~ReadingStatsStore() = default;

  // Legacy aggregate counters kept for compatibility with existing UI/reset flows.
  uint32_t totalReadingTimeSeconds = 0;
  uint32_t totalPagesRead = 0;
  uint32_t booksFinished = 0;
  uint32_t totalSessions = 0;

  static ReadingStatsStore& getInstance() { return instance; }

  void beginSession(const std::string& path, const std::string& title, const std::string& author,
                    const std::string& coverBmpPath, uint8_t progressPercent = 0, const std::string& chapterTitle = "",
                    uint8_t chapterProgressPercent = 0);
  // How long a reader must see no input before it reports quiet to
  // tickActiveSession(); see ActivityManager::isQuietFor().
  static constexpr unsigned long DEFERRED_SAVE_QUIET_MS = 1000;

  void noteActivity();
  // Call every reader loop(). Accrues a heartbeat while the page sits open and,
  // when `quiet` (no recent input and no render in flight), writes the dirty
  // store at most once per deferred-save interval. noteActivity() and
  // updateProgress() never write during a session, so a page turn is never
  // delayed by SD I/O; endSession() always writes.
  void tickActiveSession(bool quiet = false);
  void resumeSession();
  void updateProgress(uint8_t progressPercent, bool completed = false, const std::string& chapterTitle = "",
                      uint8_t chapterProgressPercent = 0);
  // allowBackgroundSync=false skips the post-session Hardcover push, for callers
  // that restart the device straight afterwards.
  void endSession(bool allowBackgroundSync = true);
  bool adjustBookReadingTime(const std::string& path, uint32_t dayOrdinal, int32_t deltaMs);
  // Reassigns a sessionLog entry to a different calendar day. Moves the
  // session's sessionMs from its previous dayOrdinal (if any) to newDayOrdinal
  // in the owning book's readingDays vector, then rebuilds the aggregated
  // readingDays. Used by the Sessions UI when the user dates an unsynced
  // session or corrects a stale one. Returns false if the index is out of
  // range, newDayOrdinal is 0, the session has no bookId we can match, or
  // nothing actually changed.
  bool editSessionDate(size_t index, uint32_t newDayOrdinal);
  bool updateBookMetadata(const std::string& path, const std::string& title, const std::string& author,
                          const std::string& coverBmpPath);
  bool updateBookPath(const std::string& oldKey, const std::string& newPath, const std::string& title = "",
                      const std::string& author = "", const std::string& coverBmpPath = "",
                      const std::string& bookId = "");
  bool removeBook(const std::string& path);
  const ReadingBookStats* findBook(const std::string& key) const;
  const ReadingBookStats* findMatchingBookForPath(const std::string& path, const std::string& title = "",
                                                  const std::string& author = "") const;
  const ReadingSessionSnapshot& getLastSessionSnapshot() const { return lastSessionSnapshot; }

  const std::vector<ReadingBookStats>& getBooks() const { return books; }
  const std::vector<ReadingDayStats>& getReadingDays() const { return readingDays; }
  const std::vector<ReadingSessionLogEntry>& getSessionLog() const { return sessionLog; }
  // Lifetime milliseconds read in each ReadingTimeBucket. Only accrues while
  // the wall clock is valid, so it stays all-zero on a device that has never
  // synced time.
  const uint64_t* getTimeOfDayMs() const { return timeOfDayMs; }
  bool hasTimeOfDayData() const;
  static bool shouldIgnorePath(const std::string& path);

  uint32_t getBooksStartedCount() const { return static_cast<uint32_t>(books.size()); }
  uint32_t getBooksFinishedCount() const;
  uint64_t getTotalReadingMs() const;
  uint64_t getTodayReadingMs() const;
  uint64_t getRecentReadingMs(uint32_t days) const;
  uint32_t getCurrentStreakDays() const;
  uint32_t getMaxStreakDays() const;
  // Lifetime session count (sum of book.sessions) and derived average length.
  // Average uses total reading time / session count, so it's a lifetime figure.
  uint32_t getTotalSessionCount() const;
  uint64_t getAverageSessionMs() const;
  // Longest single session, over the retained session log (last
  // MAX_SESSION_LOG_ENTRIES sessions), and count of sessions on the reference
  // ("today") day. 0 when the clock has never been valid.
  uint64_t getLongestSessionMs() const;
  uint32_t getSessionsToday() const;
  uint32_t getDisplayTimestamp(bool* usedFallback = nullptr) const;
  bool hasReadingDays() const { return !readingDays.empty(); }

  void reset();
  bool exportToFile(const std::string& path) const;
  bool importFromFile(const std::string& path);
  bool saveToFile() const;
  // Writes the CrossInk mirror owed by the saves since the last call (no-op when the
  // setting is off or nothing was saved). Called at sleep and before a silent restart:
  // ~500 ms of SD work kept off the reader exit and the in-reading deferred saves.
  void flushCrossInkMirror() const;
  bool loadFromFile();
  // One-shot loadFromFile(). The boot path skips the eager load when it resumes a book;
  // the first user (the reader's session start, Home, the sleep screen) loads instead.
  void ensureLoaded();
  bool releaseMemoryForNetwork();
  bool reloadAfterNetwork();

  // Legacy API compatibility wrappers.
  void addReadingTime(uint32_t seconds);
  void addPageTurns(uint32_t count);
  void addBookFinished();
  void addSession();
};

#define READING_STATS ReadingStatsStore::getInstance()
