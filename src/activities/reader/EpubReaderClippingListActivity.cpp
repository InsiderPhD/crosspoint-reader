#include "EpubReaderClippingListActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "activities/ActivityManager.h"
#include "activities/ActivityResult.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/TouchListNav.h"

namespace {
constexpr int ROW_HEIGHT = 56;
constexpr int LIST_START_Y = 60;
constexpr int DETAIL_START_Y = 70;
constexpr int DETAIL_SIDE_MARGIN = 20;
constexpr int DETAIL_BOTTOM_RESERVE = 55;
constexpr int DETAIL_LINE_GAP = 6;
constexpr unsigned long CLIPPING_DELETE_HOLD_MS = 1000;

bool isUtf8SpaceAt(const std::string& text, const size_t index, size_t& advance) {
  const auto c = static_cast<unsigned char>(text[index]);
  if (c == 0xC2 && index + 1 < text.size() && static_cast<unsigned char>(text[index + 1]) == 0xA0) {
    advance = 2;
    return true;
  }
  if (c == 0xE2 && index + 2 < text.size() && static_cast<unsigned char>(text[index + 1]) == 0x80) {
    const auto c2 = static_cast<unsigned char>(text[index + 2]);
    if (c2 == 0x83 || c2 == 0xAF) {
      advance = 3;
      return true;
    }
  }
  return false;
}

void buildOneLineSnippetText(const std::string& text, std::string& out) {
  out.clear();
  bool lastWasSpace = true;
  for (size_t i = 0; i < text.size();) {
    size_t advance = 0;
    if (isUtf8SpaceAt(text, i, advance)) {
      if (!lastWasSpace) {
        out += ' ';
        lastWasSpace = true;
      }
      i += advance;
      continue;
    }

    const char c = text[i++];
    if (c == '\r' || c == '\n' || c == '\t') {
      if (!lastWasSpace) {
        out += ' ';
        lastWasSpace = true;
      }
      continue;
    }
    out += c;
    lastWasSpace = c == ' ';
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
}

size_t utf8CharLen(const std::string& text, const size_t index) {
  const auto c = static_cast<unsigned char>(text[index]);
  if ((c & 0x80) == 0) return 1;
  if ((c & 0xE0) == 0xC0 && index + 1 < text.size()) return 2;
  if ((c & 0xF0) == 0xE0 && index + 2 < text.size()) return 3;
  if ((c & 0xF8) == 0xF0 && index + 3 < text.size()) return 4;
  return 1;
}

void appendLongWordLines(const GfxRenderer& renderer, const int fontId, const std::string& word, const int maxWidth,
                         std::vector<std::string>& out) {
  std::string line;
  for (size_t i = 0; i < word.size();) {
    const size_t charLen = utf8CharLen(word, i);
    const std::string next = word.substr(i, charLen);
    const std::string candidate = line + next;
    if (!line.empty() && renderer.getTextWidth(fontId, candidate.c_str()) > maxWidth) {
      out.push_back(line);
      line = next;
    } else {
      line = candidate;
    }
    i += charLen;
  }
  if (!line.empty()) out.push_back(line);
}

void appendWrappedWord(const GfxRenderer& renderer, const int fontId, const std::string& word, const int maxWidth,
                       std::string& currentLine, std::vector<std::string>& out) {
  if (word.empty()) return;

  if (renderer.getTextWidth(fontId, word.c_str()) > maxWidth) {
    if (!currentLine.empty()) {
      out.push_back(currentLine);
      currentLine.clear();
    }
    appendLongWordLines(renderer, fontId, word, maxWidth, out);
    return;
  }

  const std::string candidate = currentLine.empty() ? word : currentLine + " " + word;
  if (renderer.getTextWidth(fontId, candidate.c_str()) <= maxWidth) {
    currentLine = candidate;
    return;
  }

  if (!currentLine.empty()) out.push_back(currentLine);
  currentLine = word;
}

void buildWrappedDetailLines(const GfxRenderer& renderer, const int fontId, const std::string& text, const int maxWidth,
                             std::vector<std::string>& out) {
  out.clear();
  if (maxWidth <= 0) return;

  std::string currentLine;
  size_t wordStart = 0;
  while (wordStart < text.size()) {
    while (wordStart < text.size() && text[wordStart] == ' ') {
      wordStart++;
    }
    if (wordStart >= text.size()) break;

    size_t wordEnd = wordStart;
    while (wordEnd < text.size() && text[wordEnd] != ' ') {
      wordEnd++;
    }

    appendWrappedWord(renderer, fontId, text.substr(wordStart, wordEnd - wordStart), maxWidth, currentLine, out);
    wordStart = wordEnd;
  }

  if (!currentLine.empty()) out.push_back(currentLine);
}
}  // namespace

// The band the rows live in: below the title, above the hint row. Its bottom
// strip carries the page count, the same as on every other scrollable screen
// (BaseTheme::pageIndicatorRect).
Rect EpubReaderClippingListActivity::listAreaRect() const {
  const bool isPortraitInverted = renderer.getOrientation() == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterHeight = isPortraitInverted ? 50 : 0;
  const int startY = LIST_START_Y + hintGutterHeight;
  return Rect{0, startY, renderer.getScreenWidth(), renderer.getScreenHeight() - startY - ROW_HEIGHT};
}

int EpubReaderClippingListActivity::getPageItems() const {
  return std::max(1, GUI.contentHeightWithoutIndicator(listAreaRect()) / ROW_HEIGHT);
}

// Top edge of the first row band. Mirrors render()'s
// rowY = LIST_START_Y + contentY + i * ROW_HEIGHT (the selection fillRect uses
// the same origin). Keep in sync with render() or taps land on the wrong row.
int EpubReaderClippingListActivity::listTopY() const {
  const bool isPortraitInverted = renderer.getOrientation() == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterHeight = isPortraitInverted ? 50 : 0;
  return LIST_START_Y + hintGutterHeight;
}

void EpubReaderClippingListActivity::onEnter() {
  Activity::onEnter();
  if (isStandalone() && !CLIPPINGS.loadForBook(bookPath, bookTitle, bookAuthor, "epub")) {
    LOG_ERR("CLIP", "Failed to load clippings for %s", bookPath.c_str());
  }
  waitForConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  selectedIndex = 0;
  detailText.reserve(CLIPPING_TEXT_MAX);
  detailLines.reserve(32);
  requestUpdate();
}

int EpubReaderClippingListActivity::getDetailTextWidth() const {
  const auto orientation = renderer.getOrientation();
  const bool isLandscapeCw = orientation == GfxRenderer::Orientation::LandscapeClockwise;
  const bool isLandscapeCcw = orientation == GfxRenderer::Orientation::LandscapeCounterClockwise;
  const int hintGutterWidth = (isLandscapeCw || isLandscapeCcw) ? 30 : 0;
  return std::max(1, renderer.getScreenWidth() - hintGutterWidth - DETAIL_SIDE_MARGIN * 2);
}

int EpubReaderClippingListActivity::getDetailLinesPerPage() const {
  const auto orientation = renderer.getOrientation();
  const bool isPortraitInverted = orientation == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterHeight = isPortraitInverted ? 50 : 0;
  const int lineStep = renderer.getLineHeight(UI_10_FONT_ID) + DETAIL_LINE_GAP;
  const int available = renderer.getScreenHeight() - (DETAIL_START_Y + hintGutterHeight) - DETAIL_BOTTOM_RESERVE;
  return std::max(1, available / std::max(1, lineStep));
}

int EpubReaderClippingListActivity::getDetailPageCount() const {
  if (detailLinesPerPage <= 0) return 1;
  return std::max(1, static_cast<int>((detailLines.size() + detailLinesPerPage - 1) / detailLinesPerPage));
}

void EpubReaderClippingListActivity::closeDetail() {
  detailMode = false;
  detailPage = 0;
  detailText.clear();
  detailLines.clear();
  detailLayoutWidth = 0;
  detailLinesPerPage = 0;
  requestUpdate();
}

void EpubReaderClippingListActivity::onExit() {
  if (isStandalone()) CLIPPINGS.unload();
  Activity::onExit();
}

void EpubReaderClippingListActivity::jumpToSelectedClipping() {
  if (clippings.empty() || selectedIndex < 0 || selectedIndex >= static_cast<int>(clippings.size())) return;

  const Clipping& clipping = clippings[selectedIndex];
  if (isStandalone()) {
    APP_STATE.pendingOpen = {bookPath, clipping.spineIndex, clipping.startPage, clipping.pageCount};
    activityManager.goToReader(bookPath);
    return;
  }
  setResult(ClippingJumpResult{clipping.spineIndex, clipping.startPage, clipping.pageCount, clipping.paragraphIndex,
                               static_cast<uint16_t>(selectedIndex), clipping.startOffset, !clipping.foreignAnchor});
  finish();
}

void EpubReaderClippingListActivity::openSelectedDetail() {
  if (clippings.empty() || selectedIndex < 0 || selectedIndex >= static_cast<int>(clippings.size())) return;

  buildOneLineSnippetText(clippings[selectedIndex].text, detailText);
  detailMode = true;
  detailPage = 0;
  detailLayoutWidth = 0;
  detailLinesPerPage = 0;
  rebuildDetailLayoutIfNeeded();
  requestUpdate();
}

void EpubReaderClippingListActivity::rebuildDetailLayoutIfNeeded() {
  const int textWidth = getDetailTextWidth();
  const int linesPerPage = getDetailLinesPerPage();
  if (textWidth == detailLayoutWidth && linesPerPage == detailLinesPerPage && !detailLines.empty()) return;

  buildWrappedDetailLines(renderer, UI_10_FONT_ID, detailText, textWidth, detailLines);
  if (detailLines.empty()) detailLines.push_back("");
  detailLayoutWidth = textWidth;
  detailLinesPerPage = linesPerPage;
  detailPage = std::min(detailPage, getDetailPageCount() - 1);
}

bool EpubReaderClippingListActivity::deleteSelectedClipping() {
  if (clippings.empty() || selectedIndex < 0 || selectedIndex >= static_cast<int>(clippings.size())) return false;

  if (activityManager.isOnRenderTask()) {
    LOG_ERR("CLIP", "Clipping delete requested on render task; ignoring");
    return false;
  }

  if (!CLIPPINGS.removeClippingAt(static_cast<size_t>(selectedIndex))) return false;

  detailMode = false;
  detailText.clear();
  detailLines.clear();
  detailLayoutWidth = 0;
  detailLinesPerPage = 0;
  // clippings references the store's vector, so the removeClippingAt() above is already visible.
  if (clippings.empty()) {
    selectedIndex = 0;
  } else if (selectedIndex >= static_cast<int>(clippings.size())) {
    selectedIndex = static_cast<int>(clippings.size()) - 1;
  }
  requestUpdate();
  return true;
}

void EpubReaderClippingListActivity::confirmDeleteSelectedClipping() {
  if (clippings.empty() || selectedIndex < 0 || selectedIndex >= static_cast<int>(clippings.size())) return;

  // Heap: one small activity object and two strings, gone when the dialog
  // closes. The body is the one-line snippet the list row shows, so the dialog
  // names what is about to go.
  std::string snippet;
  buildOneLineSnippetText(clippings[selectedIndex].text, snippet);
  auto confirm =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE) + std::string("?"), snippet);
  if (!confirm) {
    LOG_ERR("CLIP", "OOM: clipping delete confirmation");
    return;
  }
  const int deleteIndex = selectedIndex;
  startActivityForResult(std::move(confirm), [this, deleteIndex](const ActivityResult& result) {
    // The Confirm that closed the dialog may still be held; it must not count
    // toward the list's hold-to-delete or open the clipping on release.
    waitForConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
    if (result.isCancelled || deleteIndex >= static_cast<int>(clippings.size())) return;
    selectedIndex = deleteIndex;
    deleteSelectedClipping();
  });
}

