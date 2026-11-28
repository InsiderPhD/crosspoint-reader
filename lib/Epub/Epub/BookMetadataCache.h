#pragma once

#include <BufferedFile.h>
#include <HalStorage.h>

#include <algorithm>
#include <deque>
#include <memory>
#include <string>

#include "PageList.h"

class BookMetadataCache {
 public:
  struct BookMetadata {
    std::string title;
    std::string author;
    std::string language;
    std::string coverItemHref;
    std::string textReferenceHref;
    // Short Calibre metadata, safe to keep inline in book.bin / coreMetadata.
    // The (potentially large) description is NOT here — it lives in a lazy sidecar.
    std::string tags;
    std::string seriesName;
    std::string seriesIndex;
    std::string publisher;
    std::string pubDate;    // dc:date, as written (formatted for display by Epub::getPublishedDate)
    std::string rating;     // calibre:rating, 0-10 scale (formatted by Epub::getRating)
    std::string bookshelf;  // BookFusion "bookshelf" Calibre custom column value
  };

  // Offsets/sizes stored in book.bin are 4-byte on disk (writeHeader computes
  // lutOffset as uint32_t) and readPod() fills sizeof(field) bytes, so the
  // in-memory fields must be exactly 32-bit. size_t is 4 bytes on the device but
  // 8 on the 64-bit desktop simulator, where it pulled the read stream 4 bytes
  // off and left every spine href empty. Byte-identical on the device.
  using CacheSize = uint32_t;

  struct SpineEntry {
    std::string href;
    CacheSize cumulativeSize;
    int16_t tocIndex;
    // The item's ZIP central-directory stat, from buildBookBin's size walk, so its chapter opens
    // without a directory lookup (Epub::getSpineItemStat). In book.bin only, not in the spine
    // temp file. A zipLocalHeaderOffset of 0 means the walk did not find it: looked up by name.
    uint16_t zipMethod = 0;
    uint32_t zipCompressedSize = 0;
    uint32_t zipUncompressedSize = 0;
    uint32_t zipLocalHeaderOffset = 0;

    SpineEntry() : cumulativeSize(0), tocIndex(-1) {}
    SpineEntry(std::string href, const CacheSize cumulativeSize, const int16_t tocIndex)
        : href(std::move(href)), cumulativeSize(cumulativeSize), tocIndex(tocIndex) {}
  };

  // A spine record in book.bin: the href, then BOOK_SPINE_FIXED_BYTES of cumulativeSize, tocIndex
  // and the ZIP stat, read in one call (readBookSpineEntry). The spine temp file's records stop
  // after tocIndex (readSpineEntry).
  static constexpr uint32_t BOOK_SPINE_STAT_BYTES = sizeof(uint16_t) + sizeof(uint32_t) * 3;
  static constexpr uint32_t BOOK_SPINE_FIXED_BYTES = sizeof(CacheSize) + sizeof(int16_t) + BOOK_SPINE_STAT_BYTES;

  struct TocEntry {
    std::string title;
    std::string href;
    std::string anchor;
    uint8_t level;
    int16_t spineIndex;

    TocEntry() : level(0), spineIndex(-1) {}
    TocEntry(std::string title, std::string href, std::string anchor, const uint8_t level, const int16_t spineIndex)
        : title(std::move(title)),
          href(std::move(href)),
          anchor(std::move(anchor)),
          level(level),
          spineIndex(spineIndex) {}
  };

 private:
  std::string cachePath;
  CacheSize lutOffset;
  uint16_t spineCount;
  uint16_t tocCount;
  bool loaded;
  bool buildMode;

  // Reader-session cache of every spine item's cumulative size, so progress and
  // percent lookups stop costing two SD seeks each. Filled lazily by the first
  // getSpineCumulativeSize() call: the ~25 metadata-only load() callers (Home,
  // Library, Recents, sleep screen) never ask for a size and so never pay the
  // read or the RAM. Bounded at MAX_CACHED_CUMULATIVE_SIZES entries (4KB); larger
  // spines, or a failed allocation, keep using the per-call SD lookup. Freed with
  // this object (Epub resets its BookMetadataCache on every load/unload).
  std::unique_ptr<uint32_t[]> cumulativeSizes;
  uint16_t cumulativeSizeCount = 0;
  bool cumulativeSizesTried = false;

