#pragma once

#include <cstdint>

#include "ReaderMapActivity.h"

/**
 * Reader Controls > Taps (touch boards): the reading page's three tap zones on
 * a map of the device, drawn in the screen's shape. A chip above it switches the axis the zones are cut
 * along (left/right or top/bottom), and the two dotted dividers can be dragged
 * to resize the zones. Each zone has a Tap chip and, while Hold Zones
 * is on, a Hold chip; that switch is a chip below the map, and
 * while it is off a Hold Action chip under it picks the word gesture a hold does instead. Fields:
 * CrossPointSettings::readerTapZoneLayout, readerTapZoneSplitStart/End,
 * readerTap*, readerHold*, readerHoldMode / readerHoldWordMode.
 */
class ReaderTapsActivity final : public ReaderMapActivity {
 public:
  explicit ReaderTapsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : ReaderMapActivity("ReaderTaps", renderer, mappedInput) {}

  void onEnter() override;
  void loop() override;

 protected:
  const char* title() const override;
  const char* hint() const override;
  int slotCount() const override { return entryCount; }
  Slot slot(int index) const override;
  const char* slotLabel(int index) const override;
  void activateSlot(int index) override;
  void drawBackdrop(const Rect& outline) const override;

 private:
  enum class Chip : uint8_t { Zones, Tap, Hold, HoldZones, HoldMode };
  struct Entry {
    Chip chip;
    uint8_t zone;  // 0..2 for Tap/Hold
  };
  // Zones, 3 taps, 3 holds, Hold Zones, Hold Action. Rebuilt on entry and
  // when Hold Zones flips.
  Entry chips[8] = {};
  uint8_t entryCount = 0;
  void rebuildChips();

  // The divider under the finger (0: start, 1: end), or -1 when not dragging.
  int8_t dragDivider = -1;
  // Percent along the zone axis for a screen point.
  int percentAt(int x, int y) const;
  // Zone boundaries in permille of the outline: 0, start, end, 1000.
  void bounds(int16_t (&edges)[4]) const;
};
