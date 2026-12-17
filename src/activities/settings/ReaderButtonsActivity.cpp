#include "ReaderButtonsActivity.h"

#include <GfxRenderer.h>
#include <HalGPIO.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "ReaderControlsActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace {
// Portrait positions, permille along an edge, read off the button-hint
// placement in BaseTheme (drawSideButtonHints, the power hint) on an 800px
// tall screen: the X4's stacked side keys at 345-505, its Power box above
// them; the X3 / X4 Pro keys one per side at 155-235.
constexpr int16_t kStackedUpPos = 480;
constexpr int16_t kStackedDownPos = 580;
// The Picco's side keys sit lower: 100 px (of 800) further down than the X4's.
constexpr int16_t kPiccoSideKeyShift = 125;
constexpr int16_t kPairedSidePos = 245;
constexpr int16_t kPowerSideC3Pos = 205;
constexpr int16_t kPowerSideTouchPos = 120;
constexpr int16_t kPowerTopX3Pos = 850;     // top-right corner
constexpr int16_t kPowerTopOtherPos = 625;  // EEGO A4: around x=300 of 480
constexpr int16_t kFrontPos[4] = {125, 375, 625, 875};
// The slide switch: low on the left edge.
constexpr int16_t kSlideSwitchPos = 850;

// Nub drawn outside the outline where a button sits.
constexpr int kNubDepth = 6;
constexpr int kNubLength = 40;
constexpr int kOutlineStroke = 2;
constexpr int kOutlineRadius = 18;
constexpr int kGroupPad = 6;
constexpr int kGroupGap = 8;
constexpr int kGroupRadius = 6;
constexpr int kHighlightInset = 3;
// Gap between the outline and the groups inside it.
constexpr int kInnerInset = 26;
// The routed lines' distance in from the outline (see layout's moved groups).
constexpr int kLaneOuter = 7;
constexpr int kLaneInner = 18;
// Routed lines are thicker than the short ones, so each can be followed.
constexpr int kLaneStroke = 2;
// A top or bottom row of groups sits this far in from the outline, clear of
// the routed lines and the nubs.
constexpr int kRowLift = 24;
// Bigger than the chips elsewhere: these rows are the whole screen's content.
constexpr int kFont = UI_10_FONT_ID;
}  // namespace

void ReaderButtonsActivity::onEnter() {
  buildButtons();
  ReaderMapActivity::onEnter();
}

