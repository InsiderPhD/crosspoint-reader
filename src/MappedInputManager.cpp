#include "MappedInputManager.h"

#include "CrossPointSettings.h"

#if FREEINK_CAP_TOUCH
#include <GfxRenderer.h>
#include <Logging.h>

#include <algorithm>

#include "components/ActionBar.h"
#endif

namespace {
using ButtonIndex = uint8_t;

#if FREEINK_DEVICE_PICCO
// Swipe up from this far above the bottom edge = Home (the Picco's home gesture).
constexpr int PICCO_HOME_EDGE_PX = 60;
#endif

struct SideLayoutMap {
  ButtonIndex pageBack;
  ButtonIndex pageForward;
};

// Order matches CrossPointSettings::SIDE_BUTTON_LAYOUT.
constexpr SideLayoutMap kSideLayouts[] = {
    {HalGPIO::BTN_UP, HalGPIO::BTN_DOWN},
    {HalGPIO::BTN_DOWN, HalGPIO::BTN_UP},
};
}  // namespace

bool MappedInputManager::sidePageKeysFollowOrientation() {
#if FREEINK_DEVICE_EEGO_A4
  // The A4's Up/Down keys sit the other way round in its native panel frame
  // from the X4's: in Landscape CCW (the identity frame) Up is the key on the
  // forward side of the page, so it must turn forward. Hardware-reported; CW
  // is the 180-degree turn of CCW and keeps the portrait mapping.
  return SETTINGS.orientation == CrossPointSettings::LANDSCAPE_CCW;
#else
  return false;
#endif
}

uint8_t MappedInputManager::getPhysicalButtonIndex(const Button button) const {
  const auto sideLayout = static_cast<CrossPointSettings::SIDE_BUTTON_LAYOUT>(SETTINGS.sideButtonLayout);
  const auto& layout = kSideLayouts[sideLayout];
  const SideLayoutMap side =
      sidePageKeysFollowOrientation() ? SideLayoutMap{layout.pageForward, layout.pageBack} : layout;

#if FREEINK_CAP_TOUCH
  // The X4 Pro has the same SIDE keys as the X3 and X4 -- they are Up/Down,
  // exactly as on those boards -- and no front buttons at all. What it lacks is
  // the front four, so those indices are free and touch supplies them: the Full
  // Touch action bar's slots and the swipes. Left/Right therefore mean what they
  // mean everywhere else, "the front button pair", and on this board that pair
  // is on the glass.
  //
  //   left key    -> BTN_UP      -> Up    (+ PageBack via kSideLayouts)
  //   right key   -> BTN_DOWN    -> Down  (+ PageForward via kSideLayouts)
  //   swipe right -> (nothing: Back is an Edge Swipe Action, the left edge by default)
  //   swipe left  -> BTN_CONFIRM -> Confirm
  //   swipe up    -> BTN_UP      -> Up    (the side key's gesture twin)
  //   swipe down  -> BTN_DOWN    -> Down
  //   bar slot 3  -> BTN_LEFT    -> Left
  //   bar slot 4  -> BTN_RIGHT   -> Right
  //
  // The horizontal swipe pair is the reverse of what the slot names suggest: the
  // calibrated y axis processTouchInput() derives its deltas from runs opposite
  // the logical x axis of the tap path, so a rightward flick is the one that
  // reaches BTN_BACK.
  //
  // SETTINGS.frontButton* is deliberately bypassed so imported or stale remap
  // settings can never make Back/Confirm unreachable.
  switch (button) {
    case Button::Back:
      return HalGPIO::BTN_BACK;
    case Button::Confirm:
      return HalGPIO::BTN_CONFIRM;
    case Button::Up:
      return HalGPIO::BTN_UP;
    case Button::Down:
      return HalGPIO::BTN_DOWN;
    case Button::Left:
      return HalGPIO::BTN_LEFT;
    case Button::Right:
      return HalGPIO::BTN_RIGHT;
    case Button::Power:
      return HalGPIO::BTN_POWER;
    case Button::PageBack:
      return side.pageBack;
    case Button::PageForward:
      return side.pageForward;
  }
#else
  switch (button) {
    case Button::Back:
      // Logical Back maps to user-configured front button.
      return SETTINGS.frontButtonBack;
    case Button::Confirm:
      // Logical Confirm maps to user-configured front button.
      return SETTINGS.frontButtonConfirm;
    case Button::Left:
      // Logical Left maps to user-configured front button.
      return SETTINGS.frontButtonLeft;
    case Button::Right:
      // Logical Right maps to user-configured front button.
      return SETTINGS.frontButtonRight;
    case Button::Up:
      // Side buttons remain fixed for Up/Down.
      return HalGPIO::BTN_UP;
    case Button::Down:
      // Side buttons remain fixed for Up/Down.
      return HalGPIO::BTN_DOWN;
    case Button::Power:
      // Power button bypasses remapping.
      return HalGPIO::BTN_POWER;
    case Button::PageBack:
      // Reader page navigation uses side buttons and can be swapped via settings.
      return side.pageBack;
    case Button::PageForward:
      // Reader page navigation uses side buttons and can be swapped via settings.
      return side.pageForward;
  }
#endif

  return HalGPIO::BTN_BACK;
}

