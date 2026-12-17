#include "FrontlightPanelActivity.h"

#if FREEINK_CAP_FRONTLIGHT

#include <BluetoothHIDManager.h>
#include <HalDisplay.h>
#include <I18n.h>
#include <Logging.h>
#include <TextDarkness.h>

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "SdCardFontGlobals.h"
#include "activities/ActivityManager.h"
#include "activities/settings/FontLayoutPreviewActivity.h"
#include "components/UITheme.h"
#include "components/icons/quickPanelIcons.h"
#include "fontIds.h"
#include "util/FrontlightScheduler.h"
#include "util/FrontlightToggle.h"

namespace {
// Finger-sized control band, the same 56px upstream's panel uses so the two
// look and hit alike.
constexpr int CONTROL_SIZE = 56;
constexpr int CONTROL_GAP = 8;
constexpr int CAPTION_GAP = 8;  // caption baseline band -> control band
constexpr int ROW_GAP = 16;     // after each row
constexpr int BUTTON_RADIUS = 8;
constexpr int OUTLINE = 2;
constexpr int GLYPH_LENGTH = 20;
constexpr int GLYPH_THICKNESS = 3;
constexpr int GRABBER_WIDTH = 40;
constexpr int GRABBER_HEIGHT = 5;
constexpr int GRABBER_MARGIN = 12;  // air above and below the grabber
constexpr int BOTTOM_RULE = 2;
// The strip on the card's inner edge holding the grabber and the rule.
constexpr int GRABBER_BAND = GRABBER_MARGIN + GRABBER_HEIGHT + GRABBER_MARGIN + BOTTOM_RULE;
// Side cards (opened by a swipe from the left or right edge).
constexpr int SIDE_CARD_PADDING = 16;  // above and below the content
constexpr int COLUMN_GAP = 12;         // between slider columns
constexpr int SIDE_TRACK_MAX = 240;    // a vertical track's length when there is room
constexpr int SIDE_TRACK_MIN = 160;    // shorter than this and the tile grid moves beside the sliders
constexpr int TILE_GRID_COLUMNS = 3;
// One percent per step, on the -/+ buttons and the Left/Right keys alike (the
// keys repeat while held), so a level can be set exactly.
constexpr int STEP = 1;
// The slider bottoms out at 1%: off is the On/Off button's job, so a 0% "on"
// level would only be a second way to reach the same place.
constexpr int MIN_BRIGHTNESS = 1;

// Quick-action tiles: a 32px glyph centred in the CONTROL_SIZE square.
constexpr int TILE_ICON = 32;
constexpr int TILE_FOCUS_GAP = 4;  // buttons-only focus ring, outside the tile

bool contains(const Rect& r, const int x, const int y) {
  return r.width > 0 && x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

// Blits one of the upright quickPanelIcons (clear bit = ink) at (x, y) in
// either ink colour, turned by quarter turns clockwise. drawPixel() applies the
// screen orientation, so this works in all four; the icons are at most 32x32,
// so the per-pixel path costs nothing noticeable.
void drawQuickIcon(const GfxRenderer& renderer, const uint8_t* bits, const int size, const int x, const int y,
                   const bool black, const int quarterTurnsCw = 0) {
  const int rowBytes = (size + 7) / 8;
  for (int r = 0; r < size; r++) {
    for (int c = 0; c < size; c++) {
      if (bits[r * rowBytes + (c >> 3)] & (0x80 >> (c & 7))) continue;
      int dx = c;
      int dy = r;
      switch (quarterTurnsCw & 3) {
        case 1:
          dx = size - 1 - r;
          dy = c;
          break;
        case 2:
          dx = size - 1 - c;
          dy = size - 1 - r;
          break;
        case 3:
          dx = r;
          dy = size - 1 - c;
          break;
        default:
          break;
      }
      renderer.drawPixel(x + dx, y + dy, black);
    }
  }
}
}  // namespace

void FrontlightPanelActivity::onEnter() {
  Activity::onEnter();

  lightOn = SETTINGS.frontlightBrightness > 0;
  // Off: the slider shows the level On will bring back, as the toggle action does.
  const uint8_t level = lightOn                                 ? SETTINGS.frontlightBrightness
                        : SETTINGS.frontlightLastBrightness > 0 ? SETTINGS.frontlightLastBrightness
                                                                : FrontlightToggle::FALLBACK_BRIGHTNESS;
  brightness = static_cast<uint8_t>(std::clamp<int>(level, MIN_BRIGHTNESS, 100));
  warmth = SETTINGS.frontlightWarmth;
  hasWarmthRow = halFrontlight.hasWarmth();
  dirty = false;
  invertBeneath = false;
  focusedRow = ROW_BRIGHTNESS;
  focusedTile = 0;
  dragRow = -1;
  // The tiles the user left on, in order. Font & Layout not over any other
  // reader (XTC pages are pre-rendered). Bluetooth stays in the row when on;
  // tileEnabled() greys it out off the EPUB reader.
  const bool fontLayoutHere = readerActions || !activityManager.readerOnStack();
  tileCount = 0;
  for (int t = 0; t < TILE_MAX; t++) {
    if (t == TILE_FONT_LAYOUT && !fontLayoutHere) continue;
#if !FREEINK_CAP_TOUCH
    if (t == TILE_EDGE) continue;
#endif
    if (!SETTINGS.controlCenterTileShown(static_cast<uint8_t>(t))) continue;
    slotTile[tileCount++] = static_cast<int8_t>(t);
  }

  layout();
  requestUpdate();
}

void FrontlightPanelActivity::onExit() {
  // One write for the whole visit, however many levels were tried on the way.
  // (dark mode is already in SETTINGS; this save carries it too)
  if (dirty) {
    SETTINGS.frontlightBrightness = lightOn ? brightness : 0;
    if (!lightOn) SETTINGS.frontlightLastBrightness = brightness;
    SETTINGS.frontlightWarmth = warmth;
    SETTINGS.saveToFile();
  }
  Activity::onExit();
}

bool FrontlightPanelActivity::keepsBluetoothActive() const { return activityManager.readerOnStack(); }

void FrontlightPanelActivity::layout() {
  if (vertical()) {
    layoutSide();
  } else {
    layoutBand();
  }
}

const char* FrontlightPanelActivity::rowLabel(const int row) const {
  return row == ROW_BRIGHTNESS ? tr(STR_BRIGHTNESS) : tr(STR_WARMTH);
}

void FrontlightPanelActivity::layoutBand() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  const int captionHeight = renderer.getLineHeight(UI_12_FONT_ID);
  int insetTop = 0;
  int insetRight = 0;
  int insetBottom = 0;
  int insetLeft = 0;
  renderer.getOrientedViewableTRBL(&insetTop, &insetRight, &insetBottom, &insetLeft);

