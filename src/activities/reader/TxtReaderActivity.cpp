#include "TxtReaderActivity.h"

#include <Epub/SpacedText.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Serialization.h>
#include <Utf8.h>

#include <algorithm>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "ReaderUtils.h"
#include "ReadingStatsStore.h"
#include "RecentBooksStore.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/FinishedBookMover.h"
#include "util/PowerHistory.h"
#include "util/ReaderBootGuard.h"

namespace {
constexpr size_t CHUNK_SIZE = 8 * 1024;  // 8KB chunk for reading
// Cache file magic and version. The magic is this fork's own (bytes 0xFF 'K' 'P' 'T'), not
// the "TXTI" that CrossInk still uses with its own, different, version numbering: an index.bin
// written by another firmware - or by a KatiePoint build before v5 - fails the magic check and
// is rebuilt instead of parsed, whatever its version number. Never change it.
constexpr uint32_t CACHE_MAGIC = 0x54504BFF;  // bytes: 0xFF, "KPT"
// 4: header gains characterSpacing + wordSpacingPercent (they move the wrap points).
// 5: magic moves from "TXTI" to the fork-namespaced value above; layout unchanged.
constexpr uint8_t CACHE_VERSION = 5;  // Increment when cache format changes
}  // namespace

void TxtReaderActivity::onEnter() {
  Activity::onEnter();
  readingSpeedAtEnter = SETTINGS.readingSpeedSecondsPerPage;

  if (!txt) {
    return;
  }

  ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);

  txt->setupCacheDir();

  // APP_STATE.openEpubPath and the recents entry are written by
  // rememberBookOnceRendered(), once the first page has rendered.
  auto filePath = txt->getPath();
  auto fileName = filePath.substr(filePath.rfind('/') + 1);
  READING_STATS.beginSession(filePath, fileName, "", "");

  readingSessionStartMs = millis();
  sessionPageTurns = 0;

  // Trigger first update
  requestUpdate();
}

void TxtReaderActivity::rememberBookOnceRendered(const bool renderLockHeld) {
  if (!txt || !openGate.takeFirstRender()) return;
  // The render task also touches RECENT_BOOKS (progress saves walk the list
  // this is about to insert into); keep it out for the duration.
  std::optional<RenderLock> lock;
  if (!renderLockHeld) lock.emplace();
  const std::string filePath = txt->getPath();
  RenderedBookGate::rememberOpenBook(filePath, filePath.substr(filePath.rfind('/') + 1), "", "");
}

void TxtReaderActivity::onExit() {
  Activity::onExit();

  // Rendered but not yet remembered by loop(): do it ahead of the save below.
  rememberBookOnceRendered(true);

  // Reset orientation back to portrait for the rest of the UI
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);

  pageOffsets.clear();
  currentPageLines.clear();
  ReaderBootGuard::clear();  // a clean exit: the next boot may resume this book
  APP_STATE.saveToFile();
  ReaderUtils::saveReadingSpeedIfChanged(readingSpeedAtEnter);

  const int progressPercent = (totalPages > 1) ? static_cast<int>((currentPage * 100) / (totalPages - 1)) : 0;
  READING_STATS.updateProgress(static_cast<uint8_t>(std::clamp(progressPercent, 0, 100)),
                               progressPercent >= READING_COMPLETED_PERCENT);
  READING_STATS.endSession();

  const std::string bookPath = txt ? txt->getPath() : "";
  txt.reset();
  FinishedBookMover::moveIfFinished(bookPath);
}

