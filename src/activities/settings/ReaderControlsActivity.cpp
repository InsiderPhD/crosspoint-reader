#include "ReaderControlsActivity.h"

#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <I18n.h>

#include <memory>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "ReaderActionSelectActivity.h"
#include "ReaderComboListActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/TouchListNav.h"

namespace {
// Row layout:
//  0  Back      Short press  → readerShortPressBack
//  1  Back      Long press   → readerLongPressBack
//  2  Confirm   Short press  → readerShortPressConfirm
//  3  Confirm   Long press   → readerLongPressConfirm
//  4  Left      Short press  → readerShortPressLeft
//  5  Left      Long press   → readerLongPressLeft
//  6  Right     Short press  → readerShortPressRight
//  7  Right     Long press   → readerLongPressRight
//  8  Side Up   Short press  → readerShortPressSideUp
//  9  Side Up   Long press   → readerLongPressSideUp
// 10  Side Down Short press  → readerShortPressSideDown
// 11  Side Down Long press   → readerLongPressSideDown
// 12  Power     Short press  → readerShortPressPower
// 13  Power     Long press   → (fixed: Sleep)

constexpr uint8_t kFixedRow = 13;

#if FREEINK_CAP_TOUCH
// Full Touch boards (X4 Pro, Picco, EEGO A4) have no front buttons, so the Back
// and Confirm rows (0, 2) are not listed. The fields behind them stay: they
// round-trip to the boards that have the buttons, and the Back slot is still
// live here, because a rightward swipe with no binding of its own is injected
// as Back and runs it (MappedInputManager::processTouchInput). The Swipe Right
// row therefore shows that slot while its own is empty -- see getActionForRow()
// and openActionPicker(). Nothing reaches the Confirm slot on the reading
// screen: its swipe is off there (MappedInputManager::setConfirmSwipeIgnored)
// and the reader draws no action bar.
// Rows 4/6 are the action bar's Left/Right: taps, never holds, so their
// long-press rows are hidden. Row 22
// picks the axis the tap zones are cut along and so leads them, followed by
// row 25, the Hold Action mode. Rows 14-16 are the screen tap zones with 19-21
// their hold (long-press) variants shown as tap/hold pairs (the hold rows only
// while Hold Action is Shortcut, see rebuildVisibleRows), 17/24/18 the home key
// tap, double tap and long press; the side keys and Power keep their
// short/long pairs.
// Row 26, the slide switch (Picco), sits with the other physical controls just
// before Custom Combos and only shows on a board that has the switch.
// Rows 27-34 are the swipe bindings, directions first, then the four edge
// pulls (top, bottom, left, right), listed straight after the front rows the
// unbound swipes fall back to.
constexpr uint8_t kRowIds[] = {4,  6,  27, 28, 29, 30, 33, 34, 31, 32, 22, 25, 14, 19, 15,
                               20, 16, 21, 17, 24, 18, 8,  9,  10, 11, 12, 13, 26, 23};

// Row 22 is a layout choice, not a bindable action: it has no entry in
// fieldForRow() and toggles in place instead of opening the action picker.
constexpr uint8_t kTapZoneLayoutRow = 22;

// Row 25 is the same kind of row: Hold Action cycles Shortcut / Dictionary /
// Highlight / Select Text / Look Up & Highlight in place. Rows 19-21 are the per-zone hold actions it switches off.
constexpr uint8_t kHoldModeRow = 25;
constexpr bool isHoldZoneRow(const uint8_t row) { return row >= 19 && row <= 21; }

bool tapZonesAreBands() { return SETTINGS.readerTapZoneLayout == CrossPointSettings::TAP_ZONES_TOP_BOTTOM; }

// Rows 27-34: CrossPointSettings::readerSwipeAction[row - kFirstSwipeRow].
constexpr uint8_t kFirstSwipeRow = 27;
constexpr bool isSwipeRow(const uint8_t row) {
  return row >= kFirstSwipeRow && row < kFirstSwipeRow + CrossPointSettings::READER_SWIPE_COUNT;
}
// The row that stands in for the hidden Back row (see the note above kRowIds).
constexpr uint8_t kSwipeRightRow = kFirstSwipeRow + CrossPointSettings::READER_SWIPE_RIGHT;
#else
constexpr uint8_t kRowIds[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 23};
#endif

// Last row everywhere: Custom Combos opens the chord list rather than binding
// an action of its own, so it has no entry in fieldForRow().
constexpr uint8_t kCustomCombosRow = 23;

// The slide switch takes only on/off actions, which its position sets (see
// CrossPointSettings::isSwitchableReaderAction and main.cpp handleSlideSwitch).
constexpr uint8_t kSlideSwitchRow = 26;
}  // namespace

