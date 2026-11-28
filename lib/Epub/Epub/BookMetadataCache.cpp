#include "BookMetadataCache.h"

#include <Logging.h>
#include <Memory.h>
#include <Serialization.h>
#include <ZipFile.h>

#include <cstring>
#include <deque>
#include <new>

#include "FsHelpers.h"

namespace {
// buildBookBin streams: 4 KB for book.bin (eight sectors a write), 2 KB per temp file.
constexpr size_t BOOK_BIN_IO_BUFFER = 4096;
constexpr size_t TEMP_IO_BUFFER = 2048;
// Fork namespace. Every book.bin starts with this 4-byte magic (bytes 0xFF 'K' 'P' 'B'),
// then the uint8 version below. Upstream CrossPoint starts book.bin with a bare uint8
// version (10 in 2.0) and CrossInk with 0xFF 'C' 'X' 'B', so a book.bin from either fork -
// or from a KatiePoint build before v14 - fails the magic check and is rebuilt instead of
// parsed, whatever its version number. Our files fail their checks the same way.
constexpr uint32_t BOOK_CACHE_MAGIC = 0x42504BFF;  // bytes: 0xFF, "KPB"
// v12: multiple <dc:creator> authors are now joined with " & " (was ", ") so the Authors
// folder view can split co-authors without breaking "Last, First" names. Bumping forces a
// rebuild of stale book.bin so the fix applies without a manual recache.
// v13: the publisher page list is written to pagelist.bin during the TOC pass (PageList.h).
// book.bin itself is unchanged; the bump only makes existing books rebuild so they gain it.
// v14: header gains the BOOK_CACHE_MAGIC prefix (fork namespace); body unchanged.
// v15: a spine record carries its item's ZIP central-directory stat (BOOK_SPINE_STAT_BYTES:
//      method u16, compressed u32, uncompressed u32, local-header offset u32) after tocIndex, so
//      a chapter opens without a directory walk; a v14 record ends at tocIndex.
constexpr uint8_t BOOK_CACHE_VERSION = 15;
constexpr char bookBinFile[] = "/book.bin";
// Cap on the in-RAM cumulative spine size table: 1024 x 4 bytes = 4KB, held for
// the reading session. Books with more spine items keep the on-disk lookup.
constexpr uint16_t MAX_CACHED_CUMULATIVE_SIZES = 1024;
// Transient read buffer used only while filling that table (heap: over the
// 256-byte stack-local budget; freed before the fill returns).
constexpr size_t CUMULATIVE_SIZE_READ_CHUNK = 1024;
constexpr char tmpSpineBinFile[] = "/spine.bin.tmp";
constexpr char tmpTocBinFile[] = "/toc.bin.tmp";

// HalFile::read() returns a negative int on error; never compare it to a size_t directly.
bool readExact(FsFile& file, void* out, const size_t count) {
  const int got = file.read(out, count);
  return got >= 0 && static_cast<size_t>(got) == count;
}
}  // namespace

/* ============= WRITING / BUILDING FUNCTIONS ================ */

bool BookMetadataCache::beginWrite() {
  buildMode = true;
  spineCount = 0;
  tocCount = 0;
  LOG_DBG("BMC", "Entering write mode");
  return true;
}

bool BookMetadataCache::beginContentOpfPass() {
  LOG_DBG("BMC", "Beginning content opf pass");

  // Open spine file for writing
  return Storage.openFileForWrite("BMC", cachePath + tmpSpineBinFile, spineFile);
}

bool BookMetadataCache::endContentOpfPass() {
  // Explicit close() required: member variable persists beyond function scope
  spineFile.close();
  return true;
}