void ReaderButtonsActivity::buildButtons() {
  auto& s = SETTINGS;
  buttonCount = 0;
  auto add = [this](const Button& b) {
    if (buttonCount < kMaxButtons) buttons[buttonCount++] = b;
  };

#if !FREEINK_CAP_TOUCH
  // The four front buttons along the bottom, in the physical order the user's
  // remap gives them (mapLabels hands back the logical tags left to right).
  static const char kBack[] = "B";
  static const char kConfirm[] = "C";
  static const char kLeft[] = "L";
  static const char kRight[] = "R";
  const auto order = mappedInput.mapLabels(kBack, kConfirm, kLeft, kRight, /*directional=*/false);
  const char* physical[4] = {order.btn1, order.btn2, order.btn3, order.btn4};
  for (int i = 0; i < 4; i++) {
    const char* tag = physical[i];
    if (tag == kBack) {
      add({StrId::STR_BACK, Edge::Bottom, kFrontPos[i], &s.readerShortPressBack, &s.readerLongPressBack, nullptr,
           StrId::STR_NONE_OPT});
    } else if (tag == kConfirm) {
      add({StrId::STR_CONFIRM, Edge::Bottom, kFrontPos[i], &s.readerShortPressConfirm, &s.readerLongPressConfirm,
           nullptr, StrId::STR_NONE_OPT});
    } else if (tag == kLeft) {
      add({StrId::STR_DIR_LEFT, Edge::Bottom, kFrontPos[i], &s.readerShortPressLeft, &s.readerLongPressLeft, nullptr,
           StrId::STR_NONE_OPT});
    } else if (tag == kRight) {
      add({StrId::STR_DIR_RIGHT, Edge::Bottom, kFrontPos[i], &s.readerShortPressRight, &s.readerLongPressRight, nullptr,
           StrId::STR_NONE_OPT});
    }
  }
#endif

  // Side keys: one per edge, or stacked on the right.
  if (gpio.sideKeysAreLeftRight()) {
    add({StrId::STR_BTN_SIDE_LEFT, Edge::Left, kPairedSidePos, &s.readerShortPressSideUp, &s.readerLongPressSideUp,
         nullptr, StrId::STR_NONE_OPT});
    add({StrId::STR_BTN_SIDE_RIGHT, Edge::Right, kPairedSidePos, &s.readerShortPressSideDown,
         &s.readerLongPressSideDown, nullptr, StrId::STR_NONE_OPT});
  } else {
#if FREEINK_DEVICE_PICCO
    constexpr int16_t shift = kPiccoSideKeyShift;
#else
    constexpr int16_t shift = 0;
#endif
    add({StrId::STR_BTN_SIDE_UP, Edge::Right, kStackedUpPos + shift, &s.readerShortPressSideUp,
         &s.readerLongPressSideUp, nullptr, StrId::STR_NONE_OPT});
    add({StrId::STR_BTN_SIDE_DOWN, Edge::Right, kStackedDownPos + shift, &s.readerShortPressSideDown,
         &s.readerLongPressSideDown, nullptr, StrId::STR_NONE_OPT});
  }

  // Power: its long press is always Sleep.
  if (gpio.powerKeyOnTopEdge()) {
    add({StrId::STR_BTN_POWER, Edge::Top, gpio.deviceIsX3() ? kPowerTopX3Pos : kPowerTopOtherPos,
         &s.readerShortPressPower, nullptr, nullptr, StrId::STR_SLEEP});
  } else {
#if FREEINK_CAP_TOUCH
    constexpr int16_t powerPos = kPowerSideTouchPos;
#else
    constexpr int16_t powerPos = kPowerSideC3Pos;
#endif
    add({StrId::STR_BTN_POWER, Edge::Right, powerPos, &s.readerShortPressPower, nullptr, nullptr, StrId::STR_SLEEP});
  }

  // Home key (X4 Pro pad): tap and double tap; its hold always opens the book
  // menu (CrossPointSettings::effectiveReaderLongPressHome).
  if (gpio.hasHomeKey()) {
    add({StrId::STR_HOME, Edge::Bottom, 500, &s.readerShortPressHome, nullptr, &s.readerDoubleTapHome,
         StrId::STR_READER_ACTION_OPEN_MENU});
  }
  // Slide switch (Picco): sets an on/off action by its position, so only the
  // switchable actions are offered (CrossPointSettings::isSwitchableReaderAction).
  if (gpio.hasToggleSwitch()) {
    add({StrId::STR_SLIDE_SWITCH, Edge::Left, kSlideSwitchPos, &s.readerSlideSwitch, nullptr, nullptr,
         StrId::STR_NONE_OPT, /*slide=*/true});
  }
  entryCount = 0;
  for (uint8_t i = 0; i < buttonCount && entryCount < kMaxSlots; i++) {
    if (buttons[i].slide) {
      chips[entryCount++] = {i, Press::Switch};
      continue;
    }
    chips[entryCount++] = {i, Press::Short};
    if (entryCount < kMaxSlots) chips[entryCount++] = {i, Press::Long};
    if (buttons[i].doubleField && entryCount < kMaxSlots) chips[entryCount++] = {i, Press::Double};
  }
  if (focusedSlot >= entryCount) focusedSlot = 0;
}

uint8_t* ReaderButtonsActivity::fieldFor(const Chip& c) const {
  const Button& b = buttons[c.button];
  switch (c.press) {
    case Press::Short:
    case Press::Switch:
      return b.shortField;
    case Press::Long:
      return b.longField;
    case Press::Double:
      return b.doubleField;
  }
  return nullptr;
}