#if FREEINK_CAP_TOUCH
void MappedInputManager::processTouchInput() const {
  // Cleared before any early return, or a swipe recorded on one frame would
  // still be reported as fresh on the next.
  swipe = Swipe::None;
  readerSwipe = CrossPointSettings::READER_SWIPE_COUNT;
  edgeAction = CrossPointSettings::EDGE_ACTION_NONE;
  tapConsumedByActionBar = false;
  ignoredSwipeEnd = false;
  pressFeedbackEvent = false;

  // Home key first: a bar contact also reports as an edge screen tap, so drop
  // the rest of the contact the moment a home-key event fires (the GT911 raises
  // it before the finger lifts) — otherwise the lift would double-dispatch as a
  // screen tap. What the key MEANS is left to the gesture's consumers (the
  // readers' configurable actions, main.cpp's Home route).
  homeGesture = resolveHomeKeyGesture();
  if (gpio.wasHomeKeyTapped() || gpio.wasHomeKeyLongPressed()) {
    gpio.suppressTouchContact();
    edgeDragSide = EdgeLightDrag::None;
    edgeDragEngaged = false;
    edgeDragReport = EdgeLightDrag::None;
    return;
  }

  // Edge light drag: its release frame is spent. The SDK's tap release slop
  // (59px) is wider than the drag's engage distance, so a short drag can also
  // complete as a tap; the flag hides it from wasTapPoint()/wasTapZone().
  if (updateEdgeLightDrag()) {
    tapConsumedByActionBar = true;
    return;
  }

  // Pressed-state feedback (wasPressFeedbackPoint): once per contact, when it
  // has stayed inside the tap slop for PRESS_FEEDBACK_MS. The press edge
  // re-arms it; a contact that moves out of slop never fires.
  {
    float nx, ny;
    if (gpio.wasTouchPressedAt(nx, ny)) {
      pressFeedbackFired = false;
    }
    unsigned long heldMs = 0;
    if (!pressFeedbackFired && !gpio.isHomeKeyDown() && gpio.isTouchTapCandidate(nx, ny, heldMs) &&
        heldMs >= PRESS_FEEDBACK_MS) {
      pressFeedbackFired = true;
      pressFeedbackEvent = true;
      const LogicalTouchPoint p = toLogicalPoint(nx, ny);
      pressFeedbackX = static_cast<int16_t>(p.x);
      pressFeedbackY = static_cast<int16_t>(p.y);
    }
  }

  float nxs, nys, nxe, nye;
  if (!gpio.wasSwipe(nxs, nys, nxe, nye)) {
    // The Full Touch action bar comes first, whatever the screen's own tap
    // policy is: it is the only VISIBLE Back/Confirm this board has, so it must
    // outrank both the tap-anywhere-is-Confirm fallback below and a screen's
    // own tap hit-testing. That costs nothing elsewhere -- the bar only exists
    // inside the strip every screen reserves for it (buttonHintsHeight), which
    // is outside the geometry those screens hit-test, and it is republished on
    // every paint so a screen that draws no hint bar has no slots at all.
    {
      int lx, ly;
      Button barButton;
      if (wasTapPoint(lx, ly) && ActionBar::hitTest(lx, ly, barButton)) {
        const uint8_t barIdx = getPhysicalButtonIndex(barButton);
        LOG_DBG("INPUT", "Tap logical=(%d,%d) -> action bar btn %u", lx, ly, barIdx);
        if (!gpio.isPressed(barIdx)) {
          gpio.injectButtonPress(barIdx);
        }
        // The contact is spent: it is this button's press and nothing else.
        tapConsumedByActionBar = true;
        return;
      }
    }

    // No swipe this frame: in plain UIs a completed tap anywhere is Confirm.
    // Activities that consume touch themselves (readers, keyboard) disable
    // this via setTapActsAsConfirm(false), driven from the main loop.
    float ntx, nty;
    if (tapActsAsConfirm && gpio.wasTouchTap(ntx, nty) && !gpio.isPressed(HalGPIO::BTN_CONFIRM)) {
      gpio.injectButtonPress(HalGPIO::BTN_CONFIRM);
    }
    return;
  }

  // The activity reads the drag itself; this swipe was its finger lifting.
  if (swipesIgnored) {
    const LogicalTouchPoint end = toLogicalPoint(nxe, nye);
    ignoredSwipeEndX = static_cast<int16_t>(end.x);
    ignoredSwipeEndY = static_cast<int16_t>(end.y);
    ignoredSwipeEnd = true;
    return;
  }

  // Reader Controls swipe bindings. Classified on toLogicalPoint()'s frame --
  // the one taps are verified against -- so "from the top edge" and "swipe
  // left" mean what is on screen in every orientation. A bound swipe is the
  // reader's to dispatch and injects nothing, ahead of every legacy mapping
  // below (the Picco's bottom-edge Home included: an explicit binding wins).
  if (readerSwipeBindings) {
    const LogicalTouchPoint start = toLogicalPoint(nxs, nys);
    const LogicalTouchPoint end = toLogicalPoint(nxe, nye);
    const uint8_t bound = resolveReaderSwipe(start.x, start.y, end.x, end.y, start.width, start.height);
    // A plain-direction binding yields to an edge that has an Edge Swipe
    // Action (Back on the left edge must not become Swipe Right's page turn).
    // Reader Controls has no edge slots of its own (effectiveReaderSwipeAction).
    const uint8_t edge = classifyEdgeSwipe(start.x, start.y, end.x, end.y, start.width, start.height);
    const bool edgeActionWins = edgeSwipeActions && bound < CrossPointSettings::READER_SWIPE_EDGE_LEFT &&
                                edge < CrossPointSettings::READER_SWIPE_COUNT &&
                                activeEdgeAction(edge) != CrossPointSettings::EDGE_ACTION_NONE;
    // While a drag on the text highlights, only an edge slot dispatches.
    const bool plainIgnored = plainSwipesIgnored && bound < CrossPointSettings::READER_SWIPE_EDGE_LEFT;
    if (bound < CrossPointSettings::READER_SWIPE_COUNT && !edgeActionWins && !plainIgnored) {
      LOG_INF("TIMING", "input: reader swipe slot %u", bound);  // GOHOME-TIMING
      readerSwipe = bound;
      return;
    }
  }

  // Edge Swipe Actions, every screen. Same edge bands as the reader's slots,
  // on the same tap-verified logical frame. Back is a press like any other;
  // the rest are the main loop's to run.
  if (edgeSwipeActions) {
    const LogicalTouchPoint start = toLogicalPoint(nxs, nys);
    const LogicalTouchPoint end = toLogicalPoint(nxe, nye);
    const uint8_t edge = classifyEdgeSwipe(start.x, start.y, end.x, end.y, start.width, start.height);
    const uint8_t action =
        edge < CrossPointSettings::READER_SWIPE_COUNT ? activeEdgeAction(edge) : CrossPointSettings::EDGE_ACTION_NONE;
    if (action == CrossPointSettings::EDGE_ACTION_BACK) {
      LOG_INF("TIMING", "input: edge swipe %u -> Back", edge);  // GOHOME-TIMING
      if (!gpio.isPressed(HalGPIO::BTN_BACK)) gpio.injectButtonPress(HalGPIO::BTN_BACK);
      return;
    }
    if (action != CrossPointSettings::EDGE_ACTION_NONE) {
      LOG_INF("TIMING", "input: edge swipe %u -> edge action %u", edge, action);  // GOHOME-TIMING
      edgeAction = action;
      edgeActionSlot = edge;
      return;
    }
  }

  // Deltas in calibrated panel pixels. The GT911's calibrated frame (post
  // swapXY/flipY) has its x axis along the panel's 800px dimension and y along
  // the 480px dimension, but with y INVERTED relative to the renderer's
  // physical frame — established empirically from directed swipes on hardware
  // (2026-08-11 capture): in Portrait, a left flick gives a large negative
  // y delta, a right flick positive y, an up flick negative x, down positive x.
  const int dcx = static_cast<int>((nxe - nxs) * 800.0f);
  const int dcy = static_cast<int>((nye - nys) * 480.0f);
  const int pdx = dcx;
#if FREEINK_DEVICE_PICCO
  // UNVERIFIED on hardware: the Picco's TMA525C frame (swapXY + flipY in the SDK
  // profile) was calibrated against taps, so swipes are assumed to share that
  // direct frame. If left/right or up/down swipes come out reversed, negate
  // the matching axis here.
  const int pdy = dcy;
#else
  const int pdy = -dcy;
#endif

  // Rotate physical deltas into the logical frame of the active orientation
  // (inverse of GfxRenderer::rotateCoordinates) so a swipe tracks what is on
  // screen. Falls back to the native landscape frame before setRenderer().
  int ldx = pdx;
  int ldy = pdy;
  if (renderer != nullptr) {
    switch (renderer->getOrientation()) {
      case GfxRenderer::Portrait:
        ldx = -pdy;
        ldy = pdx;
        break;
      case GfxRenderer::PortraitInverted:
        ldx = pdy;
        ldy = -pdx;
        break;
      case GfxRenderer::LandscapeClockwise:
        ldx = -pdx;
        ldy = -pdy;
        break;
      case GfxRenderer::LandscapeCounterClockwise:
        break;
    }
  }

#if FREEINK_DEVICE_PICCO
  // Swipe up from the bottom edge = Home, upstream CrossPoint's gesture for
  // touch boards without a home key. Kept even with the home pad decoded, as a
  // fallback while that decoding is unverified. Reported exactly like a home-pad
  // tap, so the main loop's Home route and the readers' home-tap action apply.
  if (renderer != nullptr && abs(ldy) > abs(ldx) && ldy < 0) {
    const LogicalTouchPoint start = toLogicalPoint(nxs, nys);
    if (start.y >= renderer->getScreenHeight() - PICCO_HOME_EDGE_PX) {
      LOG_INF("TIMING", "input: bottom-edge swipe up -> Home");  // GOHOME-TIMING
      homeGesture = HomeKeyGesture::Tap;
      return;
    }
  }
#endif

  // Look Up & Highlight: a drag on the page is a highlight gesture, so a plain
  // swipe has no meaning here. Edge swipes were handled above.
  if (plainSwipesIgnored) {
    LOG_DBG("INPUT", "Swipe logical=(%d,%d) -> plain swipe ignored, drag highlights", ldx, ldy);
    return;
  }

  // On the reading page every plain swipe is a Reader Controls slot: a bound
  // one was dispatched above, and an empty one does nothing. It is not passed
  // on as a side-key press, or "None" would still turn the page.
  if (readerSwipeBindings) {
    LOG_DBG("INPUT", "Swipe logical=(%d,%d) -> unbound reader swipe, ignored", ldx, ldy);
    return;
  }

  uint8_t idx;
  if (abs(ldx) >= abs(ldy)) {
    idx = ldx < 0 ? HalGPIO::BTN_BACK : HalGPIO::BTN_CONFIRM;  // left / right
    // No plain Back swipe: Back is an Edge Swipe Action (the left edge by
    // default), so a sideways flick mid-screen cannot leave a screen by accident.
    if (idx == HalGPIO::BTN_BACK) {
      LOG_DBG("INPUT", "Swipe logical=(%d,%d) -> Back swipe removed, use an edge", ldx, ldy);
      return;
    }
  } else {
    // A vertical swipe is the side keys' gesture twin, so it injects THEIR
    // indices -- logical Up/Down. The front indices belong to the action bar.
    idx = ldy < 0 ? HalGPIO::BTN_UP : HalGPIO::BTN_DOWN;  // up / down
  }

  // Full Touch mode outside the readers: taps do the selecting and activating,
  // so swipe-Confirm/Up/Down are wrong as button injections — a sloppy tap that
  // the panel classifies as a swipe must not silently activate a row or move
  // the cursor by one. (Back is an edge swipe, handled above.) The swipes are
  // RECORDED instead: screens read them
  // via wasSwipe() and give them a page/tab meaning of their own (see
  // TouchListNav::pageSwipe and ::tabSwipeNext); screens that don't poll simply
  // ignore them. The readers keep all swipes as injections (flag driven from
  // the main loop).
  if (swipesBackOnly && idx != HalGPIO::BTN_BACK) {
    switch (idx) {
      case HalGPIO::BTN_UP:
        swipe = Swipe::Up;
        break;
      case HalGPIO::BTN_DOWN:
        swipe = Swipe::Down;
        break;
      default:
        swipe = Swipe::Right;  // BTN_CONFIRM: the rightward swipe
        break;
    }
    const LogicalTouchPoint start = toLogicalPoint(nxs, nys);
    swipeStartX = static_cast<int16_t>(start.x);
    swipeStartY = static_cast<int16_t>(start.y);
    LOG_DBG("INPUT", "Swipe logical=(%d,%d) from (%d,%d) -> Full Touch gesture %u", ldx, ldy, start.x, start.y,
            static_cast<unsigned>(swipe));
    return;
  }
  if (pageSwipesIgnored && (idx == HalGPIO::BTN_UP || idx == HalGPIO::BTN_DOWN)) {
    LOG_DBG("INPUT", "Swipe logical=(%d,%d) -> page-turn swipes paused", ldx, ldy);
    return;
  }
  if (confirmSwipeIgnored && idx == HalGPIO::BTN_CONFIRM) {
    LOG_DBG("INPUT", "Swipe logical=(%d,%d) -> Confirm swipe disabled here", ldx, ldy);
    return;
  }
  LOG_DBG("INPUT", "Swipe cal=(%d,%d) logical=(%d,%d) -> btn %u", dcx, dcy, ldx, ldy, idx);

  // A held BLE remote button on the same index must not be disturbed: the
  // injected release half would clear the remote's hold.
  if (gpio.isPressed(idx)) {
    return;
  }
  gpio.injectButtonPress(idx);
}

