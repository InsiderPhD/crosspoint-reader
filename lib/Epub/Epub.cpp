#include "Epub.h"

#include <Bitmap.h>
#include <FsHelpers.h>
#include <GifCommon.h>
#include <GifImageLayout.h>
#include <GifLimitedWriter.h>
#include <GifToBmpConverter.h>
#include <HalStorage.h>
#include <JpegToBmpConverter.h>
#include <Logging.h>
#include <Memory.h>
#include <PngToBmpConverter.h>
#include <ZipFile.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Epub/parsers/ContainerParser.h"
#include "Epub/parsers/ContentOpfParser.h"
#include "Epub/parsers/TocNavParser.h"
#include "Epub/parsers/TocNcxParser.h"

namespace {

bool coverBmpIsReadable(const std::string& path) {
  FsFile file;
  if (!Storage.openFileForRead("EBP", path, file)) return false;

  Bitmap bitmap(file);
  const auto err = bitmap.parseHeaders();
  file.close();

  if (err != BmpReaderError::Ok) {
    LOG_ERR("EBP", "Cover BMP validation failed (err=%d): %s", static_cast<int>(err), path.c_str());
    return false;
  }
  return true;
}

// GIF cover -> BMP at outPath: the GIF is copied out of the zip (capped at 16 MB, so a lying
// directory entry cannot fill the card) and decoded from that temp file, as the JPEG and PNG
// covers are. `thumbHeight` 0 converts the full 2-bit cover, otherwise a 1-bit thumbnail.
bool convertGifCover(const Epub& epub, const std::string& href, const std::string& outPath, const bool cropped,
                     const int thumbHeight) {
  const auto gifTempPath = epub.getCachePath() + "/.cover.gif";
  FsFile gifFile;
  if (!Storage.openFileForWrite("EBP", gifTempPath, gifFile)) return false;
  GifLimitedWriter limited(gifFile, GifCommon::MAX_FILE_BYTES);
  const bool extracted = epub.readItemContentsToStream(href, limited, 1024);
  gifFile.close();
  if (!extracted || !Storage.openFileForRead("EBP", gifTempPath, gifFile)) {
    LOG_ERR("EBP", "GIF cover extraction failed or exceeded %u bytes",
            static_cast<unsigned>(GifCommon::MAX_FILE_BYTES));
    Storage.remove(gifTempPath.c_str());
    return false;
  }

  FsFile bmpFile;
  if (!Storage.openFileForWrite("EBP", outPath, bmpFile)) {
    gifFile.close();
    Storage.remove(gifTempPath.c_str());
    return false;
  }
  const bool success = thumbHeight > 0 ? GifToBmpConverter::gifFileTo1BitBmpStreamWithSize(
                                             gifFile, bmpFile, static_cast<int>(thumbHeight * 0.6), thumbHeight)
                                       : GifToBmpConverter::gifFileToBmpStream(gifFile, bmpFile, cropped);
  gifFile.close();
  bmpFile.flush();
  bmpFile.close();
  Storage.remove(gifTempPath.c_str());
  if (!success) Storage.remove(outPath.c_str());
  return success;
}

// Decides whether a spine document is a contents page from its first few KB: an EPUB 3
// `epub:type="toc"` / `role="doc-toc"` landmark, or a <title>/<h1>/<h2> reading "Contents" or
// "Table of Contents". A Print sink so the chapter streams out of the ZIP in chunks: nothing
// is buffered beyond one tag (192 B) and one heading label (64 B), both on this object.
// write() returns short once it has an answer or has scanned enough, which ends the read
// early (ZipFile allowEarlyStop). CrossInk f5be9eb7eb.
class ContentsDocumentScanner final : public Print {
 public:
  bool isContentsDocument() const { return contentsDocument; }

  size_t write(const uint8_t data) override { return write(&data, 1); }

  size_t write(const uint8_t* buffer, const size_t size) override {
    for (size_t index = 0; index < size; index++) {
      if (scannedBytes >= kMaxScanBytes || contentsDocument) return index;
      consume(static_cast<char>(buffer[index]));
      scannedBytes++;
    }
    return size;
  }

 private:
  static constexpr size_t kMaxScanBytes = 8 * 1024;
  static constexpr size_t kMaxTagLength = 192;
  static constexpr size_t kMaxLabelLength = 64;

  char tag[kMaxTagLength] = {};
  char label[kMaxLabelLength] = {};
  size_t tagLength = 0;
  size_t labelLength = 0;
  size_t scannedBytes = 0;
  bool insideTag = false;
  bool collectingLabel = false;
  bool contentsDocument = false;

  // `type="toc"` or `epub:type="toc"` anywhere in an (already lower-cased) tag.
  static bool hasTocTypeAttribute(const char* tag) {
    for (const char* attr = tag; (attr = std::strstr(attr, "type")) != nullptr; attr += 4) {
      const char preceding = attr == tag ? ' ' : attr[-1];
      if (preceding != ' ' && preceding != '\t' && preceding != '\r' && preceding != '\n' && preceding != ':') {
        continue;
      }
      const char* value = attr + 4;
      while (std::isspace(static_cast<unsigned char>(*value))) value++;
      if (*value++ != '=') continue;
      while (std::isspace(static_cast<unsigned char>(*value))) value++;
      const char quote = *value == '\'' || *value == '"' ? *value++ : '\0';
      if (std::strncmp(value, "toc", 3) != 0) continue;
      const char terminator = value[3];
      if ((quote && terminator == quote) ||
          (!quote && (terminator == '\0' || std::isspace(static_cast<unsigned char>(terminator))))) {
        return true;
      }
    }
    return false;
  }

  void clearLabel() {
    labelLength = 0;
    label[0] = '\0';
  }

  void appendLabel(const char c) {
    if (labelLength + 1 >= kMaxLabelLength) return;
    const unsigned char byte = static_cast<unsigned char>(c);
    if (std::isspace(byte)) {
      if (labelLength == 0 || label[labelLength - 1] == ' ') return;
      label[labelLength++] = ' ';
    } else {
      label[labelLength++] = static_cast<char>(std::tolower(byte));
    }
    label[labelLength] = '\0';
  }

  void finishTag() {
    tag[tagLength] = '\0';
    const char* name = tag;
    while (*name == ' ' || *name == '\t' || *name == '\r' || *name == '\n') name++;
    const bool closing = *name == '/';
    if (closing) name++;
    const bool title = std::strncmp(name, "title", 5) == 0 && (name[5] == '\0' || std::isspace(name[5]));
    const bool heading =
        name[0] == 'h' && (name[1] == '1' || name[1] == '2') && (name[2] == '\0' || std::isspace(name[2]));

    if (!closing && (std::strstr(name, "doc-toc") || hasTocTypeAttribute(name))) {
      contentsDocument = true;
    }
    if (!closing && (title || heading)) {
      collectingLabel = true;
      clearLabel();
    } else if (closing && (title || heading)) {
      while (labelLength > 0 && label[labelLength - 1] == ' ') label[--labelLength] = '\0';
      if (std::strcmp(label, "contents") == 0 || std::strcmp(label, "table of contents") == 0) {
        contentsDocument = true;
      }
      collectingLabel = false;
    }
  }

