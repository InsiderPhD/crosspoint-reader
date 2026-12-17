#pragma once

#include <BluetoothHIDManager.h>
#include <CrossPointSettings.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalTiltSensor.h>
#include <Logging.h>
#include <esp_heap_caps.h>

#include "MappedInputManager.h"
#include "activities/RenderLock.h"

namespace ReaderUtils {

constexpr unsigned long GO_HOME_MS = 1000;
constexpr int FOOTNOTE_HINT_HEIGHT = 20;

// A section build's peak demand is one 32KB CONTIGUOUS malloc for the inflate
// ring buffer (InflateReader::init), plus working room for the parser and file
// buffers. Free bytes are never the constraint here — the largest contiguous
// block is. Measured on hardware: 96KB free with a 27KB largest block fails.
constexpr size_t SECTION_BUILD_INFLATE_BYTES = 32768;
constexpr size_t SECTION_BUILD_HEADROOM_BYTES = 8192;
constexpr size_t SECTION_BUILD_REQUIRED_BLOCK = SECTION_BUILD_INFLATE_BYTES + SECTION_BUILD_HEADROOM_BYTES;
// A build also bleeds the heap through hundreds of small allocations (parsed
// words, SD-font advance tables, per-page block data) that no single-block
// check models. Measured on hardware: a bionic + SD-font rebuild starting at
// 58KB total free aborted mid-parse (ParsedText::addWord), so demand real
// cumulative headroom before declaring that a build "fits".
constexpr size_t SECTION_BUILD_REQUIRED_FREE_TOTAL = 64 * 1024;

inline size_t largestFreeBlock() { return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_DEFAULT); }

/** True when a section build would fit right now without freeing anything. */
inline bool sectionBuildFitsNow() {
  return largestFreeBlock() >= SECTION_BUILD_REQUIRED_BLOCK &&
         heap_caps_get_free_size(MALLOC_CAP_8BIT | MALLOC_CAP_DEFAULT) >= SECTION_BUILD_REQUIRED_FREE_TOTAL;
}

inline void applyOrientation(GfxRenderer& renderer, const uint8_t orientation) {
  switch (orientation) {
    case CrossPointSettings::ORIENTATION::PORTRAIT:
      renderer.setOrientation(GfxRenderer::Orientation::Portrait);
      break;
    case CrossPointSettings::ORIENTATION::LANDSCAPE_CW:
      renderer.setOrientation(GfxRenderer::Orientation::LandscapeClockwise);
      break;
    case CrossPointSettings::ORIENTATION::INVERTED:
      renderer.setOrientation(GfxRenderer::Orientation::PortraitInverted);
      break;
    case CrossPointSettings::ORIENTATION::LANDSCAPE_CCW:
      renderer.setOrientation(GfxRenderer::Orientation::LandscapeCounterClockwise);
      break;
    default:
      break;
  }
}

// The same layout turned upside down: Portrait <-> Inverted, Landscape CW <->
// Landscape CCW. An out-of-range value is returned unchanged.
constexpr uint8_t flippedOrientation(const uint8_t orientation) {
  switch (orientation) {
    case CrossPointSettings::ORIENTATION::PORTRAIT:
      return CrossPointSettings::ORIENTATION::INVERTED;
    case CrossPointSettings::ORIENTATION::INVERTED:
      return CrossPointSettings::ORIENTATION::PORTRAIT;
    case CrossPointSettings::ORIENTATION::LANDSCAPE_CW:
      return CrossPointSettings::ORIENTATION::LANDSCAPE_CCW;
    case CrossPointSettings::ORIENTATION::LANDSCAPE_CCW:
      return CrossPointSettings::ORIENTATION::LANDSCAPE_CW;
    default:
      return orientation;
  }
}
static_assert(flippedOrientation(CrossPointSettings::PORTRAIT) == CrossPointSettings::INVERTED &&
              flippedOrientation(CrossPointSettings::LANDSCAPE_CW) == CrossPointSettings::LANDSCAPE_CCW &&
              flippedOrientation(flippedOrientation(CrossPointSettings::LANDSCAPE_CCW)) ==
                  CrossPointSettings::LANDSCAPE_CCW);

// Tilt page turn for this frame. Both sensor getters consume their event, so
// both are read even when the first fires: under Next Page Only a second
// direction must not stay pending and turn another page a frame later.
struct TiltPageTurn {
  bool prev;
  bool next;
};
inline TiltPageTurn detectTiltPageTurn() {
  const bool forward = halTiltSensor.wasTiltedForward();
  const bool back = halTiltSensor.wasTiltedBack();
  if (!SETTINGS.tiltPageTurn) return {false, false};
  const bool nextOnly = SETTINGS.tiltNextPageOnly != 0;
  return {back && !nextOnly, forward || (back && nextOnly)};
}