bool MappedInputManager::updateEdgeLightDrag() const {
  edgeDragReport = EdgeLightDrag::None;
  edgeDragReleased = false;

  // Arm on the press edge. A new contact always re-arms, so a contact the SDK
  // dropped mid-drag (suppression, a second finger) cannot leak into the next.
  float nx, ny;
  if (gpio.wasTouchPressedAt(nx, ny)) {
    edgeDragSide = EdgeLightDrag::None;
    edgeDragEngaged = false;
    if (edgeBrightnessEnabled || edgeWarmthEnabled) {
      const LogicalTouchPoint p = toLogicalPoint(nx, ny);
      // Same band as resolveReaderSwipe()'s edge slots: a tenth of the width,
      // at least 40px.
      const int band = std::max(40, p.width / 10);
      if (edgeBrightnessEnabled && p.x < band) {
        edgeDragSide = EdgeLightDrag::Brightness;
      } else if (edgeWarmthEnabled && p.x >= p.width - band) {
        edgeDragSide = EdgeLightDrag::Warmth;
      }
      edgeDragStartX = static_cast<int16_t>(p.x);
      edgeDragStartY = static_cast<int16_t>(p.y);
    }
  }
  if (edgeDragSide == EdgeLightDrag::None) return false;

  if (!gpio.isTouchHeldAt(nx, ny)) {
    // Contact over (lifted, suppressed or turned multi-touch). Only an engaged
    // drag owns the release; a plain tap in the band falls through as a tap.
    const bool wasEngaged = edgeDragEngaged;
    if (wasEngaged) {
      edgeDragReport = edgeDragSide;
      edgeDragReleased = true;  // travel keeps its last value
    }
    edgeDragSide = EdgeLightDrag::None;
    edgeDragEngaged = false;
    return wasEngaged;
  }

  const LogicalTouchPoint p = toLogicalPoint(nx, ny);
  if (!edgeDragEngaged) {
    const int dy = p.y - edgeDragStartY;
    const int dx = p.x - edgeDragStartX;
    if (abs(dy) < EDGE_DRAG_ENGAGE_PX) return false;
    if (abs(dy) < 2 * abs(dx)) {
      // Mostly sideways: an ordinary swipe that started near the edge.
      edgeDragSide = EdgeLightDrag::None;
      return false;
    }
    edgeDragEngaged = true;
    // Anchor where it engaged, so the level doesn't jump by the engage distance.
    edgeDragAnchorY = static_cast<int16_t>(p.y);
    LOG_DBG("INPUT", "Edge light drag engaged: %s",
            edgeDragSide == EdgeLightDrag::Brightness ? "brightness" : "warmth");
  }
  edgeDragTravel = static_cast<int16_t>(edgeDragAnchorY - p.y);  // up = positive
  edgeDragSpan = static_cast<int16_t>(p.height);
  edgeDragReport = edgeDragSide;
  return false;
}