void EpubReaderClippingListActivity::loop() {
  if (waitForConfirmRelease) {
    if (mappedInput.isPressed(MappedInputManager::Button::Confirm) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      return;
    }
    waitForConfirmRelease = false;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (detailMode) {
      closeDetail();
      return;
    }
    ActivityResult result;
    result.isCancelled = true;
    setResult(std::move(result));
    finish();
    return;
  }

  // Hold Confirm to delete the selected clipping (mirrors the bookmarks list). The
  // deleteHoldTriggered latch prevents repeat-fire while held; it clears on release.
  if (!detailMode && mappedInput.isPressed(MappedInputManager::Button::Confirm) &&
      mappedInput.getHeldTime() >= CLIPPING_DELETE_HOLD_MS && !deleteHoldTriggered && !clippings.empty() &&
      selectedIndex >= 0 && selectedIndex < static_cast<int>(clippings.size())) {
    if (deleteSelectedClipping()) {
      deleteHoldTriggered = true;
    }
    return;
  }

  if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) {
    deleteHoldTriggered = false;
  }

#if FREEINK_CAP_TOUCH
  // Full Touch: a long tap on a list row is the hold-Confirm delete for that
  // row. Suppress the contact only when the delete actually ran, so a no-op
  // hold still falls through to the tap handling below.
  if (CrossPointSettings::FULL_TOUCH_UI && !detailMode && !clippings.empty()) {
    int lx, ly;
    if (mappedInput.wasTouchLongPressPoint(lx, ly)) {
      const int pageItems = getPageItems();
      const int top = listTopY();
      const int row = (ly - top) / ROW_HEIGHT;
      if (ly >= top && row >= 0 && row < pageItems) {
        const int itemIndex = (selectedIndex / pageItems) * pageItems + row;
        if (itemIndex < static_cast<int>(clippings.size())) {
          selectedIndex = itemIndex;
          if (deleteSelectedClipping()) {
            mappedInput.suppressTouchContact();
            return;
          }
        }
      }
    }
  }

  // Full Touch: first tap on a row moves the cursor there; a second tap on the
  // already-selected row opens its detail view.
  if (CrossPointSettings::FULL_TOUCH_UI && !detailMode && !clippings.empty()) {
    int lx, ly;
    const TouchListNav::Contact contact = TouchListNav::touchContact(mappedInput, lx, ly);
    if (contact != TouchListNav::Contact::None) {
      const int pageItems = getPageItems();
      const int top = listTopY();
      const int row = (ly - top) / ROW_HEIGHT;
      if (ly >= top && row >= 0 && row < pageItems) {
        const int itemIndex = (selectedIndex / pageItems) * pageItems + row;
        if (itemIndex < static_cast<int>(clippings.size())) {
          const bool activate = TouchListNav::tapActivates(mappedInput, contact, itemIndex, selectedIndex);
          const bool moved = itemIndex != selectedIndex;
          selectedIndex = itemIndex;
          if (activate) {
            openSelectedDetail();
          } else if (moved) {
            requestUpdate();
          }
          return;
        }
      }
      // Dead space (title bar, below the last row): no action.
    }
  }
