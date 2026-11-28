#pragma once
#include <HalStorage.h>

#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>

class ZipFile {
 public:
  struct FileStatSlim {
    uint16_t method;             // Compression method
    uint32_t compressedSize;     // Compressed size
    uint32_t uncompressedSize;   // Uncompressed size
    uint32_t localHeaderOffset;  // Offset of local file header
  };

  struct ZipDetails {
    uint32_t centralDirOffset;
    uint16_t totalEntries;
    bool isSet;
  };

  // A name for a batch walk to find (FNV-1a 64 of the normalised path, and its length) and the
  // central-directory stat the walk found for it. A table of them is sorted by before() and
  // looked up afterwards with find(). 24 B: buildBookBin keeps one per spine item of a chunk.
  // localHeaderOffset stays 0 for a name the walk did not find; offset 0 is the archive's first
  // entry, an EPUB's mimetype, never a document. (Ported from witchhunt-reader 2d89787c5.)
  struct StatTarget {
    uint64_t hash = 0;
    uint32_t uncompressedSize = 0;
    uint32_t compressedSize = 0;
    uint32_t localHeaderOffset = 0;
    uint16_t len = 0;
    uint16_t method = 0;

    static StatTarget named(std::string_view path);
    static bool before(const StatTarget& a, const StatTarget& b) {
      return a.hash < b.hash || (a.hash == b.hash && a.len < b.len);
    }
    bool found() const { return localHeaderOffset != 0; }
    FileStatSlim stat() const { return {method, compressedSize, uncompressedSize, localHeaderOffset}; }
  };

  // A few entries' stats a caller noted during a walk it made anyway (Epub's stylesheet
  // discovery), which loadFileStatSlim answers from before it walks (seedKnownEntries). Exact
  // names only, up to CAPACITY of them in NAME_BYTES of names: about 1.3 KB, for the handful of
  // package documents a book's first open reads by name. (witchhunt-reader 7870fcaba.)
  class KnownEntries {
   public:
    static constexpr size_t CAPACITY = 16;
    static constexpr size_t NAME_BYTES = 1024;
    // False when there is no room left for `name`; overflowed() from then on.
    bool add(std::string_view name, const FileStatSlim& stat);
    const FileStatSlim* find(std::string_view name) const;
    size_t size() const { return count_; }
    std::string_view name(const size_t i) const { return {names_ + entries_[i].at, entries_[i].len}; }
    // Some entry it was offered is not in it: it does not hold every name of its kind.
    bool overflowed() const { return overflowed_; }

   private:
    struct Entry {
      uint16_t at = 0;
      uint16_t len = 0;
      FileStatSlim stat = {};
    };
    Entry entries_[CAPACITY];
    char names_[NAME_BYTES] = {};
    size_t count_ = 0;
    size_t used_ = 0;
    bool overflowed_ = false;
  };