// The header spells "none" as 8 because it cannot include CrossPointSettings.h.
static_assert(CrossPointSettings::READER_SWIPE_COUNT == 8, "MappedInputManager::readerSwipe's none value");

uint8_t MappedInputManager::activeEdgeAction(const uint8_t edge) const {
  const uint8_t action = SETTINGS.edgeSwipeAction(edge);
  if (edgeSwipeBackOnly && action != CrossPointSettings::EDGE_ACTION_BACK) return CrossPointSettings::EDGE_ACTION_NONE;
  return action;
}

bool MappedInputManager::isActiveEdgeSwipe(const int sx, const int sy, const int ex, const int ey) const {
  using S = CrossPointSettings;
  if (renderer == nullptr) return false;
  const int screenW = renderer->getScreenWidth();
  const int screenH = renderer->getScreenHeight();
  const uint8_t edge = classifyEdgeSwipe(sx, sy, ex, ey, screenW, screenH);
  if (edge < S::READER_SWIPE_COUNT) {
    // The same two consumers processTouchInput() hands an edge swipe to.
    if (readerSwipeBindings && SETTINGS.effectiveReaderSwipeAction(edge) != S::READER_ACTION_NONE) return true;
    if (edgeSwipeActions && activeEdgeAction(edge) != S::EDGE_ACTION_NONE) return true;
  }
#if FREEINK_DEVICE_PICCO
  // The bottom-edge swipe up that is the Picco's Home.
  if (abs(ey - sy) > abs(ex - sx) && ey < sy && sy >= screenH - PICCO_HOME_EDGE_PX) return true;
#endif
  return false;
}

