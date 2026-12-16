#pragma once

#include <cstdint>

#include "CrossPointSettings.h"
#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

struct Rect;

/**
 * Settings > Controls > Reader Controls: what each control does on the reading
 * page, one layer at a time. The board decides the layers: Taps and Swipes on
 * a touch board, Buttons everywhere, Switch on a board with a slide switch,
 * and Custom Combos, then (touch) Hold Action Applies to Tap Zones. Taps, Swipes and Buttons open a map of the device
 * (ReaderTapsActivity, ReaderSwipesActivity, ReaderButtonsActivity); Switch
 * opens the action picker for it directly, offering only on/off actions.
 *
 * Edge swipes are not here: they are Edge Swipe Actions on every screen, the
 * reading page included.
 */
class ReaderControlsActivity final : public Activity {
 public:
  explicit ReaderControlsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ReaderControls", renderer, mappedInput) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handlesDirectTouch() const override { return true; }

  // Returns the localized action name for a READER_ACTION enum value. Public + static so
  // the reader and the layer screens can reuse it.
  static const char* actionName(CrossPointSettings::READER_ACTION action);

 private:
  // HoldZones is a setting, not a layer: "Hold Action Applies to Tap Zones".
  enum class Layer : uint8_t { Taps, Swipes, Buttons, Switch, Combos, HoldZones };
  Rect listRect() const;
  const char* layerTitle(Layer layer) const;
  const char* layerValue(Layer layer) const;
  void openLayer(Layer layer);
  void pickSwitchAction();

  Layer layers[6] = {};
  uint8_t layerCount = 0;
  uint8_t selectedRow = 0;
  // Set by the Switch picker and the Hold Zones toggle, the edits made on
  // this screen itself.
  bool isDirty = false;
  bool escapeRefused = false;
  ButtonNavigator buttonNavigator;
};
