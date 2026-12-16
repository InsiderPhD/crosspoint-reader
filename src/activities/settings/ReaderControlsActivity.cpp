#include "ReaderControlsActivity.h"

#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <I18n.h>

#include <cstdio>
#include <memory>

#include "MappedInputManager.h"
#include "ReaderActionSelectActivity.h"
#include "ReaderButtonsActivity.h"
#include "ReaderComboListActivity.h"
#include "ReaderMapActivity.h"
#include "ReaderSwipesActivity.h"
#include "ReaderTapsActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/TouchListNav.h"

void ReaderControlsActivity::onEnter() {
  Activity::onEnter();
  layerCount = 0;
#if FREEINK_CAP_TOUCH
  layers[layerCount++] = Layer::Taps;
  layers[layerCount++] = Layer::Swipes;
#endif
  layers[layerCount++] = Layer::Buttons;
  if (gpio.hasToggleSwitch()) layers[layerCount++] = Layer::Switch;
  layers[layerCount++] = Layer::Combos;
#if FREEINK_CAP_TOUCH
  layers[layerCount++] = Layer::HoldZones;
#endif
  selectedRow = 0;
  isDirty = false;
  escapeRefused = false;
  requestUpdate();
}

const char* ReaderControlsActivity::layerTitle(const Layer layer) const {
  switch (layer) {
    case Layer::Taps:
      return tr(STR_READER_LAYER_TAPS);
    case Layer::Swipes:
      return tr(STR_READER_LAYER_SWIPES);
    case Layer::Buttons:
      return tr(STR_READER_LAYER_BUTTONS);
    case Layer::Switch:
      return tr(STR_SLIDE_SWITCH);
    case Layer::Combos:
      return tr(STR_CUSTOM_COMBOS);
    case Layer::HoldZones:
      return tr(STR_HOLD_APPLIES_TO_ZONES);
  }
  return "";
}

const char* ReaderControlsActivity::layerValue(const Layer layer) const {
  switch (layer) {
    case Layer::Switch:
      return actionName(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerSlideSwitch));
    case Layer::Combos: {
      static char buf[16];
      uint8_t defined = 0;
      for (uint8_t slot = 0; slot < CrossPointSettings::READER_COMBO_SLOTS; slot++) {
        if (SETTINGS.readerComboButtons[slot] != 0) defined++;
      }
      if (defined == 0) return tr(STR_NONE_OPT);
      snprintf(buf, sizeof(buf), tr(STR_COMBOS_SET_FORMAT), static_cast<unsigned>(defined));
      return buf;
    }
    case Layer::HoldZones:
      return SETTINGS.holdZonesOn() ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case Layer::Taps:
    case Layer::Swipes:
    case Layer::Buttons:
      break;
  }
  return "";
}

void ReaderControlsActivity::openLayer(const Layer layer) {
  // Each layer screen saves its own edits on exit.
  const auto repaint = [this](const ActivityResult&) { requestUpdate(); };
  switch (layer) {
    case Layer::Taps:
      startActivityForResult(std::make_unique<ReaderTapsActivity>(renderer, mappedInput), repaint);
      return;
    case Layer::Swipes:
      startActivityForResult(std::make_unique<ReaderSwipesActivity>(renderer, mappedInput), repaint);
      return;
    case Layer::Buttons:
      startActivityForResult(std::make_unique<ReaderButtonsActivity>(renderer, mappedInput), repaint);
      return;
    case Layer::Switch:
      pickSwitchAction();
      return;
    case Layer::Combos:
      startActivityForResult(std::make_unique<ReaderComboListActivity>(renderer, mappedInput), repaint);
      return;
    case Layer::HoldZones: {
      // On: a hold runs its zone's own action (Taps shows a Hold chip per
      // zone). Off: a hold is the Hold Action word gesture. Turning it off can
      // take away the last way out of a book (a zone hold bound to the menu).
      const bool wasOn = SETTINGS.holdZonesOn();
      SETTINGS.setHoldZones(!wasOn);
      if (SETTINGS.hasReaderEscape()) {
        isDirty = true;
      } else {
        SETTINGS.setHoldZones(wasOn);
        escapeRefused = true;
      }
      requestUpdate();
      return;
    }
  }
}