  // The card spans the screen. The grabber band sits on its inner edge (the
  // one facing the rest of the screen).
  const int left = metrics.contentSidePadding;
  const int right = screenW - metrics.contentSidePadding;
  // The tiles under the sliders, as many to a row as fit, wrapping onto more
  // rows; with every tile off, the last row's gap goes too.
  const int perRow = std::max(1, (right - left + CONTROL_GAP) / (CONTROL_SIZE + CONTROL_GAP));
  const int tileColumns = std::min(std::max(tileCount, 1), perRow);
  const int tileRows = (tileCount + tileColumns - 1) / tileColumns;
  const int tileBlock = tileRows > 0 ? tileRows * CONTROL_SIZE + (tileRows - 1) * CONTROL_GAP : -ROW_GAP;
  const int contentHeight = sliderCount() * (captionHeight + CAPTION_GAP + CONTROL_SIZE + ROW_GAP) + tileBlock;
  int contentTop = 0;
  if (anchor == PanelAnchor::Bottom) {
    const int h = GRABBER_BAND + contentHeight + std::max(ROW_GAP, insetBottom);
    card = Rect{0, screenH - h, screenW, h};
    contentTop = card.y + GRABBER_BAND;
  } else {
    // Status-bar band (battery, clock) at the top of the card, as on Home.
    card = Rect{0, 0, screenW, metrics.homeTopPadding + contentHeight + GRABBER_BAND};
    contentTop = metrics.homeTopPadding;
  }

  int y = contentTop;
  for (int row = 0; row < sliderCount(); row++) {
    RowLayout& r = rows[row];
    r.caption = Rect{left, y, right - left, captionHeight};
    const int controlY = y + captionHeight + CAPTION_GAP;
    r.minus = Rect{left, controlY, CONTROL_SIZE, CONTROL_SIZE};
    // Only the brightness row has the On/Off button; warmth's track takes its room.
    const bool withToggle = row == ROW_BRIGHTNESS;
    int trailing = right;
    if (withToggle) {
      r.toggle = Rect{right - CONTROL_SIZE, controlY, CONTROL_SIZE, CONTROL_SIZE};
      trailing = r.toggle.x - CONTROL_GAP;
    } else {
      r.toggle = Rect{};
    }
    r.plus = Rect{trailing - CONTROL_SIZE, controlY, CONTROL_SIZE, CONTROL_SIZE};
    const int trackX = r.minus.x + CONTROL_SIZE + CONTROL_GAP;
    r.track = Rect{trackX, controlY, r.plus.x - CONTROL_GAP - trackX, CONTROL_SIZE};
    y = controlY + CONTROL_SIZE + ROW_GAP;
  }
  // Quick-action tiles: equal slots across the card, a CONTROL_SIZE square
  // centred in each, row after row. The whole slot is the touch target: the
  // outer ones reach the card's sides, rows meet halfway across the gap.
  for (int i = 0; i < TILE_MAX; i++) {
    if (i >= tileCount) {
      tiles[i] = tileSlots[i] = Rect{};
      continue;
    }
    const int col = i % tileColumns;
    const int row = i / tileColumns;
    const int slotLeft = col == 0 ? card.x : left + (right - left) * col / tileColumns;
    const int slotRight =
        col == tileColumns - 1 ? card.x + card.width : left + (right - left) * (col + 1) / tileColumns;
    const int centreLeft = left + (right - left) * col / tileColumns;
    const int centreRight = left + (right - left) * (col + 1) / tileColumns;
    const int ty = y + row * (CONTROL_SIZE + CONTROL_GAP);
    tiles[i] = Rect{centreLeft + (centreRight - centreLeft - CONTROL_SIZE) / 2, ty, CONTROL_SIZE, CONTROL_SIZE};
    const int slotTop = row == 0 ? ty : ty - CONTROL_GAP / 2;
    const int slotBottom = row == tileRows - 1 ? ty + CONTROL_SIZE : ty + CONTROL_SIZE + CONTROL_GAP / 2;
    tileSlots[i] = Rect{slotLeft, slotTop, slotRight - slotLeft, slotBottom - slotTop};
  }
}