bool BookMetadataCache::beginTocPass() {
  LOG_DBG("BMC", "Beginning toc pass");

  if (!Storage.openFileForRead("BMC", cachePath + tmpSpineBinFile, spineFile)) {
    return false;
  }
  if (!Storage.openFileForWrite("BMC", cachePath + tmpTocBinFile, tocFile)) {
    // Explicit close() required: member variable persists beyond function scope
    spineFile.close();
    return false;
  }

  // Optional: a book whose page list cannot be written simply has no Go to
  // Page. One small transient object, freed in endTocPass().
  pageListWriter.reset(new (std::nothrow) PageList::Writer());
  if (pageListWriter) pageListWriter->begin(cachePath);

  if (spineCount >= LARGE_SPINE_THRESHOLD) {
    spineHrefIndex.clear();
    spineHrefIndex.resize(spineCount);
    spineFile.seek(0);
    for (int i = 0; i < spineCount; i++) {
      auto entry = readSpineEntry(spineFile);
      SpineHrefIndexEntry idx;
      idx.hrefHash = fnvHash64(entry.href);
      idx.hrefLen = static_cast<uint16_t>(entry.href.size());
      idx.spineIndex = static_cast<int16_t>(i);
      spineHrefIndex[i] = idx;
    }
    std::sort(spineHrefIndex.begin(), spineHrefIndex.end(),
              [](const SpineHrefIndexEntry& a, const SpineHrefIndexEntry& b) {
                return a.hrefHash < b.hrefHash || (a.hrefHash == b.hrefHash && a.hrefLen < b.hrefLen);
              });
    spineFile.seek(0);
    useSpineHrefIndex = true;
    LOG_DBG("BMC", "Using fast index for %d spine items", spineCount);
  } else {
    useSpineHrefIndex = false;
  }

  return true;
}

bool BookMetadataCache::endTocPass() {
  // Explicit close() required: member variables persist beyond function scope
  tocFile.close();
  spineFile.close();

  if (pageListWriter) {
    pageListWriter->finish();
    pageListWriter.reset();
  }

  // clear() frees all but one deque node; shrink_to_fit() cannot release more.
  spineHrefIndex.clear();
  useSpineHrefIndex = false;

  return true;
}

bool BookMetadataCache::endWrite() {
  if (!buildMode) {
    LOG_DBG("BMC", "endWrite called but not in build mode");
    return false;
  }

  buildMode = false;
  LOG_DBG("BMC", "Wrote %d spine, %d TOC entries", spineCount, tocCount);
  return true;
}