void ReaderControlsActivity::pickSwitchAction() {
  // The slide switch takes only on/off actions, which its position sets (see
  // CrossPointSettings::isSwitchableReaderAction and main.cpp handleSlideSwitch).
  startActivityForResult(std::make_unique<ReaderActionSelectActivity>(renderer, mappedInput, tr(STR_SLIDE_SWITCH),
                                                                      SETTINGS.readerSlideSwitch,
                                                                      /*switchableOnly=*/true),
                         [this](const ActivityResult& result) {
                           const auto* picked = std::get_if<ReaderActionResult>(&result.data);
                           if (!picked || picked->action == SETTINGS.readerSlideSwitch) return;
                           if (ReaderMapActivity::applyPick(&SETTINGS.readerSlideSwitch, picked->action)) {
                             isDirty = true;
                           } else {
                             escapeRefused = true;
                           }
                           requestUpdate();
                         });
}

void ReaderControlsActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    // Backstop for edits the per-pick guards cannot see (Custom Combos).
    if (SETTINGS.ensureReaderEscape()) isDirty = true;
    if (isDirty) SETTINGS.saveToFile();
    finish();
    return;
  }

  int tappedIndex;
  switch (TouchListNav::tapRow(mappedInput, listRect(), layerCount, selectedRow, /*hasSubtitle=*/false, tappedIndex)) {
    case TouchListNav::TapResult::SelectionMoved:
      selectedRow = static_cast<uint8_t>(tappedIndex);
      requestUpdate();
      return;
    case TouchListNav::TapResult::Activated:
      selectedRow = static_cast<uint8_t>(tappedIndex);
      openLayer(layers[selectedRow]);
      return;
    case TouchListNav::TapResult::None:
      break;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    openLayer(layers[selectedRow]);
    return;
  }

  buttonNavigator.onNextRelease([this] {
    selectedRow = static_cast<uint8_t>(ButtonNavigator::nextIndex(selectedRow, layerCount));
    requestUpdate();
  });
  buttonNavigator.onPreviousRelease([this] {
    selectedRow = static_cast<uint8_t>(ButtonNavigator::previousIndex(selectedRow, layerCount));
    requestUpdate();
  });
}

// List body between the header and the button hints. Shared by render() and
// the loop()'s tap hit-testing so the two can never disagree.
Rect ReaderControlsActivity::listRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int topOffset = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight =
      renderer.getScreenHeight() - topOffset - metrics.buttonHintsHeight - metrics.verticalSpacing;
  return Rect{0, topOffset, renderer.getScreenWidth(), contentHeight};
}

void ReaderControlsActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();

  renderer.clearScreen();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_READER_CONTROLS));
  GUI.drawList(
      renderer, listRect(), layerCount, selectedRow,
      [this](int index) -> std::string { return layerTitle(layers[index]); }, nullptr, nullptr,
      [this](int index) -> std::string { return layerValue(layers[index]); }, true, nullptr);

  const auto hints = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, hints.btn1, hints.btn2, hints.btn3, hints.btn4);

  if (escapeRefused) {
    // Stays up until the next repaint (the next input).
    GUI.drawPopup(renderer, tr(STR_READER_ESCAPE_REQUIRED));
    escapeRefused = false;
  }

  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}

