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
    default:
      return StrId::STR_FONT_LAYOUT_PREVIEW;
  }
}
}  // namespace

void ControlCenterTilesActivity::onEnter() {
  Activity::onEnter();
  selectedIndex = 0;
  hiddenOnEnter = SETTINGS.controlCenterHiddenTiles;
  // The panel's order (FrontlightPanelActivity::Tile): Bluetooth before Font & Layout.
  static constexpr uint8_t kOrder[] = {S::CC_TILE_DARK, S::CC_TILE_REFRESH,   S::CC_TILE_ROTATE,     S::CC_TILE_TOUCH,
                                       S::CC_TILE_EDGE, S::CC_TILE_BLUETOOTH, S::CC_TILE_FONT_LAYOUT};
  rowCount = 0;
  for (const uint8_t tile : kOrder) {
#if !FREEINK_CAP_TOUCH
    if (tile == S::CC_TILE_EDGE) continue;
#endif
    rows[rowCount++] = tile;
  }
  requestUpdate();
}

void ControlCenterTilesActivity::toggle(const int index) {
  if (index < 0 || index >= rowCount) return;
  SETTINGS.controlCenterHiddenTiles ^= static_cast<uint8_t>(1u << rows[index]);
}

void ControlCenterTilesActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    // One write for the visit, and none if it ends where it started.
    if (SETTINGS.controlCenterHiddenTiles != hiddenOnEnter) SETTINGS.saveToFile();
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

  buttonNavigator.onNextRelease([this] {
    selectedIndex = ButtonNavigator::nextIndex(selectedIndex, rowCount);
    requestUpdate();
  });
  buttonNavigator.onPreviousRelease([this] {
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
