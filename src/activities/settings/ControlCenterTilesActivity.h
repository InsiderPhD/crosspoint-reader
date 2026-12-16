#pragma once

#include <cstdint>

#include "CrossPointSettings.h"
#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

struct Rect;

// Show/hide picker for the Control Center's quick-action tiles
// (SETTINGS.controlCenterTiles). One row per tile this board can show, in the
// panel's order (the first seven on by default, the rest opt-in); Confirm toggles it, Back saves once if anything
// changed. A hidden tile only leaves the panel: its action stays in the reader menu and the Reader Controls lists.
class ControlCenterTilesActivity final : public Activity {
 public:
  explicit ControlCenterTilesActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ControlCenterTiles", renderer, mappedInput) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handlesDirectTouch() const override { return true; }

 private:
  ButtonNavigator buttonNavigator;
  // CC_TILE_* of each row, filled in onEnter() (Edge only on touch boards).
  uint8_t rows[CrossPointSettings::CC_TILE_COUNT] = {};
  int rowCount = 0;
  int selectedIndex = 0;
  uint32_t tilesOnEnter = 0;

  void toggle(int index);
  Rect listRect() const;
};