bool BookMetadataCache::buildBookBin(const std::string& epubPath, const BookMetadata& metadata) {
  // Open all three files, writing to meta, reading from spine and toc
  if (!Storage.openFileForWrite("BMC", cachePath + bookBinFile, bookFile)) {
    return false;
  }

  if (!Storage.openFileForRead("BMC", cachePath + tmpSpineBinFile, spineFile)) {
    // Explicit close() required: member variable persists beyond function scope
    bookFile.close();
    return false;
  }

  if (!Storage.openFileForRead("BMC", cachePath + tmpTocBinFile, tocFile)) {
    // Explicit close() required: member variables persist beyond function scope
    bookFile.close();
    spineFile.close();
    return false;
  }

  // One book.bin stream and two temp-file streams, each behind its own buffer: SdFat keeps a
  // single 512-byte sector cache per volume, so the interleaved 4-byte pods below used to
  // cost one SD transaction each (22.6 s of FsFile overhead measured on a 1,732-spine book by
  // witchhunt-reader; the same shape here). The wrappers are the files' only accessors from
  // here to the closes, and `out` is flushed before book.bin is closed.
  serialization::BufferedFileWriter out(bookFile, BOOK_BIN_IO_BUFFER);
  serialization::BufferedFileReader spineIn(spineFile, TEMP_IO_BUFFER);
  serialization::BufferedFileReader tocIn(tocFile, TEMP_IO_BUFFER);

  constexpr uint32_t headerASize = sizeof(BOOK_CACHE_MAGIC) + sizeof(BOOK_CACHE_VERSION) +
                                   /* LUT Offset */ sizeof(uint32_t) + sizeof(spineCount) + sizeof(tocCount);
  const uint32_t metadataSize = metadata.title.size() + metadata.author.size() + metadata.language.size() +
                                metadata.coverItemHref.size() + metadata.textReferenceHref.size() +
                                metadata.tags.size() + metadata.seriesName.size() + metadata.seriesIndex.size() +
                                metadata.publisher.size() + metadata.pubDate.size() + metadata.rating.size() +
                                metadata.bookshelf.size() + sizeof(uint32_t) * 12;
  const uint32_t lutSize = sizeof(uint32_t) * spineCount + sizeof(uint32_t) * tocCount;
  const uint32_t lutOffset = headerASize + metadataSize;

  // Header A
  serialization::writePod(out, BOOK_CACHE_MAGIC);
  serialization::writePod(out, BOOK_CACHE_VERSION);
  serialization::writePod(out, lutOffset);
  serialization::writePod(out, spineCount);
  serialization::writePod(out, tocCount);
  // Metadata
  serialization::writeString(out, metadata.title);
  serialization::writeString(out, metadata.author);
  serialization::writeString(out, metadata.language);
  serialization::writeString(out, metadata.coverItemHref);
  serialization::writeString(out, metadata.textReferenceHref);
  serialization::writeString(out, metadata.tags);
  serialization::writeString(out, metadata.seriesName);
  serialization::writeString(out, metadata.seriesIndex);
  serialization::writeString(out, metadata.publisher);
  serialization::writeString(out, metadata.pubDate);
  serialization::writeString(out, metadata.rating);
  serialization::writeString(out, metadata.bookshelf);

  // Loop through spine entries, writing LUT positions. A book.bin spine record is its temp record
  // and the ZIP stat after it, so record i sits BOOK_SPINE_STAT_BYTES * i past its temp position.
  spineIn.seek(0);
  for (int i = 0; i < spineCount; i++) {
    uint32_t pos = spineIn.position();
    auto spineEntry = readSpineEntry(spineIn);
    serialization::writePod(out, pos + lutOffset + lutSize + static_cast<uint32_t>(i) * BOOK_SPINE_STAT_BYTES);
  }
  // Total bytes of spine records: the offset the TOC records start at, past the LUTs.
  const uint32_t spineBytesTotal =
      static_cast<uint32_t>(spineIn.position()) + static_cast<uint32_t>(spineCount) * BOOK_SPINE_STAT_BYTES;

  // Loop through toc entries, writing LUT positions
  tocIn.seek(0);
  for (int i = 0; i < tocCount; i++) {
    uint32_t pos = tocIn.position();
    auto tocEntry = readTocEntry(tocIn);
    serialization::writePod(out, pos + lutOffset + lutSize + spineBytesTotal);
  }

  // LUTs complete
  // Loop through spines from spine file matching up TOC indexes, calculating cumulative size and writing to book.bin

  // Build spineIndex->tocIndex mapping in one pass (O(n) instead of O(n*m))
  std::deque<int16_t> spineToTocIndex(spineCount, -1);
  tocIn.seek(0);
  for (int j = 0; j < tocCount; j++) {
    auto tocEntry = readTocEntry(tocIn);
    if (tocEntry.spineIndex >= 0 && tocEntry.spineIndex < spineCount) {
      if (spineToTocIndex[tocEntry.spineIndex] == -1) {
        spineToTocIndex[tocEntry.spineIndex] = static_cast<int16_t>(j);
      }
    }
  }

  ZipFile zip(epubPath);
  // Pre-open zip file to speed up size calculations
  if (!zip.open()) {
    LOG_ERR("BMC", "Could not open EPUB zip for size calculations");
    // Explicit close() required: member variables persist beyond function scope
    bookFile.close();
    spineFile.close();
    tocFile.close();
    return false;
  }
  // NOTE: We intentionally skip calling loadAllFileStatSlims() here.
  // For large EPUBs (2000+ chapters), pre-loading all ZIP central directory entries
  // into memory causes OOM crashes on ESP32-C3's limited ~380KB RAM.
  // Instead, for large books we use a batch lookup that scans the ZIP central
  // directory once per chunk and matches against spine targets using hash comparison.
  // This is O(n*log(m)) instead of O(n*m) while avoiding memory exhaustion.
  // See: https://github.com/crosspoint-reader/crosspoint-reader/issues/134
  //
  // The walk finds each spine item's whole central-directory stat, not just its size, and the
  // stat is written into the item's book.bin record so a chapter opens without a lookup
  // (witchhunt-reader 2d89787c5). Stats are resolved a chunk of STAT_TARGET_CHUNK items at a
  // time: 24 B a target, 12 KB a chunk, in deque nodes (no large contiguous block), freed with
  // the deque at the end of the build; previously 8 KB of targets plus 4 B a spine item.
  constexpr size_t STAT_TARGET_CHUNK = 512;
  const bool batched = spineCount >= LARGE_SPINE_THRESHOLD;
  std::deque<ZipFile::StatTarget> targets;
  if (batched) LOG_DBG("BMC", "Using batch stat lookup for %d spine items", spineCount);
  int walks = 0;
  // Fills `targets` with the stats of the next `count` spine records, sorted by name for the
  // lookup below, and leaves the spine reader where it found it.
  const auto resolveStats = [&](const int count) {
    const uint32_t resumeAt = spineIn.position();
    targets.clear();
    for (int j = 0; j < count; j++) {
      const auto entry = readSpineEntry(spineIn);
      // Cached hrefs are already decoded (see ContentOpfParser); decoding again would corrupt
      // filenames that legitimately contain '%' sequences.
      const std::string path = FsHelpers::normalisePath(entry.href);
      targets.push_back(ZipFile::StatTarget::named(path));
    }
    std::sort(targets.begin(), targets.end(), ZipFile::StatTarget::before);
    zip.fillFileStats(targets);
    walks++;
    spineIn.seek(resumeAt);
  };

  uint32_t cumSize = 0;
  spineIn.seek(0);
  int lastSpineTocIndex = -1;
  int tableEnd = 0;  // spine items [tableEnd - targets.size(), tableEnd) have their stats in `targets`
  for (int i = 0; i < spineCount; i++) {
    if (batched && i == tableEnd) {
      tableEnd = i + static_cast<int>(std::min<size_t>(STAT_TARGET_CHUNK, spineCount - i));
      resolveStats(tableEnd - i);
    }
    auto spineEntry = readSpineEntry(spineIn);

    spineEntry.tocIndex = spineToTocIndex[i];

    // Not a huge deal if we don't fine a TOC entry for the spine entry, this is expected behaviour for EPUBs
    // Logging here is for debugging
    if (spineEntry.tocIndex == -1) {
      LOG_DBG("BMC", "Warning: Could not find TOC entry for spine item %d: %s, using title from last section", i,
              spineEntry.href.c_str());
      spineEntry.tocIndex = lastSpineTocIndex;
    }
    lastSpineTocIndex = spineEntry.tocIndex;

    const std::string path = FsHelpers::normalisePath(spineEntry.href);
    ZipFile::FileStatSlim stat = {};
    bool found = false;
    if (batched) {
      const ZipFile::StatTarget key = ZipFile::StatTarget::named(path);
      const auto it = std::lower_bound(targets.begin(), targets.end(), key, ZipFile::StatTarget::before);
      if (it != targets.end() && it->hash == key.hash && it->len == key.len && it->found()) {
        stat = it->stat();
        found = true;
      }
    }
    // Not matched by the walk, which compares names byte for byte (an entry stored in another
    // case or with backslashes): looked up on its own, and still unknown if that fails too.
    if (!found && !zip.getFileStat(path.c_str(), &stat)) {
      LOG_ERR("BMC", "Warning: Could not get size for spine item: %s", path.c_str());
      stat = {};
    }

    cumSize += stat.uncompressedSize;
    spineEntry.cumulativeSize = cumSize;
    spineEntry.zipMethod = stat.method;
    spineEntry.zipCompressedSize = stat.compressedSize;
    spineEntry.zipUncompressedSize = stat.uncompressedSize;
    spineEntry.zipLocalHeaderOffset = stat.localHeaderOffset;

    // Write out spine data to book.bin
    writeBookSpineEntry(out, spineEntry);
  }
  if (batched) LOG_DBG("BMC", "Spine stats: %d items in %d central-directory walks", spineCount, walks);
  targets.clear();
  targets.shrink_to_fit();
  // Close opened zip file
  zip.close();

  // Loop through toc entries from toc file writing to book.bin
  tocIn.seek(0);
  for (int i = 0; i < tocCount; i++) {
    auto tocEntry = readTocEntry(tocIn);
    writeTocEntry(out, tocEntry);
  }

  const bool flushed = out.flush();
  // Explicit close() required: member variables persist beyond function scope
  bookFile.close();
  spineFile.close();
  tocFile.close();
  if (!flushed) {
    LOG_ERR("BMC", "book.bin write failed short");
    Storage.remove((cachePath + bookBinFile).c_str());
    return false;
  }

  LOG_DBG("BMC", "Successfully built book.bin");
  return true;
}

