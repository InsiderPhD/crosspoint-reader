#include "EpubReaderMenuActivity.h"

#include <BluetoothHIDManager.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <I18n.h>

#include "BookSettings.h"
#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "ReaderMenuVisibility.h"
#include "ReadingStatsStore.h"
#include "activities/settings/FrontlightBrightnessActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/ReadingStatsAnalytics.h"
#include "util/TimeUtils.h"
#include "util/TouchListNav.h"

EpubReaderMenuActivity::EpubReaderMenuActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                               const std::string& title, const int currentPage, const int totalPages,
                                               const int bookProgressPercent, const uint8_t currentOrientation,
                                               const bool hasFootnotes, const ProgressAutoSync::Provider syncProvider,
                                               const uint32_t timeLeftChapterSeconds,
                                               const uint32_t timeLeftBookSeconds, const bool hasPageList)
    : Activity("EpubReaderMenu", renderer, mappedInput),
      menuItems(buildMenuItems(hasFootnotes, syncProvider, hasPageList)),
      title(title),
      pendingOrientation(currentOrientation),
      pendingButtonHints(SETTINGS.showButtonHints),
      pendingAutosyncMode(SETTINGS.autosyncMode),
      pendingFrontlightBrightness(SETTINGS.frontlightBrightness),
      pendingFrontlightWarmth(SETTINGS.frontlightWarmth),
      currentPage(currentPage),
      totalPages(totalPages),
      bookProgressPercent(bookProgressPercent),
      timeLeftChapterSeconds(timeLeftChapterSeconds),
      timeLeftBookSeconds(timeLeftBookSeconds),
      syncProvider(syncProvider) {}