  void consume(const char c) {
    if (insideTag) {
      if (c == '>') {
        finishTag();
        tagLength = 0;
        insideTag = false;
      } else if (tagLength + 1 < kMaxTagLength) {
        tag[tagLength++] = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      return;
    }
    if (c == '<') {
      insideTag = true;
      tagLength = 0;
    } else if (collectingLabel) {
      appendLabel(c);
    }
  }
};

}  // namespace

bool Epub::findContentOpfFile(std::string* contentOpfFile) const {
  const auto containerPath = "META-INF/container.xml";
  size_t containerSize;

  // Get file size without loading it all into heap
  if (!getItemSize(containerPath, &containerSize)) {
    LOG_ERR("EBP", "Could not find or size META-INF/container.xml");
    return false;
  }

  ContainerParser containerParser(containerSize);

  if (!containerParser.setup()) {
    return false;
  }

  // Stream read (reusing your existing stream logic)
  if (!readItemContentsToStream(containerPath, containerParser, 512)) {
    LOG_ERR("EBP", "Could not read META-INF/container.xml");
    return false;
  }

  // Extract the result
  if (containerParser.fullPath.empty()) {
    LOG_ERR("EBP", "Could not find valid rootfile in container.xml");
    return false;
  }

  *contentOpfFile = std::move(containerParser.fullPath);
  return true;
}

bool Epub::parseContentOpf(BookMetadataCache::BookMetadata& bookMetadata, const bool writeSpineEntries) {
  std::string contentOpfFilePath;
  if (!findContentOpfFile(&contentOpfFilePath)) {
    LOG_ERR("EBP", "Could not find content.opf in zip");
    return false;
  }

  contentBasePath = contentOpfFilePath.substr(0, contentOpfFilePath.find_last_of('/') + 1);

  LOG_DBG("EBP", "Parsing content.opf: %s", contentOpfFilePath.c_str());

  size_t contentOpfSize;
  if (!getItemSize(contentOpfFilePath, &contentOpfSize)) {
    LOG_ERR("EBP", "Could not get size of content.opf");
    return false;
  }

  ContentOpfParser opfParser(getCachePath(), getBasePath(), contentOpfSize,
                             writeSpineEntries ? bookMetadataCache.get() : nullptr);
  if (!opfParser.setup()) {
    LOG_ERR("EBP", "Could not setup content.opf parser");
    return false;
  }

  if (!readItemContentsToStream(contentOpfFilePath, opfParser, 1024)) {
    LOG_ERR("EBP", "Could not read content.opf");
    return false;
  }

  // Grab data from opfParser into epub
  bookMetadata.title = opfParser.title;
  bookMetadata.author = opfParser.author;
  bookMetadata.language = opfParser.language;
  bookMetadata.coverItemHref = opfParser.coverItemHref;

  // Guide-based cover fallback: if no cover found via metadata/properties,
  // try extracting the image reference from the guide's cover page XHTML
  if (bookMetadata.coverItemHref.empty() && !opfParser.guideCoverPageHref.empty()) {
    LOG_DBG("EBP", "No cover from metadata, trying guide cover page: %s", opfParser.guideCoverPageHref.c_str());
    size_t coverPageSize;
    uint8_t* coverPageData = readItemContentsToBytes(opfParser.guideCoverPageHref, &coverPageSize, true);
    if (coverPageData) {
      const std::string coverPageHtml(reinterpret_cast<char*>(coverPageData), coverPageSize);
      free(coverPageData);

      // Determine base path of the cover page for resolving relative image references
      std::string coverPageBase;
      const auto lastSlash = opfParser.guideCoverPageHref.rfind('/');
      if (lastSlash != std::string::npos) {
        coverPageBase = opfParser.guideCoverPageHref.substr(0, lastSlash + 1);
      }

      // Search for image references: xlink:href="..." (SVG) and src="..." (img)
      std::string imageRef;
      for (const char* pattern : {"xlink:href=\"", "src=\""}) {
        auto pos = coverPageHtml.find(pattern);
        while (pos != std::string::npos) {
          pos += strlen(pattern);
          const auto endPos = coverPageHtml.find('"', pos);
          if (endPos != std::string::npos) {
            const auto ref = std::string_view{coverPageHtml}.substr(pos, endPos - pos);
            // Check if it's an image file
            if (FsHelpers::hasPngExtension(ref) || FsHelpers::hasJpgExtension(ref) || FsHelpers::hasGifExtension(ref)) {
              imageRef = ref;
              break;
            }
          }
          pos = coverPageHtml.find(pattern, pos);
        }
        if (!imageRef.empty()) break;
      }

      if (!imageRef.empty()) {
        bookMetadata.coverItemHref = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(coverPageBase + imageRef));
        LOG_DBG("EBP", "Found cover image from guide: %s", bookMetadata.coverItemHref.c_str());
      }
    }
  }

  bookMetadata.textReferenceHref = opfParser.textReferenceHref;
  bookMetadata.tags = opfParser.tags;
  bookMetadata.seriesName = opfParser.seriesName;
  bookMetadata.seriesIndex = opfParser.seriesIndex;
  bookMetadata.publisher = opfParser.publisher;
  bookMetadata.pubDate = opfParser.pubDate;
  bookMetadata.rating = opfParser.rating;
  bookMetadata.bookshelf = opfParser.bookshelf;

  // Persist the (large, optional) description to a lazy sidecar so it never lives in
  // book.bin / coreMetadata and is never loaded on the Library hot path. Only written
  // on the cache-building pass; read on demand by the Book Details view.
  if (writeSpineEntries) {
    std::string desc = opfParser.description;
    while (!desc.empty() && desc.back() == ' ') desc.pop_back();  // trim trailing collapse-space
    const auto descPath = getDescriptionPath();
    if (desc.empty()) {
      if (Storage.exists(descPath.c_str())) Storage.remove(descPath.c_str());
    } else {
      FsFile descFile;
      if (Storage.openFileForWrite("EBP", descPath, descFile)) {
        descFile.write(reinterpret_cast<const uint8_t*>(desc.data()), desc.size());
        descFile.close();
      } else {
        LOG_ERR("EBP", "Could not write description sidecar");
      }
    }

    // ISBN sidecar for tracker lookups (Hardcover). A sidecar rather than a
    // book.bin field: adding a field means a cache-version bump, which blanks
    // the Tags/Authors folder views for every book until a recache.
    const auto isbnPath = getIsbnPath();
    if (opfParser.isbn.empty()) {
      if (Storage.exists(isbnPath.c_str())) Storage.remove(isbnPath.c_str());
    } else if (!Storage.writeFile(isbnPath.c_str(), String(opfParser.isbn.c_str()))) {
      LOG_ERR("EBP", "Could not write ISBN sidecar");
    }
    // ASIN sidecar for sync servers that match on it (same reasoning as ISBN).
    const auto asinPath = getAsinPath();
    if (opfParser.asin.empty()) {
      if (Storage.exists(asinPath.c_str())) Storage.remove(asinPath.c_str());
    } else if (!Storage.writeFile(asinPath.c_str(), String(opfParser.asin.c_str()))) {
      LOG_ERR("EBP", "Could not write ASIN sidecar");
    }
  }

  if (!opfParser.tocNcxPath.empty()) {
    tocNcxItem = opfParser.tocNcxPath;
  }

  if (!opfParser.tocNavPath.empty()) {
    tocNavItem = opfParser.tocNavPath;
  }

  if (!opfParser.cssFiles.empty()) {
    cssFiles = opfParser.cssFiles;
  }

  LOG_DBG("EBP", "Successfully parsed content.opf");
  return true;
}

bool Epub::parseTocNcxFile() const {
  // the ncx file should have been specified in the content.opf file
  if (tocNcxItem.empty()) {
    LOG_DBG("EBP", "No ncx file specified");
    return false;
  }

  LOG_DBG("EBP", "Parsing toc ncx file: %s", tocNcxItem.c_str());

  size_t ncxSize = 0;
  if (!getItemSize(tocNcxItem, &ncxSize)) {
    LOG_ERR("EBP", "Could not get size of toc ncx file");
    return false;
  }

  TocNcxParser ncxParser(contentBasePath, ncxSize, bookMetadataCache.get());

  if (!ncxParser.setup()) {
    LOG_ERR("EBP", "Could not setup toc ncx parser");
    return false;
  }

  // Stream the inflated NCX straight into the parser (a Print) instead of round-tripping
  // through a temp file on the SD card (inflate -> write -> reopen -> reread -> delete).
  // Same shape as the content.opf parse above; the parser sees its end-of-document from
  // the inflated size, which for a plain ZIP entry is exactly what the stream delivers.
  if (!readItemContentsToStream(tocNcxItem, ncxParser, 1024)) {
    LOG_ERR("EBP", "Could not read toc ncx file");
    return false;
  }

  LOG_DBG("EBP", "Parsed TOC items");
  return true;
}

bool Epub::parseTocNavFile() const {
  // the nav file should have been specified in the content.opf file (EPUB 3)
  if (tocNavItem.empty()) {
    LOG_DBG("EBP", "No nav file specified");
    return false;
  }

  LOG_DBG("EBP", "Parsing toc nav file: %s", tocNavItem.c_str());

  size_t navSize = 0;
  if (!getItemSize(tocNavItem, &navSize)) {
    LOG_ERR("EBP", "Could not get size of toc nav file");
    return false;
  }

  // Note: We can't use `contentBasePath` here as the nav file may be in a different folder to the content.opf
  // and the HTMLX nav file will have hrefs relative to itself
  const std::string navContentBasePath = tocNavItem.substr(0, tocNavItem.find_last_of('/') + 1);
  TocNavParser navParser(navContentBasePath, navSize, bookMetadataCache.get());

  if (!navParser.setup()) {
    LOG_ERR("EBP", "Could not setup toc nav parser");
    return false;
  }

  // Stream the inflated nav document straight into the parser; see parseTocNcxFile().
  if (!readItemContentsToStream(tocNavItem, navParser, 1024)) {
    LOG_ERR("EBP", "Could not read toc nav file");
    return false;
  }

  LOG_DBG("EBP", "Parsed TOC nav items");
  return true;
}