const char* ReaderControlsActivity::actionName(const CrossPointSettings::READER_ACTION action) {
  switch (action) {
    case CrossPointSettings::READER_ACTION_NONE:
      return tr(STR_NONE_OPT);
    case CrossPointSettings::READER_ACTION_PAGE_FORWARD:
      return tr(STR_NEXT_PAGE);
    case CrossPointSettings::READER_ACTION_PAGE_BACK:
      return tr(STR_PREV_PAGE);
    case CrossPointSettings::READER_ACTION_SKIP_CHAPTER_FORWARD:
      return tr(STR_READER_ACTION_SKIP_CHAPTER_FORWARD);
    case CrossPointSettings::READER_ACTION_SKIP_CHAPTER_BACK:
      return tr(STR_READER_ACTION_SKIP_CHAPTER_BACK);
    case CrossPointSettings::READER_ACTION_OPEN_MENU:
      return tr(STR_READER_ACTION_OPEN_MENU);
    case CrossPointSettings::READER_ACTION_GO_HOME:
      return tr(STR_HOME);
    case CrossPointSettings::READER_ACTION_FILE_BROWSER:
      return tr(STR_READER_ACTION_FILE_BROWSER);
    case CrossPointSettings::READER_ACTION_SYNC:
      return tr(STR_READER_ACTION_SYNC);
    case CrossPointSettings::READER_ACTION_BOOKMARK:
      return tr(STR_READER_ACTION_BOOKMARK);
    case CrossPointSettings::READER_ACTION_FORCE_REFRESH:
      return tr(STR_REFRESH);
    case CrossPointSettings::READER_ACTION_DARK_MODE:
      // Short variant; settings/menu keep the full STR_READER_DARK_MODE wording.
      return tr(STR_READER_ACTION_DARK_MODE);
    case CrossPointSettings::READER_ACTION_SCREENSHOT:
      return tr(STR_READER_ACTION_SCREENSHOT);
    case CrossPointSettings::READER_ACTION_FOOTNOTES:
      // Short variant; the reader menu keeps the full STR_FOOTNOTES wording.
      return tr(STR_READER_ACTION_FOOTNOTES);
    case CrossPointSettings::READER_ACTION_AUTO_PAGE_TURN:
      return tr(STR_READER_ACTION_AUTO_PAGE_TURN);
    case CrossPointSettings::READER_ACTION_READING_STATS:
      return tr(STR_CAT_STATS);
    case CrossPointSettings::READER_ACTION_BIONIC_READING:
      return tr(STR_READER_ACTION_BIONIC_READING);
    case CrossPointSettings::READER_ACTION_BUTTON_HINTS:
      return tr(STR_READER_ACTION_BUTTON_HINTS);
    case CrossPointSettings::READER_ACTION_ROTATE_SCREEN:
      return tr(STR_READER_ACTION_ROTATE_SCREEN);
    case CrossPointSettings::READER_ACTION_CREATE_CLIPPING:
      return tr(STR_READER_ACTION_CREATE_CLIPPING);
    case CrossPointSettings::READER_ACTION_TOGGLE_BLUETOOTH:
      // Deliberately short (like the other action labels); the reader menu row
      // keeps the full STR_BT_REMOTE_TOGGLE wording.
      return tr(STR_READER_ACTION_BLUETOOTH);
    case CrossPointSettings::READER_ACTION_HIDE_STATUS_BAR:
      return tr(STR_READER_ACTION_STATUS_BAR);
    case CrossPointSettings::READER_ACTION_DICTIONARY:
      return tr(STR_LOOKUP);
    case CrossPointSettings::READER_ACTION_TOGGLE_FRONTLIGHT:
      return tr(STR_READER_ACTION_FRONTLIGHT);
    case CrossPointSettings::READER_ACTION_SELECT_CHAPTER:
      return tr(STR_SELECT_CHAPTER);
    case CrossPointSettings::READER_ACTION_ROTATE_180:
      return tr(STR_READER_ACTION_ROTATE_180);
    case CrossPointSettings::READER_ACTION_TOGGLE_PAGE_TURN_GESTURES:
      return tr(STR_DISABLE_PAGE_TURN_GESTURES);
    case CrossPointSettings::READER_ACTION_LIGHT_PANEL:
      return tr(STR_LIGHT_PANEL);
    case CrossPointSettings::READER_ACTION_DELETE_PAGE_CLIPPINGS:
      return tr(STR_READER_ACTION_DELETE_CLIPPINGS);
    case CrossPointSettings::READER_ACTION_VIEW_IMAGES:
      return tr(STR_READER_ACTION_VIEW_IMAGES);
    case CrossPointSettings::READER_ACTION_BOOKMARK_LIST:
      return tr(STR_BOOKMARKS);
    case CrossPointSettings::READER_ACTION_CLIPPING_LIST:
      return tr(STR_CLIPPINGS);
    case CrossPointSettings::READER_ACTION_GO_TO_PERCENT:
      return tr(STR_GO_TO_PERCENT);
    case CrossPointSettings::READER_ACTION_FONT_LAYOUT:
      return tr(STR_FONT_LAYOUT_PREVIEW);
    default:
      return tr(STR_NONE_OPT);
  }
}
