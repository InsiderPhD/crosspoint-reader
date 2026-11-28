#pragma once
#include <functional>
#include <vector>

#include "../Activity.h"
#include "../util/FileRenameFlow.h"
#include "./FileBrowserActivity.h"
#include "HomeClockCadence.h"
#include "RecentBooksStore.h"
#include "components/BookContextMenu.h"
#include "util/ButtonNavigator.h"

struct Rect;

class HomeActivity final : public Activity {
  ButtonNavigator buttonNavigator;
  int selectorIndex = 0;
  bool recentsLoading = false;
  bool recentsLoaded = false;
  bool firstRenderDone = false;
  bool coverRendered = false;      // Track if cover has been rendered once
  bool coverBufferStored = false;  // Track if cover buffer is stored
  // Live-clock themes (ThemeMetrics::homeLiveClock): the local minute of day
  // the last render showed, and when loop() last looked. -1 = clock unknown.
  int16_t shownClockMinute = -1;
  unsigned long lastClockCheckMs = 0;
  // When the user last pressed or touched anything on this screen (HomeClockCadence): after ten
  // idle minutes the clock repaints every ten minutes instead of every one.
  unsigned long lastInputMs = 0;
  // Set by the clock tick's requestUpdate(), cleared by every other one: the next render pass
  // then knows it moves only the clock and keeps that paint out of the FAST scrub streak.
  HomeClockCadence::ClockOnlyFrame clockOnlyFrame;
  BookContextMenu contextMenu;
  FileRenameFlow renameFlow;
  // Set by Book Info (a child of this screen) when it renames the book, so the
  // recents are reloaded on the way back.
  bool renamedInBookInfo = false;
  uint8_t* coverBuffer = nullptr;  // HomeActivity's own buffer for cover image
  size_t coverBufferSize = 0;      // Bytes allocated to coverBuffer
  // Logical rect last passed to drawRecentBookCover. The cover snapshot only
  // needs to cover this region, not the entire framebuffer, so we cache the
  // tile instead of all 48 KB. Set in render() before the call.
  int coverRectX = 0;
  int coverRectY = 0;
  int coverRectW = 0;
  int coverRectH = 0;
  std::vector<RecentBook> recentBooks;
  // Slot the selector starts on after a (re)load: the newest book that is a
  // real recent, so pinned books and library fillers never steal the hero
  // card from the current read. 0 when there is no such book.
  int homeSelectorIndex = 0;

  // Apply a chosen book-options action to `path`. Used by both this activity
  // and (via BookContextMenu's action enum) any future caller.
  void dispatchBookAction(BookContextMenu::Action action, const std::string& path, const std::string& title);
  void onSelectBook(const std::string& path);
  void onLibraryOpen();
  void onFileBrowserOpen();
  void onSettingsOpen();
  void onFileTransferOpen();
  void onStatsOpen();

  int getMenuItemCount() const;
  // Number of cover-area slots on the home screen (one per recent book); the
  // button-menu tiles follow them in selectorIndex space.
  int getCoverSlotsUsed() const;
  // Layout shared by render() and the Full Touch tap hit-testing in loop().
  Rect coverStripRect() const;
  Rect menuRect() const;
  // selectorIndex-space tile under a logical-frame point (cover slots first,
  // then the button-menu tiles), or -1 for a miss.
  int tileIndexAt(int lx, int ly) const;
  // The Confirm short-press action for the selected tile; also fired by a tap
  // on the already-selected tile.
  void activateSelectedTile();
#if FREEINK_CAP_TOUCH
  // Steps the selector through the cover slots by delta, wrapping. Entering
  // from the icon row lands on the first cover going forward, the last going
  // back. Returns false when there is nothing to rotate.
  bool rotateCoverSelection(int delta);
#endif
  bool storeCoverBuffer();    // Store frame buffer for cover image
  bool restoreCoverBuffer();  // Restore frame buffer from stored cover
  void freeCoverBuffer();     // Free the stored cover buffer
  void loadRecentBooks(int maxBooks);
  // Puts the store's pinned books (ThemeMetrics::homePinnedBooks) into the
  // first slots, in pin order; metadata from the recents entry or the cache.
  void loadPinnedBooks(int maxBooks);
  // Tops recentBooks up to maxBooks with library books when the theme asks for
  // it (ThemeMetrics::homeBackfillFromLibrary). Fillers carry progress -1.
  void backfillFromLibrary(int maxBooks);
  void loadRecentCovers(int coverHeight);
  bool anyRecentThumbNeedsGenerating(int coverHeight) const;

 public:
  explicit HomeActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Home", renderer, mappedInput) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Every request but the clock tick's marks the next frame as more than a clock move.
  void requestUpdate(bool immediate = false) override {
    clockOnlyFrame.other();
    Activity::requestUpdate(immediate);
  }
  // While the book context menu is open, taps belong to it (inside-row
  // hit-testing + injected Confirm); the tiles resume tap ownership on close.
  bool handlesDirectTouch() const override { return !contextMenu.isOpen(); }
};
