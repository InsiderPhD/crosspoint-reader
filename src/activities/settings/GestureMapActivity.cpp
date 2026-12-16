#include "GestureMapActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>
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
// " >" after the label says the chip opens something, as list rows do.
constexpr const char* kChevron = " >";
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

Rect GestureMapActivity::outlineRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int helpTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const char* line = hint();
  const int top = line && line[0] ? helpTop + renderer.getLineHeight(SMALL_FONT_ID) + metrics.verticalSpacing : helpTop;
  const int bottom = renderer.getScreenHeight() - metrics.buttonHintsHeight - metrics.verticalSpacing;
  const int side = std::max(metrics.contentSidePadding, renderer.getScreenWidth() / 16);
  return Rect{side, top, renderer.getScreenWidth() - 2 * side, std::max(0, bottom - top)};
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

Rect GestureMapActivity::drawChip(const Rect& outline, const Slot& s, const char* label, const bool focused) const {
  char text[48];
  snprintf(text, sizeof(text), "%s%s", label, kChevron);
  const int maxW = s.maxW > 0 ? outline.width * s.maxW / 1000 : outline.width / 2;
  const int maxTextW = maxW - 2 * kChipPadX;
  const int lineH = renderer.getLineHeight(kChipFont);

  // Too wide for one line: "Tap:" on the first and the action under it, as the
  // Buttons map wraps its rows. Only a label with a "Name: " head splits.
  std::string lines[2];
  int lineCount = 1;
  const char* colon = std::strstr(text, ": ");
  if (renderer.getTextWidth(kChipFont, text) > maxTextW && colon) {
    lines[0] = std::string(text, static_cast<size_t>(colon + 1 - text));
    lines[1] = renderer.truncatedText(kChipFont, colon + 2, maxTextW, EpdFontFamily::REGULAR);
    lineCount = 2;
  } else {
    lines[0] = renderer.truncatedText(kChipFont, text, maxTextW, EpdFontFamily::REGULAR);
  }
  int textW = 0;
  for (int i = 0; i < lineCount; i++) textW = std::max(textW, renderer.getTextWidth(kChipFont, lines[i].c_str()));
  const int w = textW + 2 * kChipPadX;
  const int h = lineCount * lineH + 2 * kChipPadY;

  const int ax = toX(outline, s.chipX);
  const int ay = toY(outline, s.chipY);
  int x = s.align == Align::Left ? ax : s.align == Align::Right ? ax - w : ax - w / 2;
  int y = ay - h / 2;
  // Keep the chip inside the outline.
  x = std::clamp(x, outline.x + kOutlineStroke + 2, outline.x + outline.width - kOutlineStroke - 2 - w);
  y = std::clamp(y, outline.y + kOutlineStroke + 2, outline.y + outline.height - kOutlineStroke - 2 - h);

  // Clear behind the chip so a cue or divider under it does not show through.
  renderer.fillRoundedRect(x, y, w, h, kChipRadius, focused ? Color::Black : Color::White);
  if (!focused) renderer.drawRoundedRect(x, y, w, h, kChipStroke, kChipRadius, true);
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
  const char* line = hint();
  if (line && line[0])
    GUI.drawHelpText(renderer, Rect{0, helpTop, pageWidth, renderer.getLineHeight(SMALL_FONT_ID)}, line);

  const Rect outline = outlineRect();
  renderer.drawRoundedRect(outline.x, outline.y, outline.width, outline.height, kOutlineStroke, kOutlineRadius, true);
  drawBackdrop(outline);

  const int count = std::min(slotCount(), kMaxSlots);
  for (int i = 0; i < count; i++) drawCue(outline, slot(i));
  // The focus fill only helps a board that moves it with keys; on touch every
  // chip is outlined alike.
  const bool showFocus = !mappedInput.hasTouch();
  chipCount = 0;
  for (int i = 0; i < count; i++) {
    chipRects[chipCount++] = drawChip(outline, slot(i), slotLabel(i), showFocus && i == focusedSlot);
  }

  const auto hints = mappedInput.mapLabels(tr(STR_SAVE_AND_BACK), tr(STR_CHANGE), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, hints.btn1, hints.btn2, hints.btn3, hints.btn4);
  drawOverlay();
  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
