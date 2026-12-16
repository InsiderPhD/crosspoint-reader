#include "ReaderTapsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "ReaderControlsActivity.h"

namespace {
using S = CrossPointSettings;

// A touch this close to a divider (pixels across it) grabs it.
constexpr int kGrabSlop = 16;
constexpr int kDash = 6;
constexpr int kDashGap = 6;
constexpr int kDividerInset = 4;
// The solid grip drawn on each divider's middle, so it reads as draggable.
constexpr int kGripLength = 36;
constexpr int kGripWidth = 5;

bool bands() { return SETTINGS.readerTapZoneLayout == S::TAP_ZONES_TOP_BOTTOM; }

uint8_t* tapField(const uint8_t zone) {
  switch (zone) {
    case 0:
      return &SETTINGS.readerTapLeft;
    case 1:
      return &SETTINGS.readerTapMiddle;
    default:
      return &SETTINGS.readerTapRight;
  }
}

uint8_t* holdField(const uint8_t zone) {
  switch (zone) {
    case 0:
      return &SETTINGS.readerHoldLeft;
    case 1:
      return &SETTINGS.readerHoldMiddle;
    default:
      return &SETTINGS.readerHoldRight;
  }
}

// The picker headings, named for the axis in force (the slots do not move,
// see MappedInputManager::TapZone).
const char* tapTitle(const uint8_t zone) {
  if (zone == 1) return tr(STR_TAP_MIDDLE);
  if (zone == 0) return bands() ? tr(STR_TAP_TOP) : tr(STR_TAP_LEFT);
  return bands() ? tr(STR_TAP_BOTTOM) : tr(STR_TAP_RIGHT);
}
const char* holdTitle(const uint8_t zone) {
  if (zone == 1) return tr(STR_HOLD_MIDDLE);
  if (zone == 0) return bands() ? tr(STR_HOLD_TOP) : tr(STR_HOLD_LEFT);
  return bands() ? tr(STR_HOLD_BOTTOM) : tr(STR_HOLD_RIGHT);
}

const char* holdWordModeName() {
  switch (static_cast<S::READER_HOLD_MODE>(SETTINGS.holdWordMode())) {
    case S::READER_HOLD_DICTIONARY:
      return tr(STR_DICTIONARY);
    case S::READER_HOLD_HIGHLIGHT:
      return tr(STR_HOLD_ACTION_HIGHLIGHT);
    case S::READER_HOLD_SELECT:
      return tr(STR_HOLD_ACTION_SELECT);
    case S::READER_HOLD_ASK:
      return tr(STR_ASK);
    case S::READER_HOLD_LOOKUP_HIGHLIGHT:
    case S::READER_HOLD_SHORTCUT:
    case S::READER_HOLD_MODE_COUNT:
      break;
  }
  return tr(STR_HOLD_ACTION_LOOKUP_HIGHLIGHT);
}

const char* actionLabel(const uint8_t action) {
  return ReaderControlsActivity::actionName(static_cast<S::READER_ACTION>(action));
}
}  // namespace

void ReaderTapsActivity::onEnter() {
  dragDivider = -1;
  rebuildChips();
  ReaderMapActivity::onEnter();
}

void ReaderTapsActivity::rebuildChips() {
  entryCount = 0;
  chips[entryCount++] = {Chip::Zones, 0};
  const bool holds = SETTINGS.holdZonesOn();
  for (uint8_t zone = 0; zone < 3; zone++) {
    chips[entryCount++] = {Chip::Tap, zone};
    // With the zones' own holds off a hold is a word gesture: the per-zone
    // actions do not apply, so their chips would be dead. Their values are kept.
    if (holds) chips[entryCount++] = {Chip::Hold, zone};
  }
  if (!holds) chips[entryCount++] = {Chip::HoldMode, 0};
  if (focusedSlot >= entryCount) focusedSlot = entryCount - 1;
}

const char* ReaderTapsActivity::title() const { return tr(STR_READER_LAYER_TAPS); }

const char* ReaderTapsActivity::hint() const { return tr(STR_TAPS_MAP_HINT); }

void ReaderTapsActivity::bounds(int16_t (&edges)[4]) const {
  int start;
  int end;
  SETTINGS.tapZoneSplits(start, end);
  edges[0] = 0;
  edges[1] = static_cast<int16_t>(start * 10);
  edges[2] = static_cast<int16_t>(end * 10);
  edges[3] = 1000;
}

int ReaderTapsActivity::percentAt(const int x, const int y) const {
  const Rect outline = outlineRect();
  if (bands()) return outline.height > 0 ? (y - outline.y) * 100 / outline.height : 50;
  return outline.width > 0 ? (x - outline.x) * 100 / outline.width : 50;
}

