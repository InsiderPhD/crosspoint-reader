#include "BookContextMenu.h"

#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HardcoverTokenStore.h>
#include <I18n.h>

#include <cstdio>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/ButtonNavigator.h"
#include "util/SyncBookLauncher.h"
#include "util/TouchListNav.h"

namespace {
using Action = BookContextMenu::Action;

// Build the list of currently-visible actions, in display order. The testing-only
// actions (Reset Progress, Rename, Delete Book Cache, Regenerate Cover) sit on a
// second page behind a Debug row that is shown only when Dev Mode is enabled.
// Returns the count; fills out[] (sized OPTIONS_COUNT).
int collectActions(Action* out, const bool syncable, const bool hardcover, const bool debugPage) {
  const bool dev = SETTINGS.devMode != 0;
  int n = 0;
  if (debugPage) {
    out[n++] = Action::ResetProgress;
    out[n++] = Action::Rename;
    out[n++] = Action::Reindex;
    out[n++] = Action::RegenerateCover;
    return n;
  }
  out[n++] = Action::BookInfo;  // First: the most common, least destructive action
  out[n++] = Action::ViewStats;
  out[n++] = Action::MarkRead;
  if (syncable) out[n++] = Action::SyncBook;
  if (dev && hardcover) out[n++] = Action::Hardcover;
  if (UITheme::getInstance().getMetrics().homePinnedBooks) out[n++] = Action::Pin;
  out[n++] = Action::Shelve;
  out[n++] = Action::Delete;
  if (dev) out[n++] = Action::Debug;
  return n;
}

const char* labelForAction(Action action, const std::string& path) {
  switch (action) {
    case Action::Pin:
      return RECENT_BOOKS.isPinned(path) ? tr(STR_UNPIN_FROM_SHELF) : tr(STR_PIN_TO_SHELF);
    case Action::MarkRead:
      return tr(STR_MARK_AS_READ);
    case Action::ResetProgress:
      return tr(STR_RESET_PROGRESS);
    case Action::Shelve:
      return tr(STR_REMOVE_FROM_RECENTS);
    case Action::Delete:
      return tr(STR_DELETE_FROM_DEVICE);
    case Action::Reindex:
      return tr(STR_DELETE_CACHE);
    case Action::RegenerateCover:
      return tr(STR_REGENERATE_COVER);
    case Action::BookInfo:
      return tr(STR_BOOK_INFO);
    case Action::ViewStats:
      return tr(STR_VIEW_STATS);
    case Action::Rename:
      return tr(STR_RENAME);
    case Action::SyncBook:
      return tr(STR_SYNC_BOOK);
    case Action::Hardcover:
      return tr(STR_HARDCOVER);
    case Action::Debug:
      return tr(STR_DEBUG);
  }
  return "";
}
}  // namespace

bool BookContextMenu::checkLongPress(const MappedInputManager& input, std::string path, std::string title,
                                     std::string author, int progressPercent, uint32_t holdMs) {
  if (showing_) return false;
  if (triggered_) return false;

  bool opened = false;
  bool viaTouch = false;
#if FREEINK_CAP_TOUCH
  // Holding a finger on the screen opens the menu for the selected book. The
  // rest of the contact is consumed so the lift cannot also register as a tap
  // (which would immediately Confirm the first menu option).
  int lx, ly;
  if (input.wasTouchLongPressPoint(lx, ly)) {
    input.suppressTouchContact();
    opened = true;
    viaTouch = true;
  }
#endif
  if (!opened) {
    if (!input.isPressed(MappedInputManager::Button::Confirm)) return false;
    if (input.getHeldTime() < holdMs) return false;
    opened = true;
  }

  triggered_ = true;
  showing_ = true;
#if FREEINK_CAP_TOUCH
  popupRectValid_ = false;  // set by the first render() of this open cycle
#endif
  // A touch hold has no Confirm button to wait out — the menu is interactive
  // immediately; the button path still waits for the Confirm release.
  awaitingRelease_ = !viaTouch;
  selectedIndex_ = 0;
  path_ = std::move(path);
  title_ = std::move(title);
  author_ = std::move(author);
  tags_.clear();  // host supplies tags via setInfoTags() after we open
  progressPercent_ = progressPercent;
  // Once per open: it reads the book's BookFusion id sidecar.
  syncable_ = SyncBookLauncher::canSync(path_);
  hardcover_ = SETTINGS.devMode != 0 && HC_TOKEN_STORE.hasToken() && FsHelpers::hasEpubExtension(path_);
  debugPage_ = false;
  return true;
}