void FrontlightPanelActivity::layoutSide() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  int insetTop = 0;
  int insetRight = 0;
  int insetBottom = 0;
  int insetLeft = 0;
  renderer.getOrientedViewableTRBL(&insetTop, &insetRight, &insetBottom, &insetLeft);
  const bool fromLeft = anchor == PanelAnchor::Left;

  // A slider column is as wide as the widest caption needs (name over
  // percentage, measured bold so the focused style fits too), never narrower
  // than the controls.
  int columnWidth = std::max(CONTROL_SIZE, renderer.getTextWidth(UI_12_FONT_ID, "100%", EpdFontFamily::BOLD));
  for (int row = 0; row < sliderCount(); row++) {
    columnWidth = std::max(columnWidth, renderer.getTextWidth(SMALL_FONT_ID, rowLabel(row), EpdFontFamily::BOLD));
  }
  const int slidersWidth = sliderCount() * columnWidth + (sliderCount() - 1) * COLUMN_GAP;
  const int captionHeight = renderer.getLineHeight(SMALL_FONT_ID) + renderer.getLineHeight(UI_12_FONT_ID);
  // Everything in a slider column but its track: caption, +, - and On/Off.
  const int sliderFixedHeight = captionHeight + CAPTION_GAP + 3 * (CONTROL_SIZE + CONTROL_GAP);

  // The tiles: a grid three across, as many rows as they need.
  // No grid (and no gap to it) with every tile off.
  const int gridRows = (tileCount + TILE_GRID_COLUMNS - 1) / TILE_GRID_COLUMNS;
  const int gridColumns = std::min(tileCount, TILE_GRID_COLUMNS);
  const int gridWidth = gridColumns > 0 ? gridColumns * CONTROL_SIZE + (gridColumns - 1) * CONTROL_GAP : 0;
  const int gridHeight = gridRows > 0 ? gridRows * CONTROL_SIZE + (gridRows - 1) * CONTROL_GAP : 0;
  const int gridGap = gridRows > 0 ? ROW_GAP : 0;
  const int gridColumnGap = gridRows > 0 ? COLUMN_GAP : 0;

  // Grid under the sliders when the screen is tall enough to leave a usable
  // track above it (portrait); otherwise beside them (landscape).
  const int availableTop = std::max(SIDE_CARD_PADDING, insetTop);
  const int availableHeight = screenH - std::max(SIDE_CARD_PADDING, insetBottom) - availableTop;
  const bool stacked = availableHeight >= sliderFixedHeight + SIDE_TRACK_MIN + gridGap + gridHeight;
  const int trackRoom = availableHeight - sliderFixedHeight - (stacked ? gridGap + gridHeight : 0);
  // Never shorter than its own round end, whatever the screen.
  const int trackLength = std::clamp(trackRoom, CONTROL_SIZE, SIDE_TRACK_MAX);
  const int slidersHeight = sliderFixedHeight + trackLength;
  const int contentWidth = stacked ? std::max(gridWidth, slidersWidth) : slidersWidth + gridColumnGap + gridWidth;
  const int contentHeight = stacked ? slidersHeight + gridGap + gridHeight : std::max(slidersHeight, gridHeight);

  // The card: only as big as its content, centred on the edge, with the
  // grabber band on the inner edge and padding that clears the bezel on the
  // outer one.
  const int outerPad = std::max(metrics.contentSidePadding, fromLeft ? insetLeft : insetRight);
  const int cardW = std::min(screenW, outerPad + contentWidth + GRABBER_BAND);
  const int cardH = std::min(screenH, contentHeight + 2 * SIDE_CARD_PADDING);
  card = Rect{fromLeft ? 0 : screenW - cardW, (screenH - cardH) / 2, cardW, cardH};
  const int left = card.x + (fromLeft ? outerPad : GRABBER_BAND);
  const int top = std::max(card.y + SIDE_CARD_PADDING, availableTop);

  // Sliders: equal slots across their area, the controls centred in each.
  const int slidersAreaWidth = stacked ? contentWidth : slidersWidth;
  const int controlsTop = top + captionHeight + CAPTION_GAP;
  const int slidersBottom = top + slidersHeight;
  for (int row = 0; row < sliderCount(); row++) {
    RowLayout& r = rows[row];
    const int slotLeft = left + slidersAreaWidth * row / sliderCount();
    const int slotRight = left + slidersAreaWidth * (row + 1) / sliderCount();
    const int controlX = slotLeft + (slotRight - slotLeft - CONTROL_SIZE) / 2;
    r.caption = Rect{slotLeft, top, slotRight - slotLeft, captionHeight};
    // Top to bottom: +, the track (filling upwards), -, then On/Off under
    // brightness. Warmth's track takes that button's room, as on the band.
    r.plus = Rect{controlX, controlsTop, CONTROL_SIZE, CONTROL_SIZE};
    int trailing = slidersBottom;
    if (row == ROW_BRIGHTNESS) {
      r.toggle = Rect{controlX, slidersBottom - CONTROL_SIZE, CONTROL_SIZE, CONTROL_SIZE};
      trailing = r.toggle.y - CONTROL_GAP;
    } else {
      r.toggle = Rect{};
    }
    r.minus = Rect{controlX, trailing - CONTROL_SIZE, CONTROL_SIZE, CONTROL_SIZE};
    const int trackY = r.plus.y + CONTROL_SIZE + CONTROL_GAP;
    r.track = Rect{controlX, trackY, CONTROL_SIZE, r.minus.y - CONTROL_GAP - trackY};
  }

  // Tiles, row by row; a short last row stays left-aligned.
  const int gridX = stacked ? left + (contentWidth - gridWidth) / 2 : left + slidersWidth + gridColumnGap;
  const int gridY = stacked ? slidersBottom + ROW_GAP : top + (contentHeight - gridHeight) / 2;
  for (int i = 0; i < TILE_MAX; i++) {
    if (i >= tileCount) {
      tiles[i] = tileSlots[i] = Rect{};
      continue;
    }
    tiles[i] = Rect{gridX + (i % TILE_GRID_COLUMNS) * (CONTROL_SIZE + CONTROL_GAP),
                    gridY + (i / TILE_GRID_COLUMNS) * (CONTROL_SIZE + CONTROL_GAP), CONTROL_SIZE, CONTROL_SIZE};
    // A grid cell: the tile plus half the gap to its neighbours all round.
    const Rect& t = tiles[i];
    tileSlots[i] = Rect{t.x - CONTROL_GAP / 2, t.y - CONTROL_GAP / 2, t.width + CONTROL_GAP, t.height + CONTROL_GAP};
  }
}

Rect FrontlightPanelActivity::tileSlot(const int slot) const {
  return slot >= 0 && slot < tileCount ? tileSlots[slot] : Rect{};
}

void FrontlightPanelActivity::applyLight() const { halFrontlight.apply(lightOn ? brightness : 0, warmth); }

