#pragma once

#include <I18n.h>

#include <cstdint>

#include "ReaderMapActivity.h"

/**
 * Reader Controls > Buttons: this board's physical buttons on a map of the
 * device, drawn smaller to leave room around it. Each button has a group on
 * its own side of the device, joined to it by a line: the button's name, then
 * a row per press (Press, Hold and, where the board has it, Double), the
 * selected one filled. A row opens the reader action picker; a fixed
 * hold (Power: Sleep, the home key: book menu) is shown but opens nothing. A
 * board with a slide switch has it on the left edge, near the bottom, with a
 * single row: the on/off action its position sets. Positions come
 * from the same per-board facts the button hints use
 * (HalGPIO::sideKeysAreLeftRight, powerKeyOnTopEdge, hasHomeKey) and follow
 * the screen's orientation.
 */
class ReaderButtonsActivity final : public ReaderMapActivity {
 public:
  explicit ReaderButtonsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : ReaderMapActivity("ReaderButtons", renderer, mappedInput) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 protected:
  const char* title() const override;
  const char* hint() const override;
  int slotCount() const override { return entryCount; }
  Slot slot(int index) const override;
  const char* slotLabel(int index) const override;
  void activateSlot(int index) override;

 private:
  enum class Edge : uint8_t { Left, Right, Top, Bottom };
  struct Button {
    StrId name;
    Edge edge;    // portrait edge the button sits on
    int16_t pos;  // permille along that edge (top to bottom, left to right)
    uint8_t* shortField;
    uint8_t* longField;    // nullptr when the long press is fixed
    uint8_t* doubleField;  // nullptr when the board has no double press for it
    StrId fixedLong;       // label for a fixed long press
    // The slide switch: one row (Press::Switch), its action in shortField.
    bool slide = false;
  };
  // Four front buttons, two side keys, Power, home key, slide switch at most.
  static constexpr int kMaxButtons = 9;
  Button buttons[kMaxButtons] = {};
  uint8_t buttonCount = 0;
  // One chip per press a button has: Press, Hold, Double; the slide switch's
  // one row.
  enum class Press : uint8_t { Short, Long, Double, Switch };
  struct Chip {
    uint8_t button;
    Press press;
  };
  Chip chips[kMaxSlots] = {};
  uint8_t entryCount = 0;
  void buildButtons();
  int rowsOf(int button) const;
  int firstChipOf(int button) const;

  struct Layout {
    Rect area;     // between the hint line and the button hints, full width
    Rect outline;  // the device, inset for the groups around it
    Rect groups[kMaxButtons];
    int sideW = 0;
    int groupH = 0;
    int rowH = 0;
    int titleH = 0;
    int lineH = 0;
    // A group too narrow for "Press: Previous page" puts the press on one
    // line and the action under it.
    bool wrapped[kMaxButtons] = {};
    // The column a group is laid out in, which can differ from its button's
    // edge (a full front row hands two groups to the left column).
    Edge column[kMaxButtons] = {};
    // For a moved group: its routing lane (0 outer, 1 inner) and the edge its
    // button is on; -1 for a group beside its own button.
    int8_t lane[kMaxButtons] = {};
    Edge laneFrom[kMaxButtons] = {};
    int rowHeight(int button) const { return wrapped[button] ? 2 * lineH + 2 * kRowPadY : rowH; }
  };
  void layout(Layout& l) const;
  // One layout; splitSides halves the side columns' width so both fit, and
  // moveRows sends a lone top or bottom group to the left column even when
  // that column is in use (it would otherwise sit under a side column).
  void layoutPass(Layout& l, bool splitSides, bool moveRows) const;
  // The chip next to the focused one in a direction (0 up, 1 down, 2 left,
  // 3 right) on the last render's grid, or -1 for none.
  int neighbour(int direction) const;
  // A row's two halves: "Press" and the action it runs.
  void rowParts(int chip, const char*& press, const char*& action) const;
  static constexpr int kRowPadY = 5;
  uint8_t* fieldFor(const Chip& c) const;
  // Where a button sits in the current orientation.
  void placed(const Button& b, Edge& edge, int& pos) const;
};
