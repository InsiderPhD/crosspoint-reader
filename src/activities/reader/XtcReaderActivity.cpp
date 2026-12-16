/**
 * XtcReaderActivity.cpp
 *
 * XTC ebook reader activity implementation
 * Displays pre-rendered XTC pages on e-ink display
 */

#include "XtcReaderActivity.h"

#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <HalTiltSensor.h>
#include <I18n.h>

#include <algorithm>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "ReaderUtils.h"
#include "ReadingStatsStore.h"
#include "RecentBooksStore.h"
#include "XtcReaderChapterSelectionActivity.h"
#include "activities/home/ReadingStatsDetailActivity.h"
#include "activities/util/FrontlightPanelActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/FinishedBookMover.h"
#include "util/FrontlightToggle.h"
#include "util/PowerHistory.h"
#include "util/ReaderBootGuard.h"
#include "util/ScreenshotUtil.h"

namespace {
constexpr unsigned long skipPageMs = 700;
}  // namespace

void XtcReaderActivity::onEnter() {
  Activity::onEnter();
  readingSpeedAtEnter = SETTINGS.readingSpeedSecondsPerPage;

  if (!xtc) {
    return;
  }

  xtc->setupCacheDir();

  // Load saved progress
  loadProgress();

  // APP_STATE.openEpubPath and the recents entry are written by
  // rememberBookOnceRendered(), once the first page has rendered.
  READING_STATS.beginSession(xtc->getPath(), xtc->getTitle(), xtc->getAuthor(), xtc->getThumbBmpPath());

  readingSessionStartMs = millis();
  sessionPageTurns = 0;

  // Trigger first update
  requestUpdate();
}

void XtcReaderActivity::rememberBookOnceRendered(const bool renderLockHeld) {
  if (!xtc || !openGate.takeFirstRender()) return;
  // The render task also touches RECENT_BOOKS (progress saves walk the list
  // this is about to insert into); keep it out for the duration.
  std::optional<RenderLock> lock;
  if (!renderLockHeld) lock.emplace();
  RenderedBookGate::rememberOpenBook(xtc->getPath(), xtc->getTitle(), xtc->getAuthor(), xtc->getThumbBmpPath());
}

// Child screens (e.g. Reading Stats) close on the Back *press*; mark buttons
// still held as consumed so that press's release doesn't run a reader action.
void XtcReaderActivity::onResume() {
  longPressBackFired = mappedInput.isPressed(MappedInputManager::Button::Back);
#if FREEINK_CAP_TOUCH
  // The Left/Right action slots dispatch on logical Up/Down (swipes) here.
  longPressLeftFired = mappedInput.isPressed(MappedInputManager::Button::Up);
  longPressRightFired = mappedInput.isPressed(MappedInputManager::Button::Down);
#else
  longPressLeftFired = mappedInput.isPressed(MappedInputManager::Button::Left);
  longPressRightFired = mappedInput.isPressed(MappedInputManager::Button::Right);
#endif
  longPressPageBackFired = mappedInput.isPressed(MappedInputManager::Button::PageBack);
  longPressPageForwardFired = mappedInput.isPressed(MappedInputManager::Button::PageForward);
}

void XtcReaderActivity::onExit() {
  Activity::onExit();

  // Rendered but not yet remembered by loop(): do it ahead of the save below.
  rememberBookOnceRendered(true);

  ReaderBootGuard::clear();  // a clean exit: the next boot may resume this book
  APP_STATE.saveToFile();
  ReaderUtils::saveReadingSpeedIfChanged(readingSpeedAtEnter);
  if (xtc && xtc->getPageCount() > 1) {
    const int clampedPage = static_cast<int>(std::min<uint32_t>(currentPage, xtc->getPageCount() - 1));
    const int progressPercent = static_cast<int>((clampedPage * 100) / (xtc->getPageCount() - 1));
    READING_STATS.updateProgress(static_cast<uint8_t>(std::clamp(progressPercent, 0, 100)),
                                 progressPercent >= READING_COMPLETED_PERCENT);
  }
  READING_STATS.endSession();

  const std::string bookPath = xtc ? xtc->getPath() : "";
  xtc.reset();
  FinishedBookMover::moveIfFinished(bookPath);
}