void ReaderControlsActivity::rebuildVisibleRows() {
  static_assert(sizeof(kRowIds) <= sizeof(visibleRowIds), "visibleRowIds cannot hold every row");
  visibleRowCount = 0;
  for (const uint8_t row : kRowIds) {
#if FREEINK_CAP_TOUCH
    // Outside Shortcut a hold is a word gesture and the per-zone actions do not
    // apply, so their rows would be dead controls. Their stored values are left
    // alone and come back with the rows.
    if (isHoldZoneRow(row) && SETTINGS.readerHoldMode != CrossPointSettings::READER_HOLD_SHORTCUT) continue;
#endif
    if (row == kSlideSwitchRow && !gpio.hasToggleSwitch()) continue;
    visibleRowIds[visibleRowCount++] = row;
  }
  if (selectedRow >= visibleRowCount) selectedRow = static_cast<uint8_t>(visibleRowCount - 1);
}

void ReaderControlsActivity::onEnter() {
  Activity::onEnter();
  selectedRow = 0;
  rebuildVisibleRows();
  isDirty = false;
  requestUpdate();
}

void ReaderControlsActivity::onExit() { Activity::onExit(); }

void ReaderControlsActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    // Backstop for edits the per-pick guard cannot see (Custom Combos).
    if (SETTINGS.ensureReaderEscape()) isDirty = true;
    if (isDirty) {
      SETTINGS.saveToFile();
    }
    finish();
    return;
  }

  int tappedIndex;
  switch (TouchListNav::tapRow(mappedInput, listRect(), visibleRowCount, selectedRow,
                               /*hasSubtitle=*/false, tappedIndex)) {
    case TouchListNav::TapResult::SelectionMoved:
      selectedRow = static_cast<uint8_t>(tappedIndex);
      requestUpdate();
      return;
    case TouchListNav::TapResult::Activated:
      selectedRow = static_cast<uint8_t>(tappedIndex);
      activateRow(visibleRowIds[selectedRow]);
      return;
    case TouchListNav::TapResult::None:
      break;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    activateRow(visibleRowIds[selectedRow]);
    return;
  }

  // Full Touch: a vertical swipe turns a page, matching the held side key.
  const int pageItems = GUI.listGeometry(listRect(), selectedRow, /*hasSubtitle=*/false).pageItems;
  int swipeIndex = selectedRow;
  if (TouchListNav::pageSwipe(mappedInput, visibleRowCount, pageItems, swipeIndex)) {
    selectedRow = static_cast<uint8_t>(swipeIndex);
    requestUpdate();
    return;
  }

  buttonNavigator.onNextRelease([this] {
    selectedRow = static_cast<uint8_t>(ButtonNavigator::nextIndex(selectedRow, visibleRowCount));
    requestUpdate();
  });

  buttonNavigator.onPreviousRelease([this] {
    selectedRow = static_cast<uint8_t>(ButtonNavigator::previousIndex(selectedRow, visibleRowCount));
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
      renderer, listRect(), visibleRowCount, selectedRow,
      [this](int index) -> std::string { return getRowTitle(visibleRowIds[index]); }, nullptr, nullptr,
      [this](int index) -> std::string { return getRowActionName(visibleRowIds[index]); }, true, nullptr);

  const auto hints = mappedInput.mapLabels(tr(STR_SAVE_AND_BACK), tr(STR_CHANGE), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, hints.btn1, hints.btn2, hints.btn3, hints.btn4);

  if (escapeRefused) {
    // Stays up until the next repaint (the next input).
    GUI.drawPopup(renderer, tr(STR_READER_ESCAPE_REQUIRED));
    escapeRefused = false;
  }

  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}

