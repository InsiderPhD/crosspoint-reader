#include "HardcoverBookActivity.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HardcoverTokenStore.h>
#include <I18n.h>
#include <Logging.h>
#include <WiFi.h>

#include <cstdio>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "ReadingStatsStore.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/reader/TlsFramebufferBorrow.h"
#include "activities/util/ListPickerActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/HardcoverRatingPicker.h"
#include "util/HardcoverSync.h"
#include "util/TouchListNav.h"

void HardcoverBookActivity::onEnter() {
  Activity::onEnter();
  if (const ReadingBookStats* book = READING_STATS.findBook(path)) {
    author = book->author;
    if (title.empty()) title = book->title;
  }
  state = CONNECTING;
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) {
                           if (result.isCancelled) {
                             resultMessage = tr(STR_WIFI_CONN_FAILED);
                             resultDetail[0] = '\0';
                             state = RESULT;
                             requestUpdate();
                             return;
                           }
                           // Glyph cache re-warms on the next paint; TLS wants the heap now.
                           if (auto* fcm = renderer.getFontCacheManager()) fcm->clearCache();
                           startWork(LOOKUP);
                         });
}

void HardcoverBookActivity::onExit() {
  Activity::onExit();
  WiFi.disconnect(false);
  delay(100);
  WiFi.mode(WIFI_OFF);
}

void HardcoverBookActivity::startWork(const Task next) {
  task = next;
  state = WORKING;
  requestUpdate();
}

std::string HardcoverBookActivity::describe(const HardcoverCandidate& book) const {
  std::string text = book.title;
  if (book.author[0] != '\0') {
    text += " - ";
    text += book.author;
  }
  if (book.isbn13[0] != '\0') {
    text += " (";
    text += book.isbn13;
    text += ")";
  }
  return text;
}

// One static frame is up (render() painted it and powered the panel down);
// everything here runs with the framebuffer lent to TLS.
void HardcoverBookActivity::runTask() {
  requestUpdateAndWait();
  HardcoverSyncClient::Error err = HardcoverSyncClient::OK;
  const char* message = nullptr;
  resultDetail[0] = '\0';
  {
    TlsFramebufferBorrow borrow(renderer);
    switch (task) {
      case LOOKUP:
        err = HardcoverSyncClient::describeLink(path.c_str(), link);
        linked = err == HardcoverSyncClient::OK;
        if (err == HardcoverSyncClient::NOT_FOUND) err = HardcoverSyncClient::OK;  // not linked yet: a valid state
        break;
      case SEARCH:
        err = HardcoverSyncClient::searchCandidates(title.c_str(), author.c_str(), candidates, MAX_CANDIDATES,
                                                    candidateCount);
        break;
      case PUSH: {
        const ReadingBookStats* book = READING_STATS.findBook(path);
        if (book == nullptr || !HardcoverSync::isEligible(*book)) {
          message = tr(STR_HARDCOVER_NO_STATS);
          break;
        }
        HardcoverSync::forgetSyncState(*book);
        HardcoverPushResult result;
        // Force Sync: a book Hardcover has as Read gets a new read rather than a refusal.
        err = HardcoverSync::pushBook(*book, &result, /*reread=*/true);
        if (err == HardcoverSyncClient::OK) {
          message = result.markedRead ? tr(STR_HARDCOVER_MARKED_READ) : tr(STR_HARDCOVER_DONE);
          if (result.totalPages > 0) {
            snprintf(resultDetail, sizeof(resultDetail), "%d / %d", static_cast<int>(result.pages),
                     static_cast<int>(result.totalPages));
          }
          // The link may have been made or verified by the push: read it back for the menu.
          linked = HardcoverSyncClient::describeLink(path.c_str(), link) == HardcoverSyncClient::OK;
        }
        break;
      }
    }
  }

  {
    RenderLock lock(*this);
    if (message == nullptr && err != HardcoverSyncClient::OK) {
      switch (err) {
        case HardcoverSyncClient::NOT_FOUND:
          message = task == SEARCH ? tr(STR_HARDCOVER_NO_CANDIDATES) : tr(STR_HARDCOVER_BOOK_NOT_FOUND);
          break;
        case HardcoverSyncClient::AUTH_FAILED:
          message = tr(STR_HARDCOVER_TOKEN_REJECTED);
          break;
        case HardcoverSyncClient::RATE_LIMITED:
          message = tr(STR_HARDCOVER_RATE_LIMITED);
          break;
        default:
          message = tr(STR_HARDCOVER_NETWORK_FAILED);
          break;
      }
    }
    if (message != nullptr) {
      resultMessage = message;
      state = RESULT;
    } else if (task == SEARCH) {
      state = PICKING;
    } else {
      state = MENU;
    }
  }
  requestUpdate();
}