#endif

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (deleteHoldTriggered) {
      deleteHoldTriggered = false;
      return;
    }
    if (!clippings.empty() && selectedIndex >= 0 && selectedIndex < static_cast<int>(clippings.size())) {
      if (detailMode) {
        jumpToSelectedClipping();
      } else {
        openSelectedDetail();
      }
    }
    return;
  }

  const int total = static_cast<int>(clippings.size());
  if (total == 0) return;

  if (detailMode) {
    rebuildDetailLayoutIfNeeded();
    const int detailPageCount = getDetailPageCount();
    // Left is Delete on the first page (its hint reads Delete there); Up still
    // pages back, and the X4 Pro's hint-bar Delete slot arrives as a Left release.
    if (canDeleteFromDetail() && mappedInput.wasReleased(MappedInputManager::Button::Left)) {
      confirmDeleteSelectedClipping();
      return;
    }
    buttonNavigator.onNextRelease([this, detailPageCount] {
      if (detailPage < detailPageCount - 1) {
        detailPage++;
        requestUpdate();
      }
    });
    buttonNavigator.onPreviousRelease([this] {
      if (detailPage > 0) {
        detailPage--;
        requestUpdate();
      }
    });
    buttonNavigator.onNextContinuous([this, detailPageCount] {
      if (detailPage < detailPageCount - 1) {
        detailPage++;
        requestUpdate();
      }
    });
    buttonNavigator.onPreviousContinuous([this] {
      if (detailPage > 0) {
        detailPage--;
        requestUpdate();
      }
    });
    return;
  }

  const int pageItems = getPageItems();
  buttonNavigator.onNextRelease([this, total] {
    selectedIndex = ButtonNavigator::nextIndex(selectedIndex, total);
    requestUpdate();
  });
  buttonNavigator.onPreviousRelease([this, total] {
    selectedIndex = ButtonNavigator::previousIndex(selectedIndex, total);
    requestUpdate();
  });
  // Full Touch: a vertical swipe turns a page, matching the held side key.
  // List mode only — detail mode returned above and pages the clipping text.
  if (TouchListNav::pageSwipe(mappedInput, total, pageItems, selectedIndex)) {
    requestUpdate();
    return;
  }

  buttonNavigator.onNextContinuous([this, total, pageItems] {
    selectedIndex = ButtonNavigator::nextPageIndex(selectedIndex, total, pageItems);
    requestUpdate();
  });
  buttonNavigator.onPreviousContinuous([this, total, pageItems] {
    selectedIndex = ButtonNavigator::previousPageIndex(selectedIndex, total, pageItems);
    requestUpdate();
  });
}