const char* ReaderControlsActivity::getRowTitle(const uint8_t row) const {
  static char buf[48];
  if (row >= kTotalRows) return "";
  if (row == kCustomCombosRow) return tr(STR_CUSTOM_COMBOS);
  if (row == kSlideSwitchRow) return tr(STR_SLIDE_SWITCH);
#if FREEINK_CAP_TOUCH
  // The first and last zone are named for the axis in force, so the rows read
  // the way the screen is actually divided. The slots behind them do not move
  // (see MappedInputManager::TapZone).
  switch (row) {
    case 14:
      return tapZonesAreBands() ? tr(STR_TAP_TOP) : tr(STR_TAP_LEFT);
    case 15:
      return tr(STR_TAP_MIDDLE);
    case 16:
      return tapZonesAreBands() ? tr(STR_TAP_BOTTOM) : tr(STR_TAP_RIGHT);
    case 19:
      return tapZonesAreBands() ? tr(STR_HOLD_TOP) : tr(STR_HOLD_LEFT);
    case 20:
      return tr(STR_HOLD_MIDDLE);
    case 21:
      return tapZonesAreBands() ? tr(STR_HOLD_BOTTOM) : tr(STR_HOLD_RIGHT);
    case kTapZoneLayoutRow:
      return tr(STR_TAP_ZONES);
    case kHoldModeRow:
      return tr(STR_HOLD_ACTION);
    case kFirstSwipeRow + CrossPointSettings::READER_SWIPE_LEFT:
      return tr(STR_SWIPE_LEFT);
    case kFirstSwipeRow + CrossPointSettings::READER_SWIPE_RIGHT:
      return tr(STR_SWIPE_RIGHT);
    case kFirstSwipeRow + CrossPointSettings::READER_SWIPE_UP:
      return tr(STR_SWIPE_UP);
    case kFirstSwipeRow + CrossPointSettings::READER_SWIPE_DOWN:
      return tr(STR_SWIPE_DOWN);
    case kFirstSwipeRow + CrossPointSettings::READER_SWIPE_EDGE_LEFT:
      return tr(STR_EDGE_SWIPE_LEFT);
    case kFirstSwipeRow + CrossPointSettings::READER_SWIPE_EDGE_RIGHT:
      return tr(STR_EDGE_SWIPE_RIGHT);
    case kFirstSwipeRow + CrossPointSettings::READER_SWIPE_EDGE_TOP:
      return tr(STR_EDGE_SWIPE_TOP);
    case kFirstSwipeRow + CrossPointSettings::READER_SWIPE_EDGE_BOTTOM:
      return tr(STR_EDGE_SWIPE_BOTTOM);
    case 17:
      snprintf(buf, sizeof(buf), "%s %s", tr(STR_HOME_BUTTON), tr(STR_SHORT_PRESS));
      return buf;
    case 18:
      snprintf(buf, sizeof(buf), "%s %s", tr(STR_HOME_BUTTON), tr(STR_LONG_PRESS));
      return buf;
    case 24:
      snprintf(buf, sizeof(buf), "%s %s", tr(STR_HOME_BUTTON), tr(STR_DOUBLE_TAP));
      return buf;
    default:
      break;
  }
#endif
  const char* btn;
  switch (row / 2) {
#if FREEINK_CAP_TOUCH
    // The front four. Back and Confirm are not listed on these boards (see
    // kRowIds); Left/Right are the action bar's outer slots. Unbound VERTICAL
    // swipes are the side keys' gesture twin and follow the side rows below.
    // See MappedInputManager's X4 Pro mapping table.
    case 0:
      btn = tr(STR_BACK);
      break;
    case 1:
      btn = tr(STR_CONFIRM);
      break;
    case 2:
      btn = tr(STR_DIR_LEFT);
      break;
    case 3:
      btn = tr(STR_DIR_RIGHT);
      break;
#else
    case 0:
      btn = tr(STR_BACK);
      break;
    case 1:
      btn = tr(STR_CONFIRM);
      break;
    case 2:
      btn = tr(STR_DIR_LEFT);
      break;
    case 3:
      btn = tr(STR_DIR_RIGHT);
      break;
#endif
    case 4:
#if FREEINK_CAP_TOUCH
      // X4 Pro side keys sit left/right of the screen, like the X3's; the
      // Picco's are Up/Down like the X4's. A vertical swipe is their gesture
      // twin -- both reach this row.
      btn = gpio.sideKeysAreLeftRight() ? tr(STR_DIR_SIDE_L) : tr(STR_DIR_UP);
#else
      // X3 side buttons sit left/right, not up/down — label them accordingly.
      btn = gpio.deviceIsX3() ? tr(STR_DIR_SIDE_L) : tr(STR_DIR_UP);
#endif
      break;
    case 5:
#if FREEINK_CAP_TOUCH
      btn = gpio.sideKeysAreLeftRight() ? tr(STR_DIR_SIDE_R) : tr(STR_DIR_DOWN);
#else
      btn = gpio.deviceIsX3() ? tr(STR_DIR_SIDE_R) : tr(STR_DIR_DOWN);
#endif
      break;
    default:
      btn = "Power";
      break;
  }
#if FREEINK_CAP_TOUCH
  // Front rows are flicks and action-bar taps — no press-type suffix.
  if (row < 8) {
    snprintf(buf, sizeof(buf), "%s", btn);
    return buf;
  }
#endif
  const char* press = (row % 2 == 0) ? tr(STR_SHORT_PRESS) : tr(STR_LONG_PRESS);
  snprintf(buf, sizeof(buf), "%s %s", btn, press);
  return buf;
}