bool BookContextMenu::handleInput(ButtonNavigator& nav, const MappedInputManager& input, Action* outAction,
                                  bool* outCancelled) {
  if (!showing_) return false;

  Action actions[OPTIONS_COUNT];
  const int actionCount = collectActions(actions, syncable_, hardcover_, debugPage_);

  // Allow next/prev wraparound across the option list while modal is up.
  nav.onNext([this, actionCount] { selectedIndex_ = (selectedIndex_ + 1) % actionCount; });
  nav.onPrevious([this, actionCount] { selectedIndex_ = (selectedIndex_ - 1 + actionCount) % actionCount; });

  // Block selecting an option until the initial long-press hold is released.
  if (awaitingRelease_) {
    if (!input.isPressed(MappedInputManager::Button::Confirm)) {
      awaitingRelease_ = false;
    }
    return false;
  }

#if FREEINK_CAP_TOUCH
  // A tap outside the popup dismisses the menu. In Full Touch mode an inside
  // tap hit-tests the option rows: a tap on an unselected row moves the
  // highlight there (two-tap model), a tap on the highlighted row falls
  // through to the tap-injected Confirm release below, which activates it.
  // Every consumed path must swallow that injected release — outside-tap via
  // the host's longPressFlagSet_ gate, row-moves via awaitingRelease_ —
  // otherwise it fires as a stray Confirm after we've acted.
  int tapX, tapY;
  const TouchListNav::Contact contact =
      popupRectValid_ ? TouchListNav::touchContact(input, tapX, tapY) : TouchListNav::Contact::None;
  if (contact == TouchListNav::Contact::Press) {
    // Yolo Selection pressed-state feedback: highlight the row under the
    // resting finger (the host redraws every pass). Nothing is injected for a
    // press, so there is no release to swallow; the lift decides below.
    const int row = (tapY - optionsTopY_) / OPTION_ROW_H;
    const bool insidePopup = tapX >= popupX_ && tapX < popupX_ + popupW_ && tapY >= popupY_ && tapY < popupY_ + popupH_;
    if (CrossPointSettings::FULL_TOUCH_UI && insidePopup && tapY >= optionsTopY_ && row >= 0 && row < actionCount) {
      selectedIndex_ = row;
    }
  } else if (contact == TouchListNav::Contact::Tap) {
    const bool insidePopup = tapX >= popupX_ && tapX < popupX_ + popupW_ && tapY >= popupY_ && tapY < popupY_ + popupH_;
    if (!insidePopup) {
      if (outCancelled) *outCancelled = true;
      longPressFlagSet_ = true;
      showing_ = false;
      triggered_ = false;
      return true;
    }
    if (CrossPointSettings::FULL_TOUCH_UI) {
      const int row = (tapY - optionsTopY_) / OPTION_ROW_H;
      const bool onRow = tapY >= optionsTopY_ && row >= 0 && row < actionCount;
      if (onRow && TouchListNav::tapActivates(input, contact, row, selectedIndex_)) {
        // Highlight the tapped row (already there unless Yolo Selection) and
        // let the injected Confirm release below activate it on this tap.
        selectedIndex_ = row;
      } else if (onRow) {
        selectedIndex_ = row;
        awaitingRelease_ = true;  // swallow this tap's injected Confirm release
        return false;
      }
      if (!onRow) {
        awaitingRelease_ = true;  // title/info tap: swallow, no action
        return false;
      }
      // Tap on the highlighted row: fall through to the Confirm release.
    }
  }
#endif

  if (input.wasReleased(MappedInputManager::Button::Confirm)) {
    if (actions[selectedIndex_] == Action::Debug) {
      // Into the Debug page; the popup stays up and the host redraws it.
      debugPage_ = true;
      selectedIndex_ = 0;
      return false;
    }
    if (outAction) *outAction = actions[selectedIndex_];
    if (outCancelled) *outCancelled = false;
    // Set the suppression flag so the host's normal short-press handler skips
    // this release (it was the menu confirmation, not "open book").
    longPressFlagSet_ = true;
    showing_ = false;
    triggered_ = false;
    return true;
  }

  if (input.wasReleased(MappedInputManager::Button::Back)) {
    if (debugPage_) {
      debugPage_ = false;  // back to the main page, not out
      selectedIndex_ = 0;
      return false;
    }
    if (outCancelled) *outCancelled = true;
    longPressFlagSet_ = true;  // Same reasoning — suppress short-press handler.
    showing_ = false;
    triggered_ = false;
    return true;
  }

  return false;
}