void ReaderButtonsActivity::placed(const Button& b, Edge& edge, int& pos) const {
  // The portrait point on the outline, turned into the current orientation
  // (the inverse of GfxRenderer's rotateCoordinates, in permille).
  int px = 0;
  int py = 0;
  switch (b.edge) {
    case Edge::Left:
      px = 0, py = b.pos;
      break;
    case Edge::Right:
      px = 1000, py = b.pos;
      break;
    case Edge::Top:
      px = b.pos, py = 0;
      break;
    case Edge::Bottom:
      px = b.pos, py = 1000;
      break;
  }
  int lx = px;
  int ly = py;
  switch (renderer.getOrientation()) {
    case GfxRenderer::Portrait:
      break;
    case GfxRenderer::LandscapeClockwise:
      lx = 1000 - py, ly = px;
      break;
    case GfxRenderer::PortraitInverted:
      lx = 1000 - px, ly = 1000 - py;
      break;
    case GfxRenderer::LandscapeCounterClockwise:
      lx = py, ly = 1000 - px;
      break;
  }
  if (lx == 0) {
    edge = Edge::Left, pos = ly;
  } else if (lx == 1000) {
    edge = Edge::Right, pos = ly;
  } else if (ly == 0) {
    edge = Edge::Top, pos = lx;
  } else {
    edge = Edge::Bottom, pos = lx;
  }
}

const char* ReaderButtonsActivity::title() const { return tr(STR_READER_LAYER_BUTTONS); }

const char* ReaderButtonsActivity::hint() const { return tr(STR_BUTTONS_MAP_HINT); }

GestureMapActivity::Slot ReaderButtonsActivity::slot(const int) const {
  // Unused: render() lays the groups out itself.
  return {};
}

void ReaderButtonsActivity::rowParts(const int chip, const char*& press, const char*& action) const {
  const Chip& c = chips[chip];
  const uint8_t* field = fieldFor(c);
  action = field ? ReaderControlsActivity::actionName(static_cast<CrossPointSettings::READER_ACTION>(*field))
                 : I18N.get(buttons[c.button].fixedLong);
  switch (c.press) {
    case Press::Short:
      press = tr(STR_GESTURE_PRESS);
      return;
    case Press::Long:
      press = tr(STR_GESTURE_HOLD);
      return;
    case Press::Double:
      press = tr(STR_GESTURE_DOUBLE);
      return;
    case Press::Switch:
      press = tr(STR_ACTION);
      return;
  }
  press = "";
}

const char* ReaderButtonsActivity::slotLabel(const int index) const {
  static char buf[64];
  const char* press;
  const char* action;
  rowParts(index, press, action);
  snprintf(buf, sizeof(buf), "%s: %s", press, action);
  return buf;
}

void ReaderButtonsActivity::activateSlot(const int index) {
  const Chip& c = chips[index];
  uint8_t* field = fieldFor(c);
  if (!field) return;  // fixed hold
  if (c.press == Press::Switch) {
    pickAction(field, tr(STR_SLIDE_SWITCH), /*switchableOnly=*/true);
    return;
  }
  char heading[48];
  snprintf(heading, sizeof(heading), "%s %s", I18N.get(buttons[c.button].name),
           c.press == Press::Short  ? tr(STR_SHORT_PRESS)
           : c.press == Press::Long ? tr(STR_LONG_PRESS)
                                    : tr(STR_DOUBLE_TAP));
  pickAction(field, heading);
}

int ReaderButtonsActivity::rowsOf(const int button) const {
  if (buttons[button].slide) return 1;
  return buttons[button].doubleField ? 3 : 2;
}

int ReaderButtonsActivity::firstChipOf(const int button) const {
  int chip = 0;
  for (int i = 0; i < button; i++) chip += rowsOf(i);
  return chip;
}

