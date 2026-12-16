#pragma once

#include <HalFrontlight.h>

#include <cstdint>

#include "CrossPointSettings.h"

// The screen edge the light panel's card hangs from. Declared on every build
// (no frontlight fence) so the readers can name it unconditionally.
enum class PanelAnchor : uint8_t { Top, Bottom, Left, Right };

// The edge a swipe came FROM, for a panel opened by a Reader Controls swipe
// (CrossPointSettings::READER_SWIPE): an edge pull anchors to its own edge, a
// plain swipe to the edge it started towards the far side from (swipe up = from
// the bottom). Anything else, including no swipe at all, keeps the top.
constexpr PanelAnchor panelAnchorForSwipe(const uint8_t swipe) {
  using S = CrossPointSettings;
  switch (swipe) {
    case S::READER_SWIPE_EDGE_BOTTOM:
    case S::READER_SWIPE_UP:
      return PanelAnchor::Bottom;
    case S::READER_SWIPE_EDGE_LEFT:
    case S::READER_SWIPE_RIGHT:
      return PanelAnchor::Left;
    case S::READER_SWIPE_EDGE_RIGHT:
    case S::READER_SWIPE_LEFT:
      return PanelAnchor::Right;
    default:
      return PanelAnchor::Top;
  }
}

#if FREEINK_CAP_FRONTLIGHT

#include <GfxRenderer.h>

#include <cstdint>

#include "activities/Activity.h"
#include "components/themes/BaseTheme.h"
#include "util/ButtonNavigator.h"

class MappedInputManager;

/**
 * Light panel ("Control Center"): a card hanging from one screen edge (the top
 * unless a Reader Controls swipe from another edge opened it) with a brightness and a
 * warmth slider, -/+ steppers, an on/off button and a row of quick-action tiles
 * (dark mode, full refresh, rotate, touch page turns, Font & Layout,
 * Bluetooth). Mirrors the layout of upstream CrossPoint's control center so
 * people moving between firmwares find the light where they expect it, but
 * drawn with our own renderer/GUI calls and our brightness model (0 = off,
 * frontlightLastBrightness = the level to come back to).
 *
 * A card on the left or right edge is a narrow sheet: the sliders run
 * vertically (filling upwards, + above the track and - below it, On/Off under
 * brightness) side by side, with the tiles in a three-column grid beneath them
 * (beside them when the screen is too short to stack the two, i.e. landscape).
 *
 * Drawn over whatever the framebuffer already holds (the page or screen beneath),
 * so it never clears the screen; the activity underneath repaints on pop.
 *
 * Opened by READER_ACTION_LIGHT_PANEL (bound by default to the reader's
 * top-edge swipe, see CrossPointSettings::READER_SWIPE) and by a tap on the
 * status bar of Home, the file browser, the library and Settings.
 *
 * The light follows every change live; settings are written once, on exit, and
 * only if something changed.
 *
 * Rotate, Font & Layout and Bluetooth need the EPUB reader (a re-layout; the
 * laid-out chapter dropped for the editor; the heap release BLE needs), so when
 * it opens the panel with readerActions set those tiles close the panel and
 * hand the action back as a ReaderActionResult for its executeReaderAction().
 * Everywhere else (Home, the browsers, Settings, XTC) Rotate only changes the
 * saved reading orientation and the Bluetooth tile is greyed out and ignores
 * taps, since BLE runs only inside the reader. Font & Layout opens the global
 * editor straight from the panel there, except over an XTC book (pre-rendered
 * pages, nothing to edit), where the tile is not shown.
 */
