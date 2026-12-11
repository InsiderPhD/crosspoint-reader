#pragma once

#include <Print.h>
#include <ZipFile.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "Epub/BookMetadataCache.h"
#include "Epub/css/CssParser.h"

class Epub {
  // the ncx file (EPUB 2)
  std::string tocNcxItem;
  // the nav file (EPUB 3)
  std::string tocNavItem;
  // where is the EPUBfile?
  std::string filepath;
  // the base path for items in the EPUB file
  std::string contentBasePath;
  // Uniq cache key based on filepath
  std::string cachePath;
  // Spine and TOC cache
  std::unique_ptr<BookMetadataCache> bookMetadataCache;
  // CSS parser for styling
  std::unique_ptr<CssParser> cssParser;
  // CSS files
  std::vector<std::string> cssFiles;

  bool findContentOpfFile(std::string* contentOpfFile) const;
  bool parseContentOpf(BookMetadataCache::BookMetadata& bookMetadata, bool writeSpineEntries = true);
  bool parseTocNcxFile() const;
  bool parseTocNavFile() const;
  void discoverCssFilesFromZip();
  void parseCssFiles() const;

  // book.bin answers the status bar asks for every page it draws, which do not change while the
  // metadata is loaded: the current spine's TOC index and that TOC entry (each was two seeks and
  // a string read per call, four per page render; witchhunt-reader 91479b753). Forgotten whenever
  // the metadata cache is (re)loaded. Cumulative sizes already live in RAM (BookMetadataCache).
  mutable int tocForSpineMemoSpine_ = -1;
  mutable int tocForSpineMemoToc_ = -1;
  mutable int tocEntryMemoIndex_ = -1;
  mutable BookMetadataCache::TocEntry tocEntryMemo_;
  void forgetMetadataMemos() const;

  // Every item read used to construct a fresh ZipFile, each re-running the EOCD scan (a 1 KB
  // read of the archive's tail) and walking the central directory from its first entry. The
  // archive's details and the lookup cursor are kept here and handed to each short-lived
  // ZipFile (primeZip / adoptZipDetails; witchhunt-reader 7507f2fcc, 3358303ed).
  mutable ZipFile::ZipDetails zipDetails_ = {0, 0, false};
  mutable uint32_t zipLookupCursor_ = 0;
  // The last entry looked up by name and its stat: a document is sized and then read
  // (container.xml, the OPF, the NCX, each stylesheet), and the read's lookup was a second walk
  // for the same name. One entry, ~16 B plus the path.
  mutable std::string statMemoPath_;
  mutable ZipFile::FileStatSlim statMemo_ = {};
  mutable bool statMemoValid_ = false;
  // The package documents' entries (container.xml, the OPF, the NCX, the stylesheets) noted as
  // the stylesheet discovery walks the directory, so the NCX / nav and every stylesheet are then
  // found without a walk of their own. ~1.3 KB, allocated by that walk and freed when load()
  // returns (witchhunt-reader 7870fcaba).
  mutable std::unique_ptr<ZipFile::KnownEntries> knownEntries_;
  void primeZip(ZipFile& zip) const;
  void adoptZipDetails(const ZipFile& zip) const;
  // The stat of the entry at the normalised `path`: the memo, a known entry, or one lookup.
  bool lookupItemStat(ZipFile& zip, const std::string& path, ZipFile::FileStatSlim* out) const;

 public:
  // Hard cap on the cached book description (Calibre comments are multi-KB HTML).
  // Bounds parser growth, sidecar size, and the on-screen read buffer so a large
  // description can never threaten the RAM ceiling. Tune here if needed.
  static constexpr size_t MAX_DESCRIPTION_BYTES = 4096;