bool XtcReaderActivity::executeReaderAction(CrossPointSettings::READER_ACTION action) {
  using A = CrossPointSettings;
  switch (action) {
    case A::READER_ACTION_NONE:
      return false;

    case A::READER_ACTION_PAGE_FORWARD: {
      if (!xtc) return false;
      if (currentPage >= xtc->getPageCount()) {
        onGoHome();
        return true;
      }
      ReaderUtils::updateReadingSpeed(readingSpeedLastTurnMs);
      sessionPageTurns++;
      READING_STATS.noteActivity();
      PowerHistory::recordReaderPageTurn();
      ReaderUtils::prewarmPanelForTurn(renderer);  // the turn below always ends in a render
      currentPage++;
      if (currentPage >= xtc->getPageCount()) currentPage = xtc->getPageCount();
      requestUpdate();
      return false;
    }

    case A::READER_ACTION_PAGE_BACK: {
      if (!xtc) return false;
      if (currentPage >= xtc->getPageCount()) {
        currentPage = xtc->getPageCount() - 1;
        requestUpdate();
        return false;
      }
      ReaderUtils::updateReadingSpeed(readingSpeedLastTurnMs);
      sessionPageTurns++;
      READING_STATS.noteActivity();
      PowerHistory::recordReaderPageTurn();
      ReaderUtils::prewarmPanelForTurn(renderer);  // the turn below always ends in a render
      if (currentPage > 0) currentPage--;
      requestUpdate();
      return false;
    }

    case A::READER_ACTION_SKIP_CHAPTER_FORWARD: {
      if (!xtc) return false;
      if (currentPage >= xtc->getPageCount()) {
        onGoHome();
        return true;
      }
      ReaderUtils::updateReadingSpeed(readingSpeedLastTurnMs);
      sessionPageTurns++;
      READING_STATS.noteActivity();
      PowerHistory::recordReaderPageTurn();
      ReaderUtils::prewarmPanelForTurn(renderer);  // the turn below always ends in a render
      currentPage = (currentPage + 10 < xtc->getPageCount()) ? currentPage + 10 : xtc->getPageCount();
      requestUpdate();
      return false;
    }

    case A::READER_ACTION_SKIP_CHAPTER_BACK: {
      if (!xtc) return false;
      ReaderUtils::updateReadingSpeed(readingSpeedLastTurnMs);
      sessionPageTurns++;
      READING_STATS.noteActivity();
      PowerHistory::recordReaderPageTurn();
      ReaderUtils::prewarmPanelForTurn(renderer);  // the turn below always ends in a render
      currentPage = (currentPage >= 10) ? currentPage - 10 : 0;
      requestUpdate();
      return false;
    }

    // XTC has no reader menu: Open Menu has always opened the chapter list, so
    // Select Chapter is the same screen under its own name.
    case A::READER_ACTION_SELECT_CHAPTER:
    case A::READER_ACTION_OPEN_MENU:
      if (xtc && xtc->hasChapters() && !xtc->getChapters().empty()) {
        startActivityForResult(
            std::make_unique<XtcReaderChapterSelectionActivity>(renderer, mappedInput, xtc, currentPage),
            [this](const ActivityResult& result) {
              if (!result.isCancelled) {
                currentPage = std::get<PageResult>(result.data).page;
              }
            });
      }
      return false;

    case A::READER_ACTION_GO_HOME:
      onGoHome();
      return true;

    case A::READER_ACTION_FILE_BROWSER:
      activityManager.goToFileBrowser(xtc ? xtc->getPath() : "");
      return true;

    case A::READER_ACTION_FORCE_REFRESH:
      renderer.displayBuffer(HalDisplay::FULL_REFRESH);
      return false;

    case A::READER_ACTION_DARK_MODE:
      SETTINGS.darkMode = !SETTINGS.darkMode;
      SETTINGS.saveToFile();
      // Every pixel flips polarity; a differential fast refresh would ghost badly.
      pagesUntilFullRefresh = 1;
      requestUpdate();
      return false;

    case A::READER_ACTION_HIDE_STATUS_BAR:
      // XTC pages are pre-rendered full-screen and the bar is an overlay, so
      // hiding it just skips the overlay draw — no layout change involved.
      SETTINGS.statusBarHidden = !SETTINGS.statusBarHidden;
      SETTINGS.saveToFile();
      requestUpdate();
      return false;

    case A::READER_ACTION_READING_STATS:
      // Open the stats detail view for *this* book directly (not the full stats
      // overview), pushed on top of the reader via startActivityForResult so
      // Back returns to the book rather than Home.
      startActivityForResult(
          std::make_unique<ReadingStatsDetailActivity>(renderer, mappedInput, xtc->getPath(),
                                                       ReadingStatsDetailContext{.allowOpenBook = false}),
          [this](const ActivityResult&) { requestUpdate(); });
      return false;

    case A::READER_ACTION_SCREENSHOT:
      // Straight to the framebuffer rather than the Epub reader's deferred
      // pendingScreenshot: this reader has no post-render hook to hang it on,
      // and the page is already painted by the time an action runs.
      if (renderer.isRenderable()) {
        RenderLock lock(*this);
        ScreenshotUtil::takeScreenshot(renderer);
      }
      return true;

    case A::READER_ACTION_LIGHT_PANEL:
#if FREEINK_CAP_FRONTLIGHT
      if (CrossPointSettings::isUnavailableReaderAction(action)) return false;
      startActivityForResult(std::make_unique<FrontlightPanelActivity>(renderer, mappedInput, /*readerActions=*/false,
                                                                       panelAnchorForSwipe(dispatchingSwipe)),
                             [this](const ActivityResult&) { requestUpdate(); });
#endif
      return false;

    case A::READER_ACTION_TOGGLE_FRONTLIGHT:
      return FrontlightToggle::toggle();

    case A::READER_ACTION_TOGGLE_PAGE_TURN_GESTURES:
      // No popup here: XTC has no transient-message slot, and its page is a
      // pre-rendered image that a repaint would only redraw unchanged.
      if (!CrossPointSettings::isUnavailableReaderAction(action)) ReaderUtils::togglePageTurnGestures();
      return false;

    default:
      return false;
  }
}

