#pragma once

#include <GfxRenderer.h>

#include <memory>
#include <vector>

#include "../Activity.h"
#include "util/ButtonNavigator.h"
#include "util/LibraryReadingStats.h"

struct ReadingBookStats;
struct Rect;

// Reading stats is a hub, like SettingsActivity: the root screen lists the
// sections (Overview, Profile, Books, ...) and opening one shows that section
// full screen. Back from a section returns to the list; Back from the list
// closes Stats.
class ReadingStatsActivity final : public Activity {
  ButtonNavigator buttonNavigator;
  static constexpr int ROOT = -1;
  int currentPage = ROOT;     // ROOT = the section list is showing
  int rootSelectedIndex = 0;  // row focus on the section list
  // Inside a section: 0 = nothing focused (the page scrolls, or Monthly steps
  // months), 1+ = highlighted content item. The row-list sections (Books,
  // Sessions) open with their first row focused.
  int selectedItemIndex = 0;
  // Sections whose content can exceed a screenful (Overview: stat rows + Reading
  // Profile + annual chart; Weekly: large goal boxes + rows + chart) scroll
  // vertically. Up/Down/Left/Right step the offset; maxScroll is recomputed by
  // the current page's render and is 0 on non-scrolling tabs.
  int scrollOffset = 0;
  int maxScroll = 0;
  // Stats always render portrait for a consistent layout; if the caller's
  // orientation differs we force Portrait on enter and restore it on exit.
  GfxRenderer::Orientation entryOrientation = GfxRenderer::Orientation::Portrait;
  bool restoreOrientationOnExit = false;
  bool fullRefreshNext = false;
  // Month section: the calendar on screen and the day under the cursor.
  int viewedYear = 0;
  unsigned viewedMonth = 1;
  uint32_t selectedDayOrdinal = 0;
  // Year section: the year on screen and the month bar under the cursor.
  int yearViewed = 0;
  unsigned yearSelectedMonth = 1;
  // Month was opened from a Year bar: Back returns to Year, not the list.
  bool monthOpenedFromYear = false;
  // Library tab (finished this month/year, top authors and tags). Computed the
  // first time the tab is drawn - it reads the Library index from the card -
  // and freed in onExit(), so nothing of it outlives the screen (~520 bytes
  // while it is open).
  std::unique_ptr<LibraryReadingStats::Summary> librarySummary;
  bool waitForConfirmRelease = false;
  bool waitForBackRelease = false;
  // Number of selectable rows on the current page.
  // For Overview/Weekly/Monthly this is 0; for Books/Sessions it's the
  // (capped) visible row count.
  int currentPageItemCount() const;
  void openSelectedBook();
  void openHardcoverPush();
  Rect hardcoverButtonRect() const;
  void confirmRemoveSelectedBook();
  void openSelectedSessionEditor();
  void openPage(int page);
  void closePage();
  // Month: the day cursor. setSelectedDay also flips the calendar when the
  // day falls in another month.
  void changeViewedMonth(int delta);
  void setSelectedDay(uint32_t dayOrdinal);
  void moveSelectedDay(int deltaDays);
  void resetSelectedDay();
  void openSelectedDay();
  void loopMonth();
  // Year: the month cursor, and drilling into a month.
  void moveYearMonth(int delta);
  void changeViewedYear(int delta);
  void openYearMonth();
  void loopYear();
  // Shared by render() and the Full Touch hit-tests.
  Rect periodStepperRect() const;  // the "< month >" / "< year >" row
  Rect monthGridRect() const;
  Rect yearChartRect() const;
  void guardBackReturn();
  // Section-list and (Books/Sessions) list geometry, shared by
  // render() and the Full Touch tap hit-testing so the two can never disagree
  // (mirrors SettingsActivity).
  int pageContentTop() const;
  Rect rootListRect() const;
  Rect listRect() const;
  void renderRoot();

 public:
  explicit ReadingStatsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ReadingStats", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handlesDirectTouch() const override { return true; }
};