const char* ReaderControlsActivity::getRowActionName(const uint8_t row) const {
  if (row == kCustomCombosRow) {
    static char comboCountBuf[16];
    const uint8_t defined = definedComboCount();
    if (defined == 0) return tr(STR_NONE_OPT);
    snprintf(comboCountBuf, sizeof(comboCountBuf), tr(STR_COMBOS_SET_FORMAT), static_cast<unsigned>(defined));
    return comboCountBuf;
  }
  if (row == kFixedRow) {
    // Power long press is always sleep; show with Fixed indicator.
    return tr(STR_SLEEP);
  }
  if (row == 18) {
    // Home hold is hard-wired to the reader menu (see
    // CrossPointSettings::effectiveReaderLongPressHome).
    return tr(STR_READER_ACTION_OPEN_MENU);
  }
#if FREEINK_CAP_TOUCH
  if (row == kTapZoneLayoutRow) {
    return tapZonesAreBands() ? tr(STR_TAP_ZONES_TOP_BOTTOM) : tr(STR_TAP_ZONES_SIDES);
  }
  if (row == kHoldModeRow) {
    switch (static_cast<CrossPointSettings::READER_HOLD_MODE>(SETTINGS.readerHoldMode)) {
      case CrossPointSettings::READER_HOLD_DICTIONARY:
        return tr(STR_DICTIONARY);
      case CrossPointSettings::READER_HOLD_HIGHLIGHT:
        return tr(STR_HOLD_ACTION_HIGHLIGHT);
      case CrossPointSettings::READER_HOLD_SELECT:
        return tr(STR_HOLD_ACTION_SELECT);
      case CrossPointSettings::READER_HOLD_LOOKUP_HIGHLIGHT:
        return tr(STR_HOLD_ACTION_LOOKUP_HIGHLIGHT);
      case CrossPointSettings::READER_HOLD_ASK:
        return tr(STR_ASK);
      case CrossPointSettings::READER_HOLD_SHORTCUT:
      case CrossPointSettings::READER_HOLD_MODE_COUNT:
        break;
    }
    return tr(STR_HOLD_ACTION_SHORTCUT);
  }
#endif
  const auto action = getActionForRow(row);
  return actionName(action);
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

uint8_t* ReaderControlsActivity::fieldForRow(const uint8_t row) const {
  switch (row) {
    case 0:
      return &SETTINGS.readerShortPressBack;
    case 1:
      return &SETTINGS.readerLongPressBack;
    case 2:
      return &SETTINGS.readerShortPressConfirm;
    case 3:
      return &SETTINGS.readerLongPressConfirm;
    case 4:
      return &SETTINGS.readerShortPressLeft;
    case 5:
      return &SETTINGS.readerLongPressLeft;
    case 6:
      return &SETTINGS.readerShortPressRight;
    case 7:
      return &SETTINGS.readerLongPressRight;
    case 8:
      return &SETTINGS.readerShortPressSideUp;
    case 9:
      return &SETTINGS.readerLongPressSideUp;
    case 10:
      return &SETTINGS.readerShortPressSideDown;
    case 11:
      return &SETTINGS.readerLongPressSideDown;
    case 12:
      return &SETTINGS.readerShortPressPower;
    case 13:
      // Power long press is fixed sleep and isn't a bindable action; the row's
      // label is special-cased in getRowActionName().
      return nullptr;
    case 14:
      return &SETTINGS.readerTapLeft;
    case 15:
      return &SETTINGS.readerTapMiddle;
    case 16:
      return &SETTINGS.readerTapRight;
    case 17:
      return &SETTINGS.readerShortPressHome;
    case 18:
      // Hard-wired to Open Menu: the menu is the only guaranteed route to Go
      // Home once every other slot is remappable. (Dev-mode override parked --
      // see CrossPointSettings::effectiveReaderLongPressHome.)
      return nullptr;
    case 19:
      return &SETTINGS.readerHoldLeft;
    case 20:
      return &SETTINGS.readerHoldMiddle;
    case 21:
      return &SETTINGS.readerHoldRight;
    case 24:
      return &SETTINGS.readerDoubleTapHome;
    case kSlideSwitchRow:
      return &SETTINGS.readerSlideSwitch;
    default:
#if FREEINK_CAP_TOUCH
      if (isSwipeRow(row)) return &SETTINGS.readerSwipeAction[row - kFirstSwipeRow];
#endif
      return nullptr;
  }
}

CrossPointSettings::READER_ACTION ReaderControlsActivity::getActionForRow(const uint8_t row) const {
#if FREEINK_CAP_TOUCH
  // What a rightward swipe actually runs: its own binding, else the Back slot
  // it is injected as. The same resolution MappedInputManager makes.
  if (row == kSwipeRightRow && SETTINGS.effectiveReaderSwipeAction(CrossPointSettings::READER_SWIPE_RIGHT) ==
                                   CrossPointSettings::READER_ACTION_NONE) {
    return static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressBack);
  }
#endif
  const uint8_t* field = fieldForRow(row);
  return field ? static_cast<CrossPointSettings::READER_ACTION>(*field) : CrossPointSettings::READER_ACTION_NONE;
}