void ReaderButtonsActivity::layout(Layout& l) const {
  // Full-width side groups first; only when a left one and a right one then
  // overlap are the two columns split (half width each, so more rows wrap and
  // the groups grow taller). The Picco's switch, low on the left, clears its
  // right column, which keeps the width.
  //
  // A top or bottom group that a side column still runs into (the X4 Pro's
  // home bar, under Power and the right key) is then moved to the left column
  // and the whole thing laid out again.
  const auto overlap = [](const Rect& p, const Rect& q) {
    return p.x < q.x + q.width && q.x < p.x + p.width && p.y < q.y + q.height + kGroupGap &&
           q.y < p.y + p.height + kGroupGap;
  };
  const auto sidesOverlap = [this, &l, &overlap]() {
    for (int a = 0; a < buttonCount; a++) {
      if (l.column[a] != Edge::Left) continue;
      for (int b = 0; b < buttonCount; b++) {
        if (l.column[b] == Edge::Right && overlap(l.groups[a], l.groups[b])) return true;
      }
    }
    return false;
  };
  const auto rowCollides = [this, &l, &overlap]() {
    for (int a = 0; a < buttonCount; a++) {
      if (l.column[a] != Edge::Top && l.column[a] != Edge::Bottom) continue;
      for (int b = 0; b < buttonCount; b++) {
        if (b != a && l.column[b] != l.column[a] && overlap(l.groups[a], l.groups[b])) return true;
      }
    }
    return false;
  };
  for (const bool moveRows : {false, true}) {
    layoutPass(l, false, moveRows);
    if (sidesOverlap()) layoutPass(l, true, moveRows);
    if (moveRows || !rowCollides()) return;
  }
}

