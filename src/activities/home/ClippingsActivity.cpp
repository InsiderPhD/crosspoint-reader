#include "ClippingsActivity.h"

#include <BluetoothHIDManager.h>
#include <DevicePolicy.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <memory>
#include <string>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/RenderLock.h"
#include "activities/reader/DictionaryDefinitionActivity.h"
#include "activities/reader/EpubReaderClippingListActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/DictionaryLookup.h"
#include "util/TouchListNav.h"

namespace {
// Same hold as the per-book clipping list's hold-Confirm delete.
constexpr unsigned long VOCAB_DELETE_HOLD_MS = 1000;
// How long a "Not found" / "No dictionary set" popup stays over the list.
constexpr unsigned long MESSAGE_DURATION_MS = 1500;
}  // namespace

ClippingsActivity::ClippingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : Activity("Clippings", renderer, mappedInput) {}

// Out of line: DictionaryLookup is only forward-declared in the header.
ClippingsActivity::~ClippingsActivity() = default;

void ClippingsActivity::onEnter() {
  Activity::onEnter();
  // Entered from a Home press: its Back may still be held / about to release.
  waitForBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
  openSection = ROOT;
  rootSelectedIndex = 0;
  selectedIndex = 0;
  loadBooks();
  requestUpdate();
}

void ClippingsActivity::onExit() {
  books.clear();
  books.shrink_to_fit();
  // Release the list buffer and the dictionary session (its open files and
  // chunk table) before Home is rebuilt.
  std::string().swap(vocab.text);
  std::vector<uint32_t>().swap(vocab.starts);
  vocabLoaded = false;
  lookup.reset();
  Activity::onExit();
}

int ClippingsActivity::itemCount() const {
  switch (openSection) {
    case SECTION_BOOKS:
      return static_cast<int>(books.size());
    case SECTION_VOCAB:
      return static_cast<int>(vocab.size());
    default:
      return SECTION_COUNT;  // the root lists the sections
  }
}

void ClippingsActivity::loadBooks() {
  books.clear();
  books.reserve(16);  // typical library; getAllClippedBooks push_backs one per clipped book
  ClippingStore::getAllClippedBooks(books);
  std::sort(books.begin(), books.end(),
            [](const ClippedBookEntry& a, const ClippedBookEntry& b) { return a.bookTitle < b.bookTitle; });
  if (openSection == SECTION_BOOKS && selectedIndex >= static_cast<int>(books.size())) {
    selectedIndex = std::max(0, static_cast<int>(books.size()) - 1);
  }
}

void ClippingsActivity::loadVocab() {
  if (!VocabStore::load(vocab)) {
    LOG_ERR("CLIP", "Failed to load the vocabulary list");
  }
  vocabLoaded = true;
}

void ClippingsActivity::openSectionAt(const int section) {
  if (section < 0 || section >= SECTION_COUNT) return;
  openSection = section;
  selectedIndex = 0;
  deleteHoldTriggered = false;
  // Loaded lazily: a reader who never opens the section never pays for the buffer.
  if (openSection == SECTION_VOCAB && !vocabLoaded) loadVocab();
  requestUpdate();
}

void ClippingsActivity::closeSection() {
  rootSelectedIndex = openSection;
  openSection = ROOT;
  selectedIndex = 0;
  deleteHoldTriggered = false;
  requestUpdate();
}

void ClippingsActivity::activateSelected() {
  if (openSection == SECTION_BOOKS) {
    openSelectedBook();
  } else {
    openSelectedWord();
  }
}

void ClippingsActivity::openSelectedBook() {
  if (selectedIndex < 0 || selectedIndex >= static_cast<int>(books.size())) return;
  const ClippedBookEntry& book = books[static_cast<size_t>(selectedIndex)];
  // Open on a clipping launches the reader (replacing this screen); the
  // handler only runs on Back.
  startActivityForResult(std::make_unique<EpubReaderClippingListActivity>(renderer, mappedInput, book.bookPath,
                                                                          book.bookTitle, book.bookAuthor),
                         [this](const ActivityResult&) {
                           // Clippings may have been deleted there: refresh the counts.
                           loadBooks();
                           waitForBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
                           requestUpdate();
                         });
}

void ClippingsActivity::showMessage(const StrId which) {
  message = which;
  messageVisible = true;
  messageTime = millis();
  requestUpdate();
}