std::vector<EpubReaderMenuActivity::MenuItem> EpubReaderMenuActivity::buildMenuItems(
    bool hasFootnotes, ProgressAutoSync::Provider syncProvider, bool hasPageList) {
  std::vector<MenuItem> items;
  items.reserve(ReaderMenuVisibility::kRowCount);

  // Every row goes through here, so a row the user switched off in
  // Settings > Reader > Customise Reader Menu can never leak back in. The
  // conditions below are the ones the user has no say over -- a dictionary that
  // isn't configured, a remote that isn't paired, a book with no sync backend.
  const auto add = [&items](const MenuAction action, const StrId label) {
    if (ReaderMenuVisibility::isVisible(action)) items.push_back({action, label});
  };

  add(MenuAction::SELECT_CHAPTER, StrId::STR_SELECT_CHAPTER);
  if (hasFootnotes) {
    add(MenuAction::FOOTNOTES, StrId::STR_FOOTNOTES);
  }
  add(MenuAction::ROTATE_SCREEN, StrId::STR_ORIENTATION);
  add(MenuAction::BUTTON_HINTS, StrId::STR_SHOW_BUTTON_HINTS);
  add(MenuAction::DARK_MODE, StrId::STR_READER_DARK_MODE);
#if FREEINK_CAP_FRONTLIGHT
  // Frontlight rows (X4 Pro): cycle in place and light the panel immediately.
  if (halFrontlight.present()) {
    add(MenuAction::FRONTLIGHT_BRIGHTNESS, StrId::STR_FRONTLIGHT_BRIGHTNESS);
    if (halFrontlight.hasWarmth()) {
      add(MenuAction::FRONTLIGHT_WARMTH, StrId::STR_FRONTLIGHT_WARMTH);
    }
  }
#endif
  add(MenuAction::FONT_LAYOUT, StrId::STR_FONT_LAYOUT_PREVIEW);
  // The same editor, but for this book only (BookSettings).
  add(MenuAction::BOOK_SETTINGS, StrId::STR_BOOK_SETTINGS);
  // Customise Status Bar, including showing or hiding it in the reader.
  add(MenuAction::STATUS_BAR, StrId::STR_CUSTOMISE_STATUS_BAR);
  add(MenuAction::READER_CONTROLS, StrId::STR_READER_CONTROLS);
  // The row that trims this menu. Hideable like the rest once the user is done
  // with it -- the same screen is always reachable from Settings > Reader.
  add(MenuAction::CUSTOMISE_MENU, StrId::STR_CUSTOMISE_READER_MENU);
  add(MenuAction::AUTO_PAGE_TURN, StrId::STR_AUTO_TURN_PAGES_PER_MIN);
  add(MenuAction::GO_TO_PERCENT, StrId::STR_GO_TO_PERCENT);
  // Only for a book that ships a publisher page list (most do not).
  if (hasPageList) {
    add(MenuAction::GO_TO_PAGE, StrId::STR_GO_TO_PAGE);
  }
  add(MenuAction::BOOKMARKS, StrId::STR_BOOKMARKS);
  add(MenuAction::ADD_BOOKMARK, StrId::STR_CREATE_BOOKMARK);
  add(MenuAction::SAVE_CLIPPING, StrId::STR_SAVE_CLIPPING);
  add(MenuAction::VIEW_CLIPPINGS, StrId::STR_VIEW_CLIPPINGS);
  // Only offered once a dictionary is actually configured: the row would
  // otherwise lead straight to a "No dictionary set" popup.
  if (SETTINGS.dictionaryName[0] != '\0') {
    add(MenuAction::LOOK_UP, StrId::STR_LOOKUP);
  }
  // Screenshot is a developer/testing action — only surface it in Dev Mode.
  if (SETTINGS.devMode) {
    add(MenuAction::SCREENSHOT, StrId::STR_SCREENSHOT_BUTTON);
  }
  // Bluetooth remote toggle: only shown once a remote has been paired
  // (pairing itself lives in Settings > Bluetooth Page Turner).
  if (SETTINGS.bleBondedDeviceAddr[0] != '\0') {
    add(MenuAction::TOGGLE_BLUETOOTH, StrId::STR_BT_REMOTE_TOGGLE);
  }
  add(MenuAction::DISPLAY_QR, StrId::STR_DISPLAY_QR);
  // Reader-to-reader position sync over ESP-NOW. Needs no account and no backend
  // linked to this book, only a second reader in the room with the same EPUB open.
  add(MenuAction::NEARBY_POSITION_SYNC, StrId::STR_NEARBY_POSITION_SYNC);
  // Sync row. Gated on the backend that would actually handle a sync for
  // THIS book (ProgressAutoSync::providerFor, resolved by the reader and passed
  // in). A book with no linked backend has nothing to sync to, and the reader's
  // SYNC handler simply falls out of its if/else and returns: the row used to
  // be shown anyway and did nothing at all when pressed, with no error and no
  // log line. One row covers both directions: the sync screen compares the two
  // positions and asks which way to go.
  //
  // Naming the destination also removes the guesswork about WHICH service a
  // generic "Push Local Progress" was about to talk to. Autosync rides the same
  // gate: it resolves its provider through the identical predicate, so it can't
  // fire for this book either. Its mode is still reachable in Settings > Reader,
  // and pendingAutosyncMode is seeded from SETTINGS regardless of whether the
  // row exists, so hiding it never writes the setting back.
  //
  // The Sync row itself shows whenever the user left it on: on a book with no
  // backend it explains why instead of vanishing (it used to disappear, which
  // read as the visibility toggle not working). Autosync stays gated: it has
  // nothing to do for such a book.
  if (syncProvider != ProgressAutoSync::Provider::None) {
    add(MenuAction::AUTOSYNC, StrId::STR_AUTOSYNC);
  }
  add(MenuAction::SYNC, syncProvider == ProgressAutoSync::Provider::BookFusion ? StrId::STR_SYNC_BOOKFUSION
                        : syncProvider == ProgressAutoSync::Provider::KOReader ? StrId::STR_SYNC_KOREADER
                                                                               : StrId::STR_SYNC_PROGRESS);
  // Delete Book Cache is a testing aid — only surface it in Dev Mode.
  if (SETTINGS.devMode) {
    add(MenuAction::DELETE_CACHE, StrId::STR_DELETE_CACHE);
  }
  // Go Home sits last so it's always the final entry in the menu.
  add(MenuAction::GO_HOME, StrId::STR_GO_HOME_BUTTON);

  // Every row switched off leaves a menu that renders as a blank list and does
  // nothing. Rather than make any single row non-hideable, put back the two that
  // lead somewhere useful — the way out of the book, and the way to undo this.
  if (items.empty()) {
    items.push_back({MenuAction::CUSTOMISE_MENU, StrId::STR_CUSTOMISE_READER_MENU});
    items.push_back({MenuAction::GO_HOME, StrId::STR_GO_HOME_BUTTON});
  }
  return items;
}

void EpubReaderMenuActivity::onEnter() {
  Activity::onEnter();
  buildInfoLines();
  requestUpdate();
}