void FrontlightPanelActivity::setRowValue(const int row, int value) {
  if (row == ROW_BRIGHTNESS) {
    value = std::clamp(value, MIN_BRIGHTNESS, 100);
    // Moving the level of a light that is off turns it on, so the slider is
    // never a control that visibly does nothing.
    if (value == brightness && lightOn) return;
    brightness = static_cast<uint8_t>(value);
    lightOn = true;
  } else {
    value = std::clamp(value, 0, 100);
    if (value == warmth) return;
    warmth = static_cast<uint8_t>(value);
  }
  dirty = true;
  applyLight();
  requestUpdate();
}

int FrontlightPanelActivity::valueAt(const int row, const int x, const int y) const {
  // Inverse of drawRow's fill: the round end's centre travels from one radius
  // in to one radius short of the far end, so the value under the finger is
  // where that centre sits. A side card's tracks fill upwards.
  const Rect& t = rows[row].track;
  if (vertical()) {
    const int travel = std::max(1, t.height - t.width);
    return ((t.y + t.height - t.width / 2 - y) * 100 + travel / 2) / travel;
  }
  const int travel = std::max(1, t.width - t.height);
  return ((x - t.x - t.height / 2) * 100 + travel / 2) / travel;
}

void FrontlightPanelActivity::toggleLight() {
  lightOn = !lightOn;
  dirty = true;
  applyLight();
  requestUpdate();
}

void FrontlightPanelActivity::toggleDarkMode() {
  {
    // render() reads and clears invertBeneath on the render task.
    RenderLock lock(*this);
    // Lasts until the next sleep (CrossPointSettings::revertControlCenterSession).
    SETTINGS.noteControlCenterChange(S::CC_FIELD_DARK_MODE);
    // Arms the full refresh a polarity flip needs; the panel's own next paint
    // takes it, so the screen beneath flips cleanly in the same refresh.
    FrontlightScheduler::setDarkMode(SETTINGS.darkMode ? CrossPointSettings::DARK_MODE_OFF
                                                       : CrossPointSettings::DARK_MODE_ON);
    invertBeneath = !invertBeneath;  // a second flip before the render cancels out
    dirty = true;
  }
  requestUpdate();
}

bool FrontlightPanelActivity::tileOn(const int tile) const {
  switch (tile) {
    case TILE_DARK:
      return SETTINGS.darkMode != 0;
    case TILE_TOUCH:
      return SETTINGS.disablePageTurnGestures == 0;
    case TILE_EDGE:
      return SETTINGS.disableEdgeGestures == 0;
    case TILE_BLUETOOTH: {
      // Wanted counts as on: the stack is torn down for section builds and
      // syncs, and the reader's auto-restore brings it back.
      const auto& bt = BluetoothHIDManager::getInstance();
      return bt.isEnabled() || bt.isBluetoothWanted();
    }
    case TILE_KEEP_AWAKE:
      return SETTINGS.keepAwake;
    case TILE_STATUS_BAR:
      return SETTINGS.statusBarHidden != 0;
    case TILE_BIONIC:
      return SETTINGS.bionicReading != 0;
    case TILE_SWAP_SIDE_KEYS:
      return SETTINGS.controlCenterChanged(S::CC_FIELD_SIDE_KEYS_SWAPPED);
    case TILE_TEXT_DARKNESS:
      return SETTINGS.textDarkness != 0;
    default:
      // Actions (Refresh, Rotate, Font & Layout, Auto, Rotate 180, Screenshot,
      // Sync, Bookmark) and Refresh Frequency, which shows its value instead.
      return false;
  }
}

bool FrontlightPanelActivity::tileEnabled(const int tile) const {
  switch (tile) {
    // Need the EPUB reader: BLE its heap release (toggleBluetoothFromReader),
    // the rest act on the open book.
    case TILE_BLUETOOTH:
    case TILE_AUTO_PAGE_TURN:
    case TILE_ROTATE_180:
    case TILE_SCREENSHOT:
    case TILE_SYNC:
    case TILE_BOOKMARK:
      return readerActions;
    default:
      return true;
  }
}

void FrontlightPanelActivity::handBack(const uint8_t readerAction) {
  setResult(ReaderActionResult{readerAction});
  close();
}