void XtcReaderActivity::loop() {
  rememberBookOnceRendered(false);
  READING_STATS.tickActiveSession(activityManager.isQuietFor(ReadingStatsStore::DEFERRED_SAVE_QUIET_MS));

  // ── Custom combos (chords) ───────────────────────────────────────────────
  // Ahead of every per-button block below, and swallowing the chord's release
  // frames after — see EpubReaderActivity for why the order matters.
  switch (readerCombos.update(mappedInput)) {
    case ReaderCombos::Result::Fired:
      executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(readerCombos.firedAction()));
      return;
    case ReaderCombos::Result::Consumed:
      return;
    case ReaderCombos::Result::None:
      break;
  }

  // ── Power: long press always sleeps; short press = configured action ──────
  if (mappedInput.isPressed(MappedInputManager::Button::Power) &&
      mappedInput.getHeldTime(MappedInputManager::Button::Power) >= skipPageMs) {
    enterDeepSleepFromReaderAction();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Power)) {
    if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressPower))) return;
  }

  // ── Confirm: short press ─────────────────────────────────────────────────
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressConfirm))) return;
  }

  // ── Back: long press / short press ───────────────────────────────────────
  if (mappedInput.isPressed(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime(MappedInputManager::Button::Back) >= skipPageMs && !longPressBackFired) {
    longPressBackFired = true;
    executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressBack));
    return;
  }
  const bool longPressBackConsumed = longPressBackFired;
  if (!mappedInput.isPressed(MappedInputManager::Button::Back)) {
    longPressBackFired = false;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) && !longPressBackConsumed) {
    if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressBack))) return;
  }

#if FREEINK_CAP_TOUCH
  // X4 Pro: Left/Right action slots belong to the swipe-up/swipe-down gestures
  // (logical Up/Down); the side keys are handled by the Side Up/Down blocks.
  // See EpubReaderActivity for the identical gating.
  constexpr auto kLeftActionButton = MappedInputManager::Button::Up;
  constexpr auto kRightActionButton = MappedInputManager::Button::Down;
  const auto shortPressLeft = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressLeft);
  const auto longPressLeft = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressLeft);
  const auto shortPressRight = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressRight);
  const auto longPressRight = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressRight);
#else
  constexpr auto kLeftActionButton = MappedInputManager::Button::Left;
  constexpr auto kRightActionButton = MappedInputManager::Button::Right;
  // Resolve Left/Right with optional orientation swap.
  const bool swapFront =
      SETTINGS.frontButtonFollowOrientation && (SETTINGS.orientation == CrossPointSettings::INVERTED ||
                                                SETTINGS.orientation == CrossPointSettings::LANDSCAPE_CCW);
  const auto shortPressLeft = static_cast<CrossPointSettings::READER_ACTION>(swapFront ? SETTINGS.readerShortPressRight
                                                                                       : SETTINGS.readerShortPressLeft);
  const auto longPressLeft = static_cast<CrossPointSettings::READER_ACTION>(swapFront ? SETTINGS.readerLongPressRight
                                                                                      : SETTINGS.readerLongPressLeft);
  const auto shortPressRight = static_cast<CrossPointSettings::READER_ACTION>(
      swapFront ? SETTINGS.readerShortPressLeft : SETTINGS.readerShortPressRight);
  const auto longPressRight = static_cast<CrossPointSettings::READER_ACTION>(swapFront ? SETTINGS.readerLongPressLeft
                                                                                       : SETTINGS.readerLongPressRight);