void Epub::discoverCssFilesFromZip() {
  const std::string& opfDir = contentBasePath;
  ZipFile zf(filepath);
  primeZip(zf);

  // This walk reads the whole central directory anyway: note the package documents a first
  // open still has to look up by name after it (the NCX or nav, every stylesheet twice: sized
  // and read, and read again by the CSS pass), so none of those lookups walks the directory.
  // Heap: ~1.3 KB, freed when load() returns; none if the heap has no room (lookups then walk).
  if (!knownEntries_) knownEntries_ = makeUniqueNoThrow<ZipFile::KnownEntries>();
  ZipFile::KnownEntries* const known = knownEntries_.get();

  if (!zf.enumerateEntries([&](std::string_view filePath, const ZipFile::FileStatSlim& stat) {
        if (known && (filePath == "META-INF/container.xml" || FsHelpers::checkFileExtension(filePath, ".opf") ||
                      FsHelpers::checkFileExtension(filePath, ".ncx") || FsHelpers::hasCssExtension(filePath))) {
          known->add(filePath, stat);
        }

        if (!opfDir.empty() && filePath.find(opfDir) != 0) {
          return;
        }

        if (!FsHelpers::hasCssExtension(filePath)) {
          return;
        }

        if (std::find(cssFiles.begin(), cssFiles.end(), filePath) != cssFiles.end()) {
          return;
        }

        LOG_DBG("EBP", "Discovered CSS file via ZIP enumeration: %.*s", (int)filePath.size(), filePath.data());
        cssFiles.push_back(std::string{filePath});
      })) {
    LOG_ERR("EBP", "Failed to enumerate ZIP file paths for CSS discovery");
  }
  adoptZipDetails(zf);
}

void Epub::primeZip(ZipFile& zip) const {
  zip.seedDetails(zipDetails_);
  zip.seedLookupCursor(zipLookupCursor_);
  zip.seedKnownEntries(knownEntries_.get());
}

void Epub::adoptZipDetails(const ZipFile& zip) const {
  if (zip.lookupCursor() != 0) zipLookupCursor_ = zip.lookupCursor();
  if (!zipDetails_.isSet && zip.details().isSet) zipDetails_ = zip.details();
}

bool Epub::lookupItemStat(ZipFile& zip, const std::string& path, ZipFile::FileStatSlim* out) const {
  if (statMemoValid_ && statMemoPath_ == path) {
    *out = statMemo_;
    return true;
  }
  if (!zip.getFileStat(path.c_str(), out)) return false;
  statMemoPath_ = path;
  statMemo_ = *out;
  statMemoValid_ = true;
  return true;
}

void Epub::forgetMetadataMemos() const {
  tocForSpineMemoSpine_ = -1;
  tocForSpineMemoToc_ = -1;
  tocEntryMemoIndex_ = -1;
  tocEntryMemo_ = {};
}

void Epub::parseCssFiles() const {
  // Maximum CSS file size we'll attempt to parse (uncompressed)
  // Larger files risk memory exhaustion on ESP32
  constexpr size_t MAX_CSS_FILE_SIZE = 128 * 1024;  // 128KB
  // Minimum heap required before attempting CSS parsing
  constexpr size_t MIN_HEAP_FOR_CSS_PARSING = 64 * 1024;  // 64KB

  if (cssFiles.empty()) {
    LOG_DBG("EBP", "No CSS files to parse, but CssParser created for inline styles");
  }

  LOG_DBG("EBP", "CSS files to parse: %zu", cssFiles.size());

  // See if we have a cached version of the CSS rules
  if (cssParser->hasCache()) {
    LOG_DBG("EBP", "CSS cache exists, skipping parseCssFiles");
    return;
  }

  // No cache yet - parse CSS files
  const unsigned long parseStartMs = millis();
  for (const auto& cssPath : cssFiles) {
    LOG_DBG("EBP", "Parsing CSS file: %s", cssPath.c_str());

    // Check heap before parsing - CSS parsing allocates heavily
    const uint32_t freeHeap = ESP.getFreeHeap();
    if (freeHeap < MIN_HEAP_FOR_CSS_PARSING) {
      LOG_ERR("EBP", "Insufficient heap for CSS parsing (%u bytes free, need %zu), skipping: %s", freeHeap,
              MIN_HEAP_FOR_CSS_PARSING, cssPath.c_str());
      continue;
    }

    // Check CSS file size before decompressing - skip files that are too large
    size_t cssFileSize = 0;
    if (getItemSize(cssPath, &cssFileSize)) {
      if (cssFileSize > MAX_CSS_FILE_SIZE) {
        LOG_ERR("EBP", "CSS file too large (%zu bytes > %zu max), skipping: %s", cssFileSize, MAX_CSS_FILE_SIZE,
                cssPath.c_str());
        continue;
      }
    }

    // Extract CSS file to temp location
    const auto tmpCssPath = getCachePath() + "/.tmp.css";
    FsFile tempCssFile;
    if (!Storage.openFileForWrite("EBP", tmpCssPath, tempCssFile)) {
      LOG_ERR("EBP", "Could not create temp CSS file");
      continue;
    }
    if (!readItemContentsToStream(cssPath, tempCssFile, 1024)) {
      LOG_ERR("EBP", "Could not read CSS file: %s", cssPath.c_str());
      // Explicitly close() file before calling Storage.remove()
      tempCssFile.close();
      Storage.remove(tmpCssPath.c_str());
      continue;
    }
    // Explicitly close() file before reopening for reading
    tempCssFile.close();

    // Parse the CSS file
    if (!Storage.openFileForRead("EBP", tmpCssPath, tempCssFile)) {
      LOG_ERR("EBP", "Could not open temp CSS file for reading");
      Storage.remove(tmpCssPath.c_str());
      continue;
    }
    cssParser->loadFromStream(tempCssFile);
    // Explicitly close() file before calling Storage.remove()
    tempCssFile.close();
    Storage.remove(tmpCssPath.c_str());
  }

  // Save to cache for next time
  LOG_DBG("EBP", "Parsed %zu CSS rules (%zu descendant/child) from %zu files in %lu ms", cssParser->ruleCount(),
          cssParser->contextualRuleCount(), cssFiles.size(), millis() - parseStartMs);
  if (!cssParser->saveToCache()) {
    LOG_ERR("EBP", "Failed to save CSS rules to cache");
  }
  cssParser->clear();
}

std::string Epub::resolveCachePath(const std::string& filepath, const std::string& cacheDir) {
  std::string path = cachePathFor(filepath, cacheDir);
  if (Storage.exists(path.c_str())) return path;

  // Same key CrossInk computes in Epub::cachePathForFilePath(): FNV-1a 64 over the
  // exact filepath bytes handed to the Epub constructor.
  const std::string crossInkPath =
      cacheDir + "/epub_" + std::to_string(ZipFile::fnvHash64(filepath.c_str(), filepath.size()));
  if (crossInkPath == path || !Storage.exists(crossInkPath.c_str())) return path;

  if (Storage.rename(crossInkPath.c_str(), path.c_str())) {
    LOG_INF("EBP", "Adopted CrossInk EPUB cache: %s -> %s", crossInkPath.c_str(), path.c_str());
  } else {
    LOG_ERR("EBP", "Failed to adopt CrossInk EPUB cache: %s -> %s", crossInkPath.c_str(), path.c_str());
  }
  return path;
}

bool Epub::hasCache(const std::string& filepath, const std::string& cacheDir, const bool skipLoadingCss) {
  // Resolve (and adopt a CrossInk-named cache) here too: the reader calls this and
  // BookSettings::begin() before it constructs the Epub.
  const std::string path = resolveCachePath(filepath, cacheDir);
  if (!BookMetadataCache::isCurrent(path)) return false;
  return skipLoadingCss || CssParser::cacheIsCurrent(path);
}

