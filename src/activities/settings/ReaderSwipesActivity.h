#pragma once

#include "ReaderMapActivity.h"

/**
 * Reader Controls > Swipes (touch boards): what a swipe up, down, left or right
 * does on the reading page (CrossPointSettings::readerSwipeAction, the four
 * plain directions), drawn as arrows out from the middle of the device. A
 * swipe that starts at an edge is not one of these: it runs that edge's Edge
 * Swipe Action, which the reader cannot rebind, and a note says so.
 *
 * An empty slot does nothing (MappedInputManager drops an unbound swipe on the
 * reading page), and its chip says None.
 */
class ReaderSwipesActivity final : public ReaderMapActivity {
 public:
  explicit ReaderSwipesActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : ReaderMapActivity("ReaderSwipes", renderer, mappedInput) {}

 protected:
  const char* title() const override;
  int slotCount() const override { return 4; }
  Slot slot(int index) const override;
  const char* slotLabel(int index) const override;
  void activateSlot(int index) override;
  void drawBackdrop(const Rect& outline) const override;
};