#endif

  // ── Left (X4 Pro: swipe up) ──────────────────────────────────────────────
  if (longPressLeft != CrossPointSettings::READER_ACTION_NONE) {
    if (mappedInput.isPressed(kLeftActionButton) && mappedInput.getHeldTime(kLeftActionButton) >= skipPageMs &&
        !longPressLeftFired) {
      longPressLeftFired = true;
      executeReaderAction(longPressLeft);
      return;
    }
    if (!mappedInput.isPressed(kLeftActionButton)) longPressLeftFired = false;
    if (mappedInput.wasReleased(kLeftActionButton) && mappedInput.getHeldTime(kLeftActionButton) < skipPageMs) {
      if (executeReaderAction(shortPressLeft)) return;
    }
  } else {
    if (mappedInput.wasPressed(kLeftActionButton)) {
      if (executeReaderAction(shortPressLeft)) return;
    }
  }

  // ── Right (X4 Pro: swipe down) ───────────────────────────────────────────
  if (longPressRight != CrossPointSettings::READER_ACTION_NONE) {
    if (mappedInput.isPressed(kRightActionButton) && mappedInput.getHeldTime(kRightActionButton) >= skipPageMs &&
        !longPressRightFired) {
      longPressRightFired = true;
      executeReaderAction(longPressRight);
      return;
    }
    if (!mappedInput.isPressed(kRightActionButton)) longPressRightFired = false;
    if (mappedInput.wasReleased(kRightActionButton) && mappedInput.getHeldTime(kRightActionButton) < skipPageMs) {
      if (executeReaderAction(shortPressRight)) return;
    }
  } else {
    if (mappedInput.wasPressed(kRightActionButton)) {
      if (executeReaderAction(shortPressRight)) return;
    }
  }

  // ── Side Up (PageBack) ───────────────────────────────────────────────────
  {
    const auto shortPressSideUp = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressSideUp);
    const auto longPressSideUp = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressSideUp);
    if (longPressSideUp != CrossPointSettings::READER_ACTION_NONE) {
      if (mappedInput.isPressed(MappedInputManager::Button::PageBack) &&
          mappedInput.getHeldTime(MappedInputManager::Button::PageBack) >= skipPageMs && !longPressPageBackFired) {
        longPressPageBackFired = true;
        executeReaderAction(longPressSideUp);
        return;
      }
      if (!mappedInput.isPressed(MappedInputManager::Button::PageBack)) longPressPageBackFired = false;
      if (mappedInput.wasReleased(MappedInputManager::Button::PageBack) &&
          mappedInput.getHeldTime(MappedInputManager::Button::PageBack) < skipPageMs) {
        if (executeReaderAction(shortPressSideUp)) return;
      }
    } else {
      if (mappedInput.wasPressed(MappedInputManager::Button::PageBack)) {
        if (executeReaderAction(shortPressSideUp)) return;
      }
    }
  }

  // ── Side Down (PageForward) ──────────────────────────────────────────────
  {
    const auto shortPressSideDown = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressSideDown);
    const auto longPressSideDown = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressSideDown);
    if (longPressSideDown != CrossPointSettings::READER_ACTION_NONE) {
      if (mappedInput.isPressed(MappedInputManager::Button::PageForward) &&
          mappedInput.getHeldTime(MappedInputManager::Button::PageForward) >= skipPageMs &&
          !longPressPageForwardFired) {
        longPressPageForwardFired = true;
        executeReaderAction(longPressSideDown);
        return;
      }
      if (!mappedInput.isPressed(MappedInputManager::Button::PageForward)) longPressPageForwardFired = false;
      if (mappedInput.wasReleased(MappedInputManager::Button::PageForward) &&
          mappedInput.getHeldTime(MappedInputManager::Button::PageForward) < skipPageMs) {
        if (executeReaderAction(shortPressSideDown)) return;
      }
    } else {
      if (mappedInput.wasPressed(MappedInputManager::Button::PageForward)) {
        if (executeReaderAction(shortPressSideDown)) return;
      }
    }
  }