void ClippingsActivity::openSelectedWord() {
  if (selectedIndex < 0 || selectedIndex >= static_cast<int>(vocab.size())) return;

  if (SETTINGS.dictionaryName[0] == '\0') {
    showMessage(StrId::STR_DICT_NO_DICT_SET);
    return;
  }
#if CROSSPOINT_BLE_EXCLUSIVE
  // Same refusal as the reader's lookup (EpubReaderActivity::dictionaryLookupAllowed):
  // the definition and its layout come off the heap the BLE stack is holding.
  if (BluetoothHIDManager::getInstance().isEnabled()) {
    showMessage(StrId::STR_DICT_BT_ON);
    return;
  }
#endif
  if (!lookup) {
    // Heap, not a member: a Dictionary holds open files and its index state,
    // which this screen only needs once a word is opened.
    lookup = makeUniqueNoThrow<DictionaryLookup>();
    if (!lookup) {
      LOG_ERR("CLIP", "OOM: dictionary session");
      showMessage(StrId::STR_DICT_LOW_MEMORY);
      return;
    }
  }

  const std::string word = vocab.wordAt(vocabIndexForRow(selectedIndex));
  lookup->prepare();
  busyMessage = lookup->needsIndexing() ? StrId::STR_DICT_INDEXING : StrId::STR_DICT_LOOKING_UP;
  // Paint the busy popup BEFORE the lookup blocks on the SD card.
  busy = true;
  requestUpdateAndWait();

  DictionaryLookup::Outcome outcome;
  {
    // run() borrows the framebuffer as its inflate window: no paint may
    // happen until it returns, and the screen is fully repainted after.
    RenderLock lock(*this);
    busy = false;
    outcome = lookup->run(renderer, word.c_str());
  }

  if (!outcome.found) {
    showMessage(outcome.message);
    return;
  }
  // No vocabulary hooks (the word is saved already); nested lookups inside the
  // definition use this screen's session.
  startActivityForResult(
      std::make_unique<DictionaryDefinitionActivity>(renderer, mappedInput, std::move(outcome.headword),
                                                     std::move(outcome.definition), outcome.html, lookup.get(), word),
      [this](const ActivityResult&) {
        waitForBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
        requestUpdate();
      });
}

bool ClippingsActivity::deleteSelectedWord() {
  if (selectedIndex < 0 || selectedIndex >= static_cast<int>(vocab.size())) return false;
  if (!VocabStore::remove(vocab, vocabIndexForRow(selectedIndex))) {
    showMessage(StrId::STR_VOCAB_SAVE_FAILED);
    return false;
  }
  if (selectedIndex >= static_cast<int>(vocab.size())) {
    selectedIndex = std::max(0, static_cast<int>(vocab.size()) - 1);
  }
  requestUpdate();
  return true;
}

void ClippingsActivity::loop() {
  if (messageVisible && millis() - messageTime >= MESSAGE_DURATION_MS) {
    messageVisible = false;
    requestUpdate();
  }

  if (waitForBackRelease) {
    if (mappedInput.isPressed(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      return;
    }
    waitForBackRelease = false;
  }

  // A section returns to the section list; the list goes Home.
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (openSection == ROOT) {
      onGoHome();
    } else {
      closeSection();
    }
    return;
  }

  if (openSection == ROOT) {
    loopRoot();
    return;
  }

#if FREEINK_CAP_TOUCH
  if (CrossPointSettings::FULL_TOUCH_UI) {
    int lx, ly;
    // Long tap on a word row: the hold-Confirm delete.
    if (openSection == SECTION_VOCAB && !vocab.starts.empty() && mappedInput.wasTouchLongPressPoint(lx, ly)) {
      const int row = GUI.hitTestList(listRect(), itemCount(), selectedIndex, /*hasSubtitle=*/true, lx, ly);
      if (row >= 0) {
        selectedIndex = row;
        mappedInput.suppressTouchContact();
        deleteSelectedWord();
        return;
      }
    }
  }
#endif

  const int count = itemCount();
  if (count == 0) return;

  int tappedIndex;
  switch (TouchListNav::tapRow(mappedInput, listRect(), count, selectedIndex, /*hasSubtitle=*/true, tappedIndex)) {
    case TouchListNav::TapResult::SelectionMoved:
      selectedIndex = tappedIndex;
      requestUpdate();
      return;
    case TouchListNav::TapResult::Activated:
      selectedIndex = tappedIndex;
      activateSelected();
      return;
    case TouchListNav::TapResult::None:
      break;
  }

  // Vocabulary: hold Confirm to delete the selected word, as in the per-book
  // clipping list. Fires while held; the latch eats the release.
  if (openSection == SECTION_VOCAB && mappedInput.isPressed(MappedInputManager::Button::Confirm) &&
      mappedInput.getHeldTime() >= VOCAB_DELETE_HOLD_MS && !deleteHoldTriggered) {
    deleteHoldTriggered = true;
    deleteSelectedWord();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (deleteHoldTriggered) {
      deleteHoldTriggered = false;
      return;
    }
    activateSelected();
    return;
  }

  const int pageItems = GUI.listGeometry(listRect(), selectedIndex, /*hasSubtitle=*/true).pageItems;
  buttonNavigator.onNextRelease([this, count] {
    selectedIndex = ButtonNavigator::nextIndex(selectedIndex, count);
    requestUpdate();
  });
  buttonNavigator.onPreviousRelease([this, count] {
    selectedIndex = ButtonNavigator::previousIndex(selectedIndex, count);
    requestUpdate();
  });
  if (TouchListNav::pageSwipe(mappedInput, count, pageItems, selectedIndex)) {
    requestUpdate();
    return;
  }
  buttonNavigator.onNextContinuous([this, count, pageItems] {
    selectedIndex = ButtonNavigator::nextPageIndex(selectedIndex, count, pageItems);
    requestUpdate();
  });
  buttonNavigator.onPreviousContinuous([this, count, pageItems] {
    selectedIndex = ButtonNavigator::previousPageIndex(selectedIndex, count, pageItems);
    requestUpdate();
  });
}