class FrontlightPanelActivity final : public Activity {
 public:
  FrontlightPanelActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const bool readerActions = false,
                          const PanelAnchor anchor = PanelAnchor::Top)
      : Activity("FrontlightPanel", renderer, mappedInput), readerActions(readerActions), anchor(anchor) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handlesDirectTouch() const override { return true; }
  // Only while a slider is being dragged: the drag would otherwise end as a
  // swipe and inject Back. The rest of the time the Back swipe closes the panel.
  bool ownsSwipes() const override { return dragRow >= 0; }
  // The panel's own sliders set the light here; an edge drag would leave them
  // stale, and an edge swipe bound to Light Panel would stack a second one.
  bool blocksEdgeGestures() const override { return true; }
  bool handlesHomeTap() const override { return true; }
  // Opened over the reader, the panel must not cost a connected page turner.
  bool keepsBluetoothActive() const override;

 private:
  enum Row : int8_t { ROW_BRIGHTNESS = 0, ROW_WARMTH = 1 };
  // Quick-action tiles, left to right. Font & Layout is not offered over an
  // XTC book, so it comes last and dropping it just shortens the row.
  // Bluetooth is always shown but only works over the EPUB reader; elsewhere
  // it is drawn greyed out and ignores taps (tileEnabled).
  // Quick-action tiles in panel order. The ids are the Settings bits
  // (CrossPointSettings::CC_TILE_*), so Control Center Buttons and the panel
  // agree; the first seven are on by default, the rest opt-in. Edge exists
  // only on touch boards, Font & Layout not over an XTC book. Tiles that need
  // the EPUB reader (Bluetooth, Auto, Rotate 180, Screenshot, Sync, Bookmark)
  // are greyed out elsewhere and ignore taps (tileEnabled).
  using S = CrossPointSettings;
  enum Tile : int8_t {
    TILE_DARK = S::CC_TILE_DARK,
    TILE_REFRESH = S::CC_TILE_REFRESH,
    TILE_ROTATE = S::CC_TILE_ROTATE,
    TILE_TOUCH = S::CC_TILE_TOUCH,
    TILE_EDGE = S::CC_TILE_EDGE,
    TILE_BLUETOOTH = S::CC_TILE_BLUETOOTH,
    TILE_FONT_LAYOUT = S::CC_TILE_FONT_LAYOUT,
    TILE_KEEP_AWAKE = S::CC_TILE_KEEP_AWAKE,
    TILE_STATUS_BAR = S::CC_TILE_STATUS_BAR,
    TILE_AUTO_PAGE_TURN = S::CC_TILE_AUTO_PAGE_TURN,
    TILE_BIONIC = S::CC_TILE_BIONIC,
    TILE_SWAP_SIDE_KEYS = S::CC_TILE_SWAP_SIDE_KEYS,
    TILE_ROTATE_180 = S::CC_TILE_ROTATE_180,
    TILE_TEXT_DARKNESS = S::CC_TILE_TEXT_DARKNESS,
    TILE_REFRESH_FREQUENCY = S::CC_TILE_REFRESH_FREQUENCY,
    TILE_SCREENSHOT = S::CC_TILE_SCREENSHOT,
    TILE_SYNC = S::CC_TILE_SYNC,
    TILE_BOOKMARK = S::CC_TILE_BOOKMARK,
    TILE_MAX = S::CC_TILE_COUNT
  };

  // One slider row's geometry, laid out once in onEnter() (orientation cannot
  // change while the panel is up) and shared by render() and hit-testing.
  // On a side card a "row" is a column.
  struct RowLayout {
    Rect caption;  // band the name and percentage are drawn in
    Rect minus;
    Rect track;
    Rect plus;
    Rect toggle;  // width 0 on rows without one
  };

  // Side cards (left/right edge): vertical sliders and a grid of tiles.
  bool vertical() const { return anchor == PanelAnchor::Left || anchor == PanelAnchor::Right; }
  void layout();
  void layoutBand();  // top and bottom cards
  void layoutSide();  // left and right cards
  const char* rowLabel(int row) const;
  // The whole touch target of the tile in a slot: its share of the strip, or its grid cell.
  Rect tileSlot(int slot) const;
  // Slider rows; the tile row comes after them, at index sliderCount().
  int sliderCount() const { return hasWarmthRow ? 2 : 1; }
  int tileRow() const { return sliderCount(); }
  // No tile row when every tile is turned off (Settings > Controls > Control Center).
  int rowCount() const { return sliderCount() + (tileCount > 0 ? 1 : 0); }
  uint8_t rowValue(int row) const { return row == ROW_BRIGHTNESS ? brightness : warmth; }
  void setRowValue(int row, int value);
  int valueAt(int row, int x, int y) const;
  void applyLight() const;
  void toggleLight();
  void toggleDarkMode();
  void runTile(int tile);
  // Closes the panel and has the EPUB reader run the action.
  void handBack(uint8_t readerAction);
  bool tileOn(int tile) const;
  // False for a tile that is shown but cannot run here (Bluetooth off the EPUB reader).
  bool tileEnabled(int tile) const;
  void close();
  void drawRow(int row) const;
  void drawTiles() const;
  void drawExtraIcon(int tile, int x, int y, bool ink) const;

  ButtonNavigator buttonNavigator;
  RowLayout rows[2];               // filled by layout()
  Rect tiles[TILE_MAX];            // per slot, filled by layout()
  Rect tileSlots[TILE_MAX];        // each slot's whole touch target, filled by layout()
  int8_t slotTile[TILE_MAX] = {};  // the Tile in each slot, set in onEnter()
  int tileCount = 0;               // slots in use: tiles shown and offered here
  const bool readerActions;
  const PanelAnchor anchor;
  // The card, in logical screen coordinates; everything outside it is the
  // screen beneath. Filled by layout().
  Rect card;
  bool hasWarmthRow = false;

  uint8_t brightness = 0;  // 1-100: the level the light is (or will be) on at
  uint8_t warmth = 0;
  bool lightOn = false;
  bool dirty = false;
  // Dark mode flipped since the last render: the screen beneath the card is
  // still in the old polarity and gets inverted on the next render.
  bool invertBeneath = false;

  int focusedRow = ROW_BRIGHTNESS;  // button navigation only
  int focusedTile = 0;              // a slot; button navigation only, on the tile row
  int dragRow = -1;
};

#endif  // FREEINK_CAP_FRONTLIGHT