#if FREEINK_CAP_TOUCH
  // ── Tap-and-hold zones (configurable; actions XTC lacks are no-ops) ───────
  // Runs before the tap zones: a hold fires while the finger is still down, and
  // suppressing the contact stops the lift from also firing a tap-zone action.
  {
    int holdX, holdY;
    const auto holdZone = mappedInput.wasTouchLongPressZone(holdX, holdY);
    if (holdZone != MappedInputManager::TapZone::None) {
      mappedInput.suppressTouchContact();
      // Hold Action = Dictionary / Highlight switches the zone actions off, and
      // an XTC page is an image with no word to pick: the hold does nothing.
      if (SETTINGS.readerHoldMode != CrossPointSettings::READER_HOLD_SHORTCUT) return;
      uint8_t holdSetting = SETTINGS.readerHoldMiddle;
      if (holdZone == MappedInputManager::TapZone::Left) holdSetting = SETTINGS.readerHoldLeft;
      if (holdZone == MappedInputManager::TapZone::Right) holdSetting = SETTINGS.readerHoldRight;
      executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(holdSetting));
      return;
    }
  }

  // ── Bound swipes and edge swipes (Reader Controls) ──────────────────────
  // Only bound swipes arrive here; an unbound one was injected as its usual
  // button and was handled above.
  {
    const uint8_t swipe = mappedInput.wasReaderSwipe();
    if (swipe < CrossPointSettings::READER_SWIPE_COUNT) {
      const uint8_t action = SETTINGS.effectiveReaderSwipeAction(swipe);
      if (!ReaderUtils::pageTurnTapPaused(action)) {
        dispatchingSwipe = swipe;
        executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(action));
        dispatchingSwipe = CrossPointSettings::READER_SWIPE_COUNT;
      }
      return;
    }
  }

  // ── Screen tap zones and the home key (configurable reader actions) ───────
  switch (mappedInput.wasTapZone()) {
    case MappedInputManager::TapZone::Left:
      if (ReaderUtils::pageTurnTapPaused(SETTINGS.readerTapLeft)) break;
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerTapLeft))) return;
      break;
    case MappedInputManager::TapZone::Middle:
      if (ReaderUtils::pageTurnTapPaused(SETTINGS.readerTapMiddle)) break;
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerTapMiddle))) return;
      break;
    case MappedInputManager::TapZone::Right:
      if (ReaderUtils::pageTurnTapPaused(SETTINGS.readerTapRight)) break;
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerTapRight))) return;
      break;
    case MappedInputManager::TapZone::None:
      break;
  }
  switch (mappedInput.homeKeyGesture()) {
    case MappedInputManager::HomeKeyGesture::Tap:
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressHome))) return;
      break;
    case MappedInputManager::HomeKeyGesture::DoubleTap:
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerDoubleTapHome))) return;
      break;
    case MappedInputManager::HomeKeyGesture::LongPress:
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.effectiveReaderLongPressHome())))
        return;
      break;
    case MappedInputManager::HomeKeyGesture::None:
      break;
  }
#endif

  // ── Tilt sensor: always page forward/back ────────────────────────────────
  {
    const auto tilt = ReaderUtils::detectTiltPageTurn();
    if (tilt.next) {
      executeReaderAction(CrossPointSettings::READER_ACTION_PAGE_FORWARD);
    } else if (tilt.prev) {
      executeReaderAction(CrossPointSettings::READER_ACTION_PAGE_BACK);
    }
  }
}

void XtcReaderActivity::render(RenderLock&&) {
  if (!xtc) {
    return;
  }

  // Bounds check
  if (currentPage >= xtc->getPageCount()) {
    // Show end of book screen
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_END_OF_BOOK), true, EpdFontFamily::BOLD);
    renderer.displayBuffer();
    openGate.markPageRendered();
    return;
  }

  renderPage();
  saveProgress();
}

XtcReaderActivity::StatusBarInfo XtcReaderActivity::getStatusBarInfo() const {
  const int bookPageCount = static_cast<int>(xtc->getPageCount());
  const int bookPage = static_cast<int>(currentPage) + 1;
  // Book title is placed independently; chapter title (and chapter-relative page
  // numbers) come from the chapter the current page falls in, when there is one.
  std::string bookTitle = xtc->getTitle();

  if (!xtc->hasChapters()) {
    return StatusBarInfo{bookPage, bookPageCount, std::move(bookTitle), std::string()};
  }

  const auto& chapters = xtc->getChapters();
  const auto chapterIt = std::find_if(chapters.begin(), chapters.end(), [this](const xtc::ChapterInfo& chapter) {
    return currentPage >= chapter.startPage && currentPage <= chapter.endPage;
  });

  if (chapterIt == chapters.end() || chapterIt->endPage < chapterIt->startPage) {
    return StatusBarInfo{bookPage, bookPageCount, std::move(bookTitle), std::string()};
  }

  std::string chapterTitle = chapterIt->name.empty() ? std::string(tr(STR_UNNAMED)) : chapterIt->name;
  return StatusBarInfo{static_cast<int>(currentPage - chapterIt->startPage) + 1,
                       static_cast<int>(chapterIt->endPage - chapterIt->startPage) + 1, std::move(bookTitle),
                       std::move(chapterTitle)};
}