// A tap-zone action the Disable Page-Turn Gestures pause swallows: only the page
// turns themselves, so a zone bound to the menu (or anything else) still works.
inline bool pageTurnTapPaused(const uint8_t action) {
  return SETTINGS.disablePageTurnGestures && (action == CrossPointSettings::READER_ACTION_PAGE_FORWARD ||
                                              action == CrossPointSettings::READER_ACTION_PAGE_BACK);
}

// Flips the pause; returns the new state. Saved because it is a deliberate
// toggle (one write per press, never per page).
inline bool togglePageTurnGestures() {
  SETTINGS.disablePageTurnGestures = SETTINGS.disablePageTurnGestures ? 0 : 1;
  SETTINGS.saveToFile();
  LOG_INF("READER", "Page-turn gestures %s", SETTINGS.disablePageTurnGestures ? "paused" : "resumed");
  return SETTINGS.disablePageTurnGestures != 0;
}

struct PageTurnResult {
  bool prev;
  bool next;
  bool fromTilt;
};

/**
 * The footnote display mode a section build/load should actually use.
 *
 * Single point of truth on purpose. footnoteDisplay is a section-cache key
 * (Section.cpp compares it on load and stamps the *requested* value into the
 * header), so the build, the load and the render-time checks must all derive it
 * the same way. Disagreement means either a layout that expects footnotes the
 * build omitted, or a chapter cached as "footnotes on" that contains none and
 * never invalidates.
 *
 * This briefly excluded on-page footnotes whenever a BLE remote was paired, back
 * when the footnote table was a single ~35KB contiguous allocation (32 entries
 * each carrying an inline char[1024]) — bigger than the inflate dictionary, and
 * the allocation that aborted builds. That table is now a packed pool with a
 * 12KB largest block, comfortably under the 32KB inflate buffer that dominates a
 * build, so the exclusion no longer earned its cost and was removed.
 */
inline uint8_t effectiveFootnoteDisplay() {
  // Bionic reading makes section builds meaningfully heavier (bold advance
  // tables to fetch, per-word split data to compute and store), and on-page
  // footnotes stack the pre-scan's second inflate reader plus the 12KB body
  // pool on top — the combination aborted a build on-device (ParsedText::
  // addWord, 2026-07-23). With bionic on, footnotes fall back to the
  // reader-menu list; the stored preference is untouched and takes effect
  // again as soon as bionic is switched off. Both values feed the section
  // cache validation, so the downgrade rebuilds consistently.
  if (SETTINGS.bionicReading) return CrossPointSettings::FOOTNOTE_IN_MENU;
  return SETTINGS.footnoteDisplay;
}

/** True when footnotes should be laid out on the page for this build/render. */
inline bool footnotesOnPage() { return effectiveFootnoteDisplay() == CrossPointSettings::FOOTNOTE_ON_PAGE; }

inline bool allowLongPressChapterSkip() {
  // BLE remote presses are injected as pulses, so their hold duration is always
  // meaningless. Keep chapter-skip semantics for the local hardware buttons only.
  return SETTINGS.longPressChapterSkip && !BluetoothHIDManager::getInstance().hadRecentRemoteInput();
}

inline PageTurnResult detectPageTurn(const MappedInputManager& input) {
  const bool usePress = !allowLongPressChapterSkip();
  const auto tilt = detectTiltPageTurn();
  const bool tiltNext = tilt.next;
  const bool tiltPrev = tilt.prev;
#if FREEINK_CAP_TOUCH
  // X4 Pro: logical Left/Right are the side keys — the same physical keys as
  // PageBack/PageForward — so counting them here would double-match one press.
  // Swipe up/down (logical Up/Down) act as prev/next instead, matching the
  // Left/Right action-slot defaults in the EPUB reader. No orientation swap:
  // the swipe direction transform already tracks the screen.
  const auto prevButton = MappedInputManager::Button::Up;
  const auto nextButton = MappedInputManager::Button::Down;
  // Screen taps page too (TXT has no per-action dispatcher, so the zone
  // mapping is fixed here: left = prev, right = next, middle unused).
  const auto tapZone = input.wasTapZone();
  const bool tapPrev = tapZone == MappedInputManager::TapZone::Left && !SETTINGS.disablePageTurnGestures;
  const bool tapNext = tapZone == MappedInputManager::TapZone::Right && !SETTINGS.disablePageTurnGestures;
#else
  const bool tapPrev = false;
  const bool tapNext = false;
  const bool swapFront =
      SETTINGS.frontButtonFollowOrientation && (SETTINGS.orientation == CrossPointSettings::INVERTED ||
                                                SETTINGS.orientation == CrossPointSettings::LANDSCAPE_CCW);
  const auto prevButton = swapFront ? MappedInputManager::Button::Right : MappedInputManager::Button::Left;
  const auto nextButton = swapFront ? MappedInputManager::Button::Left : MappedInputManager::Button::Right;
#endif
  const bool prev =
      tiltPrev || tapPrev ||
      (usePress ? (input.wasPressed(MappedInputManager::Button::PageBack) || input.wasPressed(prevButton))
                : (input.wasReleased(MappedInputManager::Button::PageBack) || input.wasReleased(prevButton)));
  const bool powerTurn = SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::PAGE_TURN &&
                         input.wasReleased(MappedInputManager::Button::Power);
  const bool next = tiltNext || tapNext ||
                    (usePress ? (input.wasPressed(MappedInputManager::Button::PageForward) || powerTurn ||
                                 input.wasPressed(nextButton))
                              : (input.wasReleased(MappedInputManager::Button::PageForward) || powerTurn ||
                                 input.wasReleased(nextButton)));
  return {prev, next, tiltPrev || tiltNext};
}