void EpubReaderMenuActivity::onExit() { Activity::onExit(); }

void EpubReaderMenuActivity::activateSelectedItem() {
  const auto selectedAction = menuItems[selectedIndex].action;
  if (selectedAction == MenuAction::ROTATE_SCREEN) {
    // Cycle orientation preview locally; actual rotation happens on menu exit.
    pendingOrientation = (pendingOrientation + 1) % orientationLabels.size();
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::AUTO_PAGE_TURN) {
    selectedPageTurnOption = (selectedPageTurnOption + 1) % pageTurnLabels.size();
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::BUTTON_HINTS) {
    // Cycle the hint mode preview locally; applied on menu exit.
    pendingButtonHints = (pendingButtonHints + 1) % CrossPointSettings::BUTTON_HINTS_MODE_COUNT;
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::AUTOSYNC) {
    // Cycle the autosync mode preview locally; applied on menu exit.
    pendingAutosyncMode = (pendingAutosyncMode + 1) % CrossPointSettings::AUTOSYNC_COUNT;
    requestUpdate();
    return;
  }

#if FREEINK_CAP_FRONTLIGHT
  if (selectedAction == MenuAction::FRONTLIGHT_BRIGHTNESS) {
    // Brightness has too many useful levels to cycle in place, so it opens the
    // picker. Only the pending value moves — the reader still persists once, on
    // menu exit, so a session of fiddling costs one SPIFFS write.
    startActivityForResult(std::make_unique<FrontlightBrightnessActivity>(
                               renderer, mappedInput, pendingFrontlightBrightness, pendingFrontlightWarmth),
                           [this](const ActivityResult& result) {
                             if (const auto* picked = std::get_if<FrontlightResult>(&result.data)) {
                               pendingFrontlightBrightness = picked->brightness;
                             }
                             halFrontlight.apply(pendingFrontlightBrightness, pendingFrontlightWarmth);
                             requestUpdate();
                           });
    return;
  }
#endif

  if (selectedAction == MenuAction::FRONTLIGHT_WARMTH) {
    // Warmth stays a plain 10% cycle in place; the web API accepts any 0-100, so
    // cap the step at 100 before wrapping so odd values still cycle. Driven live
    // here, persisted with the rest on menu exit.
    pendingFrontlightWarmth = (pendingFrontlightWarmth >= 100)
                                  ? 0
                                  : (pendingFrontlightWarmth + 10 > 100 ? 100 : pendingFrontlightWarmth + 10);
    halFrontlight.apply(pendingFrontlightBrightness, pendingFrontlightWarmth);
    requestUpdate();
    return;
  }

  setResult(MenuResult{static_cast<int>(selectedAction), pendingOrientation, selectedPageTurnOption, pendingButtonHints,
                       pendingAutosyncMode, pendingFrontlightBrightness, pendingFrontlightWarmth});
  finish();
}

void EpubReaderMenuActivity::loop() {
  // Handle navigation
  buttonNavigator.onNext([this] {
    selectedIndex = ButtonNavigator::nextIndex(selectedIndex, static_cast<int>(menuItems.size()));
    requestUpdate();
  });

  buttonNavigator.onPrevious([this] {
    selectedIndex = ButtonNavigator::previousIndex(selectedIndex, static_cast<int>(menuItems.size()));
    requestUpdate();
  });

#if FREEINK_CAP_TOUCH
  // Full Touch: a vertical swipe turns a page of the menu, same as the
  // paginated list screens (inert while the whole menu fits on one page).
  if (TouchListNav::pageSwipe(mappedInput, static_cast<int>(menuItems.size()), visibleMenuRows(), selectedIndex)) {
    requestUpdate();
    return;
  }

  // Full Touch: first tap on a row moves the cursor; a second tap on the
  // selected row runs its Confirm action (cycling rows cycle in place).
  if (CrossPointSettings::FULL_TOUCH_UI) {
    int lx, ly;
    const TouchListNav::Contact contact = TouchListNav::touchContact(mappedInput, lx, ly);
    if (contact != TouchListNav::Contact::None) {
      const int top = menuTopY();
      const int rowsPerPage = visibleMenuRows();
      const int rowInPage = (ly - top) / MENU_ROW_H;
      // Taps address the drawn window: offset by the page the selection is on
      // (the same window render() draws, so paint and touch cannot disagree).
      const int row = selectedIndex / rowsPerPage * rowsPerPage + rowInPage;
      if (ly >= top && rowInPage >= 0 && rowInPage < rowsPerPage && row < static_cast<int>(menuItems.size())) {
        const bool activate = TouchListNav::tapActivates(mappedInput, contact, row, selectedIndex);
        const bool moved = row != selectedIndex;
        selectedIndex = row;
        if (activate) {
          activateSelectedItem();
        } else if (moved) {
          requestUpdate();
        }
        return;
      }
      // Dead space (title/summary area): no action.
    }
  }
#endif

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateSelectedItem();
    return;
  } else if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    ActivityResult result;
    result.isCancelled = true;
    result.data = MenuResult{-1,
                             pendingOrientation,
                             selectedPageTurnOption,
                             pendingButtonHints,
                             pendingAutosyncMode,
                             pendingFrontlightBrightness,
                             pendingFrontlightWarmth};
    setResult(std::move(result));
    finish();
    return;
  }
}