void XtcReaderActivity::renderStatusBarOverlay(const StatusBarOverlayPosition position) const {
  // Master hide from the reader shortcut.
  if (SETTINGS.statusBarHidden) {
    return;
  }
  // XTC pages are pre-rendered full-screen, so the bars are overlays and the
  // mode says which edges get one. Legacy TOP paints the *bottom* bar's
  // configuration along the top edge, so a setting from before the top bar
  // existed keeps looking the same; BOTH paints each bar where it belongs.
  using CPS = CrossPointSettings;
  const uint8_t mode = SETTINGS.xtcStatusBarMode;
  StatusBarSide configSide;
  if (position == StatusBarOverlayPosition::Bottom) {
    if (mode != CPS::XTC_STATUS_BAR_BOTTOM && mode != CPS::XTC_STATUS_BAR_BOTH) return;
    configSide = StatusBarSide::Bottom;
  } else if (mode == CPS::XTC_STATUS_BAR_TOP) {
    configSide = StatusBarSide::Bottom;
  } else if (mode == CPS::XTC_STATUS_BAR_BOTH) {
    configSide = StatusBarSide::Top;
  } else {
    return;
  }

  const int statusBarHeight = UITheme::getStatusBarHeight(configSide);
  if (statusBarHeight <= 0) {
    return;
  }

  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);

  // Blank the strip the bar is about to overlay so page pixels never show through it.
  int clearY;
  int clearHeight;
  if (position == StatusBarOverlayPosition::Bottom) {
    clearY = std::max(0, renderer.getScreenHeight() - orientedMarginBottom - statusBarHeight - 4);
    clearHeight = renderer.getScreenHeight() - orientedMarginBottom - clearY;
  } else {
    clearY = orientedMarginTop;
    clearHeight = statusBarHeight + 4;
  }
  if (clearHeight > 0) {
    renderer.fillRect(0, clearY, renderer.getScreenWidth(), clearHeight, false);
  }

  const int pageCount = static_cast<int>(xtc->getPageCount());
  const int displayPage = static_cast<int>(currentPage) + 1;
  const float progress = pageCount > 0 ? (static_cast<float>(displayPage) * 100.0f) / pageCount : 0.0f;
  const auto pageInfo = getStatusBarInfo();
  const StatusBarSide drawSide =
      position == StatusBarOverlayPosition::Bottom ? StatusBarSide::Bottom : StatusBarSide::Top;
  GUI.drawStatusBarSide(renderer, drawSide, configSide, progress, pageInfo.currentPage, pageInfo.pageCount,
                        pageInfo.bookTitle, pageInfo.chapterTitle, /*chapterTimeLeftSeconds=*/0,
                        /*bookTimeLeftSeconds=*/0, /*isPageBookmarked=*/false);
}