void HardcoverBookActivity::activateRow() {
  switch (selectedRow) {
    case ROW_FOUND:
      startWork(LOOKUP);
      break;
    case ROW_FORCE_SYNC:
      startWork(PUSH);
      break;
    case ROW_CHANGE_BOOK:
      startWork(SEARCH);
      break;
    case ROW_RATE:
      openRatingPicker();
      break;
    default:
      break;
  }
}

// Rate (or re-rate) from the book's menu. The choice is queued in the sidecar
// like the end-of-book prompt's; with a stats record to push it goes to
// Hardcover right away, otherwise it waits for the next push of this book.
void HardcoverBookActivity::openRatingPicker() {
  state = PICKING;
  startActivityForResult(
      HardcoverRatingPicker::make(renderer, mappedInput, HardcoverSyncClient::currentRating(path.c_str())),
      [this](const ActivityResult& result) {
        const uint8_t rating = HardcoverRatingPicker::ratingFromResult(result);
        if (rating == 0) {  // Not now or Back: nothing changes
          state = MENU;
          requestUpdate();
          return;
        }
        HardcoverSyncClient::queueRating(path.c_str(), rating);
        if (READING_STATS.findBook(path) != nullptr) {
          startWork(PUSH);
        } else {
          state = MENU;
          requestUpdate();
        }
      });
}

std::string HardcoverBookActivity::ratingSubtitle() const {
  bool pending = false;
  const uint8_t rating = HardcoverSyncClient::currentRating(path.c_str(), &pending);
  std::string label = HardcoverRatingPicker::ratingLabel(rating);
  if (rating != 0 && pending) {
    char buf[96];
    snprintf(buf, sizeof(buf), tr(STR_HARDCOVER_RATING_PENDING_FORMAT), label.c_str());
    return buf;
  }
  return label;
}

void HardcoverBookActivity::openPicker() {
  auto picker = std::make_unique<ListPickerActivity>(
      renderer, mappedInput, tr(STR_HARDCOVER_PICK_BOOK), static_cast<int>(candidateCount), 0,
      [this](const int index) { return describe(candidates[static_cast<size_t>(index)]); }, nullptr,
      /*markInitial=*/false);
  startActivityForResult(std::move(picker), [this](const ActivityResult& result) {
    if (result.isCancelled) {
      state = MENU;
      requestUpdate();
      return;
    }
    const auto* pick = std::get_if<ListPickResult>(&result.data);
    const int index = pick ? pick->index : -1;
    if (index < 0 || static_cast<size_t>(index) >= candidateCount ||
        !HardcoverSyncClient::linkTo(path.c_str(), candidates[static_cast<size_t>(index)])) {
      resultMessage = tr(STR_HARDCOVER_NOT_UPDATED);
      resultDetail[0] = '\0';
      state = RESULT;
      requestUpdate();
      return;
    }
    link = candidates[static_cast<size_t>(index)];
    linked = true;
    // The new link starts the book afresh on Hardcover: push it now.
    startWork(PUSH);
  });
}

