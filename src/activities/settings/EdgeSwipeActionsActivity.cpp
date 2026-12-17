#include "EdgeSwipeActionsActivity.h"

#include <HalFrontlight.h>
#include <I18n.h>

#include <memory>

#include "CrossPointSettings.h"
#include "activities/util/ListPickerActivity.h"

namespace {
using S = CrossPointSettings;

// The four edges, in slot order, with the field each one sets.
struct Edge {
  StrId title;
  uint8_t CrossPointSettings::* field;
  uint8_t readerSwipe;  // the READER_SWIPE_EDGE_* slot edgeSwipeAction() resolves
};
constexpr Edge kEdges[] = {
    {StrId::STR_EDGE_SWIPE_LEFT, &S::edgeSwipeLeft, S::READER_SWIPE_EDGE_LEFT},
    {StrId::STR_EDGE_SWIPE_RIGHT, &S::edgeSwipeRight, S::READER_SWIPE_EDGE_RIGHT},
    {StrId::STR_EDGE_SWIPE_TOP, &S::edgeSwipeTop, S::READER_SWIPE_EDGE_TOP},
    {StrId::STR_EDGE_SWIPE_BOTTOM, &S::edgeSwipeBottom, S::READER_SWIPE_EDGE_BOTTOM},
};
constexpr int kEdgeCount = sizeof(kEdges) / sizeof(kEdges[0]);
constexpr int kLightLeftSlot = kEdgeCount;
constexpr int kLightRightSlot = kEdgeCount + 1;

// Value labels, indexed by CrossPointSettings::EDGE_SWIPE_ACTION. The same
// names the reader action picker uses for these actions.
constexpr StrId kActionNames[S::EDGE_ACTION_COUNT] = {
    StrId::STR_NONE_OPT,
    StrId::STR_BACK,
    StrId::STR_HOME,
    StrId::STR_READER_ACTION_FILE_BROWSER,
    StrId::STR_LIGHT_PANEL,
    StrId::STR_READER_ACTION_FRONTLIGHT,
    StrId::STR_READER_ACTION_DARK_MODE,
    StrId::STR_REFRESH,
    StrId::STR_CAT_STATS,
};

bool offeredHere(const uint8_t action) {
  if (action == S::EDGE_ACTION_LIGHT_PANEL || action == S::EDGE_ACTION_TOGGLE_FRONTLIGHT) {
    return halFrontlight.present();
  }
  return action < S::EDGE_ACTION_COUNT;
}

// The actions the picker lists, in enum order. Copied into the picker's
// callbacks (9 bytes + count), so it lives as long as the picker does.
struct Offered {
  uint8_t actions[S::EDGE_ACTION_COUNT] = {};
  int count = 0;
};
Offered offeredActions() {
  Offered o;
  for (uint8_t a = 0; a < S::EDGE_ACTION_COUNT; a++) {
    if (offeredHere(a)) o.actions[o.count++] = a;
  }
  return o;
}
}  // namespace

void EdgeSwipeActionsActivity::onEnter() {
  isDirty = false;
  GestureMapActivity::onEnter();
}

const char* EdgeSwipeActionsActivity::title() const { return tr(STR_EDGE_SWIPE_ACTIONS); }

// Only on touch boards, which are the only ones that open this map.
const char* EdgeSwipeActionsActivity::hint() const { return tr(STR_EDGE_SWIPE_MAP_HINT); }

int EdgeSwipeActionsActivity::slotCount() const {
  if (!halFrontlight.present()) return kEdgeCount;
  return kEdgeCount + (halFrontlight.hasWarmth() ? 2 : 1);
}

GestureMapActivity::Slot EdgeSwipeActionsActivity::slot(const int index) const {
  // Edge chips sit just inside their edge with an arrow pulling in from it.
  // The light chips sit lower down, beside a two-way arrow along the edge.
  switch (index) {
    case 0:  // left edge, swiping right
      return {120, 280, Align::Left, Cue::Arrow, 15, 280, 105, 280};
    case 1:  // right edge, swiping left
      return {880, 280, Align::Right, Cue::Arrow, 985, 280, 895, 280};
    case 2:  // top edge, swiping down
      return {500, 140, Align::Center, Cue::Arrow, 500, 12, 500, 95};
    case 3:  // bottom edge, swiping up
      return {500, 860, Align::Center, Cue::Arrow, 500, 988, 500, 905};
    case kLightLeftSlot:  // left edge, dragging up or down: brightness
      return {110, 620, Align::Left, Cue::DoubleArrow, 55, 450, 55, 790};
    default:  // right edge, dragging up or down: warmth
      return {890, 620, Align::Right, Cue::DoubleArrow, 945, 450, 945, 790};
  }
}

const char* EdgeSwipeActionsActivity::slotLabel(const int index) const {
  if (index >= kEdgeCount) {
    if (!SETTINGS.edgeLightGestures) return tr(STR_STATE_OFF);
    return index == kLightLeftSlot ? tr(STR_BRIGHTNESS) : tr(STR_WARMTH);
  }
  // What the edge actually does, so the left edge reads Back while it is
  // standing in for an unset one.
  return I18N.get(kActionNames[SETTINGS.edgeSwipeAction(kEdges[index].readerSwipe)]);
}

void EdgeSwipeActionsActivity::activateSlot(const int index) {
  if (index == kLightLeftSlot || index == kLightRightSlot) {
    // One setting drives both edges.
    SETTINGS.edgeLightGestures = SETTINGS.edgeLightGestures ? 0 : 1;
    isDirty = true;
    return;
  }
  pickEdgeAction(index);
}

void EdgeSwipeActionsActivity::pickEdgeAction(const int edge) {
  const Offered offered = offeredActions();
  const uint8_t current = SETTINGS.edgeSwipeAction(kEdges[edge].readerSwipe);
  int initial = 0;
  for (int i = 0; i < offered.count; i++) {
    if (offered.actions[i] == current) initial = i;
  }
  startActivityForResult(
      std::make_unique<ListPickerActivity>(
          renderer, mappedInput, I18N.get(kEdges[edge].title), offered.count, initial,
          [offered](const int i) -> std::string { return I18N.get(kActionNames[offered.actions[i]]); }),
      [this, offered, edge](const ActivityResult& result) {
        const auto* pick = std::get_if<ListPickResult>(&result.data);
        if (!pick || pick->index < 0 || pick->index >= offered.count) return;  // cancelled
        uint8_t& value = SETTINGS.*(kEdges[edge].field);
        const uint8_t picked = offered.actions[pick->index];
        if (picked == value) return;
        value = picked;
        isDirty = true;
        requestUpdate();
      });
}

void EdgeSwipeActionsActivity::onBack() {
  if (SETTINGS.ensureEdgeBack()) isDirty = true;
  if (isDirty) SETTINGS.saveToFile();
  finish();
}