bool BookMetadataCache::cleanupTmpFiles() const {
  const auto spineBinFile = cachePath + tmpSpineBinFile;
  if (Storage.exists(spineBinFile.c_str())) {
    Storage.remove(spineBinFile.c_str());
  }
  const auto tocBinFile = cachePath + tmpTocBinFile;
  if (Storage.exists(tocBinFile.c_str())) {
    Storage.remove(tocBinFile.c_str());
  }
  return true;
}

uint32_t BookMetadataCache::writeSpineEntry(serialization::BufferedFileWriter& out, const SpineEntry& entry) const {
  const uint32_t pos = out.position();
  serialization::writeString(out, entry.href);
  serialization::writePod(out, entry.cumulativeSize);
  serialization::writePod(out, entry.tocIndex);
  return pos;
}

uint32_t BookMetadataCache::writeBookSpineEntry(serialization::BufferedFileWriter& out, const SpineEntry& entry) const {
  const uint32_t pos = writeSpineEntry(out, entry);
  serialization::writePod(out, entry.zipMethod);
  serialization::writePod(out, entry.zipCompressedSize);
  serialization::writePod(out, entry.zipUncompressedSize);
  serialization::writePod(out, entry.zipLocalHeaderOffset);
  return pos;
}

uint32_t BookMetadataCache::writeTocEntry(serialization::BufferedFileWriter& out, const TocEntry& entry) const {
  const uint32_t pos = out.position();
  serialization::writeString(out, entry.title);
  serialization::writeString(out, entry.href);
  serialization::writeString(out, entry.anchor);
  serialization::writePod(out, entry.level);
  serialization::writePod(out, entry.spineIndex);
  return pos;
}