// load in the meta data for the epub file
bool Epub::load(const bool buildIfMissing, const bool skipLoadingCss) {
  LOG_DBG("EBP", "Loading ePub: %s", filepath.c_str());

  // The package documents noted by the stylesheet discovery serve this load only.
  struct KnownEntriesScope {
    std::unique_ptr<ZipFile::KnownEntries>& entries;
    ~KnownEntriesScope() { entries.reset(); }
  } knownEntriesScope{knownEntries_};

  // Initialize spine/TOC cache
  bookMetadataCache.reset(new BookMetadataCache(cachePath));
  forgetMetadataMemos();
  // Always create CssParser - needed for inline style parsing even without CSS files
  cssParser.reset(new CssParser(cachePath));

  // Try to load existing cache first
  if (bookMetadataCache->load()) {
    if (!skipLoadingCss) {
      // Rebuild CSS cache when missing or when cache version changed (loadFromCache removes stale file)
      if (!cssParser->hasCache() || !cssParser->loadFromCache()) {
        LOG_DBG("EBP", "CSS rules cache missing or stale, attempting to parse CSS files");
        cssParser->deleteCache();

        BookMetadataCache::BookMetadata cachedMetadata = bookMetadataCache->coreMetadata;
        if (!parseContentOpf(cachedMetadata, /*writeSpineEntries=*/false)) {
          LOG_ERR("EBP", "Could not parse content.opf from cached bookMetadata for CSS files");
          // continue anyway - book will work without CSS and we'll still load any inline style CSS
        } else {
          discoverCssFilesFromZip();
        }
        bookMetadataCache.reset();
        parseCssFiles();
        bookMetadataCache.reset(new BookMetadataCache(cachePath));
        forgetMetadataMemos();
        if (!bookMetadataCache->load()) {
          LOG_ERR("EBP", "Failed to reload cache after CSS rebuild");
          return false;
        }
        // Invalidate section caches so they are rebuilt with the new CSS
        Storage.removeDir((cachePath + "/sections").c_str());
      }
    }
    // Release the resolved CSS rule map: it is only needed transiently while building
    // section caches, and Section::createSectionFile reloads it from cache on demand
    // (and clears it again afterwards). Holding it resident pins tens of KB for the
    // whole reading session — worst on a warm resume into an already-cached chapter,
    // where createSectionFile never runs and so never clears it. Inline-style parsing
    // is unaffected: clear() drops only rulesBySelector_.
    cssParser->clear();
    syncCoverSidecarStamp();
    LOG_DBG("EBP", "Loaded ePub: %s", filepath.c_str());
    return true;
  }

  // If we didn't load from cache above and we aren't allowed to build, fail now
  if (!buildIfMissing) {
    return false;
  }

  // Cache doesn't exist or is invalid, build it
  LOG_DBG("EBP", "Cache not found, building spine/TOC cache");
  setupCacheDir();

  const uint32_t indexingStart = millis();

  // Begin building cache - stream entries to disk immediately
  if (!bookMetadataCache->beginWrite()) {
    LOG_ERR("EBP", "Could not begin writing cache");
    return false;
  }

  // OPF Pass
  const uint32_t opfStart = millis();
  BookMetadataCache::BookMetadata bookMetadata;
  if (!bookMetadataCache->beginContentOpfPass()) {
    LOG_ERR("EBP", "Could not begin writing content.opf pass");
    return false;
  }
  if (!parseContentOpf(bookMetadata)) {
    LOG_ERR("EBP", "Could not parse content.opf");
    return false;
  }
  discoverCssFilesFromZip();
  if (!bookMetadataCache->endContentOpfPass()) {
    LOG_ERR("EBP", "Could not end writing content.opf pass");
    return false;
  }
  LOG_DBG("EBP", "OPF pass completed in %lu ms", millis() - opfStart);

  // TOC Pass - try EPUB 3 nav first, fall back to NCX
  const uint32_t tocStart = millis();
  if (!bookMetadataCache->beginTocPass()) {
    LOG_ERR("EBP", "Could not begin writing toc pass");
    return false;
  }

  bool tocParsed = false;

  // Try EPUB 3 nav document first (preferred)
  if (!tocNavItem.empty()) {
    LOG_DBG("EBP", "Attempting to parse EPUB 3 nav document");
    tocParsed = parseTocNavFile();
  }

  // Fall back to NCX if nav parsing failed or wasn't available
  if (!tocParsed && !tocNcxItem.empty()) {
    LOG_DBG("EBP", "Falling back to NCX TOC");
    tocParsed = parseTocNcxFile();
  }

  if (!tocParsed) {
    LOG_ERR("EBP", "Warning: Could not parse any TOC format");
    // Continue anyway - book will work without TOC
  }

  if (!bookMetadataCache->endTocPass()) {
    LOG_ERR("EBP", "Could not end writing toc pass");
    return false;
  }
  LOG_DBG("EBP", "TOC pass completed in %lu ms", millis() - tocStart);

  // Close the cache files
  if (!bookMetadataCache->endWrite()) {
    LOG_ERR("EBP", "Could not end writing cache");
    return false;
  }

  // Build final book.bin
  const uint32_t buildStart = millis();
  if (!bookMetadataCache->buildBookBin(filepath, bookMetadata)) {
    LOG_ERR("EBP", "Could not update mappings and sizes");
    return false;
  }
  LOG_DBG("EBP", "buildBookBin completed in %lu ms", millis() - buildStart);
  LOG_DBG("EBP", "Total indexing completed in %lu ms", millis() - indexingStart);

  if (!bookMetadataCache->cleanupTmpFiles()) {
    LOG_DBG("EBP", "Could not cleanup tmp files - ignoring");
  }

  if (!skipLoadingCss) {
    // Parse CSS before reloading book.bin to leave more heap for CSS rule-table growth.
    bookMetadataCache.reset();
    parseCssFiles();
    Storage.removeDir((cachePath + "/sections").c_str());
  }

  // Reload the cache from disk so it's in the correct state
  bookMetadataCache.reset(new BookMetadataCache(cachePath));
  forgetMetadataMemos();
  if (!bookMetadataCache->load()) {
    LOG_ERR("EBP", "Failed to reload cache after writing");
    return false;
  }

  syncCoverSidecarStamp();
  LOG_DBG("EBP", "Loaded ePub: %s", filepath.c_str());
  return true;
}

bool Epub::loadMetadata(std::string& title, std::string& author, std::string* series, std::string* tags,
                        std::string* seriesIndex) {
  title.clear();
  author.clear();
  if (series) series->clear();
  if (tags) tags->clear();
  if (seriesIndex) seriesIndex->clear();

  std::string contentOpfFilePath;
  if (!findContentOpfFile(&contentOpfFilePath)) {
    LOG_ERR("EBP", "Could not find content.opf in zip");
    return false;
  }
  size_t contentOpfSize;
  if (!getItemSize(contentOpfFilePath, &contentOpfSize)) {
    LOG_ERR("EBP", "Could not get size of content.opf");
    return false;
  }

  // No BookMetadataCache and metadataOnly: the parser never opens the item
  // cache file, so cachePath is only held as a reference and no cache directory
  // is created for a book that has never been opened.
  ContentOpfParser opfParser(getCachePath(), getBasePath(), contentOpfSize, nullptr, /*metadataOnly=*/true);
  if (!opfParser.setup()) {
    LOG_ERR("EBP", "Could not setup content.opf parser");
    return false;
  }
  if (!readItemContentsToStream(contentOpfFilePath, opfParser, 1024)) {
    LOG_ERR("EBP", "Could not read content.opf");
    return false;
  }

  title = std::move(opfParser.title);
  author = std::move(opfParser.author);
  if (series) *series = std::move(opfParser.seriesName);
  if (tags) *tags = std::move(opfParser.tags);
  if (seriesIndex) *seriesIndex = std::move(opfParser.seriesIndex);
  return true;
}

bool Epub::clearCache() const {
  if (!Storage.exists(cachePath.c_str())) {
    LOG_DBG("EPB", "Cache does not exist, no action needed");
    return true;
  }

  if (!Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("EPB", "Failed to clear cache");
    return false;
  }

  LOG_DBG("EPB", "Cache cleared successfully");
  return true;
}

void Epub::setupCacheDir() const {
  if (Storage.exists(cachePath.c_str())) {
    return;
  }

  Storage.mkdir(cachePath.c_str());
}

const std::string& Epub::getCachePath() const { return cachePath; }

const std::string& Epub::getPath() const { return filepath; }

const std::string& Epub::getTitle() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return blank;
  }

  return bookMetadataCache->coreMetadata.title;
}

const std::string& Epub::getAuthor() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return blank;
  }

  return bookMetadataCache->coreMetadata.author;
}

const std::string& Epub::getLanguage() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return blank;
  }

  return bookMetadataCache->coreMetadata.language;
}

const std::string& Epub::getTags() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return blank;
  }

  return bookMetadataCache->coreMetadata.tags;
}

const std::string& Epub::getSeriesName() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return blank;
  }

  return bookMetadataCache->coreMetadata.seriesName;
}

std::string Epub::getSeriesIndex() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return {};
  }

  std::string index = bookMetadataCache->coreMetadata.seriesIndex;
  // Calibre stores the index as a float ("1.0"); trim trailing zeros / dot for display.
  if (index.find('.') != std::string::npos) {
    while (!index.empty() && index.back() == '0') index.pop_back();
    if (!index.empty() && index.back() == '.') index.pop_back();
  }
  return index;
}

const std::string& Epub::getPublisher() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return blank;
  }

  return bookMetadataCache->coreMetadata.publisher;
}

std::string Epub::getPublishedDate() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return {};
  }

  // dc:date is commonly a full ISO timestamp ("2019-01-01T00:00:00+00:00"); show the date.
  const std::string& date = bookMetadataCache->coreMetadata.pubDate;
  const auto tPos = date.find('T');
  return tPos != std::string::npos ? date.substr(0, tPos) : date;
}

std::string Epub::getRating() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return {};
  }

  const std::string& rating = bookMetadataCache->coreMetadata.rating;
  if (rating.empty()) {
    return {};
  }
  // Calibre rating is 0-10 (2 per star); present as out-of-5.
  const float stars = static_cast<float>(atof(rating.c_str())) / 2.0f;
  if (stars <= 0.0f) {
    return {};
  }
  char buf[16];
  snprintf(buf, sizeof(buf), "%g/5", stars);
  return buf;
}