void XtcReaderActivity::renderPage() {
  const uint16_t pageWidth = xtc->getPageWidth();
  const uint16_t pageHeight = xtc->getPageHeight();
  const uint8_t bitDepth = xtc->getBitDepth();

  // Calculate buffer size for one page
  // XTG (1-bit): Row-major, ((width+7)/8) * height bytes
  // XTH (2-bit): Two bit planes, column-major, ((width * height + 7) / 8) * 2 bytes
  size_t pageBufferSize;
  if (bitDepth == 2) {
    pageBufferSize = ((static_cast<size_t>(pageWidth) * pageHeight + 7) / 8) * 2;
  } else {
    pageBufferSize = ((pageWidth + 7) / 8) * pageHeight;
  }

  // Allocate page buffer
  uint8_t* pageBuffer = static_cast<uint8_t*>(malloc(pageBufferSize));
  if (!pageBuffer) {
    LOG_ERR("XTR", "Failed to allocate page buffer (%lu bytes)", pageBufferSize);
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_MEMORY_ERROR), true, EpdFontFamily::BOLD);
    renderer.displayBuffer();
    return;
  }

  // Load page data
  size_t bytesRead = xtc->loadPage(currentPage, pageBuffer, pageBufferSize);
  if (bytesRead == 0) {
    LOG_ERR("XTR", "Failed to load page %lu: bufferSize=%lu bitDepth=%u error=%s", currentPage, pageBufferSize,
            bitDepth, xtc::errorToString(xtc->getLastError()));
    free(pageBuffer);
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
    renderer.displayBuffer();
    return;
  }

  // Clear screen first
  renderer.clearScreen();

  // Copy page bitmap using GfxRenderer's drawPixel
  // XTC/XTCH pages are pre-rendered with status bar included, so render full page
  const uint16_t maxSrcY = pageHeight;

  if (bitDepth == 2) {
    // XTH 2-bit mode: Two bit planes, column-major order
    // - Columns scanned right to left (x = width-1 down to 0)
    // - 8 vertical pixels per byte (MSB = topmost pixel in group)
    // - First plane: Bit1, Second plane: Bit2
    // - Pixel value = (bit1 << 1) | bit2
    // - Grayscale: 0=White, 1=Dark Grey, 2=Light Grey, 3=Black

    const size_t planeSize = (static_cast<size_t>(pageWidth) * pageHeight + 7) / 8;
    const uint8_t* plane1 = pageBuffer;              // Bit1 plane
    const uint8_t* plane2 = pageBuffer + planeSize;  // Bit2 plane
    const size_t colBytes = (pageHeight + 7) / 8;    // Bytes per column (100 for 800 height)

    // Lambda to get pixel value at (x, y)
    auto getPixelValue = [&](uint16_t x, uint16_t y) -> uint8_t {
      const size_t colIndex = pageWidth - 1 - x;
      const size_t byteInCol = y / 8;
      const size_t bitInByte = 7 - (y % 8);
      const size_t byteOffset = colIndex * colBytes + byteInCol;
      const uint8_t bit1 = (plane1[byteOffset] >> bitInByte) & 1;
      const uint8_t bit2 = (plane2[byteOffset] >> bitInByte) & 1;
      return (bit1 << 1) | bit2;
    };

    // Optimized grayscale rendering without storeBwBuffer (saves 48KB peak memory)
    // Flow: BW display → LSB/MSB passes → grayscale display → re-render BW for next frame

    // Count pixel distribution for debugging
    uint32_t pixelCounts[4] = {0, 0, 0, 0};
    for (uint16_t y = 0; y < pageHeight; y++) {
      for (uint16_t x = 0; x < pageWidth; x++) {
        pixelCounts[getPixelValue(x, y)]++;
      }
    }
    LOG_DBG("XTR", "Pixel distribution: White=%lu, DarkGrey=%lu, LightGrey=%lu, Black=%lu", pixelCounts[0],
            pixelCounts[1], pixelCounts[2], pixelCounts[3]);

    // Pass 1: BW buffer - draw all non-white pixels as black
    for (uint16_t y = 0; y < pageHeight; y++) {
      for (uint16_t x = 0; x < pageWidth; x++) {
        if (getPixelValue(x, y) >= 1) {
          renderer.drawPixel(x, y, true);
        }
      }
    }

    // Display BW with conditional refresh based on pagesUntilFullRefresh
    if (pagesUntilFullRefresh <= 1) {
      renderer.displayBuffer(HalDisplay::HALF_REFRESH);
      pagesUntilFullRefresh = SETTINGS.getRefreshFrequency();
    } else {
      renderer.displayBuffer();
      pagesUntilFullRefresh--;
    }

    // Pass 2: LSB buffer - mark DARK gray only (XTH value 1)
    // In LUT: 0 bit = apply gray effect, 1 bit = untouched
    renderer.clearScreen(0x00);
    for (uint16_t y = 0; y < pageHeight; y++) {
      for (uint16_t x = 0; x < pageWidth; x++) {
        if (getPixelValue(x, y) == 1) {  // Dark grey only
          renderer.drawPixel(x, y, false);
        }
      }
    }
    renderer.copyGrayscaleLsbBuffers();

    // Pass 3: MSB buffer - mark LIGHT AND DARK gray (XTH value 1 or 2)
    // In LUT: 0 bit = apply gray effect, 1 bit = untouched
    renderer.clearScreen(0x00);
    for (uint16_t y = 0; y < pageHeight; y++) {
      for (uint16_t x = 0; x < pageWidth; x++) {
        const uint8_t pv = getPixelValue(x, y);
        if (pv == 1 || pv == 2) {  // Dark grey or Light grey
          renderer.drawPixel(x, y, false);
        }
      }
    }
    renderer.copyGrayscaleMsbBuffers();

    // Display grayscale overlay
    renderer.displayGrayBuffer();

    // Pass 4: Re-render BW to framebuffer (restore for next frame, instead of restoreBwBuffer)
    renderer.clearScreen();
    for (uint16_t y = 0; y < pageHeight; y++) {
      for (uint16_t x = 0; x < pageWidth; x++) {
        if (getPixelValue(x, y) >= 1) {
          renderer.drawPixel(x, y, true);
        }
      }
    }

    // Cleanup grayscale buffers with current frame buffer
    renderer.cleanupGrayscaleWithFrameBuffer();

    free(pageBuffer);

    LOG_DBG("XTR", "Rendered page %lu/%lu (2-bit grayscale)", currentPage + 1, xtc->getPageCount());
    openGate.markPageRendered();
    return;
  } else {
    // 1-bit mode: 8 pixels per byte, MSB first
    const size_t srcRowBytes = (pageWidth + 7) / 8;  // 60 bytes for 480 width

    for (uint16_t srcY = 0; srcY < maxSrcY; srcY++) {
      const size_t srcRowStart = srcY * srcRowBytes;

      for (uint16_t srcX = 0; srcX < pageWidth; srcX++) {
        // Read source pixel (MSB first, bit 7 = leftmost pixel)
        const size_t srcByte = srcRowStart + srcX / 8;
        const size_t srcBit = 7 - (srcX % 8);
        const bool isBlack = !((pageBuffer[srcByte] >> srcBit) & 1);  // XTC: 0 = black, 1 = white

        if (isBlack) {
          renderer.drawPixel(srcX, srcY, true);
        }
      }
    }
  }
  // White pixels are already cleared by clearScreen()

  free(pageBuffer);

  // Each call paints only when the mode puts a bar on that edge.
  renderStatusBarOverlay(StatusBarOverlayPosition::Top);
  renderStatusBarOverlay(StatusBarOverlayPosition::Bottom);

  // Display with appropriate refresh
  if (pagesUntilFullRefresh <= 1) {
    renderer.displayBuffer(HalDisplay::HALF_REFRESH);
    pagesUntilFullRefresh = SETTINGS.getRefreshFrequency();
  } else {
    renderer.displayBuffer();
    pagesUntilFullRefresh--;
  }

  LOG_DBG("XTR", "Rendered page %lu/%lu (%u-bit)", currentPage + 1, xtc->getPageCount(), bitDepth);
  openGate.markPageRendered();
}