uint8_t MappedInputManager::classifyEdgeSwipe(const int sx, const int sy, const int ex, const int ey, const int screenW,
                                              const int screenH) {
  using S = CrossPointSettings;
  const int dx = ex - sx;
  const int dy = ey - sy;
  // Edge band: a tenth of the dimension the swipe travels along, at least
  // 40px, so it is a deliberate pull from the bezel in portrait and landscape
  // alike without eating swipes that merely start near a margin.
  constexpr int MIN_EDGE_PX = 40;
  const int bandX = std::max(MIN_EDGE_PX, screenW / 10);
  const int bandY = std::max(MIN_EDGE_PX, screenH / 10);
  if (abs(dx) >= abs(dy)) {
    if (dx > 0 && sx < bandX) return S::READER_SWIPE_EDGE_LEFT;
    if (dx < 0 && sx >= screenW - bandX) return S::READER_SWIPE_EDGE_RIGHT;
  } else {
    if (dy > 0 && sy < bandY) return S::READER_SWIPE_EDGE_TOP;
    if (dy < 0 && sy >= screenH - bandY) return S::READER_SWIPE_EDGE_BOTTOM;
  }
  return S::READER_SWIPE_COUNT;
}

uint8_t MappedInputManager::resolveReaderSwipe(const int sx, const int sy, const int ex, const int ey,
                                               const int screenW, const int screenH) const {
  using S = CrossPointSettings;
  const int dx = ex - sx;
  const int dy = ey - sy;
  const uint8_t direction = abs(dx) >= abs(dy) ? (dx < 0 ? S::READER_SWIPE_LEFT : S::READER_SWIPE_RIGHT)
                                               : (dy < 0 ? S::READER_SWIPE_UP : S::READER_SWIPE_DOWN);
  const uint8_t edge = classifyEdgeSwipe(sx, sy, ex, ey, screenW, screenH);
  if (edge < S::READER_SWIPE_COUNT && SETTINGS.effectiveReaderSwipeAction(edge) != S::READER_ACTION_NONE) {
    return edge;
  }
  if (SETTINGS.effectiveReaderSwipeAction(direction) != S::READER_ACTION_NONE) return direction;
  return S::READER_SWIPE_COUNT;
}