const std::string& Epub::getBookshelf() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return blank;
  }

  return bookMetadataCache->coreMetadata.bookshelf;
}

std::string Epub::getDescriptionPath() const { return cachePath + "/desc.bin"; }

std::string Epub::getIsbnPath() const { return cachePath + "/isbn.txt"; }

std::string Epub::getAsinPath() const { return cachePath + "/asin.txt"; }

bool Epub::hasDescription() const { return Storage.exists(getDescriptionPath().c_str()); }

std::string Epub::getCoverBmpPath(bool cropped, bool gray) const {
  const auto coverFileName = std::string("cover") + (cropped ? "_crop" : "") + (gray ? "_gray" : "");
  return cachePath + "/" + coverFileName + ".bmp";
}

namespace {

// Full-screen cover BMP (cover.bmp and its cropped / gray variants) from a JPEG or PNG
// already on the card. Same converters as the embedded-cover path; nothing left behind
// on failure.
bool coverBmpFromImageFile(const std::string& sourcePath, const std::string& coverBmpPath, const bool cropped,
                           const bool gray, const bool rejectProgressiveJpeg) {
  const bool isPng = FsHelpers::hasPngExtension(sourcePath);
  FsFile source;
  if (!Storage.openFileForRead("EBP", sourcePath, source)) return false;
  if (!isPng && rejectProgressiveJpeg && JpegToBmpConverter::jpegFileIsProgressive(source)) {
    LOG_DBG("EBP", "Sidecar is a progressive JPEG (decodes at 1/8 only); not converting it");
    source.close();
    return false;
  }
  FsFile coverBmp;
  if (!Storage.openFileForWrite("EBP", coverBmpPath, coverBmp)) {
    source.close();
    return false;
  }
  bool success;
  if (isPng) {
    success = gray ? PngToBmpConverter::pngFileToGrayBmpStream(source, coverBmp, cropped)
                   : PngToBmpConverter::pngFileToBmpStream(source, coverBmp, cropped);
  } else {
    success = gray ? JpegToBmpConverter::jpegFileToGrayBmpStream(source, coverBmp, cropped)
                   : JpegToBmpConverter::jpegFileToBmpStream(source, coverBmp, cropped);
  }
  source.close();
  coverBmp.flush();
  coverBmp.close();
  if (!success || !coverBmpIsReadable(coverBmpPath)) {
    Storage.remove(coverBmpPath.c_str());
    return false;
  }
  return true;
}

}  // namespace

bool Epub::generateCoverBmp(bool cropped, bool gray, bool rejectProgressiveJpeg) const {
  const auto coverBmpPath = getCoverBmpPath(cropped, gray);

  // Already generated, return true
  if (Storage.exists(coverBmpPath.c_str())) {
    if (coverBmpIsReadable(coverBmpPath)) {
      return true;
    }

    LOG_ERR("EBP", "Removing invalid cached cover BMP: %s", coverBmpPath.c_str());
    Storage.remove(coverBmpPath.c_str());
  }

  // The user's sidecar wins over the book's own cover (the book's cover stays the fallback
  // when the sidecar does not convert).
  const std::string sidecar = findSidecarCover();
  if (!sidecar.empty()) {
    if (coverBmpFromImageFile(sidecar, coverBmpPath, cropped, gray, rejectProgressiveJpeg)) {
      LOG_DBG("EBP", "Generated cover BMP from sidecar %s", sidecar.c_str());
      return true;
    }
    LOG_ERR("EBP", "Cover sidecar would not convert for the cover BMP: %s", sidecar.c_str());
  }

  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "Cannot generate cover BMP, cache not loaded");
    return false;
  }

  const auto coverImageHref = bookMetadataCache->coreMetadata.coverItemHref;
  if (coverImageHref.empty()) {
    LOG_ERR("EBP", "No known cover image");
    return false;
  }

  if (FsHelpers::hasJpgExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating BMP from JPG cover image (%s mode)", cropped ? "cropped" : "fit");
    const auto coverJpgTempPath = getCachePath() + "/.cover.jpg";

    FsFile coverJpg;
    if (!Storage.openFileForWrite("EBP", coverJpgTempPath, coverJpg)) {
      return false;
    }
    readItemContentsToStream(coverImageHref, coverJpg, 1024);
    // Explicitly close() file before reopening for reading
    coverJpg.close();

    if (!Storage.openFileForRead("EBP", coverJpgTempPath, coverJpg)) {
      return false;
    }
    if (rejectProgressiveJpeg && JpegToBmpConverter::jpegFileIsProgressive(coverJpg)) {
      LOG_DBG("EBP", "Cover is a progressive JPEG (decodes at 1/8 only); not converting it");
      coverJpg.close();
      Storage.remove(coverJpgTempPath.c_str());
      return false;
    }

    FsFile coverBmp;
    if (!Storage.openFileForWrite("EBP", coverBmpPath, coverBmp)) {
      return false;
    }
    const bool success = gray ? JpegToBmpConverter::jpegFileToGrayBmpStream(coverJpg, coverBmp, cropped)
                              : JpegToBmpConverter::jpegFileToBmpStream(coverJpg, coverBmp, cropped);
    // Explicitly close() files before calling Storage.remove()
    coverJpg.close();
    coverBmp.flush();
    coverBmp.close();
    Storage.remove(coverJpgTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate BMP from cover image");
      Storage.remove(coverBmpPath.c_str());
      return false;
    }

    if (!coverBmpIsReadable(coverBmpPath)) {
      LOG_ERR("EBP", "Generated cover BMP is invalid, removing: %s", coverBmpPath.c_str());
      Storage.remove(coverBmpPath.c_str());
      return false;
    }

    LOG_DBG("EBP", "Generated BMP from JPG cover image, success: yes");
    return true;
  }

  if (FsHelpers::hasPngExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating BMP from PNG cover image (%s mode)", cropped ? "cropped" : "fit");
    const auto coverPngTempPath = getCachePath() + "/.cover.png";

    FsFile coverPng;
    if (!Storage.openFileForWrite("EBP", coverPngTempPath, coverPng)) {
      return false;
    }
    readItemContentsToStream(coverImageHref, coverPng, 1024);
    // Explicitly close() file before reopening for reading
    coverPng.close();

    if (!Storage.openFileForRead("EBP", coverPngTempPath, coverPng)) {
      return false;
    }

    FsFile coverBmp;
    if (!Storage.openFileForWrite("EBP", coverBmpPath, coverBmp)) {
      return false;
    }
    const bool success = gray ? PngToBmpConverter::pngFileToGrayBmpStream(coverPng, coverBmp, cropped)
                              : PngToBmpConverter::pngFileToBmpStream(coverPng, coverBmp, cropped);
    // Explicitly close() files before calling Storage.remove()
    coverPng.close();
    coverBmp.flush();
    coverBmp.close();
    Storage.remove(coverPngTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate BMP from PNG cover image");
      Storage.remove(coverBmpPath.c_str());
      return false;
    }

    if (!coverBmpIsReadable(coverBmpPath)) {
      LOG_ERR("EBP", "Generated cover BMP is invalid, removing: %s", coverBmpPath.c_str());
      Storage.remove(coverBmpPath.c_str());
      return false;
    }

    LOG_DBG("EBP", "Generated BMP from PNG cover image, success: yes");
    return true;
  }

  if (gray) {
    LOG_DBG("EBP", "No 8-bit cover for this image type: %s", coverImageHref.c_str());
    return false;  // callers fall back to the 2-bit cover
  }

  if (FsHelpers::hasGifExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating BMP from GIF cover image (%s mode)", cropped ? "cropped" : "fit");
    if (!GifToBmpConverter::hasHeapForDecoder()) {
      LOG_ERR("EBP", "Not enough heap for the GIF decoder now; cover left for a later attempt");
      return false;
    }
    if (!convertGifCover(*this, coverImageHref, coverBmpPath, cropped, 0)) {
      LOG_ERR("EBP", "Failed to generate BMP from GIF cover image");
      return false;
    }
    if (!coverBmpIsReadable(coverBmpPath)) {
      LOG_ERR("EBP", "Generated cover BMP is invalid, removing: %s", coverBmpPath.c_str());
      Storage.remove(coverBmpPath.c_str());
      return false;
    }
    LOG_DBG("EBP", "Generated BMP from GIF cover image, success: yes");
    return true;
  }

  LOG_ERR("EBP", "Cover image is not a supported format, skipping");
  return false;
}

std::string Epub::getThumbBmpPath() const { return cachePath + "/thumb_[HEIGHT].bmp"; }
std::string Epub::getThumbBmpPath(int height) const { return cachePath + "/thumb_" + std::to_string(height) + ".bmp"; }