void TxtReaderActivity::loop() {
  rememberBookOnceRendered(false);
  READING_STATS.tickActiveSession(activityManager.isQuietFor(ReadingStatsStore::DEFERRED_SAVE_QUIET_MS));

  // Long press BACK (1s+) goes to file selection
  if (mappedInput.isPressed(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime(MappedInputManager::Button::Back) >= ReaderUtils::GO_HOME_MS) {
    activityManager.goToFileBrowser(txt ? txt->getPath() : "");
    return;
  }

  // Short press BACK goes directly to home
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime(MappedInputManager::Button::Back) < ReaderUtils::GO_HOME_MS) {
    onGoHome();
    return;
  }

  if (ReaderUtils::detectAndApplyForceRefresh(mappedInput, renderer)) return;

  auto [prevTriggered, nextTriggered, fromTilt] = ReaderUtils::detectPageTurn(mappedInput);
  if (!prevTriggered && !nextTriggered) {
    return;
  }

  ReaderUtils::updateReadingSpeed(readingSpeedLastTurnMs);
  sessionPageTurns++;
  READING_STATS.noteActivity();
  PowerHistory::recordReaderPageTurn();

  if (prevTriggered && currentPage > 0) {
    currentPage--;
    const int progressPercent = (totalPages > 1) ? static_cast<int>((currentPage * 100) / (totalPages - 1)) : 0;
    READING_STATS.updateProgress(static_cast<uint8_t>(std::clamp(progressPercent, 0, 100)),
                                 progressPercent >= READING_COMPLETED_PERCENT);
    ReaderUtils::prewarmPanelForTurn(renderer);
    requestUpdate();
  } else if (nextTriggered) {
    if (currentPage < totalPages - 1) {
      currentPage++;
      const int progressPercent = (totalPages > 1) ? static_cast<int>((currentPage * 100) / (totalPages - 1)) : 0;
      READING_STATS.updateProgress(static_cast<uint8_t>(std::clamp(progressPercent, 0, 100)),
                                   progressPercent >= READING_COMPLETED_PERCENT);
      ReaderUtils::prewarmPanelForTurn(renderer);
      requestUpdate();
    } else {
      onGoHome();
    }
  }
}

void TxtReaderActivity::initializeReader() {
  if (initialized) {
    return;
  }

  // Store current settings for cache validation
  cachedFontId = SETTINGS.getReaderFontId();
  cachedScreenMargin = SETTINGS.screenMargin;
  cachedParagraphAlignment = SETTINGS.paragraphAlignment;
  cachedTextLayout = SETTINGS.readerTextLayout();

  // Calculate viewport dimensions
  renderer.getOrientedViewableTRBL(&cachedOrientedMarginTop, &cachedOrientedMarginRight, &cachedOrientedMarginBottom,
                                   &cachedOrientedMarginLeft);
  // Each status bar claims its edge; a bar with nothing placed on it is 0 high.
  // linesPerPage follows the viewport, and the page-index cache keys on it, so
  // moving an element between bars re-indexes the file automatically.
  cachedOrientedMarginTop +=
      std::max(cachedScreenMargin, static_cast<uint8_t>(UITheme::getInstance().getTopStatusBarHeight()));
  cachedOrientedMarginLeft += cachedScreenMargin;
  cachedOrientedMarginRight += cachedScreenMargin;
  cachedOrientedMarginBottom +=
      std::max(cachedScreenMargin, static_cast<uint8_t>(UITheme::getInstance().getStatusBarHeight()));

  viewportWidth = renderer.getScreenWidth() - cachedOrientedMarginLeft - cachedOrientedMarginRight;
  const int viewportHeight = renderer.getScreenHeight() - cachedOrientedMarginTop - cachedOrientedMarginBottom;
  const int lineHeight = renderer.getLineHeight(cachedFontId);

  linesPerPage = viewportHeight / lineHeight;
  if (linesPerPage < 1) linesPerPage = 1;

  LOG_DBG("TRS", "Viewport: %dx%d, lines per page: %d", viewportWidth, viewportHeight, linesPerPage);

  // Try to load cached page index first
  if (!loadPageIndexCache()) {
    // Cache not found, build page index
    buildPageIndex();
    // Save to cache for next time
    savePageIndexCache();
  }

  // Load saved progress
  loadProgress();

  initialized = true;
}

int TxtReaderActivity::lineWidth(const char* line) const {
  return cachedTextLayout.spacingIsNeutral() ? renderer.getTextWidth(cachedFontId, line)
                                             : SpacedText::advance(renderer, cachedFontId, line, cachedTextLayout);
}

void TxtReaderActivity::drawLine(const int x, const int y, const char* line) const {
  if (cachedTextLayout.spacingIsNeutral()) {
    renderer.drawText(cachedFontId, x, y, line);
  } else {
    SpacedText::draw(renderer, cachedFontId, x, y, line, cachedTextLayout);
  }
}