MappedInputManager::LogicalTouchPoint MappedInputManager::toLogicalPoint(const float nx, const float ny) const {
  // Calibrated point -> physical panel point, both axes direct.
  //
  // Deliberately NOT the y-inverted frame processTouchInput() uses for swipe
  // deltas. That inversion here mirrored the logical x axis in portrait: a tap
  // on the leftmost key of a keyboard row landed on the rightmost key of the
  // same row (verified on hardware, portrait). Dropping it makes this the plain
  // inverse of GfxRenderer::rotateCoordinates with no correction term.
  //
  // The two paths therefore disagree about the panel's y direction, and only
  // one of them can match the hardware. The swipe mapping is left alone because
  // its gesture-to-button assignment is what users have; if it is ever
  // recalibrated, unify it here rather than reintroducing a flip on this path.
  //
  // Falls back to the native landscape frame before setRenderer(), which is
  // also the only case the panel size is not known.
  const int panelW = renderer != nullptr ? renderer->getDisplayWidth() : 800;
  const int panelH = renderer != nullptr ? renderer->getDisplayHeight() : 480;
  const int px = static_cast<int>(nx * static_cast<float>(panelW));
  const int py = static_cast<int>(ny * static_cast<float>(panelH));

  // Physical -> logical for the active orientation (inverse of
  // GfxRenderer::rotateCoordinates), so the result is in the same frame the
  // activity drew in.
  LogicalTouchPoint p{px, py, panelW, panelH};
  if (renderer != nullptr) {
    switch (renderer->getOrientation()) {
      case GfxRenderer::Portrait:
        p = {panelH - 1 - py, px, panelH, panelW};
        break;
      case GfxRenderer::PortraitInverted:
        p = {py, panelW - 1 - px, panelH, panelW};
        break;
      case GfxRenderer::LandscapeClockwise:
        p = {panelW - 1 - px, panelH - 1 - py, panelW, panelH};
        break;
      case GfxRenderer::LandscapeCounterClockwise:
        break;
    }
  }
  return p;
}

MappedInputManager::HomeKeyGesture MappedInputManager::resolveHomeKeyGesture() const {
  // A hold is its own gesture, never the second half of a double tap.
  if (gpio.wasHomeKeyLongPressed()) {
    homeTapPending = false;
    LOG_INF("TIMING", "input: home key long press");  // GOHOME-TIMING
    return HomeKeyGesture::LongPress;
  }
  const unsigned long now = millis();
  if (gpio.wasHomeKeyTapped()) {
    if (!homeKeyDoubleTap) {
      homeTapPending = false;
      LOG_INF("TIMING", "input: home key tap");  // GOHOME-TIMING
      return HomeKeyGesture::Tap;
    }
    if (homeTapPending) {
      homeTapPending = false;
      return HomeKeyGesture::DoubleTap;
    }
    homeTapPending = true;
    homeTapAt = now;
    LOG_INF("TIMING", "input: home key tap, waiting %lu ms for a double tap", HOME_DOUBLE_TAP_MS);  // GOHOME-TIMING
    return HomeKeyGesture::None;
  }
  if (!homeTapPending) return HomeKeyGesture::None;
  // The screen that opened the window is gone (or unbound its double tap): a
  // late single tap would act on whatever replaced it, so drop it.
  if (!homeKeyDoubleTap) {
    homeTapPending = false;
    return HomeKeyGesture::None;
  }
  // A finger back on the key when the window closes is the second tap still in
  // progress: wait for its release (tap -> DoubleTap) or hold (-> LongPress).
  if (now - homeTapAt > HOME_DOUBLE_TAP_MS && !gpio.isHomeKeyDown()) {
    homeTapPending = false;
    LOG_INF("TIMING", "input: home key single tap resolved after %lu ms", now - homeTapAt);  // GOHOME-TIMING
    return HomeKeyGesture::Tap;
  }
  return HomeKeyGesture::None;
}