std::string Epub::sidecarCoverPath(const char* ext) const {
  const std::string& book = getPath();
  const size_t dot = book.find_last_of('.');
  const size_t slash = book.find_last_of('/');
  // No extension to replace (or the only dot is in a directory name): append.
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
    return book + ext;
  }
  return book.substr(0, dot) + ext;
}

namespace {

constexpr const char* kSidecarExtensions[] = {".jpg", ".jpeg", ".png"};
constexpr const char* kCoverStampName = "/cover_src.txt";

// Thumbnail BMP from a JPEG/PNG file already on the card. Leaves nothing behind on failure.
bool thumbBmpFromImageFile(const std::string& sourcePath, const std::string& thumbPath, const int height) {
  FsFile source;
  if (!Storage.openFileForRead("EBP", sourcePath, source)) return false;

  FsFile thumbBmp;
  if (!Storage.openFileForWrite("EBP", thumbPath, thumbBmp)) {
    source.close();
    return false;
  }

  const int targetWidth = static_cast<int>(height * 0.6);
  const bool success = FsHelpers::hasPngExtension(sourcePath)
                           ? PngToBmpConverter::pngFileTo1BitBmpStreamWithSize(source, thumbBmp, targetWidth, height)
                           : JpegToBmpConverter::jpegFileToBmpStreamWithSize(source, thumbBmp, targetWidth, height);

  source.close();
  thumbBmp.flush();
  thumbBmp.close();

  if (!success) {
    // Nothing half-written for the library to draw as a cover.
    Storage.remove(thumbPath.c_str());
  }
  return success;
}

}  // namespace

std::string Epub::findSidecarCover() const {
  for (const char* ext : kSidecarExtensions) {
    std::string candidate = sidecarCoverPath(ext);
    if (Storage.exists(candidate.c_str())) return candidate;
  }
  return {};
}

bool Epub::generateThumbBmpFromSidecar(const int height) const {
  for (const char* ext : kSidecarExtensions) {
    const std::string sourcePath = sidecarCoverPath(ext);
    if (!Storage.exists(sourcePath.c_str())) continue;
    if (thumbBmpFromImageFile(sourcePath, getThumbBmpPath(height), height)) {
      LOG_DBG("EBP", "Generated thumb BMP from cover sidecar %s", sourcePath.c_str());
      return true;
    }
    LOG_ERR("EBP", "Cover sidecar would not convert: %s", sourcePath.c_str());
  }
  return false;
}

bool Epub::generateThumbBmpFromPackagedThumbnail(const int height) const {
  size_t size = 0;
  if (!getItemSize(PACKAGED_THUMBNAIL_PATH, &size) || size == 0) return false;

  const auto tempPath = getCachePath() + "/.thumb.jpg";
  FsFile temp;
  if (!Storage.openFileForWrite("EBP", tempPath, temp)) return false;
  const bool extracted = readItemContentsToStream(PACKAGED_THUMBNAIL_PATH, temp, 1024);
  temp.close();

  const bool success = extracted && thumbBmpFromImageFile(tempPath, getThumbBmpPath(height), height);
  Storage.remove(tempPath.c_str());
  LOG_DBG("EBP", "Generated thumb BMP from packaged thumbnail, success: %s", success ? "yes" : "no");
  return success;
}

void Epub::invalidateCoverCache() const {
  // Names first, deletes after: removing entries while walking a folder confuses the FAT cursor.
  // A book's cache holds a handful of cover files (a few thumb sizes, the cover variants and
  // the CoverCache rescales); heap rather than stack because the names can be long.
  std::vector<std::string> doomed;
  doomed.reserve(8);
  {
    FsFile dir = Storage.open(cachePath.c_str());
    if (dir && dir.isDirectory()) {
      for (FsFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
        if (entry.isDirectory()) continue;
        char name[64];
        if (entry.getName(name, sizeof(name)) == 0) continue;
        const bool isCover = strncmp(name, "cover", 5) == 0 || strncmp(name, "thumb_", 6) == 0;
        if (!isCover || !FsHelpers::checkFileExtension(std::string_view(name), ".bmp")) continue;
        doomed.emplace_back(name);
      }
    }
    dir.close();
  }
  for (const auto& name : doomed) {
    const std::string full = cachePath + "/" + name;
    if (!Storage.remove(full.c_str())) LOG_ERR("EBP", "Could not drop cover cache %s", full.c_str());
  }
  LOG_DBG("EBP", "Invalidated %u cover cache files for %s", static_cast<unsigned>(doomed.size()), filepath.c_str());
}

void Epub::syncCoverSidecarStamp() const {
  // Stamp = "<sidecar path>|<size>|<FAT mtime>". Its absence means "built without a sidecar",
  // so a library with no sidecars never writes one. Cost on load: up to three stats and one
  // small read.
  std::string current;
  const std::string sidecar = findSidecarCover();
  if (!sidecar.empty()) {
    FsFile f;
    if (Storage.openFileForRead("EBP", sidecar, f)) {
      char tail[32];
      snprintf(tail, sizeof(tail), "|%lu|%lu", static_cast<unsigned long>(f.fileSize()),
               static_cast<unsigned long>(f.getModifyDateTimePacked()));
      f.close();
      current = sidecar + tail;
    }
  }

  const std::string stampPath = cachePath + kCoverStampName;
  std::string stored;
  if (Storage.exists(stampPath.c_str())) {
    FsFile f;
    if (Storage.openFileForRead("EBP", stampPath, f)) {
      char chunk[64];
      int n;
      while (stored.size() < 512 && (n = f.read(chunk, sizeof(chunk))) > 0) {
        stored.append(chunk, static_cast<size_t>(n));
      }
      f.close();
    }
  }

  if (current == stored) return;

  LOG_INF("EBP", "Cover sidecar changed (%s); rebuilding covers", current.empty() ? "removed" : current.c_str());
  invalidateCoverCache();
  if (current.empty()) {
    Storage.remove(stampPath.c_str());
    return;
  }
  FsFile f;
  if (Storage.openFileForWrite("EBP", stampPath, f)) {
    f.write(static_cast<const void*>(current.data()), current.size());
    f.close();
  }
}

bool Epub::generateThumbBmp(const int height, const int secondHeight) const {
  if (secondHeight <= 0 || secondHeight == height) return generateThumbBmp(height);
  const std::string thumbPath = getThumbBmpPath(height);
  const std::string secondPath = getThumbBmpPath(secondHeight);
  // An existing file (a thumbnail or the zero-byte "nothing usable" sentinel)
  // on either side means the single path has nothing to pair with.
  if (Storage.exists(thumbPath.c_str()) || Storage.exists(secondPath.c_str())) return generateThumbBmp(height);
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return generateThumbBmp(height);
  const auto& coverImageHref = bookMetadataCache->coreMetadata.coverItemHref;
  if (!FsHelpers::hasJpgExtension(coverImageHref)) return generateThumbBmp(height);
  // A sidecar or a packaged thumbnail wins over the cover; the single path knows the order.
  size_t packagedSize = 0;
  if (!findSidecarCover().empty() || getItemSize(PACKAGED_THUMBNAIL_PATH, &packagedSize)) {
    return generateThumbBmp(height);
  }

  LOG_DBG("EBP", "Generating %d and %d px thumb BMPs from one JPG cover decode", height, secondHeight);
  const auto coverJpgTempPath = getCachePath() + "/.cover.jpg";
  FsFile coverJpg;
  if (!Storage.openFileForWrite("EBP", coverJpgTempPath, coverJpg)) return generateThumbBmp(height);
  readItemContentsToStream(coverImageHref, coverJpg, 1024);
  coverJpg.close();
  if (!Storage.openFileForRead("EBP", coverJpgTempPath, coverJpg)) return generateThumbBmp(height);

  FsFile first, second;
  bool success =
      Storage.openFileForWrite("EBP", thumbPath, first) && Storage.openFileForWrite("EBP", secondPath, second) &&
      JpegToBmpConverter::jpegFileToBmpStreamsWithSizes(coverJpg, first, static_cast<int>(height * 0.6), height, second,
                                                        static_cast<int>(secondHeight * 0.6), secondHeight);
  coverJpg.close();
  if (first) {
    first.flush();
    first.close();
  }
  if (second) {
    second.flush();
    second.close();
  }
  Storage.remove(coverJpgTempPath.c_str());
  if (success) return true;

  // Leave nothing half-written: the single path below re-extracts the cover and
  // reports the failure (or writes its sentinel) the usual way.
  LOG_ERR("EBP", "Paired thumb BMPs failed; retrying the %d px one alone", height);
  Storage.remove(thumbPath.c_str());
  Storage.remove(secondPath.c_str());
  return generateThumbBmp(height);
}

