#pragma once

#include "GestureMapActivity.h"

/**
 * Settings > Controls > Gestures (touch boards): what a swipe in from
 * each screen edge does on every screen (CrossPointSettings::edgeSwipeLeft and
 * friends), drawn as a map of the device with a chip on each edge. On a board
 * with a frontlight, chips along the left and right edges switch Edge Swipe
 * Light Control (edgeLightGestures). Back must stay on some edge, so leaving
 * puts it on the left edge when none has it (CrossPointSettings::ensureEdgeBack).
 * Settings are saved once, on exit, and only if something changed.
 */
class EdgeSwipeActionsActivity final : public GestureMapActivity {
 public:
  explicit EdgeSwipeActionsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : GestureMapActivity("EdgeSwipeActions", renderer, mappedInput) {}

  void onEnter() override;

 protected:
  const char* title() const override;
  const char* hint() const override;
  int slotCount() const override;
  Slot slot(int index) const override;
  const char* slotLabel(int index) const override;
  void activateSlot(int index) override;
  void onBack() override;

 private:
  void pickEdgeAction(int edge);
  bool isDirty = false;
};