void EpubReaderClippingListActivity::renderDetail() {
  rebuildDetailLayoutIfNeeded();

  const auto pageWidth = renderer.getScreenWidth();
  const auto orientation = renderer.getOrientation();
  const bool isLandscapeCw = orientation == GfxRenderer::Orientation::LandscapeClockwise;
  const bool isLandscapeCcw = orientation == GfxRenderer::Orientation::LandscapeCounterClockwise;
  const bool isPortraitInverted = orientation == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterWidth = (isLandscapeCw || isLandscapeCcw) ? 30 : 0;
  const int contentX = isLandscapeCw ? hintGutterWidth : 0;
  const int contentWidth = pageWidth - hintGutterWidth;
  const int hintGutterHeight = isPortraitInverted ? 50 : 0;
  const int contentY = hintGutterHeight;

  const char* chapter = tr(STR_CLIPPINGS);
  if (!clippings.empty() && selectedIndex >= 0 && selectedIndex < static_cast<int>(clippings.size()) &&
      clippings[selectedIndex].chapterTitle[0] != '\0') {
    chapter = clippings[selectedIndex].chapterTitle;
  }

  const std::string title =
      renderer.truncatedText(UI_12_FONT_ID, chapter, contentWidth - DETAIL_SIDE_MARGIN * 2, EpdFontFamily::BOLD);
  const int titleX =
      contentX + (contentWidth - renderer.getTextWidth(UI_12_FONT_ID, title.c_str(), EpdFontFamily::BOLD)) / 2;
  renderer.drawText(UI_12_FONT_ID, titleX, 15 + contentY, title.c_str(), true, EpdFontFamily::BOLD);

  const int lineStep = renderer.getLineHeight(UI_10_FONT_ID) + DETAIL_LINE_GAP;
  const int textX = contentX + DETAIL_SIDE_MARGIN;
  const int firstLine = detailPage * detailLinesPerPage;
  const int lastLine = std::min(static_cast<int>(detailLines.size()), firstLine + detailLinesPerPage);
  int y = DETAIL_START_Y + contentY;
  for (int i = firstLine; i < lastLine; i++) {
    renderer.drawText(UI_10_FONT_ID, textX, y, detailLines[i].c_str());
    y += lineStep;
  }

  const int detailPageCount = getDetailPageCount();
  if (detailPageCount > 1) {
    char pageBuf[16];
    snprintf(pageBuf, sizeof(pageBuf), "%d/%d", detailPage + 1, detailPageCount);
    const int pageLabelWidth = renderer.getTextWidth(SMALL_FONT_ID, pageBuf);
    renderer.drawText(SMALL_FONT_ID, contentX + contentWidth - DETAIL_SIDE_MARGIN - pageLabelWidth,
                      renderer.getScreenHeight() - 35, pageBuf);
  }

  // First page: the Previous slot reads Delete (Left deletes, Up has nowhere to
  // go). All four slots are drawn so the X4 Pro's hint bar gives Delete and the
  // page controls their own tap targets; a tap on the text itself still opens.
  // Delete names an action, not a direction, so it must stay under logical Left
  // (directional = false) rather than follow the orientation label swap.
  const bool deleteOnLeft = canDeleteFromDetail();
  const char* previousLabel = deleteOnLeft ? tr(STR_DELETE) : (detailPage > 0 ? tr(STR_DIR_UP) : "");
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OPEN), previousLabel,
                                            detailPage < detailPageCount - 1 ? tr(STR_DIR_DOWN) : "", !deleteOnLeft);
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4, /*allSlots=*/true);
}

void EpubReaderClippingListActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto pageWidth = renderer.getScreenWidth();
  const auto orientation = renderer.getOrientation();
  const bool isLandscapeCw = orientation == GfxRenderer::Orientation::LandscapeClockwise;
  const bool isLandscapeCcw = orientation == GfxRenderer::Orientation::LandscapeCounterClockwise;
  const bool isPortraitInverted = orientation == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterWidth = (isLandscapeCw || isLandscapeCcw) ? 30 : 0;
  const int contentX = isLandscapeCw ? hintGutterWidth : 0;
  const int contentWidth = pageWidth - hintGutterWidth;
  const int hintGutterHeight = isPortraitInverted ? 50 : 0;
  const int contentY = hintGutterHeight;

  if (clippings.empty()) {
    const int titleX =
        contentX + (contentWidth - renderer.getTextWidth(UI_12_FONT_ID, tr(STR_CLIPPINGS), EpdFontFamily::BOLD)) / 2;
    renderer.drawText(UI_12_FONT_ID, titleX, 15 + contentY, tr(STR_CLIPPINGS), true, EpdFontFamily::BOLD);
    renderer.drawCenteredText(UI_10_FONT_ID, LIST_START_Y + contentY + 20, tr(STR_NO_CLIPPINGS));
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    if (SETTINGS.darkMode) renderer.invertScreen();
    renderer.displayBuffer();
    return;
  }

  if (detailMode) {
    renderDetail();
    if (SETTINGS.darkMode) renderer.invertScreen();
    renderer.displayBuffer();
    return;
  }

  // Standalone (Clippings / Stats / Book Info) has no book on screen, so the
  // header names it; inside the reader it stays "Clippings".
  const std::string header = renderer.truncatedText(
      UI_12_FONT_ID, isStandalone() && !bookTitle.empty() ? bookTitle.c_str() : tr(STR_CLIPPINGS),
      contentWidth - DETAIL_SIDE_MARGIN * 2, EpdFontFamily::BOLD);
  const int titleX =
      contentX + (contentWidth - renderer.getTextWidth(UI_12_FONT_ID, header.c_str(), EpdFontFamily::BOLD)) / 2;
  renderer.drawText(UI_12_FONT_ID, titleX, 15 + contentY, header.c_str(), true, EpdFontFamily::BOLD);

  const int pageItems = getPageItems();
  const int total = static_cast<int>(clippings.size());
  const int pageStartIndex = (selectedIndex / pageItems) * pageItems;
  const int marginLeft = contentX + 20;
  std::string snippetText;
  snippetText.reserve(CLIPPING_TEXT_MAX);

  for (int i = 0; i < pageItems; i++) {
    const int itemIndex = pageStartIndex + i;
    if (itemIndex >= total) break;

    // listTopY() mirrors this origin and is shared with the tap hit-testing.
    const int rowY = listTopY() + i * ROW_HEIGHT;
    const bool isSelected = itemIndex == selectedIndex;
    if (isSelected) {
      renderer.fillRect(contentX, rowY, contentWidth - 1, ROW_HEIGHT, true);
    }

    const Clipping& clipping = clippings[itemIndex];
    buildOneLineSnippetText(clipping.text, snippetText);
    // In curly quotes; truncatedText's ellipsis replaces the closing mark on a long one.
    snippetText.insert(0, "\xE2\x80\x9C");
    snippetText += "\xE2\x80\x9D";
    const std::string snippetTrunc = renderer.truncatedText(UI_10_FONT_ID, snippetText.c_str(), contentWidth - 40);
    renderer.drawText(UI_10_FONT_ID, marginLeft, rowY + 5, snippetTrunc.c_str(), !isSelected);

    // Chapter and the page within it (the only page number a clipping stores).
    const char* chapter = clipping.chapterTitle[0] != '\0' ? clipping.chapterTitle : tr(STR_UNKNOWN_CHAPTER);
    char location[CLIPPING_CHAPTER_TITLE_MAX + 24];
    snprintf(location, sizeof(location), tr(STR_CLIPPING_LOCATION_FORMAT), chapter, clipping.startPage + 1);
    const std::string locationTrunc = renderer.truncatedText(SMALL_FONT_ID, location, contentWidth - 40);
    renderer.drawText(SMALL_FONT_ID, marginLeft, rowY + 31, locationTrunc.c_str(), !isSelected);
  }

  // Page count, in the strip every scrollable screen reserves for it.
  GUI.drawPageIndicator(renderer, listAreaRect(), selectedIndex / pageItems + 1, (total + pageItems - 1) / pageItems);

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OPEN), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
