#include "ReaderSwipesActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include "CrossPointSettings.h"
#include "ReaderControlsActivity.h"
#include "fontIds.h"

namespace {
using S = CrossPointSettings;

// Slot order: up, left, right, down (top to bottom, for key focus).
struct Direction {
  uint8_t swipe;  // READER_SWIPE_*
  StrId title;
};
constexpr Direction kDirections[] = {
    {S::READER_SWIPE_UP, StrId::STR_SWIPE_UP},
    {S::READER_SWIPE_LEFT, StrId::STR_SWIPE_LEFT},
    {S::READER_SWIPE_RIGHT, StrId::STR_SWIPE_RIGHT},
    {S::READER_SWIPE_DOWN, StrId::STR_SWIPE_DOWN},
};

const char* actionLabel(const uint8_t action) {
  return ReaderControlsActivity::actionName(static_cast<S::READER_ACTION>(action));
}
}  // namespace

const char* ReaderSwipesActivity::title() const { return tr(STR_READER_LAYER_SWIPES); }

GestureMapActivity::Slot ReaderSwipesActivity::slot(const int index) const {
  // Arrows out from the middle, each chip just past its arrowhead.
  switch (index) {
    case 0:  // up
      return {500, 230, Align::Center, Cue::Arrow, 500, 450, 500, 290, 600};
    case 1:  // left
      return {270, 420, Align::Center, Cue::Arrow, 450, 500, 90, 500, 460};
    case 2:  // right
      return {730, 580, Align::Center, Cue::Arrow, 550, 500, 910, 500, 460};
    default:  // down
      return {500, 770, Align::Center, Cue::Arrow, 500, 550, 500, 710, 600};
  }
}

const char* ReaderSwipesActivity::slotLabel(const int index) const {
  // What the slot holds is what the swipe does: an empty one does nothing.
  return actionLabel(SETTINGS.readerSwipeAction[kDirections[index].swipe]);
}

void ReaderSwipesActivity::activateSlot(const int index) {
  const Direction& d = kDirections[index];
  pickAction(&SETTINGS.readerSwipeAction[d.swipe], I18N.get(d.title));
}

void ReaderSwipesActivity::drawBackdrop(const Rect& outline) const {
  // The edges belong to Edge Swipe Actions; say so under the cross. The full
  // screen width, not the outline's, so the line has room.
  const int lineH = renderer.getLineHeight(SMALL_FONT_ID);
  const int y = toY(outline, 910) - lineH / 2;
  GUI.drawHelpText(renderer, Rect{0, y, renderer.getScreenWidth(), lineH}, tr(STR_SWIPES_EDGE_NOTE));
}
