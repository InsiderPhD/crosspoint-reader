/**
 * XtcReaderActivity.h
 *
 * XTC ebook reader activity for CrossPoint Reader
 * Displays pre-rendered XTC pages on e-ink display
 */

#pragma once

#include <Xtc.h>

#include <string>
#include <utility>

#include "CrossPointSettings.h"
#include "ReaderActivity.h"
#include "activities/Activity.h"
#include "util/ReaderCombos.h"

class XtcReaderActivity final : public Activity {
  std::shared_ptr<Xtc> xtc;

  uint32_t currentPage = 0;
  int pagesUntilFullRefresh = 0;
  unsigned long readingSpeedLastTurnMs = 0UL;
  uint16_t readingSpeedAtEnter = 0;  // saveReadingSpeedIfChanged() compares against this on exit
  unsigned long readingSessionStartMs = 0UL;
  uint32_t sessionPageTurns = 0;
  // Custom combos (chords); see EpubReaderActivity for the ordering rule.
  ReaderCombos readerCombos;
  bool longPressBackFired = false;
  bool longPressLeftFired = false;
  bool longPressRightFired = false;
  bool longPressPageBackFired = false;
  bool longPressPageForwardFired = false;

  enum class StatusBarOverlayPosition { Bottom, Top };
  struct StatusBarInfo {
    int currentPage;
    int pageCount;
    std::string bookTitle;
    std::string chapterTitle;
  };

  // Remembers this book as the one to wake into, once a page has rendered.
  RenderedBookGate openGate;
  // renderLockHeld: true from onExit(), which already runs under the RenderLock.
  void rememberBookOnceRendered(bool renderLockHeld);

  void renderPage();
  void renderStatusBarOverlay(StatusBarOverlayPosition position) const;
  StatusBarInfo getStatusBarInfo() const;
  void saveProgress() const;
  void loadProgress();
  bool executeReaderAction(CrossPointSettings::READER_ACTION action);
  // See EpubReaderActivity::dispatchingSwipe.
  uint8_t dispatchingSwipe = CrossPointSettings::READER_SWIPE_COUNT;

 public:
  explicit XtcReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::unique_ptr<Xtc> xtc)
      : Activity("XtcReader", renderer, mappedInput), xtc(std::move(xtc)) {}
  void onEnter() override;
  void onExit() override;
  void onResume() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool isReaderActivity() const override { return true; }
  // Dispatches tap zones and home-key actions itself (X4 Pro).
  bool consumesTouchInput() const override { return true; }
  bool dispatchesReaderSwipes() const override { return true; }
  ScreenshotInfo getScreenshotInfo() const override;
};