void XtcReaderActivity::saveProgress() const {
  FsFile f;
  if (Storage.openFileForWrite("XTR", xtc->getCachePath() + "/progress.bin", f)) {
    uint8_t data[4];
    data[0] = currentPage & 0xFF;
    data[1] = (currentPage >> 8) & 0xFF;
    data[2] = (currentPage >> 16) & 0xFF;
    data[3] = (currentPage >> 24) & 0xFF;
    f.write(data, 4);
    f.close();
  }

  const uint32_t pageCount = xtc->getPageCount();
  if (pageCount > 0) {
    const auto progressPercent = static_cast<int8_t>(100u * currentPage / pageCount);
    RECENT_BOOKS.updateProgress(xtc->getPath(), progressPercent);
  }
}

void XtcReaderActivity::loadProgress() {
  FsFile f;
  if (Storage.openFileForRead("XTR", xtc->getCachePath() + "/progress.bin", f)) {
    uint8_t data[4];
    if (f.read(data, 4) == 4) {
      currentPage = data[0] | (data[1] << 8) | (data[2] << 16) | (data[3] << 24);
      LOG_DBG("XTR", "Loaded progress: page %lu", currentPage);

      // Validate page number
      if (currentPage >= xtc->getPageCount()) {
        currentPage = 0;
      }
    }
    f.close();
  }
}

ScreenshotInfo XtcReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Xtc;
  if (xtc) {
    const std::string t = xtc->getTitle();
    snprintf(info.title, sizeof(info.title), "%s", t.c_str());
    const uint32_t pageCount = xtc->getPageCount();
    info.totalPages = pageCount;
    // Clamp to last valid page to avoid sentinel value (currentPage == pageCount)
    uint32_t clampedPage = (pageCount > 0 && currentPage >= pageCount) ? pageCount - 1 : currentPage;
    info.progressPercent = pageCount > 0 ? xtc->calculateProgress(clampedPage) : 0;
    info.endProgressPercent = info.progressPercent;  // XTC counts the visible page as read
    info.currentPage = static_cast<int>(clampedPage) + 1;
  } else {
    info.currentPage = currentPage + 1;
  }
  return info;
}
