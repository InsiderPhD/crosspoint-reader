#pragma once

#include <I18n.h>

#include <memory>
#include <vector>

#include "ClippingStore.h"
#include "VocabStore.h"
#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

struct Rect;
class DictionaryLookup;

// Clippings is a hub, like Settings: the root screen lists two sections, and
// opening one shows its list. Back from a section returns to the root; Back
// from the root goes Home.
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
// VocabStore::MAX_FILE_BYTES, loaded when the section is first opened.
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
  // Rows are tapped directly on both levels.
  bool handlesDirectTouch() const override { return true; }

 private:
  // Root rows, in display order; the value is also the open section's id.
  enum Section : int { SECTION_BOOKS = 0, SECTION_VOCAB = 1, SECTION_COUNT };
  static constexpr int ROOT = -1;

  std::vector<ClippedBookEntry> books;
  VocabStore::VocabList vocab;
  bool vocabLoaded = false;
  // Created on the first lookup from the Vocabulary section and kept for the
  // visit, so a second word costs a lookup rather than another open.
  std::unique_ptr<DictionaryLookup> lookup;

  ButtonNavigator buttonNavigator;
  int openSection = ROOT;     // ROOT = the section list is showing
  int rootSelectedIndex = 0;  // row focus on the section list
  int selectedIndex = 0;      // row focus inside the open section
  // Swallow the Back release that closed a sub-screen, so it does not also
  // close this screen.
  bool waitForBackRelease = false;
  // Hold-Confirm delete latch (Vocabulary section): set when the hold fired, so the
  // release does not also open the next word.
  bool deleteHoldTriggered = false;
  // "Looking up..." over the list before a lookup blocks on the SD card.
  bool busy = false;
  StrId busyMessage = StrId::STR_DICT_LOOKING_UP;
  bool messageVisible = false;
  StrId message = StrId::STR_DICT_NOT_FOUND;
  unsigned long messageTime = 0;

  int itemCount() const;
  void openSectionAt(int section);
  void closeSection();
  void loopRoot();
  void loadBooks();
  void loadVocab();
  void activateSelected();
  void openSelectedBook();
  void openSelectedWord();
  bool deleteSelectedWord();
  void showMessage(StrId which);
  // Newest first: row i of the list is entry size-1-i of the file.
  size_t vocabIndexForRow(int row) const { return vocab.size() - 1 - static_cast<size_t>(row); }
  // Shared by both levels: the root list and a section's list fill the same body.
  Rect listRect() const;
};