  // FNV-1a 64-bit hash computed from char buffer (no std::string allocation)
  static uint64_t fnvHash64(const char* s, size_t len) {
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < len; i++) {
      hash ^= static_cast<uint8_t>(s[i]);
      hash *= 1099511628211ull;
    }
    return hash;
  }

 private:
  const std::string& filePath;
  FsFile file;
  ZipDetails zipDetails = {0, 0, false};
  std::unordered_map<std::string, FileStatSlim> fileStatSlimCache;

  // Cursor for sequential central-dir scanning optimization. An archive offset, so it survives
  // close() and can be handed from one instance to the next (seedLookupCursor).
  uint32_t lastCentralDirPos = 0;
  bool lastCentralDirPosValid = false;
  // Answers loadFileStatSlim has without a walk (seedKnownEntries); not owned.
  const KnownEntries* knownEntries_ = nullptr;

  bool loadFileStatSlim(const char* filename, FileStatSlim* fileStat);
  // Data offset of the entry at `fileStat`, or -1 when its local header does not check out.
  // `expectedName`, when given, must match the name in the local header: a stat carried from a
  // cache (book.bin) is only trusted for the entry it was recorded for.
  long getDataOffset(const FileStatSlim& fileStat, const char* expectedName = nullptr);
  bool loadZipDetails();
  bool enumerateEntriesImpl(void* context, void (*callback)(void*, std::string_view, const FileStatSlim&));

 public:
  explicit ZipFile(const std::string& filePath) : filePath(filePath) {}
  ~ZipFile() = default;
  // Zip file can be opened and closed by hand in order to allow for quick calculation of inflated file size
  // It is NOT recommended to pre-open it for any kind of inflation due to memory constraints
  bool isOpen() const { return !!file; }
  bool open();
  bool close();
  bool loadAllFileStatSlims();
  bool getInflatedFileSize(const char* filename, size_t* size);
  // The central-directory stat of `filename` (a known entry, the cursor memo, or a walk).
  bool getFileStat(const char* filename, FileStatSlim* stat) { return loadFileStatSlim(filename, stat); }
  // Batch lookup: ONE walk of the central directory fills in the stat of every target whose
  // (hash, len) names an entry and leaves the others alone. `targets` must be sorted by
  // StatTarget::before. Returns the number of targets matched; the walk stops once that reaches
  // the target count. A deque, as BookMetadataCache chunks its spine: no large contiguous block.
  int fillFileStats(std::deque<StatTarget>& targets);
  // Due to the memory required to run each of these, it is recommended to not preopen the zip file for multiple
  // These functions will open and close the zip as needed
  uint8_t* readFileToMemory(const char* filename, size_t* size = nullptr, bool trailingNullByte = false);
  // allowEarlyStop: a sink that accepts fewer bytes than offered ends the read as a success
  // (a scanner that has seen enough) instead of an error.
  bool readFileToStream(const char* filename, Print& out, size_t chunkSize, bool allowEarlyStop = false);
  // The same, from a stat already in hand (no directory walk). `expectedName` is checked against
  // the local header's name so a stale stat fails instead of extracting the wrong entry.
  uint8_t* readFileToMemory(const FileStatSlim& stat, const char* expectedName, size_t* size = nullptr,
                            bool trailingNullByte = false);
  bool readFileToStream(const FileStatSlim& stat, const char* expectedName, Print& out, size_t chunkSize,
                        bool allowEarlyStop = false);

  // EOCD details: every instance re-runs the backward EOCD search on first use, so a caller that
  // constructs many short-lived instances over one archive (Epub, per item read) harvests
  // details() after an operation and seeds the next instance (witchhunt-reader 7507f2fcc).
  const ZipDetails& details() const { return zipDetails; }
  void seedDetails(const ZipDetails& d) {
    if (d.isSet && !zipDetails.isSet) zipDetails = d;
  }
  // The lookup cursor, an archive offset (0: none): where the last lookup by name left off, so a
  // lookup for a name stored after it does not start again at the first entry.
  uint32_t lookupCursor() const { return lastCentralDirPosValid ? lastCentralDirPos : 0; }
  void seedLookupCursor(const uint32_t cursor) {
    if (cursor != 0) {
      lastCentralDirPos = cursor;
      lastCentralDirPosValid = true;
    }
  }
  // Entries loadFileStatSlim finds by exact name without walking; null: none. Must outlive the
  // lookups.
  void seedKnownEntries(const KnownEntries* known) { knownEntries_ = known; }

  template <typename F>
  bool enumerateFilePaths(F&& callback) {
    // Stack-only adapter: keeps capturing callbacks working without std::function
    // and without a second copy of the central-directory parser per callback type.
    auto visit = [&callback](std::string_view path, const FileStatSlim&) { callback(path); };
    return enumerateEntriesImpl(&visit, [](void* context, std::string_view path, const FileStatSlim& stat) {
      (*static_cast<decltype(visit)*>(context))(path, stat);
    });
  }
  // As enumerateFilePaths, with each entry's stat as well: a caller walking the directory anyway
  // can note the entries it will look up later (KnownEntries).
  template <typename F>
  bool enumerateEntries(F&& callback) {
    auto visit = [&callback](std::string_view path, const FileStatSlim& stat) { callback(path, stat); };
    return enumerateEntriesImpl(&visit, [](void* context, std::string_view path, const FileStatSlim& stat) {
      (*static_cast<decltype(visit)*>(context))(path, stat);
    });
  }
};