void FrontlightPanelActivity::runTile(const int tile) {
  if (tile < 0 || tile >= TILE_MAX || !tileEnabled(tile)) return;
  switch (tile) {
    case TILE_DARK:
      toggleDarkMode();
      return;

    case TILE_REFRESH:
      // Cleaning the frame with the panel still on it would clean a frame
      // about to be dismissed: drop the panel and let the screen beneath take
      // the full refresh when it repaints on pop.
      display.requestResync(1);
      close();
      return;

    case TILE_ROTATE:
      SETTINGS.noteControlCenterChange(S::CC_FIELD_ORIENTATION);
      if (readerActions) {
        // The reader re-lays out the chapter (applyOrientation); the panel was
        // laid out for the old orientation, so it closes first.
        handBack(S::READER_ACTION_ROTATE_SCREEN);
        return;
      }
      // Not over the EPUB reader: only the saved reading orientation changes,
      // picked up the next time a book opens. Written on exit with the rest.
      SETTINGS.orientation = static_cast<uint8_t>((SETTINGS.orientation + 1) % CrossPointSettings::ORIENTATION_COUNT);
      dirty = true;
      requestUpdate();
      return;

    case TILE_TOUCH:
      // Pauses only the page-turn taps and swipes (ReaderUtils::pageTurnTapPaused):
      // a tap zone bound to this panel, the status-bar tap and the home key keep
      // working, so it can always be switched back on from here. Written on exit.
      SETTINGS.noteControlCenterChange(S::CC_FIELD_PAGE_TURN_PAUSE);
      SETTINGS.disablePageTurnGestures = SETTINGS.disablePageTurnGestures ? 0 : 1;
      LOG_INF("FLPANEL", "Page-turn gestures %s", SETTINGS.disablePageTurnGestures ? "paused" : "resumed");
      dirty = true;
      requestUpdate();
      return;

#if FREEINK_CAP_TOUCH
    case TILE_EDGE:
      // Pauses the Edge Swipe Actions (all but Back) and the edge light drag;
      // the same tap resumes them. Written on exit.
      SETTINGS.noteControlCenterChange(S::CC_FIELD_EDGE_PAUSE);
      SETTINGS.disableEdgeGestures = SETTINGS.disableEdgeGestures ? 0 : 1;
      LOG_INF("FLPANEL", "Edge gestures %s", SETTINGS.disableEdgeGestures ? "paused" : "resumed");
      dirty = true;
      requestUpdate();
      return;
#endif

    case TILE_FONT_LAYOUT:
      if (readerActions) {
        // The reader drops the laid-out chapter for the editor and repaginates
        // after it (its Font & Layout menu row), so it opens the editor.
        setResult(ReaderActionResult{CrossPointSettings::READER_ACTION_FONT_LAYOUT});
        close();
        return;
      }
      // No book open: the global editor goes over this panel, and the panel
      // leaves with it, back to the screen it was opened on. Same follow-up
      // as Settings > Reader: reload the (possibly changed) active font.
      startActivityForResult(std::make_unique<FontLayoutPreviewActivity>(renderer, mappedInput),
                             [this](const ActivityResult&) {
                               ensureSdFontLoaded();
                               close();
                             });
      return;

    case TILE_BLUETOOTH:
      // Only enabled with readerActions: enabling BLE needs the reader's heap
      // release (toggleBluetoothFromReader), so the reader runs it.
      handBack(S::READER_ACTION_TOGGLE_BLUETOOTH);
      return;

    case TILE_KEEP_AWAKE:
      // RAM only: the next sleep or boot ends it.
      SETTINGS.keepAwake = !SETTINGS.keepAwake;
      LOG_INF("FLPANEL", "Keep awake %s", SETTINGS.keepAwake ? "on" : "off");
      requestUpdate();
      return;

    case TILE_STATUS_BAR:
      SETTINGS.noteControlCenterChange(S::CC_FIELD_STATUS_BAR);
      // Over the reader it moves the text block, which wants the reader's
      // full refresh; elsewhere it is just the setting for the next book.
      if (readerActions) {
        handBack(S::READER_ACTION_HIDE_STATUS_BAR);
        return;
      }
      SETTINGS.statusBarHidden = SETTINGS.statusBarHidden ? 0 : 1;
      dirty = true;
      requestUpdate();
      return;

    case TILE_BIONIC:
      SETTINGS.noteControlCenterChange(S::CC_FIELD_BIONIC);
      // Over the reader it repaginates the chapter, so the reader runs it.
      if (readerActions) {
        handBack(S::READER_ACTION_BIONIC_READING);
        return;
      }
      SETTINGS.bionicReading = SETTINGS.bionicReading ? 0 : 1;
      dirty = true;
      requestUpdate();
      return;

    case TILE_SWAP_SIDE_KEYS: {
      // Tracked as a session bit: on means swapped from what Settings left.
      const bool swapped = SETTINGS.controlCenterChanged(S::CC_FIELD_SIDE_KEYS_SWAPPED);
      SETTINGS.swapSideKeyActions();
      if (swapped) {
        SETTINGS.controlCenterSession &= static_cast<uint16_t>(~(1u << S::CC_FIELD_SIDE_KEYS_SWAPPED));
      } else {
        SETTINGS.noteControlCenterChange(S::CC_FIELD_SIDE_KEYS_SWAPPED);
      }
      dirty = true;
      requestUpdate();
      return;
    }

    case TILE_TEXT_DARKNESS:
      // Render-time only: the page beneath repaints darker on pop.
      SETTINGS.noteControlCenterChange(S::CC_FIELD_TEXT_DARKNESS);
      SETTINGS.textDarkness = static_cast<uint8_t>((SETTINGS.textDarkness + 1) % textDarkness::COUNT);
      dirty = true;
      requestUpdate();
      return;

    case TILE_REFRESH_FREQUENCY:
      SETTINGS.noteControlCenterChange(S::CC_FIELD_REFRESH_FREQUENCY);
      SETTINGS.refreshFrequency = static_cast<uint8_t>((SETTINGS.refreshFrequency + 1) % S::REFRESH_FREQUENCY_COUNT);
      dirty = true;
      requestUpdate();
      return;

    case TILE_ROTATE_180:
      SETTINGS.noteControlCenterChange(S::CC_FIELD_ORIENTATION);
      handBack(S::READER_ACTION_ROTATE_180);
      return;

    case TILE_AUTO_PAGE_TURN:
      handBack(S::READER_ACTION_AUTO_PAGE_TURN);
      return;

    case TILE_SCREENSHOT:
      // The reader captures its next frame, which is the page without the panel.
      handBack(S::READER_ACTION_SCREENSHOT);
      return;

    case TILE_SYNC:
      handBack(S::READER_ACTION_SYNC);
      return;

    case TILE_BOOKMARK:
      handBack(S::READER_ACTION_BOOKMARK);
      return;

    default:
      return;
  }
}

void FrontlightPanelActivity::close() { finish(); }