BookMetadataCache::SpineEntry BookMetadataCache::readSpineEntry(serialization::BufferedFileReader& in) const {
  SpineEntry entry;
  serialization::readString(in, entry.href);
  serialization::readPod(in, entry.cumulativeSize);
  serialization::readPod(in, entry.tocIndex);
  return entry;
}

BookMetadataCache::TocEntry BookMetadataCache::readTocEntry(serialization::BufferedFileReader& in) const {
  TocEntry entry;
  serialization::readString(in, entry.title);
  serialization::readString(in, entry.href);
  serialization::readString(in, entry.anchor);
  serialization::readPod(in, entry.level);
  serialization::readPod(in, entry.spineIndex);
  return entry;
}

uint32_t BookMetadataCache::writeSpineEntry(FsFile& file, const SpineEntry& entry) const {
  const uint32_t pos = file.position();
  serialization::writeString(file, entry.href);
  serialization::writePod(file, entry.cumulativeSize);
  serialization::writePod(file, entry.tocIndex);
  return pos;
}

uint32_t BookMetadataCache::writeTocEntry(FsFile& file, const TocEntry& entry) const {
  const uint32_t pos = file.position();
  serialization::writeString(file, entry.title);
  serialization::writeString(file, entry.href);
  serialization::writeString(file, entry.anchor);
  serialization::writePod(file, entry.level);
  serialization::writePod(file, entry.spineIndex);
  return pos;
}

// Note: for the LUT to be accurate, this **MUST** be called for all spine items before `addTocEntry` is ever called
// this is because in this function we're marking positions of the items
void BookMetadataCache::createSpineEntry(const std::string& href) {
  if (!buildMode || !spineFile) {
    LOG_DBG("BMC", "createSpineEntry called but not in build mode");
    return;
  }

  const SpineEntry entry(href, 0, -1);
  writeSpineEntry(spineFile, entry);
  spineCount++;
}

void BookMetadataCache::createTocEntry(const std::string& title, const std::string& href, const std::string& anchor,
                                       const uint8_t level) {
  if (!buildMode || !tocFile || !spineFile) {
    LOG_DBG("BMC", "createTocEntry called but not in build mode");
    return;
  }

  const int16_t spineIndex = findSpineIndexForHref(href);
  if (spineIndex == -1) {
    LOG_DBG("BMC", "createTocEntry: Could not find spine item for TOC href %s", href.c_str());
  }

  const TocEntry entry(title, href, anchor, level, spineIndex);
  writeTocEntry(tocFile, entry);
  tocCount++;
}