uint8_t ReaderControlsActivity::definedComboCount() {
  uint8_t count = 0;
  for (uint8_t slot = 0; slot < CrossPointSettings::READER_COMBO_SLOTS; slot++) {
    if (SETTINGS.readerComboButtons[slot] != 0) count++;
  }
  return count;
}

void ReaderControlsActivity::activateRow(const uint8_t row) {
  if (row == kCustomCombosRow) {
    // The combo list owns its own save: its slots are not the per-row action
    // fields this screen batches, and it can be left without touching them.
    startActivityForResult(std::make_unique<ReaderComboListActivity>(renderer, mappedInput), nullptr);
    return;
  }
#if FREEINK_CAP_TOUCH
  if (row == kTapZoneLayoutRow) {
    // Two values: a tap flips it in place rather than opening a picker, and the
    // re-render immediately relabels the tap/hold rows below it.
    SETTINGS.readerTapZoneLayout =
        tapZonesAreBands() ? CrossPointSettings::TAP_ZONES_SIDES : CrossPointSettings::TAP_ZONES_TOP_BOTTOM;
    isDirty = true;
    requestUpdate();
    return;
  }
  if (row == kHoldModeRow) {
    // Every READER_HOLD_MODE, cycled in place like the row above. The hold-zone rows
    // follow it in the list, so hiding or restoring them never moves this row
    // out from under the selection.
    SETTINGS.readerHoldMode =
        static_cast<uint8_t>((SETTINGS.readerHoldMode + 1) % CrossPointSettings::READER_HOLD_MODE_COUNT);
    rebuildVisibleRows();
    isDirty = true;
    requestUpdate();
    return;
  }
#endif
  openActionPicker(row);
}

// Every board: a list with a one-line description per action reads better
// than cycling through ~25 values in place, at the cost of an extra press to
// open and one to pick.
void ReaderControlsActivity::openActionPicker(const uint8_t row) {
  uint8_t* field = fieldForRow(row);
  if (!field) return;

  // The row's displayed action, which is *field everywhere except the Full
  // Touch Swipe Right row while it is showing the Back slot.
  const auto current = static_cast<uint8_t>(getActionForRow(row));
  startActivityForResult(std::make_unique<ReaderActionSelectActivity>(renderer, mappedInput, getRowTitle(row), current,
                                                                      /*switchableOnly=*/row == kSlideSwitchRow),
                         [this, field, row](const ActivityResult& result) {
                           const auto* picked = std::get_if<ReaderActionResult>(&result.data);
                           if (!picked || picked->action == static_cast<uint8_t>(getActionForRow(row))) return;
                           const uint8_t previous = *field;
                           *field = picked->action;
#if FREEINK_CAP_TOUCH
                           // None on Swipe Right has to empty the Back slot too,
                           // or the swipe would fall back to it and still act.
                           const uint8_t previousBack = SETTINGS.readerShortPressBack;
                           if (row == kSwipeRightRow && picked->action == CrossPointSettings::READER_ACTION_NONE) {
                             SETTINGS.readerShortPressBack = CrossPointSettings::READER_ACTION_NONE;
                           }
#endif
                           if (!SETTINGS.hasReaderEscape()) {
                             // That was the last control out of a book: keep it.
                             *field = previous;
#if FREEINK_CAP_TOUCH
                             SETTINGS.readerShortPressBack = previousBack;
#endif
                             escapeRefused = true;
                             requestUpdate();
                             return;
                           }
                           // Batched: the single save happens when this screen exits.
                           isDirty = true;
                         });
}