void TxtReaderActivity::buildPageIndex() {
  pageOffsets.clear();
  pageOffsets.push_back(0);  // First page starts at offset 0

  size_t offset = 0;
  const size_t fileSize = txt->getFileSize();

  LOG_DBG("TRS", "Building page index for %zu bytes...", fileSize);

  GUI.drawPopup(renderer, tr(STR_INDEXING));

  while (offset < fileSize) {
    std::vector<std::string> tempLines;
    size_t nextOffset = offset;

    if (!loadPageAtOffset(offset, tempLines, nextOffset)) {
      break;
    }

    if (nextOffset <= offset) {
      // No progress made, avoid infinite loop
      break;
    }

    offset = nextOffset;
    if (offset < fileSize) {
      pageOffsets.push_back(offset);
    }

    // Yield to other tasks periodically
    if (pageOffsets.size() % 20 == 0) {
      vTaskDelay(1);
    }
  }

  totalPages = pageOffsets.size();
  LOG_DBG("TRS", "Built page index: %d pages", totalPages);
}

bool TxtReaderActivity::loadPageAtOffset(size_t offset, std::vector<std::string>& outLines, size_t& nextOffset) {
  outLines.clear();
  const size_t fileSize = txt->getFileSize();

  if (offset >= fileSize) {
    return false;
  }

  // Read a chunk from file
  size_t chunkSize = std::min(CHUNK_SIZE, fileSize - offset);
  auto* buffer = static_cast<uint8_t*>(malloc(chunkSize + 1));
  if (!buffer) {
    LOG_ERR("TRS", "Failed to allocate %zu bytes", chunkSize);
    return false;
  }

  if (!txt->readContent(buffer, offset, chunkSize)) {
    free(buffer);
    return false;
  }
  buffer[chunkSize] = '\0';

  // Parse lines from buffer
  size_t pos = 0;

  while (pos < chunkSize && static_cast<int>(outLines.size()) < linesPerPage) {
    // Find end of line
    size_t lineEnd = pos;
    while (lineEnd < chunkSize && buffer[lineEnd] != '\n') {
      lineEnd++;
    }

    // Check if we have a complete line
    bool lineComplete = (lineEnd < chunkSize) || (offset + lineEnd >= fileSize);

    if (!lineComplete && static_cast<int>(outLines.size()) > 0) {
      // Incomplete line and we already have some lines, stop here
      break;
    }

    // Calculate the actual length of line content in the buffer (excluding newline)
    size_t lineContentLen = lineEnd - pos;

    // Check for carriage return
    bool hasCR = (lineContentLen > 0 && buffer[pos + lineContentLen - 1] == '\r');
    size_t displayLen = hasCR ? lineContentLen - 1 : lineContentLen;

    // Extract line content for display (without CR/LF)
    std::string line(reinterpret_cast<char*>(buffer + pos), displayLen);

    // Track position within this source line (in bytes from pos)
    size_t lineBytePos = 0;

    // Emit at least one visual line for each source line (including blank lines),
    // then continue with wrapping when needed.
    do {
      if (line.empty()) {
        outLines.emplace_back();
        break;
      }

      const int width = lineWidth(line.c_str());

      if (width <= viewportWidth) {
        outLines.push_back(line);
        lineBytePos = displayLen;  // Consumed entire display content
        line.clear();
        break;
      }

      // Find break point
      size_t breakPos = line.length();
      while (breakPos > 0 && lineWidth(line.substr(0, breakPos).c_str()) > viewportWidth) {
        // Try to break at space
        size_t spacePos = line.rfind(' ', breakPos - 1);
        if (spacePos != std::string::npos && spacePos > 0) {
          breakPos = spacePos;
        } else {
          // Break at character boundary for UTF-8
          breakPos--;
          // Make sure we don't break in the middle of a UTF-8 sequence
          while (breakPos > 0 && (line[breakPos] & 0xC0) == 0x80) {
            breakPos--;
          }
        }
      }

      if (breakPos == 0) {
        breakPos = 1;
      }

      outLines.push_back(line.substr(0, breakPos));

      // Skip space at break point
      size_t skipChars = breakPos;
      if (breakPos < line.length() && line[breakPos] == ' ') {
        skipChars++;
      }
      lineBytePos += skipChars;
      line = line.substr(skipChars);
    } while (!line.empty() && static_cast<int>(outLines.size()) < linesPerPage);

    // Determine how much of the source buffer we consumed
    if (line.empty()) {
      // Fully consumed this source line, move past the newline
      pos = lineEnd + 1;
    } else {
      // Partially consumed - page is full mid-line
      // Move pos to where we stopped in the line (NOT past the line)
      pos = pos + lineBytePos;
      break;
    }
  }

  // Ensure we make progress even if calculations go wrong
  if (pos == 0 && !outLines.empty()) {
    // Fallback: at minimum, consume something to avoid infinite loop
    pos = 1;
  }

  nextOffset = offset + pos;

  // Make sure we don't go past the file
  if (nextOffset > fileSize) {
    nextOffset = fileSize;
  }

  free(buffer);

  return !outLines.empty();
}

