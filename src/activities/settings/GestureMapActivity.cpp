#include "GestureMapActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <cstring>
#include <string>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "fontIds.h"

namespace {
constexpr int kOutlineStroke = 2;
constexpr int kOutlineRadius = 18;
constexpr int kChipRadius = 8;
constexpr int kChipStroke = 2;
constexpr int kChipPadX = 10;
constexpr int kChipPadY = 6;
constexpr int kArrowHead = 7;  // half-width of an arrowhead, and its length
constexpr int kCueStroke = 2;
constexpr int kTapRing = 9;  // outer radius of a tap cue's ring
// A tap this far outside a chip still counts: chips are small for a finger.
constexpr int kTapSlop = 12;
// Chip labels: the size the Buttons map uses.
constexpr int kChipFont = UI_10_FONT_ID;

void drawHead(const GfxRenderer& r, const int tipX, const int tipY, const int dx, const int dy) {
  // dx/dy: unit direction the head points (axis-aligned).
  int xs[3];
  int ys[3];
  xs[0] = tipX;
  ys[0] = tipY;
  if (dx != 0) {
    xs[1] = xs[2] = tipX - dx * kArrowHead;
    ys[1] = tipY - kArrowHead;
    ys[2] = tipY + kArrowHead;
  } else {
    ys[1] = ys[2] = tipY - dy * kArrowHead;
    xs[1] = tipX - kArrowHead;
    xs[2] = tipX + kArrowHead;
  }
  r.fillPolygon(xs, ys, 3, true);
}
}  // namespace

void GestureMapActivity::onEnter() {
  Activity::onEnter();
  focusedSlot = 0;
  requestUpdate();
}

void GestureMapActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    onBack();
    return;
  }

  int x;
  int y;
  if (mappedInput.wasScreenTapped(x, y)) {
    // A direct hit first, then the slop: chips that touch (rows of a group)
    // must not steal each other's taps through the slop.
    for (const int slop : {0, kTapSlop}) {
      for (int i = 0; i < chipCount; i++) {
        const Rect& c = chipRects[i];
        if (x >= c.x - slop && x < c.x + c.width + slop && y >= c.y - slop && y < c.y + c.height + slop) {
          focusedSlot = i;
          activateSlot(i);
          requestUpdate();
          return;
        }
      }
    }
    return;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    if (focusedSlot < slotCount()) activateSlot(focusedSlot);
    requestUpdate();
    return;
  }

  buttonNavigator.onNextRelease([this] {
    focusedSlot = ButtonNavigator::nextIndex(focusedSlot, slotCount());
    requestUpdate();
  });
  buttonNavigator.onPreviousRelease([this] {
    focusedSlot = ButtonNavigator::previousIndex(focusedSlot, slotCount());
    requestUpdate();
  });
}

// Tapping is the only way the hint describes, so a board without touch (X4,
// X3) shows none and the map takes the line.
const char* GestureMapActivity::hint() const { return mappedInput.hasTouch() ? tr(STR_GESTURE_MAP_HINT) : ""; }

// The hint wrapped to the width drawHelpText allows, at most two lines: an
// explanation longer than one line (the Gestures map's) is not cut off.
std::vector<std::string> GestureMapActivity::wrapHint() const {
  const char* line = hint();
  if (!line || !line[0]) return {};
  const int maxW = renderer.getScreenWidth() - 2 * UITheme::getInstance().getMetrics().contentSidePadding;
  return renderer.wrappedText(SMALL_FONT_ID, line, maxW, 2);
}

int GestureMapActivity::countPlace(const Place place) const {
  const int count = std::min(slotCount(), kMaxSlots);
  int n = 0;
  for (int i = 0; i < count; i++) {
    // A right half shares the row its left half started.
    const Slot s = slot(i);
    if (s.place == place && s.half != Slot::Half::Right) n++;
  }
  return n;
}

// A one-line chip and the gap between it and the outline.
int GestureMapActivity::outsideRowHeight() const {
  return renderer.getLineHeight(kChipFont) + 2 * kChipPadY + UITheme::getInstance().getMetrics().verticalSpacing;
}

Rect GestureMapActivity::outlineRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int helpTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int hintLines = static_cast<int>(wrapHint().size());
  int top =
      hintLines > 0 ? helpTop + hintLines * renderer.getLineHeight(SMALL_FONT_ID) + metrics.verticalSpacing : helpTop;
  int bottom = renderer.getScreenHeight() - metrics.buttonHintsHeight - metrics.verticalSpacing;
  top += countPlace(Place::Above) * outsideRowHeight();
  bottom -= countPlace(Place::Below) * outsideRowHeight();
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  const int side = std::max(metrics.contentSidePadding, screenW / 16);
  int w = screenW - 2 * side;
  int h = std::max(0, bottom - top);
  if (screenW > 0 && screenH > 0) {
    // The device's shape: shrink whichever side is too long for the screen's
    // aspect ratio, and centre what is left in the space.
    if (w * screenH > h * screenW) {
      w = h * screenW / screenH;
    } else {
      const int fitH = w * screenH / screenW;
      top += (h - fitH) / 2;
      h = fitH;
    }
  }
  return Rect{(screenW - w) / 2, top, w, h};
}

