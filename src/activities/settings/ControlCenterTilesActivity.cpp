#include "ControlCenterTilesActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/TouchListNav.h"

namespace {
using S = CrossPointSettings;

StrId tileLabel(const uint8_t tile) {
  switch (tile) {
    case S::CC_TILE_DARK:
      return StrId::STR_READER_DARK_MODE;
    case S::CC_TILE_REFRESH:
      return StrId::STR_FORCE_REFRESH;
    case S::CC_TILE_ROTATE:
      return StrId::STR_READER_ACTION_ROTATE_SCREEN;
    case S::CC_TILE_TOUCH:
      return StrId::STR_CC_TILE_PAGE_TURN_GESTURES;
    case S::CC_TILE_EDGE:
      return StrId::STR_CC_TILE_EDGE_GESTURES;
    case S::CC_TILE_BLUETOOTH:
      return StrId::STR_BLUETOOTH;
    case S::CC_TILE_FONT_LAYOUT:
      return StrId::STR_FONT_LAYOUT_PREVIEW;
    case S::CC_TILE_KEEP_AWAKE:
      return StrId::STR_CC_TILE_KEEP_AWAKE;
    case S::CC_TILE_STATUS_BAR:
      return StrId::STR_CC_TILE_STATUS_BAR;
    case S::CC_TILE_AUTO_PAGE_TURN:
      return StrId::STR_CC_TILE_AUTO_PAGE_TURN;
    case S::CC_TILE_BIONIC:
      return StrId::STR_BIONIC_READING;
    case S::CC_TILE_SWAP_SIDE_KEYS:
      return StrId::STR_CC_TILE_SWAP_SIDE_KEYS;
    case S::CC_TILE_ROTATE_180:
      return StrId::STR_READER_ACTION_ROTATE_180;
    case S::CC_TILE_TEXT_DARKNESS:
      return StrId::STR_TEXT_DARKNESS;
    case S::CC_TILE_REFRESH_FREQUENCY:
      return StrId::STR_REFRESH_FREQ;
    case S::CC_TILE_SCREENSHOT:
      return StrId::STR_CC_TILE_SCREENSHOT;
    case S::CC_TILE_SYNC:
      return StrId::STR_CC_TILE_SYNC;
    case S::CC_TILE_BOOKMARK:
    default:
      return StrId::STR_CC_TILE_BOOKMARK;
  }
}
}  // namespace

void ControlCenterTilesActivity::onEnter() {
  Activity::onEnter();
  selectedIndex = 0;
  tilesOnEnter = SETTINGS.controlCenterTiles;
  // The panel's order (FrontlightPanelActivity::Tile follows CC_TILE_*).
  rowCount = 0;
  for (uint8_t tile = 0; tile < S::CC_TILE_COUNT; tile++) {
#if !FREEINK_CAP_TOUCH
    if (tile == S::CC_TILE_EDGE) continue;
#endif
    rows[rowCount++] = tile;
  }
  requestUpdate();
}

void ControlCenterTilesActivity::toggle(const int index) {
  if (index < 0 || index >= rowCount) return;
  SETTINGS.controlCenterTiles ^= 1u << rows[index];
}

void ControlCenterTilesActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    // One write for the visit, and none if it ends where it started.
    if (SETTINGS.controlCenterTiles != tilesOnEnter) SETTINGS.saveToFile();
    finish();
    return;
  }

  int tappedIndex;
  switch (TouchListNav::tapRow(mappedInput, listRect(), rowCount, selectedIndex, /*hasSubtitle=*/false, tappedIndex)) {
    case TouchListNav::TapResult::SelectionMoved:
      selectedIndex = tappedIndex;
      requestUpdate();
      return;
    case TouchListNav::TapResult::Activated:
      selectedIndex = tappedIndex;
      toggle(selectedIndex);
      requestUpdate();
      return;
    case TouchListNav::TapResult::None:
      break;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    toggle(selectedIndex);
    requestUpdate();
    return;
  }

  // Full Touch: a vertical swipe turns a page of the list.
  const int pageItems = GUI.listGeometry(listRect(), selectedIndex, /*hasSubtitle=*/false).pageItems;
  if (TouchListNav::pageSwipe(mappedInput, rowCount, pageItems, selectedIndex)) {
    requestUpdate();
    return;
  }

  buttonNavigator.onNextRelease([this] {
    selectedIndex = ButtonNavigator::nextIndex(selectedIndex, rowCount);
    requestUpdate();
  });
  buttonNavigator.onPreviousRelease([this] {
    selectedIndex = ButtonNavigator::previousIndex(selectedIndex, rowCount);
    requestUpdate();
  });
  buttonNavigator.onNextContinuous([this] {
    selectedIndex = ButtonNavigator::nextIndex(selectedIndex, rowCount);
    requestUpdate();
  });
  buttonNavigator.onPreviousContinuous([this] {
    selectedIndex = ButtonNavigator::previousIndex(selectedIndex, rowCount);
    requestUpdate();
  });
}

// List body between the header and the button hints; shared by render() and
// the tap hit-testing.
Rect ControlCenterTilesActivity::listRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight =
      renderer.getScreenHeight() - contentTop - metrics.buttonHintsHeight - metrics.verticalSpacing * 2;
  return Rect{0, contentTop, renderer.getScreenWidth(), contentHeight};
}

void ControlCenterTilesActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 tr(STR_CONTROL_CENTER_BUTTONS));

  GUI.drawList(
      renderer, listRect(), rowCount, selectedIndex,
      [this](const int index) -> std::string { return I18N.get(tileLabel(rows[index])); }, nullptr, nullptr,
      [this](const int index) -> std::string {
        return SETTINGS.controlCenterTileShown(rows[index]) ? tr(STR_SHOW) : tr(STR_HIDE);
      },
      true);

  const auto labels = mappedInput.mapLabels(tr(STR_SAVE_AND_BACK), tr(STR_TOGGLE), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
