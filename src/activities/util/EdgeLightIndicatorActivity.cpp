#include "EdgeLightIndicatorActivity.h"

#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT

#include <HalDisplay.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/ActivityManager.h"
#include "fontIds.h"

namespace {
// Matches the light panel's side card (FrontlightPanelActivity.cpp).
constexpr int PADDING = 12;
constexpr int CAPTION_GAP = 8;
constexpr int TRACK_WIDTH = 24;
constexpr int TRACK_MIN = 120;
constexpr int TRACK_MAX = 240;
constexpr int OUTLINE = 2;
constexpr int RULE = 2;
}  // namespace

bool EdgeLightIndicatorActivity::keepsBluetoothActive() const { return activityManager.readerOnStack(); }

uint8_t EdgeLightIndicatorActivity::level() const {
  return warmth ? SETTINGS.frontlightWarmth : SETTINGS.frontlightBrightness;
}

void EdgeLightIndicatorActivity::onEnter() {
  Activity::onEnter();

  // Laid out once: orientation cannot change during a drag.
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  const char* label = warmth ? tr(STR_WARMTH) : tr(STR_BRIGHTNESS);
  const int textWidth = std::max(renderer.getTextWidth(SMALL_FONT_ID, label, EpdFontFamily::BOLD),
                                 renderer.getTextWidth(UI_12_FONT_ID, "100%", EpdFontFamily::BOLD));
  const int cardW = std::max(textWidth, TRACK_WIDTH) + 2 * PADDING;
  const int captionH = renderer.getLineHeight(SMALL_FONT_ID) + renderer.getLineHeight(UI_12_FONT_ID);
  const int trackH = std::clamp(screenH / 3, TRACK_MIN, TRACK_MAX);
  const int cardH = PADDING + captionH + CAPTION_GAP + trackH + PADDING;

  // On the edge being dragged, centred top to bottom.
  card = Rect{warmth ? screenW - cardW : 0, (screenH - cardH) / 2, cardW, cardH};
  track = Rect{card.x + (cardW - TRACK_WIDTH) / 2, card.y + PADDING + captionH + CAPTION_GAP, TRACK_WIDTH, trackH};

  shownLevel = level();
  requestUpdate();
}

void EdgeLightIndicatorActivity::loop() {
  int travel = 0;
  int span = 0;
  bool released = false;
  if (mappedInput.edgeLightDrag(travel, span, released) == MappedInputManager::EdgeLightDrag::None || released) {
    finish();
    return;
  }
  if (level() != shownLevel) {
    shownLevel = level();
    requestUpdate();
  }
}

void EdgeLightIndicatorActivity::render(RenderLock&&) {
  const uint8_t value = level();
  const char* label = warmth ? tr(STR_WARMTH) : tr(STR_BRIGHTNESS);
  char pct[8];
  snprintf(pct, sizeof(pct), "%u%%", static_cast<unsigned>(value));

  renderer.fillRect(card.x, card.y, card.width, card.height, false);

  // Rules along every card edge that faces the screen.
  const bool fromLeft = !warmth;
  renderer.fillRect(fromLeft ? card.x + card.width - RULE : card.x, card.y, RULE, card.height, true);
  renderer.fillRect(card.x, card.y, card.width, RULE, true);
  renderer.fillRect(card.x, card.y + card.height - RULE, card.width, RULE, true);

  // Caption: the name over the percentage, both centred.
  const int labelW = renderer.getTextWidth(SMALL_FONT_ID, label, EpdFontFamily::BOLD);
  const int pctW = renderer.getTextWidth(UI_12_FONT_ID, pct, EpdFontFamily::BOLD);
  const int textY = card.y + PADDING;
  renderer.drawText(SMALL_FONT_ID, card.x + (card.width - labelW) / 2, textY, label, true, EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, card.x + (card.width - pctW) / 2, textY + renderer.getLineHeight(SMALL_FONT_ID), pct,
                    true, EpdFontFamily::BOLD);

  // Track: an outlined capsule filled from the bottom, keeping its round end at
  // 0% (the panel's side-card track). An unlit light greys the fill.
  const int radius = track.width / 2;
  const Color fill = (!warmth && value == 0) ? Color::LightGray : Color::Black;
  renderer.drawRoundedRect(track.x, track.y, track.width, track.height, OUTLINE, radius, true);
  const int fillH = track.width + (track.height - track.width) * value / 100;
  const int fillY = track.y + track.height - fillH;
  renderer.fillRoundedRect(track.x, fillY, track.width, fillH, radius, fill);
  renderer.drawRoundedRect(track.x, fillY, track.width, fillH, OUTLINE, radius, true);

  // The frame beneath is already in dark-mode polarity; only the card flips.
  if (SETTINGS.darkMode) renderer.invertRect(card.x, card.y, card.width, card.height);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

#endif  // FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