int EpubReaderMenuActivity::chapterLineHeight() const {
  return showsChapter() ? renderer.getLineHeight(UI_10_FONT_ID) : 0;
}

// Top of the screen to the line under the book title: the title sits 15px down
// and is one 12pt line tall (45px at the stock font size).
int EpubReaderMenuActivity::titleBlockHeight() const { return 16 + renderer.getLineHeight(UI_12_FONT_ID); }

int EpubReaderMenuActivity::menuTopY() const {
  // Mirrors render()'s vertical flow: title block (45 + whatever the hints
  // reserve above it), chapter line, summary line, status line, 10px gap. Any
  // change to those offsets in render() must be reflected here or taps land on
  // the wrong row.
  const int contentY = hintReserve().top;
  const int lineStep = renderer.getLineHeight(UI_10_FONT_ID) + 2;
  const int infoY = titleBlockHeight() + contentY + chapterLineHeight();
  return infoY + static_cast<int>(infoLines.size()) * lineStep + 8;
}

Rect EpubReaderMenuActivity::menuRect() const {
  // The rows' own rect: from the first row down to whatever the hints reserve
  // at the bottom. The page counter lives in its bottom strip, exactly as it
  // does on every list screen (BaseTheme::pageIndicatorRect).
  const int top = menuTopY();
  return Rect{hintReserve().left, top, renderer.getScreenWidth() - hintReserve().left - hintReserve().right,
              renderer.getScreenHeight() - hintReserve().bottom - top};
}

int EpubReaderMenuActivity::visibleMenuRows() const {
  // Mirrors render()'s vertical layout. Only the bottom edge matters here; the
  // top reserve is already inside menuTopY() and the side ones cost no rows.
  const int usable = GUI.contentHeightWithoutIndicator(menuRect());
  return usable >= MENU_ROW_H ? usable / MENU_ROW_H : 1;
}

std::string EpubReaderMenuActivity::lastSyncLine() const {
  if (lastSyncEpoch == 0) return tr(STR_BF_NEVER_SYNCED);
  const uint32_t now = TimeUtils::getCurrentValidTimestamp();
  char buf[64];
  if (now == 0 || now < lastSyncEpoch) {
    // No trustworthy clock (or the sync is stamped ahead of it): the date itself.
    snprintf(buf, sizeof(buf), tr(STR_SYNC_LAST_SYNCED_FORMAT), TimeUtils::formatDateTime(lastSyncEpoch).c_str());
    return buf;
  }
  const uint32_t ago = now - lastSyncEpoch;
  if (ago < 60) return tr(STR_LAST_SYNC_JUST_NOW);
  char span[16];
  if (ago < 3600) {
    snprintf(span, sizeof(span), "%um", static_cast<unsigned>(ago / 60));
  } else if (ago < 86400) {
    snprintf(span, sizeof(span), "%uh", static_cast<unsigned>(ago / 3600));
  } else {
    snprintf(span, sizeof(span), "%ud", static_cast<unsigned>(ago / 86400));
  }
  snprintf(buf, sizeof(buf), tr(STR_LAST_SYNC_AGO_FORMAT), span);
  return buf;
}