bool Epub::generateThumbBmp(int height) const {
  const std::string thumbPath = getThumbBmpPath(height);
  if (Storage.exists(thumbPath.c_str())) {
    // A zero-byte thumb is the sentinel written below to stop a book with no
    // usable artwork being re-examined on every paint. It must not outlive the
    // artwork arriving: a cover sidecar can be written long after the book was
    // first listed, and the sentinel would hide it forever.
    // Cheap to check -- one stat on a file we already know is there.
    FsFile existing;
    size_t existingSize = 0;
    if (Storage.openFileForRead("EBP", thumbPath, existing)) {
      existingSize = existing.fileSize();
      existing.close();
    }
    if (existingSize > 0) return true;
    if (!generateThumbBmpFromSidecar(height)) return true;  // still nothing; keep the sentinel
    LOG_DBG("EBP", "Cover sidecar appeared after the empty thumb was cached; rebuilt it");
    return true;
  }

  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "Cannot generate thumb BMP, cache not loaded");
    return false;
  }

  // Source order: the user's sidecar, then a pre-sized packaged thumbnail, then the book's cover.
  if (generateThumbBmpFromSidecar(height)) return true;
  if (generateThumbBmpFromPackagedThumbnail(height)) return true;

  const auto coverImageHref = bookMetadataCache->coreMetadata.coverItemHref;
  if (coverImageHref.empty()) {
    LOG_DBG("EBP", "No known cover image for thumbnail");
  } else if (FsHelpers::hasJpgExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating thumb BMP from JPG cover image");
    const auto coverJpgTempPath = getCachePath() + "/.cover.jpg";

    FsFile coverJpg;
    if (!Storage.openFileForWrite("EBP", coverJpgTempPath, coverJpg)) {
      return false;
    }
    readItemContentsToStream(coverImageHref, coverJpg, 1024);
    // Explicitly close() file before reopening for reading
    coverJpg.close();

    if (!Storage.openFileForRead("EBP", coverJpgTempPath, coverJpg)) {
      return false;
    }

    FsFile thumbBmp;
    if (!Storage.openFileForWrite("EBP", getThumbBmpPath(height), thumbBmp)) {
      return false;
    }
    // Use smaller target size for Continue Reading card (half of screen: 240x400)
    // Use regular grayscale BMP instead of 1-bit BMP to avoid reading issues
    int THUMB_TARGET_WIDTH = height * 0.6;
    int THUMB_TARGET_HEIGHT = height;
    const bool success =
        JpegToBmpConverter::jpegFileToBmpStreamWithSize(coverJpg, thumbBmp, THUMB_TARGET_WIDTH, THUMB_TARGET_HEIGHT);
    // Explicitly flush and close() files before calling Storage.remove()
    coverJpg.close();
    LOG_DBG("EBP", "Flushing BMP data to disk...");
    thumbBmp.flush();  // Force buffered data to disk
    const auto fileSize = thumbBmp.size();
    thumbBmp.close();
    LOG_DBG("EBP", "BMP file size after flush: %lu bytes", static_cast<unsigned long>(fileSize));
    Storage.remove(coverJpgTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate thumb BMP from JPG cover image");
      Storage.remove(getThumbBmpPath(height).c_str());
    }
    LOG_DBG("EBP", "Generated thumb BMP from JPG cover image, success: %s", success ? "yes" : "no");
    if (success) return true;
    // Falls through to the sidecar: the OPF can name a cover whose bytes do not
    // decode.
  } else if (FsHelpers::hasPngExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating thumb BMP from PNG cover image");
    const auto coverPngTempPath = getCachePath() + "/.cover.png";

    FsFile coverPng;
    if (!Storage.openFileForWrite("EBP", coverPngTempPath, coverPng)) {
      return false;
    }
    readItemContentsToStream(coverImageHref, coverPng, 1024);
    // Explicitly close() file before reopening for reading
    coverPng.close();

    if (!Storage.openFileForRead("EBP", coverPngTempPath, coverPng)) {
      return false;
    }

    FsFile thumbBmp;
    if (!Storage.openFileForWrite("EBP", getThumbBmpPath(height), thumbBmp)) {
      return false;
    }
    int THUMB_TARGET_WIDTH = height * 0.6;
    int THUMB_TARGET_HEIGHT = height;
    const bool success =
        PngToBmpConverter::pngFileTo1BitBmpStreamWithSize(coverPng, thumbBmp, THUMB_TARGET_WIDTH, THUMB_TARGET_HEIGHT);
    // Explicitly close() files before calling Storage.remove()
    coverPng.close();
    thumbBmp.close();
    Storage.remove(coverPngTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate thumb BMP from PNG cover image");
      Storage.remove(getThumbBmpPath(height).c_str());
    }
    LOG_DBG("EBP", "Generated thumb BMP from PNG cover image, success: %s", success ? "yes" : "no");
    if (success) return true;
  } else if (FsHelpers::hasGifExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating thumb BMP from GIF cover image");
    // Low heap is transient: return before the empty-thumb sentinel below, which would hide
    // this cover for good.
    if (!GifToBmpConverter::hasHeapForDecoder()) {
      LOG_ERR("EBP", "Not enough heap for the GIF decoder now; thumbnail left for a later attempt");
      return false;
    }
    if (convertGifCover(*this, coverImageHref, getThumbBmpPath(height), false, height)) return true;
    LOG_ERR("EBP", "Failed to generate thumb BMP from GIF cover image");
  } else {
    LOG_ERR("EBP", "Cover image format not supported for thumbnail: %s", coverImageHref.c_str());
  }

  // Write an empty bmp file to avoid generation attempts in the future
  FsFile thumbBmp;
  Storage.openFileForWrite("EBP", getThumbBmpPath(height), thumbBmp);
  thumbBmp.close();

  return false;
}

uint8_t* Epub::readItemContentsToBytes(const std::string& itemHref, size_t* size, const bool trailingNullByte) const {
  if (itemHref.empty()) {
    LOG_DBG("EBP", "Failed to read item, empty href");
    return nullptr;
  }

  const std::string path = FsHelpers::normalisePath(itemHref);

  ZipFile zip(filepath);
  primeZip(zip);
  ZipFile::FileStatSlim stat = {};
  uint8_t* content = nullptr;
  if (lookupItemStat(zip, path, &stat)) content = zip.readFileToMemory(stat, path.c_str(), size, trailingNullByte);
  adoptZipDetails(zip);
  if (!content) {
    LOG_DBG("EBP", "Failed to read item %s", path.c_str());
    return nullptr;
  }

  return content;
}

bool Epub::readItemContentsToStream(const std::string& itemHref, Print& out, const size_t chunkSize,
                                    const bool allowEarlyStop) const {
  if (itemHref.empty()) {
    LOG_DBG("EBP", "Failed to read item, empty href");
    return false;
  }

  const std::string path = FsHelpers::normalisePath(itemHref);
  ZipFile zip(filepath);
  primeZip(zip);
  ZipFile::FileStatSlim stat = {};
  const bool ok =
      lookupItemStat(zip, path, &stat) && zip.readFileToStream(stat, path.c_str(), out, chunkSize, allowEarlyStop);
  adoptZipDetails(zip);
  return ok;
}

bool Epub::getItemSize(const std::string& itemHref, size_t* size) const {
  const std::string path = FsHelpers::normalisePath(itemHref);
  ZipFile zip(filepath);
  primeZip(zip);
  ZipFile::FileStatSlim stat = {};
  const bool ok = lookupItemStat(zip, path, &stat);
  adoptZipDetails(zip);
  if (ok) *size = static_cast<size_t>(stat.uncompressedSize);
  return ok;
}

bool Epub::getSpineItemStat(const int spineIndex, ZipFile::FileStatSlim* out) const {
  if (!out || !bookMetadataCache || !bookMetadataCache->isLoaded() || spineIndex < 0 ||
      spineIndex >= bookMetadataCache->getSpineCount()) {
    return false;
  }
  const BookMetadataCache::SpineEntry spine = bookMetadataCache->getSpineEntry(spineIndex);
  // A found entry has a non-zero local-header offset: offset 0 is the archive's first local
  // header, an EPUB's `mimetype` (spec-mandated first, stored), never a chapter, so 0 means
  // "not found by buildBookBin's walk" here.
  if (spine.zipLocalHeaderOffset != 0) {
    *out = {spine.zipMethod, spine.zipCompressedSize, spine.zipUncompressedSize, spine.zipLocalHeaderOffset};
    return true;
  }
  const std::string path = FsHelpers::normalisePath(spine.href);
  ZipFile zip(filepath);
  primeZip(zip);
  const bool ok = lookupItemStat(zip, path, out);
  adoptZipDetails(zip);
  return ok;
}