void GestureMapActivity::drawCue(const Rect& outline, const Slot& s) const {
  if (s.cue == Cue::None) return;
  const int x1 = toX(outline, s.fromX);
  const int y1 = toY(outline, s.fromY);
  if (s.cue == Cue::Tap) {
    // A ring: a dot with its middle cleared.
    renderer.fillRoundedRect(x1 - kTapRing, y1 - kTapRing, 2 * kTapRing, 2 * kTapRing, kTapRing, Color::Black);
    constexpr int inner = kTapRing - 3;
    renderer.fillRoundedRect(x1 - inner, y1 - inner, 2 * inner, 2 * inner, inner, Color::White);
    return;
  }
  const int x2 = toX(outline, s.toX);
  const int y2 = toY(outline, s.toY);
  const int dx = (x2 > x1) - (x2 < x1);
  const int dy = (y2 > y1) - (y2 < y1);
  // Shaft stops short of each head so its square end does not poke past the tip.
  const int startX = s.cue == Cue::DoubleArrow ? x1 + dx * kArrowHead : x1;
  const int startY = s.cue == Cue::DoubleArrow ? y1 + dy * kArrowHead : y1;
  renderer.drawLine(startX, startY, x2 - dx * kArrowHead, y2 - dy * kArrowHead, kCueStroke, true);
  drawHead(renderer, x2, y2, dx, dy);
  if (s.cue == Cue::DoubleArrow) drawHead(renderer, x1, y1, -dx, -dy);
}

int GestureMapActivity::chipWidth(const char* label) const {
  return renderer.getTextWidth(kChipFont, label) + 2 * kChipPadX;
}

Rect GestureMapActivity::drawChip(const Rect& outline, const Slot& s, const char* label, const bool focused,
                                  const int row, const int minW, const bool borderless, const Rect* under,
                                  const int extraH) const {
  const char* text = label;
  const bool outside = s.place != Place::Inside;
  const int contentSide = UITheme::getInstance().getMetrics().contentSidePadding;
  const int contentW = renderer.getScreenWidth() - 2 * contentSide;
  const int gap = UITheme::getInstance().getMetrics().verticalSpacing;
  const int rowW = s.half == Slot::Half::None ? contentW : (contentW - gap) / 2;
  const int maxW = outside || s.overflow ? (outside ? rowW : contentW)
                   : s.maxW > 0          ? outline.width * s.maxW / 1000
                                         : outline.width / 2;
  const int maxTextW = maxW - 2 * kChipPadX;
  const int lineH = renderer.getLineHeight(kChipFont);

  // Too wide for one line: "Tap:" on the first and the action under it, as the
  // Buttons map wraps its rows. Only a label with a "Name: " head splits.
  std::string lines[2];
  int lineCount = 1;
  const char* colon = std::strstr(text, ": ");
  if (!outside && !s.overflow && renderer.getTextWidth(kChipFont, text) > maxTextW && colon) {
    lines[0] = std::string(text, static_cast<size_t>(colon + 1 - text));
    lines[1] = renderer.truncatedText(kChipFont, colon + 2, maxTextW, EpdFontFamily::REGULAR);
    lineCount = 2;
  } else {
    lines[0] = renderer.truncatedText(kChipFont, text, maxTextW, EpdFontFamily::REGULAR);
  }
  int textW = 0;
  for (int i = 0; i < lineCount; i++) textW = std::max(textW, renderer.getTextWidth(kChipFont, lines[i].c_str()));
  // Every chip is the size of its text. An outside one may be as wide as the
  // screen's content area (maxW), so it can run past the device's edges.
  const int w = std::max(textW + 2 * kChipPadX, minW);
  const int h = lineCount * lineH + 2 * kChipPadY;
  const int cardH = h + extraH;

  int x;
  int y;
  if (outside) {
    // Centred over (or under) the outline, in the rows outlineRect() left.
    const int rowH = outsideRowHeight();
    // Centred under the device; a pair sits either side of its middle.
    const int mid = outline.x + outline.width / 2;
    x = s.half == Slot::Half::Left ? mid - gap / 2 - w : s.half == Slot::Half::Right ? mid + gap / 2 : mid - w / 2;
    x = std::clamp(x, contentSide, std::max(contentSide, contentSide + contentW - w));
    y = s.place == Place::Above ? outline.y - (countPlace(Place::Above) - row) * rowH
                                : outline.y + outline.height + gap + row * rowH;
  } else if (under) {
    // The next row of a card, straight under the one above.
    x = under->x;
    y = under->y + under->height;
  } else {
    const int ax = toX(outline, s.chipX);
    const int ay = toY(outline, s.chipY);
    x = s.align == Align::Left ? ax : s.align == Align::Right ? ax - w : ax - w / 2;
    y = ay - cardH / 2;
    // Keep the chip inside the outline, or (overflow) on the screen.
    if (s.overflow) {
      x = std::clamp(x, contentSide, std::max(contentSide, contentSide + contentW - w));
    } else {
      x = std::clamp(x, outline.x + kOutlineStroke + 2, outline.x + outline.width - kOutlineStroke - 2 - w);
    }
    y = std::clamp(y, outline.y + kOutlineStroke + 2, outline.y + outline.height - kOutlineStroke - 2 - cardH);
    // And inside its band, when the band is tall enough for it.
    const int bandTop = std::max(toY(outline, s.bandTop) + 4, outline.y + kOutlineStroke + 2);
    const int bandBottom = std::min(toY(outline, s.bandBottom) - 4, outline.y + outline.height - kOutlineStroke - 2);
    if (bandBottom - bandTop >= cardH) y = std::clamp(y, bandTop, bandBottom - cardH);
  }

  // Clear behind the chip so a cue or divider under it does not show through.
  if (borderless) {
    // A card row: the card's outline is drawn round it later; the focused
    // row is filled inset, as on the Buttons map.
    renderer.fillRect(x, y, w, h, false);
    if (focused) renderer.fillRoundedRect(x + 3, y + 2, w - 6, h - 4, kChipRadius, Color::Black);
  } else {
    renderer.fillRoundedRect(x, y, w, h, kChipRadius, focused ? Color::Black : Color::White);
    if (!focused) renderer.drawRoundedRect(x, y, w, h, kChipStroke, kChipRadius, true);
  }
  for (int i = 0; i < lineCount; i++) {
    renderer.drawText(kChipFont, x + kChipPadX, y + kChipPadY + i * lineH, lines[i].c_str(), !focused);
  }
  return Rect{x, y, w, h};
}

