#pragma once

#include <cstdint>

#include "CrossPointSettings.h"
#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

struct Rect;

/**
 * Settings > Controls > Reader Controls: what each control does on the reading
 * page, one layer at a time. The board decides the layers: Taps and Swipes on
 * a touch board, Buttons everywhere, and Custom Combos. Taps, Swipes and
 * Buttons open a map of the device (ReaderTapsActivity, ReaderSwipesActivity,
 * ReaderButtonsActivity, which also has the slide switch on a board with one).
 *
 * Edge swipes are not here: they are Gestures on every screen, the reading
 * page included. Hold Zones is on the Taps map.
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
  enum class Layer : uint8_t { Taps, Swipes, Buttons, Combos };
  Rect listRect() const;
  const char* layerTitle(Layer layer) const;
  const char* layerValue(Layer layer) const;
  void openLayer(Layer layer);

  Layer layers[4] = {};
  uint8_t layerCount = 0;
  uint8_t selectedRow = 0;
  // Set when leaving had to restore a way out of a book (ensureReaderEscape).
  bool isDirty = false;
  ButtonNavigator buttonNavigator;
};