void FrontlightPanelActivity::loop() {
#if FREEINK_CAP_TOUCH
  if (mappedInput.wasHomeGesture()) {
    close();
    return;
  }

  int x = 0;
  int y = 0;
  if (dragRow >= 0) {
    // Follow the finger until it lifts. The lift also reports as a tap, which
    // must not land on whatever is under the finger now.
    if (mappedInput.heldTouchPoint(x, y)) {
      setRowValue(dragRow, valueAt(dragRow, x, y));
    } else {
      dragRow = -1;
    }
    return;
  }

  if (mappedInput.wasTouchDownPoint(x, y)) {
    for (int row = 0; row < sliderCount(); row++) {
      if (contains(rows[row].track, x, y)) {
        dragRow = row;
        focusedRow = row;
        setRowValue(row, valueAt(row, x, y));
        return;
      }
    }
  }

  if (mappedInput.wasTapPoint(x, y)) {
    if (!contains(card, x, y)) {
      close();
      return;
    }
    // Hit-test the whole slot a tile sits in, not just its square.
    for (int i = 0; i < tileCount; i++) {
      if (contains(tileSlot(i), x, y)) {
        runTile(slotTile[i]);
        return;
      }
    }
    for (int row = 0; row < sliderCount(); row++) {
      const RowLayout& r = rows[row];
      if (contains(r.minus, x, y)) {
        setRowValue(row, rowValue(row) - STEP);
        return;
      }
      if (contains(r.plus, x, y)) {
        setRowValue(row, rowValue(row) + STEP);
        return;
      }
      if (contains(r.toggle, x, y)) {
        toggleLight();
        return;
      }
    }
    return;
  }
#endif

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    close();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (tileCount > 0 && focusedRow == tileRow()) {
      runTile(slotTile[focusedTile]);
    } else {
      toggleLight();
    }
    return;
  }

  // Up/Down pick the row and Left/Right move its level, so the stock
  // next/previous sets (which pair Down with Right) don't fit here. Same keys
  // on a side card, where a row is a column: only a swipe opens one, so the
  // keys there are at most a page-turner remote's.
  buttonNavigator.onRelease({MappedInputManager::Button::Down}, [this] {
    focusedRow = ButtonNavigator::nextIndex(focusedRow, rowCount());
    requestUpdate();
  });
  buttonNavigator.onRelease({MappedInputManager::Button::Up}, [this] {
    focusedRow = ButtonNavigator::previousIndex(focusedRow, rowCount());
    requestUpdate();
  });
  // On the tile row Left/Right pick a tile and Confirm runs it.
  if (tileCount > 0 && focusedRow == tileRow()) {
    buttonNavigator.onRelease({MappedInputManager::Button::Left}, [this] {
      focusedTile = ButtonNavigator::previousIndex(focusedTile, tileCount);
      requestUpdate();
    });
    buttonNavigator.onRelease({MappedInputManager::Button::Right}, [this] {
      focusedTile = ButtonNavigator::nextIndex(focusedTile, tileCount);
      requestUpdate();
    });
    return;
  }
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Left},
                                       [this] { setRowValue(focusedRow, rowValue(focusedRow) - STEP); });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Right},
                                       [this] { setRowValue(focusedRow, rowValue(focusedRow) + STEP); });
}

void FrontlightPanelActivity::drawRow(const int row) const {
  const RowLayout& r = rows[row];
  const uint8_t value = rowValue(row);

  // Caption: name on the left, live percentage on the right; on a side card,
  // the name over the percentage, both centred on the column. The focused row
  // is bold so the Left/Right keys have a visible target; on a touch board
  // there is no focus to show.
  const bool focused = !mappedInput.hasTouch() && row == focusedRow;
  const auto style = focused ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
  const char* label = rowLabel(row);
  char pct[8];
  snprintf(pct, sizeof(pct), "%u%%", static_cast<unsigned>(value));
  const Rect& c = r.caption;
  const int pctWidth = renderer.getTextWidth(UI_12_FONT_ID, pct, style);
  if (vertical()) {
    const int labelX = c.x + (c.width - renderer.getTextWidth(SMALL_FONT_ID, label, style)) / 2;
    renderer.drawText(SMALL_FONT_ID, labelX, c.y, label, true, style);
    renderer.drawText(UI_12_FONT_ID, c.x + (c.width - pctWidth) / 2, c.y + renderer.getLineHeight(SMALL_FONT_ID), pct,
                      true, style);
  } else {
    renderer.drawText(UI_12_FONT_ID, c.x, c.y, label, true, style);
    renderer.drawText(UI_12_FONT_ID, c.x + c.width - pctWidth, c.y, pct, true, style);
  }

  // -/+ steppers: outlined buttons with a drawn glyph, so no font has to carry them.
  const auto drawStepper = [this](const Rect& b, const bool plus) {
    renderer.drawRoundedRect(b.x, b.y, b.width, b.height, OUTLINE, BUTTON_RADIUS, true);
    const int cx = b.x + b.width / 2;
    const int cy = b.y + b.height / 2;
    renderer.fillRect(cx - GLYPH_LENGTH / 2, cy - GLYPH_THICKNESS / 2, GLYPH_LENGTH, GLYPH_THICKNESS, true);
    if (plus) renderer.fillRect(cx - GLYPH_THICKNESS / 2, cy - GLYPH_LENGTH / 2, GLYPH_THICKNESS, GLYPH_LENGTH, true);
  };
  drawStepper(r.minus, false);
  drawStepper(r.plus, true);

  // Track: an outlined capsule filled from the left (from the bottom, on a
  // side card) up to the value. The fill always keeps its round end (0% is a
  // circle at the start), so a low level never collapses into a sliver. An
  // unlit light greys the brightness fill so the level it will come back on at
  // still reads.
  const Rect& t = r.track;
  const Color fill = (row == ROW_BRIGHTNESS && !lightOn) ? Color::LightGray : Color::Black;
  if (vertical()) {
    const int radius = t.width / 2;
    renderer.drawRoundedRect(t.x, t.y, t.width, t.height, OUTLINE, radius, true);
    const int fillHeight = t.width + (t.height - t.width) * value / 100;
    const int fillY = t.y + t.height - fillHeight;
    renderer.fillRoundedRect(t.x, fillY, t.width, fillHeight, radius, fill);
    renderer.drawRoundedRect(t.x, fillY, t.width, fillHeight, OUTLINE, radius, true);
  } else {
    const int radius = t.height / 2;
    renderer.drawRoundedRect(t.x, t.y, t.width, t.height, OUTLINE, radius, true);
    const int fillWidth = t.height + (t.width - t.height) * value / 100;
    renderer.fillRoundedRect(t.x, t.y, fillWidth, t.height, radius, fill);
    renderer.drawRoundedRect(t.x, t.y, fillWidth, t.height, OUTLINE, radius, true);
  }

  // On/Off: filled while lit, outlined while off.
  if (r.toggle.width > 0) {
    const Rect& b = r.toggle;
    const char* state = lightOn ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    if (lightOn) {
      renderer.fillRoundedRect(b.x, b.y, b.width, b.height, BUTTON_RADIUS, Color::Black);
    } else {
      renderer.drawRoundedRect(b.x, b.y, b.width, b.height, OUTLINE, BUTTON_RADIUS, true);
    }
    const int textX = b.x + (b.width - renderer.getTextWidth(SMALL_FONT_ID, state, EpdFontFamily::BOLD)) / 2;
    const int textY = b.y + (b.height - renderer.getLineHeight(SMALL_FONT_ID)) / 2;
    renderer.drawText(SMALL_FONT_ID, textX, textY, state, !lightOn, EpdFontFamily::BOLD);
  }
}