  FsFile bookFile;
  // Temp file handles during build
  FsFile spineFile;
  FsFile tocFile;
  // Streams the publisher page list to its own sidecar during the TOC pass. Held
  // by pointer so the cache that stays resident while reading carries 4 bytes of
  // it, not a file handle; null outside beginTocPass()..endTocPass().
  std::unique_ptr<PageList::Writer> pageListWriter;

  // Index for fast href→spineIndex lookup (used only for large EPUBs)
  struct SpineHrefIndexEntry {
    uint64_t hrefHash;  // FNV-1a 64-bit hash
    uint16_t hrefLen;   // length for collision reduction
    int16_t spineIndex;
  };
  std::deque<SpineHrefIndexEntry> spineHrefIndex;
  bool useSpineHrefIndex = false;

  static constexpr uint16_t LARGE_SPINE_THRESHOLD = 400;

  // FNV-1a 64-bit hash function
  static uint64_t fnvHash64(const std::string& s) {
    uint64_t hash = 14695981039346656037ull;
    for (char c : s) {
      hash ^= static_cast<uint8_t>(c);
      hash *= 1099511628211ull;
    }
    return hash;
  }

  // Temp-file spine record (href, cumulativeSize, tocIndex) and TOC records.
  uint32_t writeSpineEntry(FsFile& file, const SpineEntry& entry) const;
  uint32_t writeTocEntry(FsFile& file, const TocEntry& entry) const;
  SpineEntry readSpineEntry(FsFile& file) const;
  TocEntry readTocEntry(FsFile& file) const;
  // book.bin's spine record: the temp record followed by the ZIP stat.
  SpineEntry readBookSpineEntry(FsFile& file) const;
  // The same entries through the buffered wrappers (buildBookBin): see BufferedFile.h.
  uint32_t writeSpineEntry(serialization::BufferedFileWriter& out, const SpineEntry& entry) const;
  uint32_t writeBookSpineEntry(serialization::BufferedFileWriter& out, const SpineEntry& entry) const;
  uint32_t writeTocEntry(serialization::BufferedFileWriter& out, const TocEntry& entry) const;
  SpineEntry readSpineEntry(serialization::BufferedFileReader& in) const;
  TocEntry readTocEntry(serialization::BufferedFileReader& in) const;
  void cacheSpineCumulativeSizes();
  // Spine index of a normalised href, -1 when it is not a spine item. TOC pass only.
  int16_t findSpineIndexForHref(const std::string& href);

 public:
  BookMetadata coreMetadata;

  explicit BookMetadataCache(std::string cachePath)
      : cachePath(std::move(cachePath)), lutOffset(0), spineCount(0), tocCount(0), loaded(false), buildMode(false) {}
  ~BookMetadataCache() = default;

  // Building phase (stream to disk immediately)
  bool beginWrite();
  bool beginContentOpfPass();
  void createSpineEntry(const std::string& href);
  bool endContentOpfPass();
  bool beginTocPass();
  void createTocEntry(const std::string& title, const std::string& href, const std::string& anchor, uint8_t level);
  // One page of the publisher page list (TOC pass only); see PageList.h.
  void createPageListEntry(const std::string& label, const std::string& href, const std::string& anchor);
  bool endTocPass();
  bool endWrite();
  bool cleanupTmpFiles() const;

  // Post-processing to update mappings and sizes
  bool buildBookBin(const std::string& epubPath, const BookMetadata& metadata);

  // Cheap check (no parsing): does a book.bin of the current version exist at
  // cachePath? Predicts whether load() will succeed without doing the load.
  static bool isCurrent(const std::string& cachePath);

  // Reading phase (read mode)
  bool load();
  SpineEntry getSpineEntry(int index);
  // Cumulative size of spine item `index` without materialising its href. Served
  // from RAM when the bounded size cache is populated, otherwise read from SD.
  CacheSize getSpineCumulativeSize(int index);
  TocEntry getTocEntry(int index);
  int getSpineCount() const { return spineCount; }
  int getTocCount() const { return tocCount; }
  bool isLoaded() const { return loaded; }
};