void TxtReaderActivity::render(RenderLock&&) {
  if (!txt) {
    return;
  }

  // Initialize reader if not done
  if (!initialized) {
    initializeReader();
  }

  if (pageOffsets.empty()) {
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_EMPTY_FILE), true, EpdFontFamily::BOLD);
    renderer.displayBuffer();
    return;
  }

  // Bounds check
  if (currentPage < 0) currentPage = 0;
  if (currentPage >= totalPages) currentPage = totalPages - 1;

  // Load current page content
  size_t offset = pageOffsets[currentPage];
  size_t nextOffset;
  currentPageLines.clear();
  loadPageAtOffset(offset, currentPageLines, nextOffset);

  renderer.clearScreen();
  renderPage();
  openGate.markPageRendered();

  // Save progress
  saveProgress();
}

void TxtReaderActivity::renderPage() {
  // Text Darkness for this paint only (the anti-aliased passes run inside it).
  const GfxRenderer::TextDarknessScope darkness(renderer, SETTINGS.textDarkness);
  const int lineHeight = renderer.getLineHeight(cachedFontId);
  const int contentWidth = viewportWidth;

  // Render text lines with alignment
  auto renderLines = [&]() {
    int y = cachedOrientedMarginTop;
    for (const auto& line : currentPageLines) {
      if (!line.empty()) {
        int x = cachedOrientedMarginLeft;

        // Apply text alignment
        switch (cachedParagraphAlignment) {
          case CrossPointSettings::LEFT_ALIGN:
          default:
            // x already set to left margin
            break;
          case CrossPointSettings::CENTER_ALIGN: {
            int textWidth = lineWidth(line.c_str());
            x = cachedOrientedMarginLeft + (contentWidth - textWidth) / 2;
            break;
          }
          case CrossPointSettings::RIGHT_ALIGN: {
            int textWidth = lineWidth(line.c_str());
            x = cachedOrientedMarginLeft + contentWidth - textWidth;
            break;
          }
          case CrossPointSettings::JUSTIFIED:
            // For plain text, justified is treated as left-aligned
            // (true justification would require word spacing adjustments)
            break;
        }

        drawLine(x, y, line.c_str());
      }
      y += lineHeight;
    }
  };

  // Font prewarm: scan pass accumulates text, then prewarm, then real render
  auto* fcm = renderer.getFontCacheManager();
  auto scope = fcm->createPrewarmScope();
  renderLines();  // scan pass — text accumulated, no drawing
  scope.endScanAndPrewarm();

  // BW rendering
  renderLines();
  renderStatusBar();

  const ReaderUtils::ReaderRefreshScope readerRefresh;
  if (SETTINGS.darkMode) renderer.invertScreen();

  // Skip anti-aliasing in dark mode (AA LUT was computed for black-on-white)
  if (SETTINGS.textAntiAliasing && !SETTINGS.darkMode) {
    ReaderUtils::displayGrayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);
    ReaderUtils::renderAntiAliased(renderer, [&renderLines]() { renderLines(); });
  } else {
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  }
  // scope destructor clears font cache via FontCacheManager
}