bool MappedInputManager::wasTapPoint(int& lx, int& ly) const {
  // A frame with a home-key event is a bar contact, never a screen tap.
  if (gpio.wasHomeKeyTapped() || gpio.wasHomeKeyLongPressed()) {
    return false;
  }
  // Already spent on an action-bar button. Note processTouchInput() calls this
  // itself to find the bar hit, and sets the flag only afterwards.
  if (tapConsumedByActionBar) {
    return false;
  }
  float nx, ny;
  if (!gpio.wasTouchTap(nx, ny)) {
    return false;
  }
  const LogicalTouchPoint p = toLogicalPoint(nx, ny);
  lx = p.x;
  ly = p.y;
  return true;
}

bool MappedInputManager::wasTouchDownPoint(int& lx, int& ly) const {
  if (gpio.isHomeKeyDown() || gpio.wasHomeKeyTapped() || gpio.wasHomeKeyLongPressed()) {
    return false;
  }
  float nx, ny;
  if (!gpio.wasTouchPressedAt(nx, ny)) {
    return false;
  }
  const LogicalTouchPoint p = toLogicalPoint(nx, ny);
  lx = p.x;
  ly = p.y;
  return true;
}

bool MappedInputManager::wasPressFeedbackPoint(int& lx, int& ly) const {
  if (!pressFeedbackEvent) {
    return false;
  }
  lx = pressFeedbackX;
  ly = pressFeedbackY;
  return true;
}

bool MappedInputManager::wasTouchLongPressPoint(int& lx, int& ly) const {
  if (gpio.wasHomeKeyTapped() || gpio.wasHomeKeyLongPressed()) {
    return false;
  }
  float nx, ny;
  if (!gpio.wasTouchLongPress(nx, ny)) {
    return false;
  }
  const LogicalTouchPoint p = toLogicalPoint(nx, ny);
  lx = p.x;
  ly = p.y;
  return true;
}

bool MappedInputManager::wasPinchPoint(int& scalePercent, int& lx, int& ly) const {
  if (gpio.wasHomeKeyTapped() || gpio.wasHomeKeyLongPressed()) {
    return false;
  }
  float scale, nx, ny;
  if (!gpio.wasPinch(scale, nx, ny)) {
    return false;
  }
  scalePercent = static_cast<int>(scale * 100.0f + 0.5f);
  const LogicalTouchPoint p = toLogicalPoint(nx, ny);
  lx = p.x;
  ly = p.y;
  return true;
}

MappedInputManager::TapZone MappedInputManager::wasTapZone() const {
  // A frame with a home-key event is a bar contact, never a screen tap.
  if (gpio.wasHomeKeyTapped() || gpio.wasHomeKeyLongPressed()) {
    return TapZone::None;
  }
  if (tapConsumedByActionBar) {
    return TapZone::None;
  }
  float nx, ny;
  if (!gpio.wasTouchTap(nx, ny)) {
    return TapZone::None;
  }

  const LogicalTouchPoint p = toLogicalPoint(nx, ny);
  const TapZone zone = classifyZone(p);
  LOG_DBG("INPUT", "Tap logical=(%d,%d) of %dx%d -> zone %u", p.x, p.y, p.width, p.height, static_cast<unsigned>(zone));
  return zone;
}

// Three zones of the logical screen, cut along the axis the user chose at
// the user's split points (CrossPointSettings::tapZoneSplits). The point is
// already in the active orientation's frame, so "top" is the top of the page as
// drawn, in every rotation.
MappedInputManager::TapZone MappedInputManager::classifyZone(const LogicalTouchPoint& p) {
  int start;
  int end;
  SETTINGS.tapZoneSplits(start, end);
  if (SETTINGS.readerTapZoneLayout == CrossPointSettings::TAP_ZONES_TOP_BOTTOM) {
    // Top band takes the Left slot and the bottom band the Right slot, so the
    // defaults stay "back, then forward" and a layout switch rebinds nothing.
    return (p.y * 100 < start * p.height)  ? TapZone::Left
           : (p.y * 100 >= end * p.height) ? TapZone::Right
                                           : TapZone::Middle;
  }
  return (p.x * 100 < start * p.width)  ? TapZone::Left
         : (p.x * 100 >= end * p.width) ? TapZone::Right
                                        : TapZone::Middle;
}

MappedInputManager::TapZone MappedInputManager::heldTouchZone() const {
  float nx, ny;
  // An engaged edge light drag has spent the contact, like a suppressed one.
  if (edgeDragEngaged || !gpio.isTouchHeldAt(nx, ny)) return TapZone::None;
  const LogicalTouchPoint p = toLogicalPoint(nx, ny);
  // A finger resting on an action-bar button is operating a control, not
  // holding a part of the page. Asked of ActionBar rather than of the strip's
  // geometry so only slots that were actually just drawn are excluded: a screen
  // with no bar (the reader with its hints off) keeps every pixel.
  Button barButton;
  if (ActionBar::hitTest(p.x, p.y, barButton)) return TapZone::None;
  // Same zone classification as a tap, so a chord's zone and the zone whose
  // action it replaces can never be two different thirds.
  return classifyZone(p);
}