bool Epub::readSpineItemContentsToStream(const int spineIndex, Print& out, const size_t chunkSize,
                                         const bool allowEarlyStop) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded() || spineIndex < 0 ||
      spineIndex >= bookMetadataCache->getSpineCount()) {
    LOG_ERR("EBP", "readSpineItemContentsToStream: spine %d unavailable", spineIndex);
    return false;
  }
  const BookMetadataCache::SpineEntry spine = bookMetadataCache->getSpineEntry(spineIndex);
  const std::string path = FsHelpers::normalisePath(spine.href);
  ZipFile zip(filepath);
  primeZip(zip);
  bool ok = false;
  if (spine.zipLocalHeaderOffset != 0) {
    const ZipFile::FileStatSlim stat = {spine.zipMethod, spine.zipCompressedSize, spine.zipUncompressedSize,
                                        spine.zipLocalHeaderOffset};
    ok = zip.readFileToStream(stat, path.c_str(), out, chunkSize, allowEarlyStop);
    // A stat the archive no longer matches (the book replaced in place under the same name)
    // fails the local-header name check before a byte is written: look the entry up instead.
    if (!ok) LOG_ERR("EBP", "Stored ZIP stat for spine %d is stale; looking %s up by name", spineIndex, path.c_str());
  }
  if (!ok) {
    ZipFile::FileStatSlim stat = {};
    ok = lookupItemStat(zip, path, &stat) && zip.readFileToStream(stat, path.c_str(), out, chunkSize, allowEarlyStop);
  }
  adoptZipDetails(zip);
  return ok;
}

bool Epub::isNavigationDocumentSpine(const int spineIndex, bool* const scanSucceeded) const {
  if (scanSucceeded) *scanSucceeded = false;
  if (spineIndex < 0 || spineIndex >= getSpineItemsCount()) {
    return false;
  }
  // tocNavItem is only known while the book is being indexed (the OPF is not re-read on a
  // cache hit), so the content scan below is the usual path.
  if (!tocNavItem.empty() && getSpineItem(spineIndex).href == tocNavItem) {
    if (scanSucceeded) *scanSucceeded = true;
    return true;
  }

  ContentsDocumentScanner scanner;
  if (!readSpineItemContentsToStream(spineIndex, scanner, 512, /*allowEarlyStop=*/true)) {
    return false;
  }
  if (scanSucceeded) *scanSucceeded = true;
  return scanner.isContentsDocument();
}

int Epub::getSpineItemsCount() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }
  return bookMetadataCache->getSpineCount();
}

size_t Epub::getCumulativeSpineItemSize(const int spineIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getCumulativeSpineItemSize called but cache not loaded");
    return 0;
  }

  // Same out-of-range behaviour as getSpineItem(): fall back to the first entry.
  if (spineIndex < 0 || spineIndex >= bookMetadataCache->getSpineCount()) {
    LOG_ERR("EBP", "getCumulativeSpineItemSize index:%d is out of range", spineIndex);
    return bookMetadataCache->getSpineCount() > 0 ? bookMetadataCache->getSpineCumulativeSize(0) : 0;
  }

  return bookMetadataCache->getSpineCumulativeSize(spineIndex);
}

BookMetadataCache::SpineEntry Epub::getSpineItem(const int spineIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getSpineItem called but cache not loaded");
    return {};
  }

  if (spineIndex < 0 || spineIndex >= bookMetadataCache->getSpineCount()) {
    LOG_ERR("EBP", "getSpineItem index:%d is out of range", spineIndex);
    return bookMetadataCache->getSpineEntry(0);
  }

  return bookMetadataCache->getSpineEntry(spineIndex);
}

BookMetadataCache::TocEntry Epub::getTocItem(const int tocIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_DBG("EBP", "getTocItem called but cache not loaded");
    return {};
  }

  if (tocIndex < 0 || tocIndex >= bookMetadataCache->getTocCount()) {
    LOG_DBG("EBP", "getTocItem index:%d is out of range", tocIndex);
    return {};
  }

  // The status bar asks for the current chapter's entry on every page render.
  if (tocEntryMemoIndex_ != tocIndex) {
    tocEntryMemo_ = bookMetadataCache->getTocEntry(tocIndex);
    tocEntryMemoIndex_ = tocIndex;
  }
  return tocEntryMemo_;
}

int Epub::getTocItemsCount() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }

  return bookMetadataCache->getTocCount();
}

// work out the section index for a toc index
int Epub::getSpineIndexForTocIndex(const int tocIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getSpineIndexForTocIndex called but cache not loaded");
    return 0;
  }

  if (tocIndex < 0 || tocIndex >= bookMetadataCache->getTocCount()) {
    LOG_ERR("EBP", "getSpineIndexForTocIndex: tocIndex %d out of range", tocIndex);
    return 0;
  }

  const int spineIndex = bookMetadataCache->getTocEntry(tocIndex).spineIndex;
  if (spineIndex < 0) {
    LOG_DBG("EBP", "Section not found for TOC index %d", tocIndex);
    return 0;
  }

  return spineIndex;
}

int Epub::getTocIndexForSpineIndex(const int spineIndex) const {
  // Memoised for the current spine only (the status bar's question, twice a page); an index the
  // memo cannot answer, or an out-of-range one, takes getSpineItem's path and its fallbacks.
  if (!bookMetadataCache || !bookMetadataCache->isLoaded() || spineIndex < 0 ||
      spineIndex >= bookMetadataCache->getSpineCount()) {
    return getSpineItem(spineIndex).tocIndex;
  }
  if (tocForSpineMemoSpine_ != spineIndex) {
    tocForSpineMemoToc_ = bookMetadataCache->getSpineEntry(spineIndex).tocIndex;
    tocForSpineMemoSpine_ = spineIndex;
  }
  return tocForSpineMemoToc_;
}

size_t Epub::getBookSize() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded() || bookMetadataCache->getSpineCount() == 0) {
    return 0;
  }
  return getCumulativeSpineItemSize(getSpineItemsCount() - 1);
}

int Epub::getSpineIndexForTextReference() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getSpineIndexForTextReference called but cache not loaded");
    return 0;
  }
  LOG_DBG("EBP", "Core Metadata: cover(%d)=%s, textReference(%d)=%s",
          bookMetadataCache->coreMetadata.coverItemHref.size(), bookMetadataCache->coreMetadata.coverItemHref.c_str(),
          bookMetadataCache->coreMetadata.textReferenceHref.size(),
          bookMetadataCache->coreMetadata.textReferenceHref.c_str());

  if (bookMetadataCache->coreMetadata.textReferenceHref.empty()) {
    // there was no textReference in epub, so we return 0 (the first chapter)
    return 0;
  }

  // loop through spine items to get the correct index matching the text href
  for (size_t i = 0; i < getSpineItemsCount(); i++) {
    if (getSpineItem(i).href == bookMetadataCache->coreMetadata.textReferenceHref) {
      LOG_DBG("EBP", "Text reference %s found at index %d", bookMetadataCache->coreMetadata.textReferenceHref.c_str(),
              i);
      return i;
    }
  }
  // This should not happen, as we checked for empty textReferenceHref earlier
  LOG_DBG("EBP", "Section not found for text reference");
  return 0;
}

// Calculate progress in book (returns 0.0-1.0)
float Epub::calculateProgress(const int currentSpineIndex, const float currentSpineRead) const {
  const size_t bookSize = getBookSize();
  if (bookSize == 0) {
    return 0.0f;
  }
  const size_t prevChapterSize = (currentSpineIndex >= 1) ? getCumulativeSpineItemSize(currentSpineIndex - 1) : 0;
  const size_t curChapterSize = getCumulativeSpineItemSize(currentSpineIndex) - prevChapterSize;
  const float sectionProgSize = currentSpineRead * static_cast<float>(curChapterSize);
  const float totalProgress = static_cast<float>(prevChapterSize) + sectionProgSize;
  return totalProgress / static_cast<float>(bookSize);
}

int Epub::resolveHrefToSpineIndex(const std::string& href) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return -1;

  // Split before decoding so escaped '#' characters in filenames stay part of the path.
  const size_t hashPos = href.find('#');
  const std::string rawTarget = hashPos != std::string::npos ? href.substr(0, hashPos) : href;
  const std::string target = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(rawTarget));

  // Same-file reference (anchor-only)
  if (target.empty()) return -1;

  // Extract just the filename for comparison
  size_t targetSlash = target.find_last_of('/');
  std::string targetFilename = (targetSlash != std::string::npos) ? target.substr(targetSlash + 1) : target;

  // An exact path anywhere in the spine wins over an earlier filename-only
  // match: books that reuse a filename across folders (CrossPoint #4472).
  int filenameMatch = -1;
  for (int i = 0; i < getSpineItemsCount(); i++) {
    const auto& spineHref = getSpineItem(i).href;
    if (spineHref == target) return i;
    if (filenameMatch != -1) continue;
    const size_t spineSlash = spineHref.find_last_of('/');
    if (spineHref.compare(spineSlash == std::string::npos ? 0 : spineSlash + 1, std::string::npos, targetFilename) ==
        0) {
      filenameMatch = i;
    }
  }
  return filenameMatch;
}
