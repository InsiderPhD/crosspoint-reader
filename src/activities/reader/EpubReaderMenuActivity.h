#pragma once
#include <Epub.h>
#include <I18n.h>

#include <string>
#include <vector>

#include "../Activity.h"
#include "CrossPointSettings.h"
#include "components/UITheme.h"
#include "util/ButtonNavigator.h"
#include "util/ProgressAutoSync.h"

class EpubReaderMenuActivity final : public Activity {
 public:
  // Menu actions available from the reader menu.
  enum class MenuAction {
    SELECT_CHAPTER,
    FOOTNOTES,
    GO_TO_PERCENT,
    AUTO_PAGE_TURN,
    ROTATE_SCREEN,
    BUTTON_HINTS,
    DARK_MODE,
    FRONTLIGHT_BRIGHTNESS,
    FRONTLIGHT_WARMTH,
    FONT_LAYOUT,
    READER_CONTROLS,
    CUSTOMISE_MENU,
    BOOKMARKS,
    ADD_BOOKMARK,
    SAVE_CLIPPING,
    LOOK_UP,
    VIEW_CLIPPINGS,
    SCREENSHOT,
    TOGGLE_BLUETOOTH,
    DISPLAY_QR,
    GO_HOME,
    AUTOSYNC,
    SYNC,
    NEARBY_POSITION_SYNC,
    DELETE_CACHE,
    BOOK_SETTINGS,
    GO_TO_PAGE,
    STATUS_BAR
  };

  // syncProvider is the backend that would actually handle a Push/Pull for THIS
  // book, resolved by the caller via ProgressAutoSync::providerFor(). It decides
  // whether the sync rows appear at all and what they're labelled — see
  // buildMenuItems().
  explicit EpubReaderMenuActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& title,
                                  const int currentPage, const int totalPages, const int bookProgressPercent,
                                  const uint8_t currentOrientation, const bool hasFootnotes,
                                  const ProgressAutoSync::Provider syncProvider = ProgressAutoSync::Provider::None,
                                  const uint32_t timeLeftChapterSeconds = 0, const uint32_t timeLeftBookSeconds = 0,
                                  const bool hasPageList = false);

  // Set before the menu is started; a setter rather than one more defaulted
  // constructor argument.
  void setChapterTitle(std::string chapter) { chapterTitle = std::move(chapter); }
  // This book's last successful sync (epoch seconds, 0 = never), for the
  // "Last sync" info line. Only shown when the book has a sync backend.
  void setLastSync(uint32_t epoch) { lastSyncEpoch = epoch; }
  // For a book with no sync backend: why, for the sync line (e.g. "Not linked
  // to BookFusion"). Unset: "Sync not set up".
  void setSyncUnavailable(StrId reason) { syncUnavailable = reason; }

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool isReaderActivity() const override { return true; }
  bool handlesDirectTouch() const override { return true; }

 private:
  struct MenuItem {
    MenuAction action;
    StrId labelId;
  };

  static std::vector<MenuItem> buildMenuItems(bool hasFootnotes, ProgressAutoSync::Provider syncProvider,
                                              bool hasPageList);

  // Edges the button hints occupy in the current orientation, so render(),
  // menuTopY() and visibleMenuRows() all lay out against the same numbers.
  UITheme::HintReserve hintReserve() const {
    return UITheme::getHintReserve(renderer, HINT_SIDE_GUTTER, HINT_INVERTED_TOP_GUTTER);
  }
  static constexpr int HINT_SIDE_GUTTER = 30;
  static constexpr int HINT_INVERTED_TOP_GUTTER = 50;

  // Menu row pitch; row i spans [menuTopY() + i*MENU_ROW_H, + MENU_ROW_H).
  // Shared by render() and the Full Touch tap hit-testing in loop().
  static constexpr int MENU_ROW_H = uiFontScaled(34);  // was 30: a larger tap target
  int menuTopY() const;
  int titleBlockHeight() const;
  // Height of the chapter-title line under the book title (0 without one);
  // pushes the summary, status line and rows down by that much.
  int chapterLineHeight() const;
  // The chapter-title line is on (Info: Chapter) and the reader gave a title.
  bool showsChapter() const {
    return !chapterTitle.empty() && (SETTINGS.readerMenuInfo & CrossPointSettings::READER_MENU_INFO_CHAPTER);
  }
  // The info lines under the title (SETTINGS.readerMenuInfo), built once in
  // onEnter() so render() and menuTopY() lay out the same number of lines.
  void buildInfoLines();
  std::string lastSyncLine() const;
  std::vector<std::string> infoLines;
  // Rows that fit between menuTopY() and the bottom of the usable area. The
  // list pages by this window (render, tap hit-testing, and swipe paging all
  // derive from it, so they can never disagree).
  int visibleMenuRows() const;
  // Rect the menu rows are laid out in; its bottom strip holds the page count.
  Rect menuRect() const;
  // The Confirm action for the selected row (in-place cycling rows cycle;
  // everything else closes the menu with a MenuResult). Also fired by a Full
  // Touch tap on the selected row.
  void activateSelectedItem();

  // Fixed menu layout
  const std::vector<MenuItem> menuItems;

  int selectedIndex = 0;

  ButtonNavigator buttonNavigator;
  std::string title = "Reader Menu";
  // Current chapter's TOC title, drawn under the book title. Empty: no line.
  std::string chapterTitle;
  uint8_t pendingOrientation = 0;
  uint8_t selectedPageTurnOption = 0;
  uint8_t pendingButtonHints = 0;
  uint8_t pendingAutosyncMode = 0;
  // Frontlight rows cycle these and drive the hardware live so the user sees
  // the level change; the reader persists them on menu exit.
  uint8_t pendingFrontlightBrightness = 0;
  uint8_t pendingFrontlightWarmth = 50;
  const std::vector<StrId> orientationLabels = {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW, StrId::STR_INVERTED,
                                                StrId::STR_LANDSCAPE_CCW};
  const std::vector<StrId> buttonHintsLabels = {StrId::STR_NONE_OPT, StrId::STR_SHORT_PRESS, StrId::STR_LONG_PRESS,
                                                StrId::STR_HINTS_FRONT_SHORT, StrId::STR_HINTS_FRONT_LONG};
  // Mirrors the Settings > Reader "Progress Autosync" enum order (STR_NONE_OPT is
  // the Off entry). Kept in sync with CrossPointSettings::AUTOSYNC.
  const std::vector<StrId> autosyncLabels = {StrId::STR_NONE_OPT, StrId::STR_AUTOSYNC_CHAPTER, StrId::STR_AUTOSYNC_5PCT,
                                             StrId::STR_AUTOSYNC_10PCT, StrId::STR_AUTOSYNC_ON_EXIT};
  const std::vector<const char*> pageTurnLabels = {
      I18N.get(StrId::STR_STATE_OFF), "Auto", "60s", "50s", "40s", "35s", "30s", "25s", "20s"};
  int currentPage = 0;
  int totalPages = 0;
  int bookProgressPercent = 0;
  uint32_t timeLeftChapterSeconds = 0;
  uint32_t timeLeftBookSeconds = 0;
  ProgressAutoSync::Provider syncProvider = ProgressAutoSync::Provider::None;
  uint32_t lastSyncEpoch = 0;
  StrId syncUnavailable = StrId::STR_SYNC_NOT_SET_UP_LINE;
};