bool MappedInputManager::heldTouchPoint(int& lx, int& ly) const {
  float nx, ny;
  // An engaged edge light drag has spent the contact: no drag consumer (the
  // reader's drag-to-highlight, list scrolling) may also act on it.
  if (edgeDragEngaged || !gpio.isTouchHeldAt(nx, ny)) return false;
  const LogicalTouchPoint p = toLogicalPoint(nx, ny);
  Button barButton;
  if (ActionBar::hitTest(p.x, p.y, barButton)) return false;
  lx = p.x;
  ly = p.y;
  return true;
}

MappedInputManager::TapZone MappedInputManager::wasTouchLongPressZone(int& lx, int& ly) const {
  if (gpio.wasHomeKeyTapped() || gpio.wasHomeKeyLongPressed()) {
    return TapZone::None;
  }
  float nx, ny;
  if (!gpio.wasTouchLongPress(nx, ny)) {
    return TapZone::None;
  }
  const LogicalTouchPoint p = toLogicalPoint(nx, ny);
  lx = p.x;
  ly = p.y;
  // Same zone classification as wasTapZone().
  return classifyZone(p);
}
#endif

bool MappedInputManager::mapButton(const Button button, bool (HalGPIO::*fn)(uint8_t) const) const {
  return (gpio.*fn)(getPhysicalButtonIndex(button));
}

bool MappedInputManager::wasPressed(const Button button) const { return mapButton(button, &HalGPIO::wasPressed); }

bool MappedInputManager::wasReleased(const Button button) const { return mapButton(button, &HalGPIO::wasReleased); }

bool MappedInputManager::isPressed(const Button button) const { return mapButton(button, &HalGPIO::isPressed); }

bool MappedInputManager::wasAnyPressed() const { return gpio.wasAnyPressed(); }

bool MappedInputManager::wasAnyReleased() const { return gpio.wasAnyReleased(); }

unsigned long MappedInputManager::getHeldTime() const { return gpio.getHeldTime(); }

unsigned long MappedInputManager::getHeldTime(const Button button) const {
  return gpio.getHeldTime(getPhysicalButtonIndex(button));
}

MappedInputManager::Labels MappedInputManager::mapLabels(const char* back, const char* confirm, const char* previous,
                                                         const char* next, const bool directional) const {
  // Swap previous/next labels to match the page turn direction swap in INVERTED and LANDSCAPE_CCW.
  // Only for labels that name a direction: see the header.
  const bool swapLabels = directional && SETTINGS.frontButtonFollowOrientation &&
                          (SETTINGS.orientation == CrossPointSettings::INVERTED ||
                           SETTINGS.orientation == CrossPointSettings::LANDSCAPE_CCW);
  const char* leftLabel = swapLabels ? next : previous;
  const char* rightLabel = swapLabels ? previous : next;

  // Build the label order based on the configured hardware mapping.
  auto labelForHardware = [&](uint8_t hw) -> const char* {
    // Compare against configured logical roles and return the matching label.
    if (hw == SETTINGS.frontButtonBack) {
      return back;
    }
    if (hw == SETTINGS.frontButtonConfirm) {
      return confirm;
    }
    if (hw == SETTINGS.frontButtonLeft) {
      return leftLabel;
    }
    if (hw == SETTINGS.frontButtonRight) {
      return rightLabel;
    }
    return "";
  };

#if FREEINK_CAP_TOUCH
  // The X4 Pro bypasses SETTINGS.frontButton* in getPhysicalButtonIndex(), so
  // resolving labels through it would place them in slots that do not match the
  // buttons they act on -- and these slots are the Full Touch action bar's tap
  // targets (ActionBar::kSlotButtons), not passive labels under fixed hardware.
  // Return them in the fixed Back/Confirm/Left/Right order that mapping uses.
  //
  // The orientation swap is skipped for the same reason: it exists so a label
  // stays under the physical button that moves that way, and these slots are not
  // under anything. Slot 3 injects Button::Left in every orientation, so it must
  // keep the caller's `previous` label or a sign ("-"/"+") would read backwards.
  (void)labelForHardware;
  (void)leftLabel;
  (void)rightLabel;
  return {back, confirm, previous, next};
#else
  return {labelForHardware(HalGPIO::BTN_BACK), labelForHardware(HalGPIO::BTN_CONFIRM),
          labelForHardware(HalGPIO::BTN_LEFT), labelForHardware(HalGPIO::BTN_RIGHT)};
#endif
}

int MappedInputManager::getPressedFrontButton() const {
  // Scan the raw front buttons in hardware order.
  // This bypasses remapping so the remap activity can capture physical presses.
  if (gpio.wasPressed(HalGPIO::BTN_BACK)) {
    return HalGPIO::BTN_BACK;
  }
  if (gpio.wasPressed(HalGPIO::BTN_CONFIRM)) {
    return HalGPIO::BTN_CONFIRM;
  }
  if (gpio.wasPressed(HalGPIO::BTN_LEFT)) {
    return HalGPIO::BTN_LEFT;
  }
  if (gpio.wasPressed(HalGPIO::BTN_RIGHT)) {
    return HalGPIO::BTN_RIGHT;
  }
  return -1;
}
