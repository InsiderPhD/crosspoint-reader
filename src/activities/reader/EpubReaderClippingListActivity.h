#pragma once

#include <string>
#include <vector>

#include "ClippingStore.h"
#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

struct Rect;

// Lists the current book's saved clippings. Up/Down scroll, Confirm opens a paged detail view
// (Confirm again jumps to the clipping's location, Left on its first page asks to delete it),
// Back exits, and holding Confirm deletes the selected clipping from the list. Returns a
// ClippingJumpResult when the user jumps.
class EpubReaderClippingListActivity final : public Activity {
 public:
  // Holds a reference into the ClippingStore singleton rather than a copy: 64 clippings of up
  // to 512B text each is ~40KB of avoidable heap. The store stays loaded for the whole book
  // (the reader is this activity's parent), so the reference outlives the activity; deletions
  // through removeClippingAt() are visible immediately via the same vector.
  EpubReaderClippingListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                 const std::vector<Clipping>& clippings)
      : Activity("EpubClippingList", renderer, mappedInput), clippings(clippings) {}

  // Standalone (outside the reader: Stats > Clippings, Book Info). Loads this book's clippings
  // into the store on enter and unloads them on exit; Open launches the reader at the clipping
  // instead of returning a result. The store is otherwise unused outside the reader, so
  // borrowing the singleton costs no extra copy.
  EpubReaderClippingListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                                 std::string bookTitle, std::string bookAuthor)
      : Activity("EpubClippingList", renderer, mappedInput),
        clippings(CLIPPINGS.getClippings()),
        bookPath(std::move(bookPath)),
        bookTitle(std::move(bookTitle)),
        bookAuthor(std::move(bookAuthor)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Only the list has hit-testable rows: the paged detail view and the empty
  // state keep the injected-Confirm tap behaviour.
  bool handlesDirectTouch() const override { return !detailMode && !clippings.empty(); }

 private:
  const std::vector<Clipping>& clippings;
  // Non-empty only in standalone mode.
  std::string bookPath;
  std::string bookTitle;
  std::string bookAuthor;
  std::string detailText;
  std::vector<std::string> detailLines;
  ButtonNavigator buttonNavigator;
  int selectedIndex = 0;
  int detailPage = 0;
  int detailLayoutWidth = 0;
  int detailLinesPerPage = 0;
  bool deleteHoldTriggered = false;
  bool detailMode = false;
  // Swallow a Confirm still held from the screen that opened us (e.g. Book Info's hold-to-open),
  // so it can't count toward hold-to-delete.
  bool waitForConfirmRelease = false;

  bool isStandalone() const { return !bookPath.empty(); }

  int getPageItems() const;
  // Band the rows are laid out in; its bottom strip holds the page count.
  Rect listAreaRect() const;
  // Top edge of the first list row band; row i spans
  // [listTopY() + i*ROW_HEIGHT, + ROW_HEIGHT). Shared by render() and the Full
  // Touch tap hit-testing in loop().
  int listTopY() const;
  int getDetailTextWidth() const;
  int getDetailLinesPerPage() const;
  int getDetailPageCount() const;
  // The hold-Confirm delete, also fired by a Full Touch long tap on a row.
  // Returns true when a clipping was actually removed.
  bool deleteSelectedClipping();
  // Detail view: Left is Delete on the first page (the Previous hint is free
  // there, including on single-page clippings). On the X4 Pro the hint bar
  // draws all four slots so the same label is a tap target.
  bool canDeleteFromDetail() const { return detailMode && detailPage == 0; }
  // Asks before deleting from the detail view; the list keeps its hold-Confirm.
  void confirmDeleteSelectedClipping();
  void closeDetail();
  void jumpToSelectedClipping();
  void openSelectedDetail();
  void rebuildDetailLayoutIfNeeded();
  void renderDetail();
};