void BookMetadataCache::createPageListEntry(const std::string& label, const std::string& href,
                                            const std::string& anchor) {
  if (!buildMode || !spineFile || !pageListWriter) return;
  // A page list has hundreds of entries but they run in document order, so
  // consecutive ones share a file: resolve each file once, not each page. (The
  // small-spine lookup is a linear read of the spine temp file.)
  if (!pageListWriter->memoValid || pageListWriter->memoHref != href) {
    pageListWriter->memoHref = href;
    pageListWriter->memoSpine = findSpineIndexForHref(href);
    pageListWriter->memoValid = true;
  }
  // An entry pointing outside the spine has nowhere to jump to; the writer drops it.
  pageListWriter->add(label, pageListWriter->memoSpine, anchor);
}

int16_t BookMetadataCache::findSpineIndexForHref(const std::string& href) {
  int16_t spineIndex = -1;

  if (useSpineHrefIndex) {
    uint64_t targetHash = fnvHash64(href);
    uint16_t targetLen = static_cast<uint16_t>(href.size());

    auto it =
        std::lower_bound(spineHrefIndex.begin(), spineHrefIndex.end(), SpineHrefIndexEntry{targetHash, targetLen, 0},
                         [](const SpineHrefIndexEntry& a, const SpineHrefIndexEntry& b) {
                           return a.hrefHash < b.hrefHash || (a.hrefHash == b.hrefHash && a.hrefLen < b.hrefLen);
                         });

    while (it != spineHrefIndex.end() && it->hrefHash == targetHash && it->hrefLen == targetLen) {
      spineIndex = it->spineIndex;
      break;
    }

  } else {
    spineFile.seek(0);
    for (int i = 0; i < spineCount; i++) {
      auto spineEntry = readSpineEntry(spineFile);
      if (spineEntry.href == href) {
        spineIndex = static_cast<int16_t>(i);
        break;
      }
    }
  }
  return spineIndex;
}

/* ============= READING / LOADING FUNCTIONS ================ */

bool BookMetadataCache::isCurrent(const std::string& cachePath) {
  const std::string path = cachePath + bookBinFile;
  // exists() first: openFileForRead logs an error for a missing file, and a
  // missing book.bin is the normal first-open case, not a fault.
  if (!Storage.exists(path.c_str())) return false;
  FsFile file;
  if (!Storage.openFileForRead("BMC", path, file)) return false;
  uint32_t magic = 0;
  uint8_t version = 0;
  const bool ok = serialization::tryReadPod(file, magic) && magic == BOOK_CACHE_MAGIC &&
                  serialization::tryReadPod(file, version) && version == BOOK_CACHE_VERSION;
  file.close();
  return ok;
}

bool BookMetadataCache::load() {
  if (!Storage.openFileForRead("BMC", cachePath + bookBinFile, bookFile)) {
    return false;
  }

  cumulativeSizes.reset();
  cumulativeSizeCount = 0;
  cumulativeSizesTried = false;

  uint32_t magic = 0;
  uint8_t version = 0;
  if (!serialization::tryReadPod(bookFile, magic) || magic != BOOK_CACHE_MAGIC ||
      !serialization::tryReadPod(bookFile, version) || version != BOOK_CACHE_VERSION) {
    LOG_DBG("BMC", "Cache mismatch: expected magic %08lx v%d, got %08lx v%d",
            static_cast<unsigned long>(BOOK_CACHE_MAGIC), BOOK_CACHE_VERSION, static_cast<unsigned long>(magic),
            version);
    // Explicit close() required: member variable persists beyond function scope
    bookFile.close();
    return false;
  }

  serialization::readPod(bookFile, lutOffset);
  serialization::readPod(bookFile, spineCount);
  serialization::readPod(bookFile, tocCount);

  serialization::readString(bookFile, coreMetadata.title);
  serialization::readString(bookFile, coreMetadata.author);
  serialization::readString(bookFile, coreMetadata.language);
  serialization::readString(bookFile, coreMetadata.coverItemHref);
  serialization::readString(bookFile, coreMetadata.textReferenceHref);
  serialization::readString(bookFile, coreMetadata.tags);
  serialization::readString(bookFile, coreMetadata.seriesName);
  serialization::readString(bookFile, coreMetadata.seriesIndex);
  serialization::readString(bookFile, coreMetadata.publisher);
  serialization::readString(bookFile, coreMetadata.pubDate);
  serialization::readString(bookFile, coreMetadata.rating);
  serialization::readString(bookFile, coreMetadata.bookshelf);

  loaded = true;
  LOG_DBG("BMC", "Loaded cache data: %d spine, %d TOC entries", spineCount, tocCount);
  return true;
}

