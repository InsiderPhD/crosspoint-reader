#pragma once

#include <cstddef>
#include <functional>
#include <memory>

#include "CrossPointSettings.h"
#include "components/themes/BaseTheme.h"

class UITheme {
  // Static instance
  static UITheme instance;

 public:
  UITheme();
  static UITheme& getInstance() { return instance; }

  const ThemeMetrics& getMetrics() const { return *currentMetrics; }
  const BaseTheme& getTheme() const { return *currentTheme; }
  void reload();
  void setTheme(CrossPointSettings::UI_THEME type);
  static int getNumberOfItemsPerPage(const GfxRenderer& renderer, bool hasHeader, bool hasTabBar, bool hasButtonHints,
                                     bool hasSubtitle, int extraReservedHeight = 0);
  static std::string getCoverThumbPath(std::string coverBmpPath, int coverHeight);

  // Every distinct homeCoverHeight across the themes, i.e. every thumbnail a
  // theme switch can later ask for. A cover source that cannot be re-read
  // later (the BookFusion API) must prime all of them while it has the image:
  // Epub::generateThumbBmp has nothing to regenerate from for those books, so
  // it writes its zero-byte "already tried" sentinel and the cover stays blank.
  static constexpr size_t COVER_THUMB_HEIGHT_COUNT = 3;
  static const int* getCoverThumbHeights();
  static UIIcon getFileIcon(const std::string& filename);
  // Height the body layout gives up for the BOTTOM status bar (text lane when
  // any element is placed there, its fill bar, and the user's extra gap).
  static int getStatusBarHeight();
  // Same for the top bar. 0 when nothing is placed on it and its fill bar is
  // hidden, which is the default, so existing layouts and section caches are
  // untouched until a user puts something up there.
  static int getTopStatusBarHeight();
  static int getStatusBarHeight(StatusBarSide side);
  // Reader status bar text size (SETTINGS.statusBarTextSize): the font both
  // bars draw with, how much taller than the classic Small lane that font is,
  // and the resulting text-lane height. Small returns the theme's own lane, so
  // the default layout is unchanged.
  static int getStatusBarFontId();
  static int getStatusBarTextExtraHeight();
  static int getStatusBarTextLaneHeight();
  // Height of the fill bar strip alone (0 when hidden), per bar.
  static int getProgressBarHeight();
  static int getProgressBarHeight(StatusBarSide side);
  // Whether any text/icon element is placed on the given bar. Shared by the
  // height maths and the themes' draw routine so the two never disagree.
  static bool statusBarHasElements(StatusBarSide side);

  // File browser context menu (book rows get the full list, other files only
  // the file actions).
  static constexpr int BOOK_OPTIONS_COUNT = 10;
  static constexpr int BOOK_OPT_MARK_READ = 0;
  static constexpr int BOOK_OPT_RESET_PROGRESS = 1;
  static constexpr int BOOK_OPT_SHELVE = 2;
  static constexpr int BOOK_OPT_DELETE = 3;
  static constexpr int BOOK_OPT_REINDEX = 4;
  static constexpr int BOOK_OPT_BOOK_INFO = 5;
  static constexpr int BOOK_OPT_DELETE_CLIPPINGS = 6;
  static constexpr int BOOK_OPT_PIN = 7;  // Pin / Unpin from Shelf; only on a theme with homePinnedBooks
  static constexpr int BOOK_OPT_RENAME = 8;
  static constexpr int BOOK_OPT_SYNC = 9;  // Sync Book; only for an EPUB with a sync account

  // Fills ids[] with the BOOK_OPT_* values currently visible (honoring Dev Mode —
  // Delete Book Cache is hidden when Dev Mode is off; Delete Clippings appears only when
  // the book has a clippings file) and returns the count. Used by both
  // drawBookOptionsPopup (labels) and the host activities (index -> option id).
  // fileOnly: the row is not a book (text file, image), so only the actions that
  // make sense for any file are listed — Rename and Delete.
  // includeSync: list Sync Book (SyncBookLauncher::canSync).
  static int getVisibleBookOptions(int* ids, int maxIds, bool includeDeleteClippings, bool fileOnly = false,
                                   bool includeSync = false);

  // Layout of the popup just drawn, for Full Touch tap hit-testing: option
  // row i spans y in [optionsTopY + i*optionRowH, optionsTopY + (i+1)*optionRowH).
  struct BookOptionsPopupLayout {
    Rect popup;
    int optionsTopY;
    int optionRowH;
  };
  static BookOptionsPopupLayout drawBookOptionsPopup(GfxRenderer& renderer, const char* title, const char* author,
                                                     const char* folderPath, int progressPercent,
                                                     int selectedOptionIndex, bool includeDeleteClippings,
                                                     bool pinned = false, bool fileOnly = false,
                                                     bool includeSync = false);

  // dark: draw the popup in dark-mode colours (black card, white text) on top of
  // whatever the framebuffer holds, so the caller must NOT invertScreen()
  // afterwards. Inverting the whole buffer after drawing flips the page under
  // the popup too, which is wrong whenever that page was already inverted.
  static void drawSyncProgressPopup(GfxRenderer& renderer, const char* title, const char* statusMessage,
                                    bool dark = false);

  // Where the button hints sit, expressed as a per-edge reserve in the CURRENT
  // logical frame. Screens subtract these before laying out, so content never
  // runs under the hints -- and, just as important, never reserves an edge the
  // hints are not on, which shows up as an empty margin down one side.
  //
  // Front-button boards (X3/X4): BaseTheme::drawButtonHints() forces portrait
  // and paints along the panel's physical bottom so each label lands under its
  // physical button. In a landscape logical frame that strip is a vertical
  // band -- the left edge in Landscape CW, the right edge in CCW -- and in
  // inverted portrait it is the top (see rotateCoordinates() in
  // GfxRenderer.cpp).
  //
  // X4 Pro: there are no front buttons to label. ActionBar::draw() paints tap
  // targets in the logical frame, along the bottom in EVERY orientation, so the
  // only reserve is the bar's height (already 0 in gesture mode).
  //
  // sideGutter / invertedTopGutter stay per-screen: the existing screens use
  // different widths (30, 40, sideButtonHintsWidth) and this must not silently
  // relayout them.
  struct HintReserve {
    int left;
    int right;
    int top;
    int bottom;
  };
  static HintReserve getHintReserve(const GfxRenderer& renderer, int sideGutter, int invertedTopGutter);

 private:
  const ThemeMetrics* currentMetrics;
  std::unique_ptr<BaseTheme> currentTheme;
};

// Helper macro to access current theme
#define GUI UITheme::getInstance().getTheme()