void ReaderButtonsActivity::layoutPass(Layout& l, const bool splitSides, const bool moveRows) const {
  const Rect outline = outlineRect();
  const int lineH = renderer.getLineHeight(kFont);
  l.rowH = lineH + 2 * kRowPadY;
  l.titleH = lineH + kRowPadY;
  l.lineH = lineH;
  l.outline = outline;
  // Groups sit inside the outline, against the edge their button is on.
  l.area = Rect{outline.x + kInnerInset, outline.y + kInnerInset, std::max(0, outline.width - 2 * kInnerInset),
                std::max(0, outline.height - 2 * kInnerInset)};
  // Wide enough for "Press: Previous page", leaving the middle of the device.
  // A lone column (no split) may take more: the device is drawn in the
  // screen's shape, narrow in portrait, and wrapped rows make its groups too
  // tall to fit one above another.
  const int widest = splitSides ? 60 : 75;
  int sideW = std::min(l.area.width * widest / 100, std::max(l.area.width * 45 / 100, 200));

  // Which column each group goes in: its button's edge, except that a full
  // front row (four buttons along one edge, the X4's) hands its first two
  // (Back and Confirm on a stock layout) to the left column, so the other two
  // get the row's width. Their lines are routed round the inside of the
  // outline (render), so they never pass under another group.
  int pos[kMaxButtons] = {};
  int edgeCount[4] = {};
  for (int i = 0; i < buttonCount; i++) {
    Edge edge;
    placed(buttons[i], edge, pos[i]);
    l.column[i] = edge;
    l.lane[i] = -1;
    edgeCount[static_cast<int>(edge)]++;
  }
  for (const Edge row : {Edge::Bottom, Edge::Top}) {
    if (edgeCount[static_cast<int>(row)] != 4 || edgeCount[static_cast<int>(Edge::Left)] > 1) continue;
    int order[kMaxButtons];
    int n = 0;
    for (int i = 0; i < buttonCount; i++) {
      if (l.column[i] == row) order[n++] = i;
    }
    std::sort(order, order + n, [&pos](const int a, const int b) { return pos[a] < pos[b]; });
    for (int k = 0; k < 2; k++) {
      l.column[order[k]] = Edge::Left;
      l.lane[order[k]] = static_cast<int8_t>(k);
      l.laneFrom[order[k]] = row;
    }
    edgeCount[static_cast<int>(row)] -= 2;
    edgeCount[static_cast<int>(Edge::Left)] += 2;
    break;
  }
  // A lone top or bottom button with the side keys stacked on the right (the
  // EEGO A4's Power on top and home key below): its box would sit on top of
  // theirs, so it goes to the empty left column, routed round the inside of
  // the outline like the above. Both can go: the top one beside the first
  // right group (outer lane), the bottom one beside the last (inner lane).
  // With moveRows (see layout) it goes even when the left column is in use:
  // the X4 Pro's home bar, which otherwise sits under its right column.
  const bool leftWasEmpty = edgeCount[static_cast<int>(Edge::Left)] == 0;
  for (const Edge row : {Edge::Top, Edge::Bottom}) {
    if (edgeCount[static_cast<int>(row)] != 1 || !(leftWasEmpty || moveRows) ||
        edgeCount[static_cast<int>(Edge::Right)] == 0) {
      continue;
    }
    for (int i = 0; i < buttonCount; i++) {
      if (l.column[i] != row) continue;
      l.column[i] = Edge::Left;
      l.lane[i] = static_cast<int8_t>(row == Edge::Top ? 0 : 1);
      l.laneFrom[i] = row;
    }
    edgeCount[static_cast<int>(row)] = 0;
    edgeCount[static_cast<int>(Edge::Left)]++;
  }

  // Both side columns in use: split the width between them, a gap apart.
  if (splitSides && edgeCount[static_cast<int>(Edge::Left)] > 0 && edgeCount[static_cast<int>(Edge::Right)] > 0) {
    sideW = std::min(sideW, (l.area.width - kGroupGap) / 2);
  }
  l.sideW = sideW;

  for (int i = 0; i < buttonCount; i++) {
    const Edge col = l.column[i];
    int w = sideW;
    if (col == Edge::Top || col == Edge::Bottom) {
      // The row shared out evenly, a gap between groups.
      const int n = std::max(edgeCount[static_cast<int>(col)], 1);
      w = std::min(sideW, (l.area.width - (n - 1) * kGroupGap) / n);
      if (n == 2) w = (l.area.width - kGroupGap) / 2;
    }
#if FREEINK_DEVICE_PICCO
    // The Picco's Power, alone at the top of the right edge, gets the device's
    // whole width: half of the narrow portrait outline wraps every row.
    if (buttons[i].name == StrId::STR_BTN_POWER && (col == Edge::Left || col == Edge::Right)) w = l.area.width;
#endif
    // Wrap the group's rows when any of them would not fit on one line.
    l.wrapped[i] = false;
    const int first = firstChipOf(i);
    for (int r = 0; r < rowsOf(i); r++) {
      if (renderer.getTextWidth(kFont, slotLabel(first + r)) > w - 2 * kGroupPad) l.wrapped[i] = true;
    }
    const int h = l.titleH + rowsOf(i) * l.rowHeight(i) + 2 * kGroupPad;
    Rect& g = l.groups[i];
    switch (col) {
      case Edge::Left:
        g = Rect{l.area.x, toY(outline, pos[i]) - h / 2, w, h};
        break;
      case Edge::Right:
        g = Rect{l.area.x + l.area.width - w, toY(outline, pos[i]) - h / 2, w, h};
        break;
      case Edge::Top:
        g = Rect{toX(outline, pos[i]) - w / 2, l.area.y + kRowLift, w, h};
        break;
      case Edge::Bottom:
        g = Rect{toX(outline, pos[i]) - w / 2, l.area.y + l.area.height - h - kRowLift, w, h};
        break;
    }
  }

  // Pushes apart the groups of one column: down/right from the start, then
  // back from the end.
  const auto spread = [this, &l](const Edge e) {
    const bool vertical = e == Edge::Left || e == Edge::Right;
    int order[kMaxButtons];
    int n = 0;
    for (int i = 0; i < buttonCount; i++) {
      if (l.column[i] == e) order[n++] = i;
    }
    std::sort(order, order + n, [&l, vertical](const int a, const int b) {
      return vertical ? l.groups[a].y < l.groups[b].y : l.groups[a].x < l.groups[b].x;
    });
    int lo = vertical ? l.area.y : l.area.x;
    int hi = vertical ? l.area.y + l.area.height : l.area.x + l.area.width;
    if (vertical && n > 0) {
      // Side groups stay clear of the top and bottom rows of groups above or
      // below them; a row group off to the other side (the X3's Power, top
      // right) leaves this column its height.
      int colX0 = l.groups[order[0]].x;
      int colX1 = colX0 + l.groups[order[0]].width;
      for (int k = 1; k < n; k++) {
        colX0 = std::min(colX0, l.groups[order[k]].x);
        colX1 = std::max(colX1, l.groups[order[k]].x + l.groups[order[k]].width);
      }
      for (int i = 0; i < buttonCount; i++) {
        const Rect& g = l.groups[i];
        if (g.x >= colX1 || g.x + g.width <= colX0) continue;
        if (l.column[i] == Edge::Top) lo = std::max(lo, g.y + g.height + kGroupGap);
        if (l.column[i] == Edge::Bottom) hi = std::min(hi, g.y - kGroupGap);
      }
    }
    int cursor = lo;
    for (int k = 0; k < n; k++) {
      Rect& g = l.groups[order[k]];
      int& at = vertical ? g.y : g.x;
      at = std::max(at, cursor);
      cursor = at + (vertical ? g.height : g.width) + kGroupGap;
    }
    cursor = hi;
    for (int k = n - 1; k >= 0; k--) {
      Rect& g = l.groups[order[k]];
      int& at = vertical ? g.y : g.x;
      const int size = vertical ? g.height : g.width;
      at = std::min(at, cursor - size);
      cursor = at - kGroupGap;
    }
    // A column too tall for the space: keep its first group clear of the help
    // text above the device and let the overflow run off the bottom instead.
    if (n > 0) {
      Rect& first = l.groups[order[0]];
      const int deficit = lo - (vertical ? first.y : first.x);
      if (deficit > 0) {
        for (int k = 0; k < n; k++) (vertical ? l.groups[order[k]].y : l.groups[order[k]].x) += deficit;
      }
    }
  };
  spread(Edge::Top);
  spread(Edge::Bottom);
  spread(Edge::Right);

  // The moved groups line up with the right column: the first beside its
  // top group, the second beside its bottom one, so the screen reads as a grid.
  int firstRight = -1;
  int lastRight = -1;
  for (int i = 0; i < buttonCount; i++) {
    if (l.column[i] != Edge::Right) continue;
    if (firstRight < 0 || l.groups[i].y < l.groups[firstRight].y) firstRight = i;
    if (lastRight < 0 || l.groups[i].y > l.groups[lastRight].y) lastRight = i;
  }
  for (int i = 0; i < buttonCount; i++) {
    if (l.lane[i] < 0 || firstRight < 0) continue;
    l.groups[i].y = l.groups[l.lane[i] == 0 ? firstRight : lastRight].y;
  }
  spread(Edge::Left);
}