BookMetadataCache::SpineEntry BookMetadataCache::getSpineEntry(const int index) {
  if (!loaded) {
    LOG_ERR("BMC", "getSpineEntry called but cache not loaded");
    return {};
  }

  if (index < 0 || index >= static_cast<int>(spineCount)) {
    LOG_ERR("BMC", "getSpineEntry index %d out of range", index);
    return {};
  }

  // Seek to spine LUT item, read from LUT and get out data
  bookFile.seek(lutOffset + sizeof(uint32_t) * index);
  uint32_t spineEntryPos;
  serialization::readPod(bookFile, spineEntryPos);
  bookFile.seek(spineEntryPos);
  return readBookSpineEntry(bookFile);
}

void BookMetadataCache::cacheSpineCumulativeSizes() {
  // One attempt per load(): a failed allocation or a short read must not turn
  // every later lookup into another failed attempt.
  cumulativeSizesTried = true;
  cumulativeSizeCount = 0;
  if (spineCount == 0 || spineCount > MAX_CACHED_CUMULATIVE_SIZES) {
    return;
  }

  auto sizes = makeUniqueNoThrow<uint32_t[]>(spineCount);
  auto chunk = makeUniqueNoThrow<uint8_t[]>(CUMULATIVE_SIZE_READ_CHUNK);
  if (!sizes || !chunk) {
    LOG_DBG("BMC", "Could not allocate %u-byte cumulative size cache; using SD lookups",
            static_cast<unsigned>(spineCount * sizeof(uint32_t)));
    return;
  }

  // Spine entries are written back to back in spine order (buildBookBin), so one
  // forward pass from the first entry covers them all.
  uint32_t firstEntryPos = 0;
  if (!bookFile.seek(lutOffset) || !readExact(bookFile, &firstEntryPos, sizeof(firstEntryPos)) ||
      !bookFile.seek(firstEntryPos)) {
    LOG_DBG("BMC", "Could not seek to spine data for cumulative size cache; using SD lookups");
    return;
  }

  size_t fill = 0;
  size_t off = 0;
  // Copies (dst != nullptr) or skips the next n bytes of the stream, refilling the chunk as needed.
  const auto pull = [&](uint8_t* dst, size_t n) -> bool {
    while (n > 0) {
      if (off == fill) {
        const int got = bookFile.read(chunk.get(), CUMULATIVE_SIZE_READ_CHUNK);
        if (got <= 0) return false;
        fill = static_cast<size_t>(got);
        off = 0;
      }
      const size_t take = std::min(n, fill - off);
      if (dst) {
        memcpy(dst, chunk.get() + off, take);
        dst += take;
      }
      off += take;
      n -= take;
    }
    return true;
  };

  for (uint16_t i = 0; i < spineCount; ++i) {
    // Entry layout (writeBookSpineEntry): u32 hrefLen, href bytes, u32 cumulativeSize, i16 tocIndex,
    // then BOOK_SPINE_STAT_BYTES of ZIP stat. Fields are copied out bytewise: they sit at
    // unaligned offsets in the chunk.
    uint32_t hrefLen = 0;
    uint8_t raw[sizeof(uint32_t)];
    uint32_t size = 0;
    if (!pull(raw, sizeof(raw))) break;
    memcpy(&hrefLen, raw, sizeof(hrefLen));
    if (!pull(nullptr, hrefLen) || !pull(raw, sizeof(raw)) || !pull(nullptr, sizeof(int16_t) + BOOK_SPINE_STAT_BYTES)) {
      break;
    }
    memcpy(&size, raw, sizeof(size));
    sizes[i] = size;
    cumulativeSizeCount = static_cast<uint16_t>(i + 1);
  }

  if (cumulativeSizeCount != spineCount) {
    LOG_DBG("BMC", "Could not populate cumulative size cache; using SD lookups");
    cumulativeSizeCount = 0;
    return;
  }

  cumulativeSizes = std::move(sizes);
}

