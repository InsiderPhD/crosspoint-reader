#pragma once

#include <I18n.h>

#include <memory>
#include <vector>

#include "ClippingStore.h"
#include "VocabStore.h"
#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

struct Rect;
struct TabInfo;
class DictionaryLookup;

// Clippings, in two tabs (Left/Right or a tap on the ribbon switch them):
//
// Books: every book with saved clippings, Kindle style: one row per book
// (title - author, clipping count). Confirm opens that book's clippings
// (EpubReaderClippingListActivity, standalone), where each clipping opens its
// full text and can jump into the book. Only the book list is held here
// (ClippedBookEntry, read from each clipping file's header); clippings
// themselves are loaded one book at a time by the per-book list.
//
// Vocabulary: the words saved from the dictionary (VocabStore), newest first,
// with the book each came from. Confirm looks the word up again and opens its
// definition; holding Confirm deletes it. The list is one buffer of at most
// VocabStore::MAX_FILE_BYTES, loaded when the tab is first shown.
//
// Reached from Home (Licorice's clipping card).
class ClippingsActivity final : public Activity {
 public:
  ClippingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);
  ~ClippingsActivity() override;

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // The tab ribbon is always hit-testable.
  bool handlesDirectTouch() const override { return true; }

 private:
  enum Tab : uint8_t { TAB_BOOKS = 0, TAB_VOCAB = 1, TAB_COUNT };

  std::vector<ClippedBookEntry> books;
  VocabStore::VocabList vocab;
  bool vocabLoaded = false;
  // Created on the first lookup from the Vocabulary tab and kept for the
  // visit, so a second word costs a lookup rather than another open.
  std::unique_ptr<DictionaryLookup> lookup;

  ButtonNavigator buttonNavigator;
  Tab tab = TAB_BOOKS;
  int selectedIndex = 0;
  // Swallow the Back release that closed a sub-screen, so it does not also
  // close this screen.
  bool waitForBackRelease = false;
  // Hold-Confirm delete latch (Vocabulary tab): set when the hold fired, so the
  // release does not also open the next word.
  bool deleteHoldTriggered = false;
  // "Looking up..." over the list before a lookup blocks on the SD card.
  bool busy = false;
  StrId busyMessage = StrId::STR_DICT_LOOKING_UP;
  bool messageVisible = false;
  StrId message = StrId::STR_DICT_NOT_FOUND;
  unsigned long messageTime = 0;

  int itemCount() const;
  void switchTab(Tab next);
  void loadBooks();
  void loadVocab();
  void activateSelected();
  void openSelectedBook();
  void openSelectedWord();
  bool deleteSelectedWord();
  void showMessage(StrId which);
  // Newest first: row i of the tab is entry size-1-i of the file.
  size_t vocabIndexForRow(int row) const { return vocab.size() - 1 - static_cast<size_t>(row); }
  void buildTabs(std::vector<TabInfo>& tabs) const;
  Rect tabBarRect() const;
  Rect listRect() const;
};