// If the user has Power short-press mapped to FORCE_REFRESH and Power was just released,
// half-refresh the e-ink screen. Used by the reader activities; the global main loop no
// longer handles Power so the setting's scope stays reader-only (Power in list activities
// opens the sort menu).
inline bool detectAndApplyForceRefresh(const MappedInputManager& input, const GfxRenderer& renderer) {
  if (SETTINGS.shortPwrBtn != CrossPointSettings::SHORT_PWRBTN::FORCE_REFRESH) return false;
  if (!input.wasReleased(MappedInputManager::Button::Power)) return false;
  LOG_DBG("READER", "Manual screen refresh triggered");
  renderer.displayBuffer(HalDisplay::HALF_REFRESH);
  return true;
}

// The reader settings that decide how much text a page holds. Seconds per page
// learned under one layout say little about another, so a change here relearns
// the pace quickly instead of dragging the old average along for ~15 turns
// (CrossInk f5c462e37d keeps a per-book layout signature; ours is one global
// pace, so the signature only speeds the first samples up).
inline uint32_t readingPaceLayoutSignature() {
  uint32_t sig = 2166136261u;
  for (const uint32_t v :
       {static_cast<uint32_t>(SETTINGS.fontFamily), static_cast<uint32_t>(SETTINGS.fontSize),
        static_cast<uint32_t>(SETTINGS.lineSpacing), static_cast<uint32_t>(SETTINGS.screenMargin),
        static_cast<uint32_t>(SETTINGS.orientation), static_cast<uint32_t>(SETTINGS.extraParagraphSpacing)}) {
    sig = (sig ^ v) * 16777619u;
  }
  return sig;
}

// Called on each user-initiated page turn to update the rolling reading speed estimate.
// lastTurnMs should be a per-activity member initialised to 0.
inline void updateReadingSpeed(unsigned long& lastTurnMs) {
  // Session-local: a boot starts from the persisted average either way.
  static uint32_t paceLayoutSignature = 0;
  static uint8_t fastSamplesLeft = 0;
  const uint32_t signature = readingPaceLayoutSignature();
  if (signature != paceLayoutSignature) {
    if (paceLayoutSignature != 0) fastSamplesLeft = 4;  // relearn; the old estimate stays visible meanwhile
    paceLayoutSignature = signature;
  }
  const unsigned long now = millis();
  if (lastTurnMs > 0) {
    const unsigned long elapsed = now - lastTurnMs;
    // Only count if between 2s and 5 minutes — ignores idle gaps and accidental taps
    if (elapsed >= 2000UL && elapsed <= 300000UL) {
      const uint16_t secsPerPage = static_cast<uint16_t>(elapsed / 1000UL);
      if (SETTINGS.readingSpeedSecondsPerPage == 0) {
        SETTINGS.readingSpeedSecondsPerPage = secsPerPage;
      } else {
        // Exponential moving average, alpha = 0.15; 0.5 for the first turns after a layout change.
        const float alpha = fastSamplesLeft > 0 ? 0.5f : 0.15f;
        if (fastSamplesLeft > 0) fastSamplesLeft--;
        SETTINGS.readingSpeedSecondsPerPage =
            static_cast<uint16_t>((1.0f - alpha) * static_cast<float>(SETTINGS.readingSpeedSecondsPerPage) +
                                  alpha * static_cast<float>(secsPerPage));
      }
    }
  }
  lastTurnMs = now;
}

// Reader exit: the reading-speed estimate is the only setting a reading session
// changes on its own, so settings.json is rewritten (~300 ms on the X3) only when
// that estimate moved since the reader opened. speedAtEnter is the value
// snapshotted in onEnter(). Integer EMA steps often round back to the same value.
inline void saveReadingSpeedIfChanged(const uint16_t speedAtEnter) {
  if (SETTINGS.readingSpeedSecondsPerPage == speedAtEnter) return;
  SETTINGS.saveToFile();
}