BookMetadataCache::CacheSize BookMetadataCache::getSpineCumulativeSize(const int index) {
  if (!loaded) {
    LOG_ERR("BMC", "getSpineCumulativeSize called but cache not loaded");
    return 0;
  }

  if (index < 0 || index >= static_cast<int>(spineCount)) {
    LOG_ERR("BMC", "getSpineCumulativeSize index %d out of range", index);
    return 0;
  }

  if (!cumulativeSizesTried) {
    cacheSpineCumulativeSizes();
  }
  if (cumulativeSizes && index < static_cast<int>(cumulativeSizeCount)) {
    return cumulativeSizes[index];
  }

  // Uncached (spine over the cap, or no memory): LUT seek + entry seek, reading
  // only the size field rather than building the whole SpineEntry.
  uint32_t spineEntryPos = 0;
  uint32_t hrefLen = 0;
  CacheSize size = 0;
  if (!bookFile.seek(lutOffset + sizeof(uint32_t) * index) ||
      !readExact(bookFile, &spineEntryPos, sizeof(spineEntryPos)) || !bookFile.seek(spineEntryPos) ||
      !readExact(bookFile, &hrefLen, sizeof(hrefLen)) || !bookFile.seekCur(hrefLen) ||
      !readExact(bookFile, &size, sizeof(size))) {
    LOG_ERR("BMC", "Failed to read cumulative size for spine item %d", index);
    return 0;
  }
  return size;
}

BookMetadataCache::TocEntry BookMetadataCache::getTocEntry(const int index) {
  if (!loaded) {
    LOG_ERR("BMC", "getTocEntry called but cache not loaded");
    return {};
  }

  if (index < 0 || index >= static_cast<int>(tocCount)) {
    LOG_ERR("BMC", "getTocEntry index %d out of range", index);
    return {};
  }

  // Seek to TOC LUT item, read from LUT and get out data
  bookFile.seek(lutOffset + sizeof(uint32_t) * spineCount + sizeof(uint32_t) * index);
  uint32_t tocEntryPos;
  serialization::readPod(bookFile, tocEntryPos);
  bookFile.seek(tocEntryPos);
  return readTocEntry(bookFile);
}

BookMetadataCache::SpineEntry BookMetadataCache::readSpineEntry(FsFile& file) const {
  SpineEntry entry;
  serialization::readString(file, entry.href);
  serialization::readPod(file, entry.cumulativeSize);
  serialization::readPod(file, entry.tocIndex);
  return entry;
}

BookMetadataCache::SpineEntry BookMetadataCache::readBookSpineEntry(FsFile& file) const {
  SpineEntry entry;
  serialization::readString(file, entry.href);
  // The fixed fields in one call, not one each (every call takes the storage mutex). Copied out
  // field by field: they sit at arbitrary offsets in the byte buffer.
  uint8_t fixed[BOOK_SPINE_FIXED_BYTES];
  if (!readExact(file, fixed, sizeof(fixed))) {
    LOG_ERR("BMC", "Short spine record for %s", entry.href.c_str());
    return entry;
  }
  size_t at = 0;
  const auto get = [&fixed, &at](auto& field) {
    memcpy(&field, fixed + at, sizeof(field));
    at += sizeof(field);
  };
  get(entry.cumulativeSize);
  get(entry.tocIndex);
  get(entry.zipMethod);
  get(entry.zipCompressedSize);
  get(entry.zipUncompressedSize);
  get(entry.zipLocalHeaderOffset);
  static_assert(sizeof(entry.cumulativeSize) + sizeof(entry.tocIndex) + sizeof(entry.zipMethod) +
                        sizeof(entry.zipCompressedSize) + sizeof(entry.zipUncompressedSize) +
                        sizeof(entry.zipLocalHeaderOffset) ==
                    BOOK_SPINE_FIXED_BYTES,
                "book.bin spine record changed: update BOOK_SPINE_FIXED_BYTES and bump BOOK_CACHE_VERSION");
  return entry;
}

BookMetadataCache::TocEntry BookMetadataCache::readTocEntry(FsFile& file) const {
  TocEntry entry;
  serialization::readString(file, entry.title);
  serialization::readString(file, entry.href);
  serialization::readString(file, entry.anchor);
  serialization::readPod(file, entry.level);
  serialization::readPod(file, entry.spineIndex);
  return entry;
}