void EpubReaderMenuActivity::buildInfoLines() {
  infoLines.clear();
  infoLines.reserve(3);
  const uint8_t info = SETTINGS.readerMenuInfo;

  // One line from whichever of speed, chapter, time left and book progress are
  // on, e.g. "45s/pg | Ch 3/12 ~5m | Book 40% ~2h".
  const bool progress = info & CrossPointSettings::READER_MENU_INFO_PROGRESS;
  const bool timeLeft = info & CrossPointSettings::READER_MENU_INFO_TIME_LEFT;
  const bool speed = info & CrossPointSettings::READER_MENU_INFO_SPEED;
  auto formatMins = [](uint32_t secs) -> std::string {
    const uint32_t mins = (secs + 30) / 60;
    char buf[12];
    if (mins < 60) {
      snprintf(buf, sizeof(buf), "~%um", static_cast<unsigned>(mins < 1 ? 1 : mins));
    } else {
      const uint32_t h = mins / 60;
      const uint32_t m = mins % 60;
      if (m == 0) {
        snprintf(buf, sizeof(buf), "~%uh", static_cast<unsigned>(h));
      } else {
        snprintf(buf, sizeof(buf), "~%uh%um", static_cast<unsigned>(h), static_cast<unsigned>(m));
      }
    }
    return std::string(buf);
  };
  std::string progressLine;
  const auto addPart = [&progressLine](const std::string& part) {
    if (part.empty()) return;
    if (!progressLine.empty()) progressLine += " | ";
    progressLine += part;
  };
  if (speed && SETTINGS.readingSpeedSecondsPerPage > 0) {
    char speedBuf[16];
    const unsigned spp = SETTINGS.readingSpeedSecondsPerPage;
    if (spp < 60) {
      snprintf(speedBuf, sizeof(speedBuf), "%us/pg", spp);
    } else {
      snprintf(speedBuf, sizeof(speedBuf), "%um%us/pg", spp / 60, spp % 60);
    }
    addPart(speedBuf);
  }
  {
    std::string chapterPart;
    if (progress && totalPages > 0)
      chapterPart = "Ch " + std::to_string(currentPage) + "/" + std::to_string(totalPages);
    if (timeLeft && timeLeftChapterSeconds > 0) {
      chapterPart += (chapterPart.empty() ? "Ch " : " ") + formatMins(timeLeftChapterSeconds);
    }
    addPart(chapterPart);
  }
  {
    std::string bookPart;
    if (progress) bookPart = "Book " + std::to_string(bookProgressPercent) + "%";
    if (timeLeft && timeLeftBookSeconds > 0) {
      bookPart += (bookPart.empty() ? "Book " : " ") + formatMins(timeLeftBookSeconds);
    }
    addPart(bookPart);
  }
  if (!progressLine.empty()) infoLines.push_back(std::move(progressLine));

  // Last sync, or why there is none for this book. Autosync's inactive notice
  // rides along: it is about the same thing.
  if ((info & CrossPointSettings::READER_MENU_INFO_LAST_SYNC) && syncProvider == ProgressAutoSync::Provider::None) {
    infoLines.push_back(I18N.get(syncUnavailable));
  } else if (info & CrossPointSettings::READER_MENU_INFO_LAST_SYNC) {
    std::string syncLine = lastSyncLine();
    // Autosync needs the boot NTP check to have succeeded (that's how the
    // firmware knows WiFi works this session). When it didn't, autosync is
    // silently inactive -- say so rather than leaving the user to wonder.
    if (SETTINGS.autosyncMode != CrossPointSettings::AUTOSYNC_OFF && !TimeUtils::wasTimeSyncedThisBoot()) {
      syncLine += " | ";
      syncLine += tr(STR_AUTOSYNC_OFF_NOTICE);
    }
    infoLines.push_back(std::move(syncLine));
  }

  // Time & date and the reading goal share a line, as they always have.
  std::string statusLine;
  if (info & CrossPointSettings::READER_MENU_INFO_CLOCK) {
    // Hidden while the clock has never been set (the timestamp is 0 then).
    const uint32_t nowTs = TimeUtils::getCurrentValidTimestamp();
    const std::string clockText = TimeUtils::formatTime(nowTs);
    if (!clockText.empty()) statusLine = clockText + " " + TimeUtils::formatShortDate(nowTs);
  }
  if ((info & CrossPointSettings::READER_MENU_INFO_GOAL) && SETTINGS.trackReadingStats) {
    // Past the goal it keeps showing actual/goal (e.g. "17m / 15m").
    if (!statusLine.empty()) statusLine += " | ";
    statusLine += ReadingStatsAnalytics::formatDurationHm(READING_STATS.getTodayReadingMs()) + " / " +
                  ReadingStatsAnalytics::formatDurationHm(SETTINGS.getDailyGoalMs());
  }
  if (!statusLine.empty()) infoLines.push_back(std::move(statusLine));
}

void EpubReaderMenuActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto pageWidth = renderer.getScreenWidth();
  // Keep the menu clear of wherever this board actually draws its hints: a side
  // gutter in landscape and a top one in inverted portrait on the front-button
  // boards, the bottom action bar in every orientation on the X4 Pro.
  const auto reserve = hintReserve();
  const int contentX = reserve.left;
  const int contentWidth = pageWidth - reserve.left - reserve.right;
  const int contentY = reserve.top;

  // Title
  const std::string truncTitle =
      renderer.truncatedText(UI_12_FONT_ID, title.c_str(), contentWidth - 40, EpdFontFamily::BOLD);
  // Manual centering so we can respect the content gutter.
  const int titleX =
      contentX + (contentWidth - renderer.getTextWidth(UI_12_FONT_ID, truncTitle.c_str(), EpdFontFamily::BOLD)) / 2;
  renderer.drawText(UI_12_FONT_ID, titleX, 15 + contentY, truncTitle.c_str(), true, EpdFontFamily::BOLD);

  // Chapter title, one line under the book title. Costs one row of the list in
  // landscape; the list pages, so nothing is lost.
  if (showsChapter()) {
    const std::string truncChapter = renderer.truncatedText(UI_10_FONT_ID, chapterTitle.c_str(), contentWidth - 40);
    const int chapterX = contentX + (contentWidth - renderer.getTextWidth(UI_10_FONT_ID, truncChapter.c_str())) / 2;
    renderer.drawText(UI_10_FONT_ID, chapterX, titleBlockHeight() + contentY, truncChapter.c_str(), true);
  }

  // Info lines (SETTINGS.readerMenuInfo), built in onEnter().
  const int lineStep = renderer.getLineHeight(UI_10_FONT_ID) + 2;
  int infoY = titleBlockHeight() + contentY + chapterLineHeight();
  for (const auto& line : infoLines) {
    const std::string trunc = renderer.truncatedText(UI_10_FONT_ID, line.c_str(), contentWidth - 20);
    const int lineX = contentX + (contentWidth - renderer.getTextWidth(UI_10_FONT_ID, trunc.c_str())) / 2;
    renderer.drawText(UI_10_FONT_ID, lineX, infoY, trunc.c_str(), true);
    infoY += lineStep;
  }

  // Menu Items (menuTopY() == below the info lines; shared with
  // the tap hit-testing so paint and touch can never disagree). The list pages
  // by visibleMenuRows(): the window containing the selection is drawn, and
  // Up/Down wrap (or a Full Touch vertical swipe) walks through the pages.
  const int startY = menuTopY();
  constexpr int lineHeight = MENU_ROW_H;
  // Rows are centred in the row band.
  constexpr int rowFont = UI_10_FONT_ID;
  const int rowTextOffset = (lineHeight - renderer.getLineHeight(rowFont)) / 2;
  const int rowsPerPage = visibleMenuRows();
  const size_t pageStart = static_cast<size_t>(selectedIndex / rowsPerPage * rowsPerPage);
  const size_t pageEnd = menuItems.size() < pageStart + rowsPerPage ? menuItems.size() : pageStart + rowsPerPage;

  // Page count, in the same strip at the bottom of the rows that every other
  // scrollable screen uses — the hidden rows are otherwise invisible on a menu
  // this long, and a counter that moves from screen to screen is one nobody
  // learns to look for.
  {
    const int totalPages = (static_cast<int>(menuItems.size()) + rowsPerPage - 1) / rowsPerPage;
    GUI.drawPageIndicator(renderer, menuRect(), selectedIndex / rowsPerPage + 1, totalPages);
  }

  for (size_t i = pageStart; i < pageEnd; ++i) {
    const int displayY = startY + static_cast<int>(i - pageStart) * lineHeight;
    const bool isSelected = (static_cast<int>(i) == selectedIndex);

    const int textY = displayY + rowTextOffset;

    if (isSelected) {
      // Highlight only the content area so we don't paint over hint gutters.
      renderer.fillRect(contentX, displayY, contentWidth - 1, lineHeight, true);
    }

    renderer.drawText(rowFont, contentX + 20, textY, I18N.get(menuItems[i].labelId), !isSelected);

    if (menuItems[i].action == MenuAction::ROTATE_SCREEN) {
      // Render current orientation value on the right edge of the content area.
      const char* value = I18N.get(orientationLabels[pendingOrientation]);
      const auto width = renderer.getTextWidth(rowFont, value);
      renderer.drawText(rowFont, contentX + contentWidth - 20 - width, textY, value, !isSelected);
    }

    if (menuItems[i].action == MenuAction::BUTTON_HINTS) {
      const char* value = I18N.get(buttonHintsLabels[pendingButtonHints]);
      const auto width = renderer.getTextWidth(rowFont, value);
      renderer.drawText(rowFont, contentX + contentWidth - 20 - width, textY, value, !isSelected);
    }

    if (menuItems[i].action == MenuAction::DARK_MODE) {
      const char* value = SETTINGS.darkMode ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
      const auto width = renderer.getTextWidth(rowFont, value);
      renderer.drawText(rowFont, contentX + contentWidth - 20 - width, textY, value, !isSelected);
    }

    if (menuItems[i].action == MenuAction::BOOK_SETTINGS && BookSettings::hasOverrides()) {
      // Says at a glance that this book is not following the global settings.
      const char* value = tr(STR_CUSTOM);
      const auto width = renderer.getTextWidth(rowFont, value);
      renderer.drawText(rowFont, contentX + contentWidth - 20 - width, textY, value, !isSelected);
    }

    if (menuItems[i].action == MenuAction::TOGGLE_BLUETOOTH) {
      // Show WHICH remote is active rather than a bare "On".
      std::string value;
      if (BluetoothHIDManager::getInstance().isEnabled()) {
        value = SETTINGS.bleBondedDeviceName[0] ? renderer.truncatedText(rowFont, SETTINGS.bleBondedDeviceName, 160)
                                                : tr(STR_STATE_ON);
      } else {
        value = tr(STR_STATE_OFF);
      }
      const auto width = renderer.getTextWidth(rowFont, value.c_str());
      renderer.drawText(rowFont, contentX + contentWidth - 20 - width, textY, value.c_str(), !isSelected);
    }

    if (menuItems[i].action == MenuAction::AUTO_PAGE_TURN) {
      char valueBuf[24];
      if (selectedPageTurnOption == 1 && SETTINGS.readingSpeedSecondsPerPage > 0) {
        snprintf(valueBuf, sizeof(valueBuf), "Auto (~%us)", static_cast<unsigned>(SETTINGS.readingSpeedSecondsPerPage));
      } else {
        snprintf(valueBuf, sizeof(valueBuf), "%s", pageTurnLabels[selectedPageTurnOption]);
      }
      const auto width = renderer.getTextWidth(rowFont, valueBuf);
      renderer.drawText(rowFont, contentX + contentWidth - 20 - width, textY, valueBuf, !isSelected);
    }

    if (menuItems[i].action == MenuAction::AUTOSYNC) {
      const char* value = I18N.get(autosyncLabels[pendingAutosyncMode]);
      const auto width = renderer.getTextWidth(rowFont, value);
      renderer.drawText(rowFont, contentX + contentWidth - 20 - width, textY, value, !isSelected);
    }

    if (menuItems[i].action == MenuAction::FRONTLIGHT_BRIGHTNESS ||
        menuItems[i].action == MenuAction::FRONTLIGHT_WARMTH) {
      const uint8_t pct = (menuItems[i].action == MenuAction::FRONTLIGHT_BRIGHTNESS) ? pendingFrontlightBrightness
                                                                                     : pendingFrontlightWarmth;
      char valueBuf[16];  // fits "100%" and translated "Off" (UTF-8)
      if (menuItems[i].action == MenuAction::FRONTLIGHT_BRIGHTNESS && pct == 0) {
        snprintf(valueBuf, sizeof(valueBuf), "%s", tr(STR_STATE_OFF));
      } else {
        snprintf(valueBuf, sizeof(valueBuf), "%u%%", pct);
      }
      const auto width = renderer.getTextWidth(rowFont, valueBuf);
      renderer.drawText(rowFont, contentX + contentWidth - 20 - width, textY, valueBuf, !isSelected);
    }
  }

  // Footer / Hints
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