  explicit Epub(std::string filepath, const std::string& cacheDir) : filepath(std::move(filepath)) {
    cachePath = resolveCachePath(this->filepath, cacheDir);
  }
  ~Epub() = default;
  // Cache directory for a book: a key based on the filepath.
  static std::string cachePathFor(const std::string& filepath, const std::string& cacheDir) {
    return cacheDir + "/epub_" + std::to_string(std::hash<std::string>{}(filepath));
  }
  // cachePathFor() plus CrossInk swap compatibility: CrossInk keys EPUB caches by
  // ZipFile::fnvHash64(filepath) and renames our std::hash dir to that name when it
  // opens a book. If our dir is missing but CrossInk's exists, rename it back so
  // progress, per-book settings and sidecars survive flashing back. Never renames
  // the other way. Fast path is a single Storage.exists() on our own dir.
  static std::string resolveCachePath(const std::string& filepath, const std::string& cacheDir);
  // True when load(true, skipLoadingCss) will take its fast path for this book: a
  // book.bin of the current version exists and, unless CSS is skipped, so does a
  // current CSS rules cache. Costs two file opens and two 1-byte reads, no parsing.
  // A missing or stale cache returns false, i.e. "this open will rebuild something".
  static bool hasCache(const std::string& filepath, const std::string& cacheDir, bool skipLoadingCss);
  std::string& getBasePath() { return contentBasePath; }
  bool load(bool buildIfMissing = true, bool skipLoadingCss = false);
  // Metadata-only read for the Library index scan, which visits every EPUB on
  // the card and cannot afford a full load() per book. Parses the OPF up to
  // </metadata> and nothing else: no book.bin, no spine/TOC, no CSS, no cache
  // directory, no sidecars. `tags` receives every dc:subject joined with ", "
  // (as Epub::getTags does) and `seriesIndex` the raw calibre:series_index.
  // Any of the three optional outputs may be null.
  bool loadMetadata(std::string& title, std::string& author, std::string* series = nullptr, std::string* tags = nullptr,
                    std::string* seriesIndex = nullptr);
  bool clearCache() const;
  void setupCacheDir() const;
  const std::string& getCachePath() const;
  const std::string& getPath() const;
  const std::string& getTitle() const;
  const std::string& getAuthor() const;
  const std::string& getLanguage() const;
  const std::string& getTags() const;
  const std::string& getSeriesName() const;
  // Series index cleaned for display (Calibre stores it as a float, e.g. "1.0" -> "1").
  std::string getSeriesIndex() const;
  const std::string& getPublisher() const;
  // Publication date trimmed to YYYY-MM-DD (dc:date is often a full ISO timestamp).
  std::string getPublishedDate() const;
  // calibre:rating is a 0-10 scale; returned as "N/5" (e.g. "4/5", "4.5/5"), empty if unset.
  std::string getRating() const;
  const std::string& getBookshelf() const;
  // Path to the lazily-stored description sidecar (read on demand into a bounded
  // buffer; deliberately NOT returned as a heap std::string).
  std::string getDescriptionPath() const;
  // ISBN-13 sidecar written on the metadata-build pass; absent when the book has
  // no valid ISBN or its cache predates the sidecar.
  std::string getIsbnPath() const;
  // ASIN sidecar, same lifecycle as the ISBN one.
  std::string getAsinPath() const;
  bool hasDescription() const;
  // gray: the 8-bit grayscale cover kept for the Picco's 16-level sleep screen.
  std::string getCoverBmpPath(bool cropped = false, bool gray = false) const;
  // gray: 8-bit grayscale (every tone, no dithering), JPEG and PNG covers only.
  // rejectProgressiveJpeg: fail instead of converting a progressive JPEG, which
  // only decodes at 1/8 and would give a blurry upscale.
  bool generateCoverBmp(bool cropped = false, bool gray = false, bool rejectProgressiveJpeg = false) const;
  std::string getThumbBmpPath() const;
  std::string getThumbBmpPath(int height) const;
  bool generateThumbBmp(int height) const;
  // Same, but when the `secondHeight` thumbnail is missing too and the cover
  // is a JPEG, both are written from one decode (the Home and Library sizes
  // of a book the two screens share). Any other case falls back to
  // generateThumbBmp(height); the result is that of the `height` thumbnail.
  bool generateThumbBmp(int height, int secondHeight) const;
  // Path of the cover image file that may sit beside the book
  // ("/Books/Title.epub" -> "/Books/Title.jpg"), for `ext` including the dot.
  std::string sidecarCoverPath(const char* ext) const;
  // The first cover sidecar that exists (.jpg, .jpeg, .png), or "" when there is none.
  std::string findSidecarCover() const;
  // Build the thumbnail from that sidecar, if one is there and converts.
  //
  // A sidecar is the user's explicit choice (dropped on the card, or set from the
  // web Files page), so it wins over the book's own cover for every thumbnail and
  // for the sleep cover. The book's cover remains the fallback when the sidecar is
  // missing or does not decode.
  bool generateThumbBmpFromSidecar(int height) const;
  // Packaged device thumbnail: a pre-sized JPEG at META-INF/thumbnail.jpg (written
  // by scripts/add_epub_thumbnail.py). Converting it is much cheaper than decoding a
  // full-size cover. Thumbnails only: it is too small for the sleep cover.
  static constexpr const char* PACKAGED_THUMBNAIL_PATH = "META-INF/thumbnail.jpg";
  bool generateThumbBmpFromPackagedThumbnail(int height) const;
  // Delete every cover and thumbnail BMP derived from the book's artwork, so the
  // next request rebuilds them from whatever source now wins. Layout, progress and
  // metadata are untouched.
  void invalidateCoverCache() const;
  // Called on load: if the sidecar cover was added, changed or removed since the
  // cached covers were built (a stamp in the cache dir records which file they came
  // from), invalidate them. Catches sidecars dropped on the card over USB.
  void syncCoverSidecarStamp() const;
  uint8_t* readItemContentsToBytes(const std::string& itemHref, size_t* size = nullptr,
                                   bool trailingNullByte = false) const;
  // allowEarlyStop: a sink that takes fewer bytes than offered has seen enough; the read ends
  // as a success instead of an error.
  bool readItemContentsToStream(const std::string& itemHref, Print& out, size_t chunkSize,
                                bool allowEarlyStop = false) const;
  bool getItemSize(const std::string& itemHref, size_t* size) const;
  // A spine item's ZIP central-directory stat, from its book.bin record (buildBookBin's walk
  // found it at the first open), so a chapter opens without a directory walk. A record the walk
  // did not find is looked up by name. False only if the entry cannot be found at all.
  bool getSpineItemStat(int spineIndex, ZipFile::FileStatSlim* out) const;
  // readItemContentsToStream for spine item `spineIndex`, opened straight from its stored stat.
  // Section's chapter extraction uses this; the stat is checked against the entry's name in
  // the archive, and a stale one (the book replaced in place) falls back to a lookup by name.
  bool readSpineItemContentsToStream(int spineIndex, Print& out, size_t chunkSize, bool allowEarlyStop = false) const;
  BookMetadataCache::SpineEntry getSpineItem(int spineIndex) const;
  BookMetadataCache::TocEntry getTocItem(int tocIndex) const;
  int getSpineItemsCount() const;
  int getTocItemsCount() const;
  int getSpineIndexForTocIndex(int tocIndex) const;
  int getTocIndexForSpineIndex(int spineIndex) const;
  // Whether spine item `spineIndex` is a contents page: the EPUB 3 nav document, or a chapter
  // whose first 8 KB carry a `toc` nav type / `doc-toc` role or a "Contents" title/heading.
  // Reads the chapter head from the ZIP; `scanSucceeded` (optional) reports whether that read
  // worked, as a false answer from a failed read means nothing.
  bool isNavigationDocumentSpine(int spineIndex, bool* scanSucceeded = nullptr) const;
  size_t getCumulativeSpineItemSize(int spineIndex) const;
  int getSpineIndexForTextReference() const;

  size_t getBookSize() const;
  float calculateProgress(int currentSpineIndex, float currentSpineRead) const;
  CssParser* getCssParser() const { return cssParser.get(); }
  int resolveHrefToSpineIndex(const std::string& href) const;
};
