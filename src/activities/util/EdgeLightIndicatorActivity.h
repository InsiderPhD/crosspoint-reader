#pragma once

// Derives FREEINK_CAP_FRONTLIGHT, which the fence below needs.
#include <BoardConfig.h>

#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT

#include <cstdint>

#include "activities/Activity.h"
#include "components/themes/BaseTheme.h"

/**
 * On-screen feedback for the edge light drag (SETTINGS.edgeLightGestures): a
 * narrow card on the edge being dragged, with the level's name, its percentage
 * and a vertical bar filled to it, the same bar the light panel's side card
 * draws.
 *
 * Display only. The main loop sets the light (applyEdgeLightDrag) and pushes
 * this when a drag engages; it repaints whenever the level it shows is out of
 * date and closes itself once the finger lifts. Drawn over whatever the
 * framebuffer holds, like the light panel, so the screen beneath repaints
 * properly on pop. One fast refresh per repaint, and the render task coalesces
 * requests, so a quick drag costs a refresh per panel update, not per sample.
 */
class EdgeLightIndicatorActivity final : public Activity {
 public:
  EdgeLightIndicatorActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const bool warmth)
      : Activity("EdgeLightIndicator", renderer, mappedInput), warmth(warmth) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Opened over the reader, it must not cost a connected page turner.
  bool keepsBluetoothActive() const override;

 private:
  uint8_t level() const;

  const bool warmth;  // false = brightness
  Rect card{};
  Rect track{};
  // Last level painted (or requested); 0xFF before the first paint.
  uint8_t shownLevel = 0xFF;
};

#endif  // FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
