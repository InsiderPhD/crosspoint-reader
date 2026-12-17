#pragma once

#include <cstdint>
#include <string>
#include <vector>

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
  // A chip on the device, or in a row of its own just above or below it (a
  // setting of the map as a whole rather than a gesture on the device).
  enum class Place : uint8_t { Inside, Above, Below };

  // Coordinates are permille of the device outline (0..1000 on each axis).
  struct Slot {
    int16_t chipX, chipY;
    Align align;
    Cue cue;
    int16_t fromX, fromY, toX, toY;
    // Widest the chip may grow, in permille of the outline width; 0 for half.
    int16_t maxW = 0;
    // Above/Below: chipX/chipY and maxW are ignored; the chip, sized to its
    // text (at most the screen's content width), is centred in a row of its
    // own (in slot order), on one line.
    Place place = Place::Inside;
    // Inside: the band (permille, top to bottom) the chip is kept within when
    // it fits, e.g. its tap zone, so a divider never runs under it.
    int16_t bandTop = 0;
    int16_t bandBottom = 1000;
    // Above/Below: the whole row (Half::None), or its left or right half; a
    // Right slot shares the row of the Left slot just before it.
    enum class Half : uint8_t { None, Left, Right };
    Half half = Half::None;
    // Inside: the chip may be wider than the outline and run past its edges
    // (up to the screen's content width) rather than wrap; maxW is ignored.
    bool overflow = false;
    // Inside: a second row of the previous slot's box (its Hold under its
    // Tap): one outline round both, the rows as wide as the wider, and the
    // focused row filled, as the Buttons map draws a button's presses.
    bool stacked = false;
  };

  static constexpr int kMaxSlots = 16;

  virtual const char* title() const = 0;
  // The text under the title (up to two lines). Default: "Tap an option to change it".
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

  // Device outline, in the screen's aspect ratio, centred between the help
  // text and the bottom of the screen less a chip row per Above/Below slot.
  Rect outlineRect() const;
  int toX(const Rect& outline, int permille) const { return outline.x + outline.width * permille / 1000; }
  int toY(const Rect& outline, int permille) const { return outline.y + outline.height * permille / 1000; }

  // hint() wrapped to the help text's width, at most two lines.
  std::vector<std::string> wrapHint() const;

  int focusedSlot = 0;

  // Chip rects from the last render, for hit-testing taps. A subclass that
  // draws its own layout (render override) fills these itself.
  mutable Rect chipRects[kMaxSlots];
  mutable int chipCount = 0;

 private:
  int countPlace(Place place) const;
  int outsideRowHeight() const;
  void drawCue(const Rect& outline, const Slot& s) const;
  // row: for an Above/Below slot, its place among the slots on that side.
  // Card rows (a slot and the stacked one under it) pass minW, the wider row's
  // width; borderless, as the card's outline is drawn round both; under, the
  // row above (stacked row only); and extraH, the rows still to come, so the
  // first row's clamp keeps the whole card on the device.
  Rect drawChip(const Rect& outline, const Slot& s, const char* label, bool focused, int row, int minW = 0,
                bool borderless = false, const Rect* under = nullptr, int extraH = 0) const;
  // A chip's single-line width (text and padding), for sizing a card's rows.
  int chipWidth(const char* label) const;
  ButtonNavigator buttonNavigator;
};