void BookContextMenu::render(GfxRenderer& renderer) const {
  if (!showing_) return;

  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  constexpr int POPUP_W = 420;
  constexpr int BORDER = 2;
  constexpr int H_PAD = 14;
  constexpr int INFO_H = 28;
#if FREEINK_CAP_TOUCH
  constexpr int OPTION_H = OPTION_ROW_H;  // shared with handleInput's tap-row mapping
#else
  constexpr int OPTION_H = 34;
#endif
  constexpr int LINE_V_PAD = 6;

  const auto titleLines = renderer.wrappedText(UI_10_FONT_ID, title_.c_str(), POPUP_W - H_PAD * 2, 2);
  const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
  const int TITLE_H = LINE_V_PAD + static_cast<int>(titleLines.size()) * lineH + LINE_V_PAD;

  // Build the info lines, skipping any that are empty so the popup doesn't reserve
  // dead space for missing fields (e.g. a book with no author or sitting at the root).
  char infoBuf[96];
  std::string infoLines[4];
  int infoCount = 0;
  if (!author_.empty()) {
    snprintf(infoBuf, sizeof(infoBuf), "%s: %s", tr(STR_BOOK_INFO_AUTHOR), author_.c_str());
    infoLines[infoCount++] = infoBuf;
  }
  if (!tags_.empty()) {
    snprintf(infoBuf, sizeof(infoBuf), "%s: %s", tr(STR_BOOK_INFO_TAGS), tags_.c_str());
    infoLines[infoCount++] = infoBuf;
  }
  const auto lastSlash = path_.rfind('/');
  if (lastSlash != std::string::npos && lastSlash > 0) {
    infoLines[infoCount++] = path_.substr(0, lastSlash);
  }
  if (progressPercent_ < 0) {
    snprintf(infoBuf, sizeof(infoBuf), "%s: %s", tr(STR_BOOK_INFO_PROGRESS), tr(STR_BOOK_INFO_NOT_STARTED));
  } else {
    snprintf(infoBuf, sizeof(infoBuf), "%s: %d%%", tr(STR_BOOK_INFO_PROGRESS), progressPercent_);
  }
  infoLines[infoCount++] = infoBuf;

  Action actions[OPTIONS_COUNT];
  const int actionCount = collectActions(actions, syncable_, hardcover_, debugPage_);

  const int infoBlockH = infoCount * INFO_H;
  const int POPUP_H = TITLE_H + infoBlockH + actionCount * OPTION_H + H_PAD;
  const int px = (pageWidth - POPUP_W) / 2;
  const int py = (pageHeight - POPUP_H) / 2;

#if FREEINK_CAP_TOUCH
  popupX_ = px;
  popupY_ = py;
  popupW_ = POPUP_W;
  popupH_ = POPUP_H;
  optionsTopY_ = py + TITLE_H + infoBlockH;
  popupRectValid_ = true;
#endif

  renderer.fillRect(px, py, POPUP_W, POPUP_H, false);
  renderer.drawRect(px, py, POPUP_W, POPUP_H, BORDER, true);

  for (int i = 0; i < static_cast<int>(titleLines.size()); i++) {
    renderer.drawText(UI_10_FONT_ID, px + H_PAD, py + LINE_V_PAD + i * lineH, titleLines[i].c_str(), true);
  }
  renderer.drawLine(px + BORDER, py + TITLE_H, px + POPUP_W - BORDER - 1, py + TITLE_H);

  for (int i = 0; i < infoCount; i++) {
    const std::string line = renderer.truncatedText(UI_10_FONT_ID, infoLines[i].c_str(), POPUP_W - H_PAD * 2);
    renderer.drawText(UI_10_FONT_ID, px + H_PAD, py + TITLE_H + i * INFO_H + (INFO_H - lineH) / 2, line.c_str());
  }

  renderer.drawLine(px + BORDER, py + TITLE_H + infoBlockH, px + POPUP_W - BORDER - 1, py + TITLE_H + infoBlockH);

  for (int i = 0; i < actionCount; i++) {
    const int optY = py + TITLE_H + infoBlockH + i * OPTION_H;
    if (i == selectedIndex_) {
      renderer.fillRect(px + BORDER, optY, POPUP_W - BORDER * 2, OPTION_H, true);
    }
    renderer.drawText(UI_10_FONT_ID, px + H_PAD * 2, optY + (OPTION_H - lineH) / 2, labelForAction(actions[i], path_),
                      i != selectedIndex_);
  }
}

void BookContextMenu::close() {
  showing_ = false;
  triggered_ = false;
  awaitingRelease_ = false;
  selectedIndex_ = 0;
  debugPage_ = false;
#if FREEINK_CAP_TOUCH
  popupRectValid_ = false;
#endif
}

bool BookContextMenu::consumeLongPressFlag() {
  const bool was = longPressFlagSet_;
  longPressFlagSet_ = false;
  return was;
}
