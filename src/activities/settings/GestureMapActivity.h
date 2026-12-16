#pragma once

#include <cstdint>

#include "activities/Activity.h"
#include "components/UITheme.h"
#include "util/ButtonNavigator.h"

/**
 * Base for the touch boards' gesture settings screens: an outline of the
 * device with one chip per gesture, placed where the gesture happens, each
 * labelled with what it does now. A tap on a chip (or Confirm on the focused
 * one) calls activateSlot(), which usually opens a picker.
 *
 * A subclass describes its slots in permille of the outline, so one layout
 * serves every screen size and orientation. Fixed capacity, no heap: the chip
 * rects of the last render are kept for hit-testing the next tap.
 */
class GestureMapActivity : public Activity {
 public:
  using Activity::Activity;

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handlesDirectTouch() const override { return true; }

 protected:
  // Where a chip sits relative to its anchor point.
  enum class Align : uint8_t { Center, Left, Right };
  // The cue drawn for a gesture: a line with a head at its end, both ends
  // for a drag that goes either way, a ring at the from point for a tap, or
  // nothing.
  enum class Cue : uint8_t { None, Arrow, DoubleArrow, Tap };

  // Coordinates are permille of the device outline (0..1000 on each axis).
  struct Slot {
    int16_t chipX, chipY;
    Align align;
    Cue cue;
    int16_t fromX, fromY, toX, toY;
    // Widest the chip may grow, in permille of the outline width; 0 for half.
    int16_t maxW = 0;
  };

  static constexpr int kMaxSlots = 16;

  virtual const char* title() const = 0;
  // The line under the title. Default: "Tap an option to change it".
  virtual const char* hint() const;
  virtual int slotCount() const = 0;
  virtual Slot slot(int index) const = 0;
  // What the chip reads: the gesture's current action. Valid until the next call.
  virtual const char* slotLabel(int index) const = 0;
  virtual void activateSlot(int index) = 0;
  // Back: write what changed and leave. Default just leaves.
  virtual void onBack() { finish(); }
  // Drawn after the outline and before the chips, e.g. tap-zone dividers.
  virtual void drawBackdrop(const Rect& outline) const { (void)outline; }
  // Drawn last, over everything, e.g. a popup. Default draws nothing.
  virtual void drawOverlay() {}

  // Device outline, between the help line and the bottom of the screen.
  Rect outlineRect() const;
  int toX(const Rect& outline, int permille) const { return outline.x + outline.width * permille / 1000; }
  int toY(const Rect& outline, int permille) const { return outline.y + outline.height * permille / 1000; }

  int focusedSlot = 0;

  // Chip rects from the last render, for hit-testing taps. A subclass that
  // draws its own layout (render override) fills these itself.
  mutable Rect chipRects[kMaxSlots];
  mutable int chipCount = 0;

 private:
  void drawCue(const Rect& outline, const Slot& s) const;
  Rect drawChip(const Rect& outline, const Slot& s, const char* label, bool focused) const;
  ButtonNavigator buttonNavigator;
};