inline void displayWithRefreshCycle(const GfxRenderer& renderer, int& pagesUntilFullRefresh) {
  if (pagesUntilFullRefresh <= 1) {
    renderer.displayBuffer(HalDisplay::HALF_REFRESH);
    pagesUntilFullRefresh = SETTINGS.getRefreshFrequency();
  } else {
    renderer.displayBuffer();
    pagesUntilFullRefresh--;
  }
}

// displayWithRefreshCycle() for a page whose grey pass follows. On a panel that paints the B/W base
// and the greys together (EEGO A4) the base is only handed to the driver. Returns true in that
// case: nothing is on the panel until displayGrayBuffer(), or cleanupGrayscaleWithFrameBuffer()
// when the grey pass is dropped, which paints the base alone.
inline bool displayGrayBaseWithRefreshCycle(const GfxRenderer& renderer, int& pagesUntilFullRefresh) {
  const bool scrub = pagesUntilFullRefresh <= 1;
  if (!display.combinesGrayscaleBase() ||
      !renderer.displayGrayscaleBase(HalDisplay::GrayscaleMode::Overlay,
                                     scrub ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH)) {
    displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
    return false;
  }
  pagesUntilFullRefresh = scrub ? SETTINGS.getRefreshFrequency() : pagesUntilFullRefresh - 1;
  return true;
}

// Held while a book page is painted (HalDisplay::setReaderRefresh). Not in dark mode: the readers
// invert the framebuffer themselves, so the driver cannot tell, and it would drive the whole black
// background at full length on every turn.
struct ReaderRefreshScope {
  ReaderRefreshScope() { display.setReaderRefresh(!SETTINGS.darkMode); }
  ~ReaderRefreshScope() {
    display.setOverlayFullTone(false);
    display.setReaderRefresh(false);
  }
  ReaderRefreshScope(const ReaderRefreshScope&) = delete;
  ReaderRefreshScope& operator=(const ReaderRefreshScope&) = delete;
};

// displayWithRefreshCycle() through the two-call split: the waveform is started and the
// caller runs CPU-only work before renderer.completeDisplay(). Same cadence bookkeeping.
inline void triggerWithRefreshCycle(const GfxRenderer& renderer, int& pagesUntilFullRefresh) {
  if (pagesUntilFullRefresh <= 1) {
    renderer.triggerDisplay(HalDisplay::HALF_REFRESH);
    pagesUntilFullRefresh = SETTINGS.getRefreshFrequency();
  } else {
    renderer.triggerDisplay();
    pagesUntilFullRefresh--;
  }
}

// A page turn is certain and its refresh will follow: start the panel's power-on now, on the
// main task, so the X3's PON ramp (~70-130 ms) runs under the page load and render instead of
// ahead of the refresh (the render's displayStart drains it). A no-op while the rails are up
// (the X3 keeps them up between pages unless the fading fix or the idle power-off took them)
// or a refresh is pending, and on drivers without a prewarm (the S3 boards). The command goes
// out on the display bus, so it is only sent while the render task is idle: a Try-lock that
// does not take means a render is in flight and will pay the PON itself.
inline void prewarmPanelForTurn(const GfxRenderer& renderer) {
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return;
  if (renderer.prewarmPowerOn()) LOG_DBG("READER", "Panel power-on started ahead of the turn");
}

// Grayscale anti-aliasing pass. Renders content twice (LSB + MSB) to build
// the grayscale buffer. Only the content callback is re-rendered — status bars
// and other overlays should be drawn before calling this.
// Kept as a template to avoid std::function overhead; instantiated once per reader type.
template <typename RenderFn>
void renderAntiAliased(GfxRenderer& renderer, RenderFn&& renderFn) {
  if (!renderer.storeBwBuffer()) {
    LOG_ERR("READER", "Failed to store BW buffer for anti-aliasing");
    // The page may still be waiting in the driver for this pass (displayGrayBaseWithRefreshCycle).
    if (display.combinesGrayscaleBase()) renderer.cleanupGrayscaleWithFrameBuffer();
    return;
  }

  renderer.clearScreen(0x00);
  renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
  renderFn();
  renderer.copyGrayscaleLsbBuffers();

  renderer.clearScreen(0x00);
  renderer.setRenderMode(GfxRenderer::GRAYSCALE_MSB);
  renderFn();
  renderer.copyGrayscaleMsbBuffers();

  renderer.displayGrayBuffer();
  renderer.setRenderMode(GfxRenderer::BW);

  renderer.restoreBwBuffer();
}

}  // namespace ReaderUtils

// Shared by all reader activities: saves APP_STATE and enters deep sleep.
// Defined in EpubReaderActivity.cpp; declared here so other readers can call it.
void enterDeepSleepFromReaderAction();