void GestureMapActivity::render(RenderLock&&) {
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

  const Rect outline = outlineRect();
  renderer.drawRoundedRect(outline.x, outline.y, outline.width, outline.height, kOutlineStroke, kOutlineRadius, true);
  drawBackdrop(outline);

  const int count = std::min(slotCount(), kMaxSlots);
  for (int i = 0; i < count; i++) drawCue(outline, slot(i));
  // The focus fill only helps a board that moves it with keys; on touch every
  // chip is outlined alike.
  const bool showFocus = !mappedInput.hasTouch();
  chipCount = 0;
  int aboveRow = 0;
  int belowRow = 0;
  for (int i = 0; i < count; i++) {
    const Slot s = slot(i);
    int row = 0;
    if (s.place != Place::Inside) {
      int& next = s.place == Place::Above ? aboveRow : belowRow;
      row = s.half == Slot::Half::Right ? std::max(next - 1, 0) : next++;
    }
    const bool card = s.place == Place::Inside && i + 1 < count && slot(i + 1).stacked;
    if (!card) {
      chipRects[chipCount++] = drawChip(outline, s, slotLabel(i), showFocus && i == focusedSlot, row);
      continue;
    }
    // A card: this row and the stacked one under it in one box. slotLabel's
    // buffer is reused, so each label is measured before the next is asked for.
    const int firstW = chipWidth(slotLabel(i));
    const int cardW = std::max(firstW, chipWidth(slotLabel(i + 1)));
    const int rowH = renderer.getLineHeight(kChipFont) + 2 * kChipPadY;
    const Rect top = drawChip(outline, s, slotLabel(i), showFocus && i == focusedSlot, 0, cardW, true, nullptr, rowH);
    const Rect bottom =
        drawChip(outline, slot(i + 1), slotLabel(i + 1), showFocus && i + 1 == focusedSlot, 0, cardW, true, &top);
    renderer.drawRoundedRect(top.x, top.y, top.width, top.height + bottom.height, kChipStroke, kChipRadius, true);
    chipRects[chipCount++] = top;
    chipRects[chipCount++] = bottom;
    i++;
  }

  const auto hints = mappedInput.mapLabels(tr(STR_SAVE_AND_BACK), tr(STR_CHANGE), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, hints.btn1, hints.btn2, hints.btn3, hints.btn4);
  drawOverlay();
  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