int ReaderButtonsActivity::neighbour(const int direction) const {
  if (focusedSlot < 0 || focusedSlot >= chipCount) return chipCount > 0 ? 0 : -1;
  const Rect& cur = chipRects[focusedSlot];
  const int cx = cur.x + cur.width / 2;
  const int cy = cur.y + cur.height / 2;
  int best = -1;
  long bestScore = 0;
  for (int i = 0; i < chipCount; i++) {
    if (i == focusedSlot) continue;
    const Rect& c = chipRects[i];
    const int x = c.x + c.width / 2;
    const int y = c.y + c.height / 2;
    long score;
    if (direction <= 1) {
      // Up/Down: the nearest row above/below in the same column.
      const bool sameColumn = x >= cur.x && x < cur.x + cur.width;
      if (!sameColumn || (direction == 0 ? y >= cy : y <= cy)) continue;
      score = std::abs(y - cy);
    } else {
      // Left/Right: the nearest row level with this one in the next column over.
      if (direction == 2 ? x >= cur.x : x < cur.x + cur.width) continue;
      score = static_cast<long>(std::abs(y - cy)) * 4 + std::abs(x - cx);
    }
    if (best < 0 || score < bestScore) {
      best = i;
      bestScore = score;
    }
  }
  return best;
}

void ReaderButtonsActivity::loop() {
  // Keys move round the grid by position rather than in list order.
  using B = MappedInputManager::Button;
  int direction = -1;
  if (mappedInput.wasReleased(B::Up)) direction = 0;
  if (mappedInput.wasReleased(B::Down)) direction = 1;
  if (mappedInput.wasReleased(B::Left)) direction = 2;
  if (mappedInput.wasReleased(B::Right)) direction = 3;
  if (direction >= 0) {
    const int next = neighbour(direction);
    if (next >= 0 && next != focusedSlot) {
      focusedSlot = next;
      requestUpdate();
    }
    return;
  }
  ReaderMapActivity::loop();
}

void ReaderButtonsActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  renderer.clearScreen();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, title());
  const int helpTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int hintLineH = renderer.getLineHeight(SMALL_FONT_ID);
  const auto hintLines = wrapHint();
  for (size_t i = 0; i < hintLines.size(); i++) {
    GUI.drawHelpText(renderer, Rect{0, helpTop + static_cast<int>(i) * hintLineH, pageWidth, hintLineH},
                     hintLines[i].c_str());
  }

  Layout l;
  layout(l);
  const Rect& o = l.outline;
  renderer.drawRoundedRect(o.x, o.y, o.width, o.height, kOutlineStroke, kOutlineRadius, true);

  chipCount = 0;
  for (int i = 0; i < buttonCount; i++) {
    Edge edge;
    int pos;
    placed(buttons[i], edge, pos);
    const Rect& g = l.groups[i];

    // The button: a nub on the outline, and a line from it to its group.
    int nubX = 0;
    int nubY = 0;
    switch (edge) {
      case Edge::Left:
        nubX = o.x - kNubDepth, nubY = toY(o, pos);
        renderer.fillRect(o.x - kNubDepth, nubY - kNubLength / 2, kNubDepth, kNubLength, true);
        break;
      case Edge::Right:
        nubX = o.x + o.width + kNubDepth, nubY = toY(o, pos);
        renderer.fillRect(o.x + o.width, nubY - kNubLength / 2, kNubDepth, kNubLength, true);
        break;
      case Edge::Top:
        nubX = toX(o, pos), nubY = o.y - kNubDepth;
        renderer.fillRect(nubX - kNubLength / 2, o.y - kNubDepth, kNubLength, kNubDepth, true);
        break;
      case Edge::Bottom:
        nubX = toX(o, pos), nubY = o.y + o.height + kNubDepth;
        renderer.fillRect(nubX - kNubLength / 2, o.y + o.height, kNubLength, kNubDepth, true);
        break;
    }
    const int titleY = g.y + kGroupPad + l.titleH / 2;
    if (l.lane[i] >= 0) {
      // A group moved off its edge: along the gap inside that edge to the left
      // side, up (or down) that side, then across into the group. The outer
      // lane goes to the group further away, so the two lines never cross.
      const int off = l.lane[i] == 0 ? kLaneOuter : kLaneInner;
      const int sideX = o.x + off;
      const int edgeY = l.laneFrom[i] == Edge::Bottom ? o.y + o.height - off : o.y + off;
      renderer.drawLine(nubX, nubY, nubX, edgeY, kLaneStroke, true);
      renderer.drawLine(nubX, edgeY, sideX, edgeY, kLaneStroke, true);
      renderer.drawLine(sideX, edgeY, sideX, titleY, kLaneStroke, true);
      renderer.drawLine(sideX, titleY, g.x, titleY, kLaneStroke, true);
    } else {
      // Right angles only, turning in the gap between the outline and the
      // group, so a line never runs under a box: out from the nub, along the
      // gap to level with the group, then into the group's near side.
      switch (edge) {
        case Edge::Left:
        case Edge::Right: {
          const int nearX = edge == Edge::Left ? g.x : g.x + g.width;
          const int turnX = (nubX + nearX) / 2;
          const int endY = std::clamp(nubY, g.y + kGroupRadius, g.y + g.height - kGroupRadius);
          renderer.drawLine(nubX, nubY, turnX, nubY, 1, true);
          renderer.drawLine(turnX, nubY, turnX, endY, 1, true);
          renderer.drawLine(turnX, endY, nearX, endY, 1, true);
          break;
        }
        case Edge::Top:
        case Edge::Bottom: {
          const int nearY = edge == Edge::Top ? g.y : g.y + g.height;
          const int turnY = (nubY + nearY) / 2;
          const int endX = std::clamp(nubX, g.x + kGroupRadius, g.x + g.width - kGroupRadius);
          renderer.drawLine(nubX, nubY, nubX, turnY, 1, true);
          renderer.drawLine(nubX, turnY, endX, turnY, 1, true);
          renderer.drawLine(endX, turnY, endX, nearY, 1, true);
          break;
        }
      }
    }

    // The group: a box with the button's name, then one row per press.
    renderer.fillRoundedRect(g.x, g.y, g.width, g.height, kGroupRadius, Color::White);
    renderer.drawRoundedRect(g.x, g.y, g.width, g.height, 1, kGroupRadius, true);
    const int textX = g.x + kGroupPad;
    const int textW = g.width - 2 * kGroupPad;
    const std::string name = renderer.truncatedText(kFont, I18N.get(buttons[i].name), textW, EpdFontFamily::BOLD);
    renderer.drawText(kFont, textX, g.y + kGroupPad, name.c_str(), true, EpdFontFamily::BOLD);

    const int first = firstChipOf(i);
    const int rowH = l.rowHeight(i);
    for (int r = 0; r < rowsOf(i); r++) {
      const int chip = first + r;
      const int rowY = g.y + kGroupPad + l.titleH + r * rowH;
      // The selected row is filled, as list selections are elsewhere.
      const bool selected = chip == focusedSlot;
      if (selected) {
        renderer.fillRoundedRect(g.x + kHighlightInset, rowY, g.width - 2 * kHighlightInset, rowH, kGroupRadius,
                                 Color::Black);
      }
      if (l.wrapped[i]) {
        // "Press:" on one line, the action under it.
        const char* press;
        const char* action;
        rowParts(chip, press, action);
        char head[24];
        snprintf(head, sizeof(head), "%s:", press);
        renderer.drawText(kFont, textX, rowY + kRowPadY, head, !selected);
        const std::string shown = renderer.truncatedText(kFont, action, textW, EpdFontFamily::REGULAR);
        renderer.drawText(kFont, textX, rowY + kRowPadY + l.lineH, shown.c_str(), !selected);
      } else {
        const std::string label = renderer.truncatedText(kFont, slotLabel(chip), textW, EpdFontFamily::REGULAR);
        renderer.drawText(kFont, textX, rowY + kRowPadY, label.c_str(), !selected);
      }
      if (chip < kMaxSlots) {
        chipRects[chip] = Rect{g.x, rowY, g.width, rowH};
        chipCount = std::max(chipCount, chip + 1);
      }
    }
  }

  const auto hints = mappedInput.mapLabels(tr(STR_SAVE_AND_BACK), tr(STR_CHANGE), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, hints.btn1, hints.btn2, hints.btn3, hints.btn4);
  drawOverlay();
  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