// The opt-in tiles' icons in the TILE_ICON box at (x, y): Lucide bitmaps,
// except Text Darkness (an A over level bars) and Refresh Frequency (the
// number of pages), which show their value.
void FrontlightPanelActivity::drawExtraIcon(const int tile, const int x, const int y, const bool ink) const {
  const auto centredText = [&](const int font, const char* text, const int top) {
    const int w = renderer.getTextWidth(font, text, EpdFontFamily::BOLD);
    renderer.drawText(font, x + (TILE_ICON - w) / 2, top, text, ink, EpdFontFamily::BOLD);
  };
  switch (tile) {
    case TILE_KEEP_AWAKE:
      drawQuickIcon(renderer, QuickCoffee32, TILE_ICON, x, y, ink);
      break;
    case TILE_STATUS_BAR:
      drawQuickIcon(renderer, QuickKeyboardOff32, TILE_ICON, x, y, ink);
      break;
    case TILE_AUTO_PAGE_TURN:
      drawQuickIcon(renderer, QuickCirclePlay32, TILE_ICON, x, y, ink);
      break;
    case TILE_BIONIC:
      drawQuickIcon(renderer, QuickBold32, TILE_ICON, x, y, ink);
      break;
    case TILE_SWAP_SIDE_KEYS:
      drawQuickIcon(renderer, QuickArrowDownUp32, TILE_ICON, x, y, ink);
      break;
    case TILE_ROTATE_180:
      drawQuickIcon(renderer, QuickSquareAxisHorizontal32, TILE_ICON, x, y, ink);
      break;
    case TILE_TEXT_DARKNESS:
      // A bold A over three level bars, filled up to the current level.
      centredText(UI_12_FONT_ID, "A", y - 2);
      for (int k = 0; k < textDarkness::COUNT; k++) {
        const int bx = x + 3 + k * 9;
        if (k <= SETTINGS.textDarkness) {
          renderer.fillRect(bx, y + 25, 8, 6, ink);
        } else {
          renderer.drawRect(bx, y + 25, 8, 6, 1, ink);
        }
      }
      break;
    case TILE_REFRESH_FREQUENCY: {
      // Pages between full refreshes.
      static constexpr const char* kLabels[] = {"1", "5", "10", "15", "30"};
      static_assert(sizeof(kLabels) / sizeof(kLabels[0]) == CrossPointSettings::REFRESH_FREQUENCY_COUNT,
                    "one label per refresh frequency");
      const uint8_t f = std::min<uint8_t>(SETTINGS.refreshFrequency, CrossPointSettings::REFRESH_FREQUENCY_COUNT - 1);
      centredText(UI_12_FONT_ID, kLabels[f], y + (TILE_ICON - renderer.getLineHeight(UI_12_FONT_ID)) / 2 - 3);
      renderer.fillRect(x + 6, y + 29, 20, 2, ink);
      break;
    }
    case TILE_SCREENSHOT:
      drawQuickIcon(renderer, QuickCamera32, TILE_ICON, x, y, ink);
      break;
    case TILE_SYNC:
      drawQuickIcon(renderer, QuickCloudSync32, TILE_ICON, x, y, ink);
      break;
    case TILE_BOOKMARK:
      drawQuickIcon(renderer, QuickBookmarkPlus32, TILE_ICON, x, y, ink);
      break;
    default:
      break;
  }
}