namespace {
// Root row labels, indexed by Section.
constexpr StrId SECTION_NAMES[] = {StrId::STR_CLIPPINGS_BOOKS_TAB, StrId::STR_VOCABULARY};
constexpr StrId SECTION_DESCRIPTIONS[] = {StrId::STR_CLIPPINGS_BOOKS_DESC, StrId::STR_VOCABULARY_DESC};
constexpr UIIcon SECTION_ICONS[] = {UIIcon::Clippings, UIIcon::BookA};
}  // namespace

// The section list: the same controls as the Settings root.
void ClippingsActivity::loopRoot() {
  int tappedIndex;
  switch (TouchListNav::tapRow(mappedInput, listRect(), SECTION_COUNT, rootSelectedIndex, /*hasSubtitle=*/true,
                               tappedIndex)) {
    case TouchListNav::TapResult::SelectionMoved:
      rootSelectedIndex = tappedIndex;
      requestUpdate();
      return;
    case TouchListNav::TapResult::Activated:
      openSectionAt(tappedIndex);
      return;
    case TouchListNav::TapResult::None:
      break;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    openSectionAt(rootSelectedIndex);
    return;
  }
  buttonNavigator.onNextRelease([this] {
    rootSelectedIndex = ButtonNavigator::nextIndex(rootSelectedIndex, SECTION_COUNT);
    requestUpdate();
  });
  buttonNavigator.onPreviousRelease([this] {
    rootSelectedIndex = ButtonNavigator::previousIndex(rootSelectedIndex, SECTION_COUNT);
    requestUpdate();
  });
}

// Shared by render() and loop()'s tap hit-testing so the two can never disagree.
Rect ClippingsActivity::listRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight =
      renderer.getScreenHeight() - contentTop - metrics.buttonHintsHeight - metrics.verticalSpacing * 2;
  return Rect{0, contentTop, renderer.getScreenWidth(), contentHeight};
}

void ClippingsActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const Rect headerRect{0, metrics.topPadding, pageWidth, metrics.headerHeight};

  const int count = itemCount();
  if (openSection == ROOT) {
    GUI.drawHeader(renderer, headerRect, tr(STR_CLIPPINGS));
    GUI.drawList(
        renderer, listRect(), SECTION_COUNT, rootSelectedIndex,
        [](const int index) { return std::string(I18N.get(SECTION_NAMES[index])); },
        [](const int index) { return std::string(I18N.get(SECTION_DESCRIPTIONS[index])); },
        [](const int index) { return SECTION_ICONS[index]; });
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OPEN), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (count == 0) {
    GUI.drawHeader(renderer, headerRect, I18N.get(SECTION_NAMES[openSection]));
    const Rect r = listRect();
    renderer.drawCenteredText(UI_10_FONT_ID, r.y + 20,
                              openSection == SECTION_BOOKS ? tr(STR_NO_CLIPPINGS) : tr(STR_NO_VOCABULARY));
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else {
    GUI.drawHeader(renderer, headerRect, I18N.get(SECTION_NAMES[openSection]));
    if (openSection == SECTION_BOOKS) {
      GUI.drawList(
          renderer, listRect(), count, selectedIndex, [this](const int index) { return books[index].bookTitle; },
          [this](const int index) { return books[index].bookAuthor; }, nullptr,
          [this](const int index) { return std::to_string(books[index].count); }, false);
    } else {
      // Rows are copied out of the list buffer per visible row (a word and a
      // short title), never for the whole list.
      GUI.drawList(
          renderer, listRect(), count, selectedIndex,
          [this](const int index) { return vocab.wordAt(vocabIndexForRow(index)); },
          [this](const int index) { return vocab.bookAt(vocabIndexForRow(index)); }, nullptr, nullptr, false);
    }
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OPEN), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }

  // drawPopup() inverts for dark mode and pushes the frame itself.
  if (busy) {
    GUI.drawPopup(renderer, I18N.get(busyMessage));
    return;
  }
  if (messageVisible) {
    GUI.drawPopup(renderer, I18N.get(message));
    return;
  }
  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