void HardcoverBookActivity::loop() {
  switch (state) {
    case CONNECTING:
      return;
    case WORKING:
      runTask();
      return;
    case PICKING:
      openPicker();
      state = MENU;  // the picker's result decides what comes next
      return;
    case MENU: {
      if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
        finish();
        return;
      }
      int tappedRow;
      switch (TouchListNav::tapRow(mappedInput, listRect(), ROW_COUNT, selectedRow, /*hasSubtitle=*/true, tappedRow)) {
        case TouchListNav::TapResult::SelectionMoved:
          selectedRow = tappedRow;
          requestUpdate();
          return;
        case TouchListNav::TapResult::Activated:
          selectedRow = tappedRow;
          activateRow();
          return;
        case TouchListNav::TapResult::None:
          break;
      }
      if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
        activateRow();
        return;
      }
      buttonNavigator.onNextRelease([this] {
        selectedRow = (selectedRow + 1) % ROW_COUNT;
        requestUpdate();
      });
      buttonNavigator.onPreviousRelease([this] {
        selectedRow = (selectedRow + ROW_COUNT - 1) % ROW_COUNT;
        requestUpdate();
      });
      return;
    }
    case RESULT:
      if (mappedInput.wasPressed(MappedInputManager::Button::Back) ||
          mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
        // Back to the menu when the link is usable, else out.
        if (linked || resultMessage == tr(STR_HARDCOVER_NO_CANDIDATES)) {
          state = MENU;
          requestUpdate();
        } else {
          finish();
        }
      }
      return;
  }
}

Rect HardcoverBookActivity::listRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight =
      renderer.getScreenHeight() - contentTop - metrics.buttonHintsHeight - metrics.verticalSpacing;
  return Rect{0, contentTop, renderer.getScreenWidth(), contentHeight};
}

void HardcoverBookActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const int centerY = pageHeight / 2 - lineHeight;

  renderer.clearScreen();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_HARDCOVER));

  const char* backLabel = tr(STR_BACK);
  const char* confirmLabel = "";
  const char* upLabel = "";
  const char* downLabel = "";

  switch (state) {
    case CONNECTING:
    case PICKING:
      break;

    case WORKING:
      renderer.drawCenteredText(UI_10_FONT_ID, centerY, tr(STR_HARDCOVER_WORKING), true, EpdFontFamily::BOLD);
      renderer.drawCenteredText(UI_10_FONT_ID, centerY + lineHeight + 10, tr(STR_DOWNLOAD_WAIT));
      backLabel = "";
      break;

    case MENU:
      GUI.drawList(
          renderer, listRect(), ROW_COUNT, selectedRow,
          [this](const int index) -> std::string {
            switch (index) {
              case ROW_FOUND:
                return tr(STR_HARDCOVER_FOUND_BOOK);
              case ROW_FORCE_SYNC:
                return tr(STR_HARDCOVER_FORCE_SYNC);
              case ROW_RATE:
                return tr(STR_HARDCOVER_RATE);
              default:
                return tr(STR_HARDCOVER_CHANGE_BOOK);
            }
          },
          [this](const int index) -> std::string {
            if (index == ROW_FOUND) return linked ? describe(link) : std::string(tr(STR_HARDCOVER_NOT_LINKED));
            if (index == ROW_CHANGE_BOOK) return title;
            if (index == ROW_RATE) return ratingSubtitle();
            return "";
          },
          nullptr, nullptr, false);
      confirmLabel = tr(STR_SELECT);
      upLabel = tr(STR_DIR_UP);
      downLabel = tr(STR_DIR_DOWN);
      break;

    case RESULT:
      renderer.drawCenteredText(UI_10_FONT_ID, centerY, resultMessage ? resultMessage : "", true, EpdFontFamily::BOLD);
      if (resultDetail[0] != '\0') {
        renderer.drawCenteredText(UI_10_FONT_ID, centerY + lineHeight + 10, resultDetail);
      }
      confirmLabel = tr(STR_CONFIRM);
      break;
  }

  const auto labels = mappedInput.mapLabels(backLabel, confirmLabel, upLabel, downLabel);
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  if (SETTINGS.darkMode) renderer.invertScreen();
  // The WORKING frame is followed by the blocking network call (runTask waits
  // on this very render): power the panel rails down for it, as the push
  // screen does, so WiFi TX peaks on the shared rail cannot ghost the panel.
  renderer.displayBuffer(HalDisplay::FAST_REFRESH, /*powerOffAfter=*/state == WORKING);
}