void FrontlightPanelActivity::drawTiles() const {
  // Buttons-only boards need a visible target; on a touch board there is no focus.
  const bool showFocus = !mappedInput.hasTouch() && focusedRow == tileRow();
  for (int i = 0; i < tileCount; i++) {
    const Rect& b = tiles[i];
    const int tile = slotTile[i];
    const bool enabled = tileEnabled(tile);
    const bool on = enabled && tileOn(tile);
    // Filled while on (dark mode, touch page turns, edge gestures, Bluetooth), outlined
    // otherwise; the rest are actions, so always outlined.
    if (on) {
      renderer.fillRoundedRect(b.x, b.y, b.width, b.height, BUTTON_RADIUS, Color::Black);
    } else {
      renderer.drawRoundedRect(b.x, b.y, b.width, b.height, OUTLINE, BUTTON_RADIUS, true);
    }
    if (showFocus && i == focusedTile) {
      renderer.drawRoundedRect(b.x - TILE_FOCUS_GAP, b.y - TILE_FOCUS_GAP, b.width + 2 * TILE_FOCUS_GAP,
                               b.height + 2 * TILE_FOCUS_GAP, OUTLINE, BUTTON_RADIUS + TILE_FOCUS_GAP, true);
    }

    const int ix = b.x + (b.width - TILE_ICON) / 2;
    const int iy = b.y + (b.height - TILE_ICON) / 2;
    const bool ink = !on;
    switch (tile) {
      case TILE_DARK:
        drawQuickIcon(renderer, QuickMoon32, TILE_ICON, ix, iy, ink);
        break;
      case TILE_REFRESH:
        drawQuickIcon(renderer, QuickRefresh32, TILE_ICON, ix, iy, ink);
        break;
      case TILE_ROTATE: {
        // An underlined T turned to the saved reading orientation relative to
        // the screen right now, so the tile previews where the next tap lands
        // (outside the reader the panel sits in the UI's orientation). The
        // ORIENTATION values and GfxRenderer::Orientation share their order:
        // each step is a quarter turn clockwise.
        constexpr int count = CrossPointSettings::ORIENTATION_COUNT;
        const int turns = (SETTINGS.orientation + count - static_cast<int>(renderer.getOrientation())) % count;
        // Same mapping as upstream: a step clockwise in orientation shows the T
        // a quarter turn counter-clockwise.
        const int iconTurns = (count - turns) % count;
        constexpr int glyph = 24;
        constexpr int inset = (TILE_ICON - glyph) / 2;
        drawQuickIcon(renderer, QuickText24, glyph, ix + inset, iy + inset, ink, iconTurns);
        // Underline under the glyph's baseline, turned with it (32px box).
        struct Bar {
          int8_t x, y, w, h;
        };
        static constexpr Bar underlines[] = {{4, 29, 24, 3}, {0, 4, 3, 24}, {4, 0, 24, 3}, {29, 4, 3, 24}};
        const Bar& u = underlines[iconTurns];
        renderer.fillRect(ix + u.x, iy + u.y, u.w, u.h, ink);
        break;
      }
      case TILE_TOUCH:
        drawQuickIcon(renderer, QuickPointer32, TILE_ICON, ix, iy, ink);
        break;
#if FREEINK_CAP_TOUCH
      case TILE_EDGE: {
        // No bitmap for it: a bar for the screen edge and an arrow pulling in
        // from it, drawn from primitives.
        constexpr int bar = 4;
        constexpr int shaftH = 4;
        constexpr int head = 9;  // half-height of the arrowhead
        renderer.fillRect(ix + 2, iy, bar, TILE_ICON, ink);
        const int cy = iy + TILE_ICON / 2;
        const int tipX = ix + TILE_ICON - 2;
        renderer.fillRect(ix + 10, cy - shaftH / 2, tipX - head - (ix + 10), shaftH, ink);
        for (int d = 0; d <= head; d++) {
          // Column by column, narrowing to the tip.
          renderer.fillRect(tipX - head + d, cy - (head - d), 1, 2 * (head - d) + 1, ink);
        }
        break;
      }
#endif
      case TILE_FONT_LAYOUT:
        drawQuickIcon(renderer, QuickCaseSensitive32, TILE_ICON, ix, iy, ink);
        break;
      case TILE_BLUETOOTH:
        drawQuickIcon(renderer, on ? QuickBluetooth32 : QuickBluetoothOff32, TILE_ICON, ix, iy, ink);
        break;
      default:
        drawExtraIcon(tile, ix, iy, ink);
        break;
    }
    if (!enabled) {
      // Greyed out: knock every other pixel of the outlined tile back to white,
      // a 50% checkerboard that reads as disabled on a 1-bit panel. (The dither
      // fills replace both inks, so they cannot fade what is already drawn.)
      for (int py = b.y; py < b.y + b.height; py++) {
        for (int px = b.x + ((py - b.y) & 1); px < b.x + b.width; px += 2) {
          renderer.drawPixel(px, py, false);
        }
      }
    }
  }
}

void FrontlightPanelActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();

  // The card. Everything outside it is left as the screen underneath.
  renderer.fillRect(card.x, card.y, card.width, card.height, false);
  if (anchor == PanelAnchor::Top) {
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.homeTopPadding - metrics.topPadding}, nullptr);
  }

  for (int row = 0; row < sliderCount(); row++) drawRow(row);
  drawTiles();

  // A rule along every card edge that faces the page, and the grabber in the
  // band on the inner edge.
  const int cardRight = card.x + card.width;
  const int cardBottom = card.y + card.height;
  switch (anchor) {
    case PanelAnchor::Top:
      renderer.fillRect(card.x, cardBottom - BOTTOM_RULE, card.width, BOTTOM_RULE, true);
      renderer.fillRoundedRect(card.x + (card.width - GRABBER_WIDTH) / 2,
                               cardBottom - BOTTOM_RULE - GRABBER_MARGIN - GRABBER_HEIGHT, GRABBER_WIDTH,
                               GRABBER_HEIGHT, GRABBER_HEIGHT / 2, Color::Black);
      break;
    case PanelAnchor::Bottom:
      renderer.fillRect(card.x, card.y, card.width, BOTTOM_RULE, true);
      renderer.fillRoundedRect(card.x + (card.width - GRABBER_WIDTH) / 2, card.y + BOTTOM_RULE + GRABBER_MARGIN,
                               GRABBER_WIDTH, GRABBER_HEIGHT, GRABBER_HEIGHT / 2, Color::Black);
      break;
    case PanelAnchor::Left:
    case PanelAnchor::Right: {
      const bool fromLeft = anchor == PanelAnchor::Left;
      const int innerRuleX = fromLeft ? cardRight - BOTTOM_RULE : card.x;
      renderer.fillRect(innerRuleX, card.y, BOTTOM_RULE, card.height, true);
      if (card.y > 0) renderer.fillRect(card.x, card.y, card.width, BOTTOM_RULE, true);
      if (cardBottom < height) renderer.fillRect(card.x, cardBottom - BOTTOM_RULE, card.width, BOTTOM_RULE, true);
      const int grabberX =
          fromLeft ? cardRight - BOTTOM_RULE - GRABBER_MARGIN - GRABBER_HEIGHT : card.x + BOTTOM_RULE + GRABBER_MARGIN;
      renderer.fillRoundedRect(grabberX, card.y + (card.height - GRABBER_WIDTH) / 2, GRABBER_HEIGHT, GRABBER_WIDTH,
                               GRABBER_HEIGHT / 2, Color::Black);
      break;
    }
  }

  // Dark mode was switched from here: bring the page beneath into the new
  // polarity too (the activity underneath repaints it properly on pop).
  // Inverting the whole frame and then the card again leaves the card as drawn.
  if (invertBeneath) {
    renderer.invertRect(0, 0, width, height);
    renderer.invertRect(card.x, card.y, card.width, card.height);
    invertBeneath = false;
  }
  // The frame beneath is already in dark-mode polarity, so only the card needs
  // flipping to match it.
  if (SETTINGS.darkMode) renderer.invertRect(card.x, card.y, card.width, card.height);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

#endif  // FREEINK_CAP_FRONTLIGHT