void TxtReaderActivity::renderStatusBar() const {
  // Master hide from the reader shortcut. Layout still reserves the strip
  // (see the getStatusBarHeight() bottom margin above), so the text stays put.
  if (SETTINGS.statusBarHidden) {
    return;
  }
  using CPS = CrossPointSettings;
  const float progress = totalPages > 0 ? (currentPage + 1) * 100.0f / totalPages : 0;

  // A .txt has no chapters, so map its single title into whichever title slot is
  // placed (chapter takes precedence, matching the default centred layout).
  std::string bookTitle;
  std::string chapterTitle;
  if (SETTINGS.statusBarElementPlaced(CPS::SB_ELEM_CHAPTER_TITLE)) {
    chapterTitle = txt->getTitle();
  } else if (SETTINGS.statusBarElementPlaced(CPS::SB_ELEM_BOOK_TITLE)) {
    bookTitle = txt->getTitle();
  }

  // Likewise, the single remaining-time estimate fills whichever time-left slot is placed.
  uint32_t bookTimeLeftSeconds = 0;
  uint32_t chapterTimeLeftSeconds = 0;
  if (SETTINGS.readingSpeedSecondsPerPage > 0) {
    const int pagesLeft = totalPages - currentPage - 1;
    if (pagesLeft > 0) {
      const uint32_t seconds = static_cast<uint32_t>(pagesLeft) * SETTINGS.readingSpeedSecondsPerPage;
      if (SETTINGS.statusBarElementPlaced(CPS::SB_ELEM_CHAPTER_TIME_LEFT)) {
        chapterTimeLeftSeconds = seconds;
      } else if (SETTINGS.statusBarElementPlaced(CPS::SB_ELEM_BOOK_TIME_LEFT)) {
        bookTimeLeftSeconds = seconds;
      }
    }
  }
  GUI.drawStatusBar(renderer, progress, currentPage + 1, totalPages, bookTitle, chapterTitle, chapterTimeLeftSeconds,
                    bookTimeLeftSeconds);
  if (UITheme::getTopStatusBarHeight() > 0) {
    GUI.drawStatusBarSide(renderer, StatusBarSide::Top, StatusBarSide::Top, progress, currentPage + 1, totalPages,
                          bookTitle, chapterTitle, chapterTimeLeftSeconds, bookTimeLeftSeconds);
  }
}

void TxtReaderActivity::saveProgress() const {
  FsFile f;
  if (Storage.openFileForWrite("TRS", txt->getCachePath() + "/progress.bin", f)) {
    uint8_t data[4];
    data[0] = currentPage & 0xFF;
    data[1] = (currentPage >> 8) & 0xFF;
    data[2] = 0;
    data[3] = 0;
    f.write(data, 4);
  }

  if (totalPages > 0) {
    const auto progressPercent = static_cast<int8_t>(100 * currentPage / totalPages);
    RECENT_BOOKS.updateProgress(txt->getPath(), progressPercent);
  }
}

void TxtReaderActivity::loadProgress() {
  FsFile f;
  if (Storage.openFileForRead("TRS", txt->getCachePath() + "/progress.bin", f)) {
    uint8_t data[4];
    if (f.read(data, 4) == 4) {
      currentPage = data[0] + (data[1] << 8);
      if (currentPage >= totalPages) {
        currentPage = totalPages - 1;
      }
      if (currentPage < 0) {
        currentPage = 0;
      }
      LOG_DBG("TRS", "Loaded progress: page %d/%d", currentPage, totalPages);
    }
  }
}