void ReaderTapsActivity::loop() {
#if FREEINK_CAP_TOUCH
  int x = 0;
  int y = 0;
  if (dragDivider >= 0) {
    // Follow the finger until it lifts. Returning here also keeps the lift
    // from landing as a tap on whatever chip is under the finger now.
    if (!mappedInput.heldTouchPoint(x, y)) {
      dragDivider = -1;
      requestUpdate();
      return;
    }
    constexpr int minGap = S::TAP_ZONE_MIN_PERCENT;
    const int p = percentAt(x, y);
    int start;
    int end;
    SETTINGS.tapZoneSplits(start, end);
    if (dragDivider == 0) {
      start = std::clamp(p, minGap, end - minGap);
    } else {
      end = std::clamp(p, start + minGap, 100 - minGap);
    }
    if (start != SETTINGS.readerTapZoneSplitStart || end != SETTINGS.readerTapZoneSplitEnd) {
      SETTINGS.readerTapZoneSplitStart = static_cast<uint8_t>(start);
      SETTINGS.readerTapZoneSplitEnd = static_cast<uint8_t>(end);
      isDirty = true;  // written once, on exit
      requestUpdate();
    }
    return;
  }

  if (mappedInput.wasTouchDownPoint(x, y)) {
    const Rect outline = outlineRect();
    const bool inside =
        x >= outline.x && x < outline.x + outline.width && y >= outline.y && y < outline.y + outline.height;
    if (inside) {
      int16_t edges[4];
      bounds(edges);
      for (int8_t d = 0; d < 2; d++) {
        const int at = bands() ? toY(outline, edges[d + 1]) : toX(outline, edges[d + 1]);
        const int across = bands() ? y : x;
        if (std::abs(across - at) <= kGrabSlop) {
          dragDivider = d;
          return;
        }
      }
    }
  }
#endif
  ReaderMapActivity::loop();
}

GestureMapActivity::Slot ReaderTapsActivity::slot(const int index) const {
  const Entry& e = chips[index];
  switch (e.chip) {
    case Chip::Zones:
      return {500, 70, Align::Center, Cue::None, 0, 0, 0, 0, 800};
    case Chip::HoldMode:
      return {500, 930, Align::Center, Cue::None, 0, 0, 0, 0, 800};
    case Chip::Tap:
    case Chip::Hold:
      break;
  }
  int16_t edges[4];
  bounds(edges);
  const auto mid = static_cast<int16_t>((edges[e.zone] + edges[e.zone + 1]) / 2);
  const auto span = static_cast<int16_t>(edges[e.zone + 1] - edges[e.zone]);
  const bool tap = e.chip == Chip::Tap;
  if (bands()) {
    // One band per zone: Tap on the left half, Hold on the right, a ring for the tap.
    if (tap) return {290, mid, Align::Center, Cue::Tap, 45, mid, 0, 0, 420};
    return {710, mid, Align::Center, Cue::None, 0, 0, 0, 0, 420};
  }
  // One column per zone: a ring, the Tap chip under it, the Hold chip lower.
  const auto maxW = static_cast<int16_t>(std::max<int>(span - 20, 100));
  if (tap) return {mid, 420, Align::Center, Cue::Tap, mid, 340, 0, 0, maxW};
  return {mid, 580, Align::Center, Cue::None, 0, 0, 0, 0, maxW};
}

const char* ReaderTapsActivity::slotLabel(const int index) const {
  static char buf[64];
  const Entry& e = chips[index];
  switch (e.chip) {
    case Chip::Zones:
      snprintf(buf, sizeof(buf), "%s: %s", tr(STR_TAP_ZONES),
               bands() ? tr(STR_TAP_ZONES_TOP_BOTTOM) : tr(STR_TAP_ZONES_SIDES));
      return buf;
    case Chip::HoldMode:
      snprintf(buf, sizeof(buf), "%s: %s", tr(STR_HOLD_ACTION), holdWordModeName());
      return buf;
    case Chip::Tap:
      snprintf(buf, sizeof(buf), "%s: %s", tr(STR_GESTURE_TAP), actionLabel(*tapField(e.zone)));
      return buf;
    case Chip::Hold:
      snprintf(buf, sizeof(buf), "%s: %s", tr(STR_GESTURE_HOLD), actionLabel(*holdField(e.zone)));
      return buf;
  }
  return "";
}

void ReaderTapsActivity::activateSlot(const int index) {
  const Entry e = chips[index];
  switch (e.chip) {
    case Chip::Zones:
      // Two values: flips in place, and the map redraws with the new zones.
      SETTINGS.readerTapZoneLayout = bands() ? S::TAP_ZONES_SIDES : S::TAP_ZONES_TOP_BOTTOM;
      isDirty = true;
      return;
    case Chip::HoldMode:
      // Cycled in place through the word gestures.
      SETTINGS.cycleHoldWordMode();
      isDirty = true;
      return;
    case Chip::Tap:
      pickAction(tapField(e.zone), tapTitle(e.zone));
      return;
    case Chip::Hold:
      pickAction(holdField(e.zone), holdTitle(e.zone));
      return;
  }
}

void ReaderTapsActivity::drawBackdrop(const Rect& outline) const {
  // Dashed dividers between the three zones, along the axis in force, each
  // with a solid grip on its middle (thicker while it is being dragged).
  int16_t edges[4];
  bounds(edges);
  for (int d = 0; d < 2; d++) {
    const int permille = edges[d + 1];
    const int grip = d == dragDivider ? kGripWidth + 4 : kGripWidth;
    if (bands()) {
      const int y = toY(outline, permille);
      const int end = outline.x + outline.width - kDividerInset;
      for (int x = outline.x + kDividerInset; x < end; x += kDash + kDashGap) {
        renderer.fillRect(x, y, std::min(kDash, end - x), 1, true);
      }
      renderer.fillRect(outline.x + outline.width / 2 - kGripLength / 2, y - grip / 2, kGripLength, grip, true);
    } else {
      const int x = toX(outline, permille);
      const int end = outline.y + outline.height - kDividerInset;
      for (int y = outline.y + kDividerInset; y < end; y += kDash + kDashGap) {
        renderer.fillRect(x, y, 1, std::min(kDash, end - y), true);
      }
      renderer.fillRect(x - grip / 2, outline.y + outline.height / 2 - kGripLength / 2, grip, kGripLength, true);
    }
  }
}