bool TxtReaderActivity::loadPageIndexCache() {
  // Cache file format (using serialization module):
  // - uint32_t: magic (bytes 0xFF "KPT", see CACHE_MAGIC)
  // - uint8_t: cache version
  // - uint32_t: file size (to validate cache)
  // - int32_t: viewport width
  // - int32_t: lines per page
  // - int32_t: font ID (to invalidate cache on font change)
  // - int32_t: screen margin (to invalidate cache on margin change)
  // - uint8_t: paragraph alignment (to invalidate cache on alignment change)
  // - int8_t: character spacing, uint8_t: word spacing percent (both move the wrap points)
  // - uint32_t: total pages count
  // - N * uint32_t: page offsets

  std::string cachePath = txt->getCachePath() + "/index.bin";
  FsFile f;
  if (!Storage.openFileForRead("TRS", cachePath, f)) {
    LOG_DBG("TRS", "No page index cache found");
    return false;
  }

  // Read and validate header using serialization module
  uint32_t magic;
  serialization::readPod(f, magic);
  if (magic != CACHE_MAGIC) {
    LOG_DBG("TRS", "Cache magic mismatch, rebuilding");
    return false;
  }

  uint8_t version;
  serialization::readPod(f, version);
  if (version != CACHE_VERSION) {
    LOG_DBG("TRS", "Cache version mismatch (%d != %d), rebuilding", version, CACHE_VERSION);
    return false;
  }

  uint32_t fileSize;
  serialization::readPod(f, fileSize);
  if (fileSize != txt->getFileSize()) {
    LOG_DBG("TRS", "Cache file size mismatch, rebuilding");
    return false;
  }

  int32_t cachedWidth;
  serialization::readPod(f, cachedWidth);
  if (cachedWidth != viewportWidth) {
    LOG_DBG("TRS", "Cache viewport width mismatch, rebuilding");
    return false;
  }

  int32_t cachedLines;
  serialization::readPod(f, cachedLines);
  if (cachedLines != linesPerPage) {
    LOG_DBG("TRS", "Cache lines per page mismatch, rebuilding");
    return false;
  }

  int32_t fontId;
  serialization::readPod(f, fontId);
  if (fontId != cachedFontId) {
    LOG_DBG("TRS", "Cache font ID mismatch (%d != %d), rebuilding", fontId, cachedFontId);
    return false;
  }

  int32_t margin;
  serialization::readPod(f, margin);
  if (margin != cachedScreenMargin) {
    LOG_DBG("TRS", "Cache screen margin mismatch, rebuilding");
    return false;
  }

  uint8_t alignment;
  serialization::readPod(f, alignment);
  if (alignment != cachedParagraphAlignment) {
    LOG_DBG("TRS", "Cache paragraph alignment mismatch, rebuilding");
    return false;
  }

  TextLayoutOptions fileTextLayout;
  serialization::readPod(f, fileTextLayout.characterSpacing);
  serialization::readPod(f, fileTextLayout.wordSpacingPercent);
  if (fileTextLayout.characterSpacing != cachedTextLayout.characterSpacing ||
      fileTextLayout.wordSpacingPercent != cachedTextLayout.wordSpacingPercent) {
    LOG_DBG("TRS", "Cache text spacing mismatch, rebuilding");
    return false;
  }

  uint32_t numPages;
  serialization::readPod(f, numPages);

  // Read page offsets
  pageOffsets.clear();
  pageOffsets.reserve(numPages);

  for (uint32_t i = 0; i < numPages; i++) {
    uint32_t offset;
    serialization::readPod(f, offset);
    pageOffsets.push_back(offset);
  }

  totalPages = pageOffsets.size();
  LOG_DBG("TRS", "Loaded page index cache: %d pages", totalPages);
  return true;
}

void TxtReaderActivity::savePageIndexCache() const {
  std::string cachePath = txt->getCachePath() + "/index.bin";
  FsFile f;
  if (!Storage.openFileForWrite("TRS", cachePath, f)) {
    LOG_ERR("TRS", "Failed to save page index cache");
    return;
  }

  // Write header using serialization module
  serialization::writePod(f, CACHE_MAGIC);
  serialization::writePod(f, CACHE_VERSION);
  serialization::writePod(f, static_cast<uint32_t>(txt->getFileSize()));
  serialization::writePod(f, static_cast<int32_t>(viewportWidth));
  serialization::writePod(f, static_cast<int32_t>(linesPerPage));
  serialization::writePod(f, static_cast<int32_t>(cachedFontId));
  serialization::writePod(f, static_cast<int32_t>(cachedScreenMargin));
  serialization::writePod(f, cachedParagraphAlignment);
  serialization::writePod(f, cachedTextLayout.characterSpacing);
  serialization::writePod(f, cachedTextLayout.wordSpacingPercent);
  serialization::writePod(f, static_cast<uint32_t>(pageOffsets.size()));

  // Write page offsets
  for (size_t offset : pageOffsets) {
    serialization::writePod(f, static_cast<uint32_t>(offset));
  }

  LOG_DBG("TRS", "Saved page index cache: %d pages", totalPages);
}

ScreenshotInfo TxtReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Txt;
  if (txt) {
    const std::string t = txt->getTitle();
    snprintf(info.title, sizeof(info.title), "%s", t.c_str());
  }
  info.currentPage = currentPage + 1;
  info.totalPages = totalPages;
  info.progressPercent = totalPages > 0 ? static_cast<int>((currentPage + 1) * 100.0f / totalPages + 0.5f) : 0;
  if (info.progressPercent > 100) info.progressPercent = 100;
  // Rounded down, 100 only on the last page (progressPercent rounds to nearest).
  if (totalPages > 0) {
    const int endPct = static_cast<int>((currentPage + 1) * 100LL / totalPages);
    info.endProgressPercent = currentPage + 1 >= totalPages ? 100 : std::min(endPct, 99);
  }
  return info;
}
