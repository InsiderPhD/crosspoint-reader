#pragma once

// The touch UI is gated on FREEINK_CAP_TOUCH across src/, including in headers
// that declare class members (this one among them) and can be parsed before
// BoardConfig.h derives the flag. A touch env must therefore pass it on the
// command line, or translation units would disagree on class layouts.
#if (FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_PICCO) && !FREEINK_CAP_TOUCH
#error "Touch boards must build with -DFREEINK_CAP_TOUCH=1 (see [env:x4pro] / [env:picco])"
#endif

#include <HalGPIO.h>

class GfxRenderer;

class MappedInputManager {
 public:
  enum class Button { Back, Confirm, Left, Right, Up, Down, Power, PageBack, PageForward };

  struct Labels {
    const char* btn1;
    const char* btn2;
    const char* btn3;
    const char* btn4;
  };

  explicit MappedInputManager(HalGPIO& gpio) : gpio(gpio) {}

#if FREEINK_CAP_TOUCH
  // Screen tap zones: thirds of the logical frame, cut along the axis chosen by
  // SETTINGS.readerTapZoneLayout. The names follow the default SIDES layout
  // (columns); under TAP_ZONES_TOP_BOTTOM the same three zones become bands and
  // Left is the TOP one, Right the BOTTOM one. Keeping the names means the
  // reader's three action slots (readerTap*/readerHold*) are the same slots in
  // either layout, so switching axis never rebinds an action.
  enum class TapZone : uint8_t { None, Left, Middle, Right };

  // Orientation source for swipe direction classification. Set once in setup();
  // a setter (not a constructor arg) because the global MappedInputManager is
  // constructed before the renderer's orientation is meaningful.
  void setRenderer(const GfxRenderer* r) { renderer = r; }

  // Home-key gesture resolved for this frame. A tap is held back for
  // HOME_DOUBLE_TAP_MS only while the double-tap window is on (the reading
  // screen with a double-tap action bound); everywhere else it is reported on
  // the frame it lands, so Home never waits on a gesture nothing listens for.
  enum class HomeKeyGesture : uint8_t { None, Tap, DoubleTap, LongPress };
  static constexpr unsigned long HOME_DOUBLE_TAP_MS = 350;
  void setHomeKeyDoubleTap(bool enabled) { homeKeyDoubleTap = enabled; }

  // When true, a completed screen tap anywhere injects Confirm. The main loop
  // disables this for activities that consume touch themselves (readers'
  // tap zones, keyboard hit-testing) via Activity::consumesTouchInput().
  void setTapActsAsConfirm(bool enabled) { tapActsAsConfirm = enabled; }

  // When true (Full Touch mode outside the readers), swipe synthesis injects
  // nothing (Back is an edge swipe, see setEdgeSwipeActions): taps do the selecting/activating there,
  // and a sloppy tap classified as a swipe must not act invisibly. The main
  // loop keeps this false inside reader activities so their configured swipe
  // actions keep working unchanged. Up/down/right swipes are not injected but
  // are recorded for wasSwipe() so screens can give them a meaning of their own.
  void setSwipesBackOnly(bool enabled) { swipesBackOnly = enabled; }

  // When true, a swipe is neither injected nor recorded: the activity tracks
  // the finger itself via heldTouchPoint() (see Activity::ownsSwipes()).
  void setSwipesIgnored(bool enabled) { swipesIgnored = enabled; }
  // When true (the reading screen), the swipe that would inject Confirm injects
  // nothing: bound to Open Menu by default, it opened the menu on a sloppy
  // page-turn flick. The action bar's Confirm button still runs that slot.
  void setConfirmSwipeIgnored(bool enabled) { confirmSwipeIgnored = enabled; }
  // When true (the reading screen while Disable Page-Turn Gestures is on), the
  // vertical swipes -- the page-turn swipes, injected as the side keys -- are
  // dropped. The edge swipes and the physical side keys are untouched.
  void setPageSwipesIgnored(bool enabled) { pageSwipesIgnored = enabled; }
  // When true (the EPUB / XTC reading screen, see Activity::dispatchesReaderSwipes),
  // a swipe whose Reader Controls slot is bound (SETTINGS.readerSwipeAction,
  // edge slot first, then the plain direction) is NOT injected as a button:
  // it is reported once through wasReaderSwipe() for the reader to dispatch.
  // An unbound swipe keeps its usual injection.
  void setReaderSwipeBindings(bool enabled) { readerSwipeBindings = enabled; }
  // When true (the EPUB reading page while Hold Action is Look Up & Highlight,
  // see Activity::dragsHighlight), a drag across the text is a highlight, so a
  // plain mid-screen swipe does nothing: no Reader Controls direction slot, no
  // side-key injection. Swipes in from an edge (Edge Swipe Actions, Reader
  // Controls' edge slots, the Picco's bottom-edge Home) always still act.
  void setPlainSwipesIgnored(bool enabled) { plainSwipesIgnored = enabled; }
  // True when a contact moving between two logical points is a swipe in from
  // an edge that will act on release (an edge slot or Edge Swipe Action is
  // bound there). Drag consumers on the reading page check it so they never
  // take an edge swipe away (the reader's drag-to-highlight).
  bool isActiveEdgeSwipe(int sx, int sy, int ex, int ey) const;
  // When true (every screen but those that block edge gestures, see main.cpp),
  // a swipe in from an edge runs that edge's Edge Swipe Action
  // (CrossPointSettings::edgeSwipeAction): Back is injected here, anything else
  // is reported once through wasEdgeSwipeAction() for the main loop to run.
  // The reading page included: the reader has no edge slots of its own.
  void setEdgeSwipeActions(bool enabled) { edgeSwipeActions = enabled; }
  // When true (SETTINGS.disableEdgeGestures), only an edge set to Back still acts.
  void setEdgeSwipeBackOnly(bool enabled) { edgeSwipeBackOnly = enabled; }
  // This frame's Edge Swipe Action (a CrossPointSettings::EDGE_SWIPE_ACTION
  // other than Back), or EDGE_ACTION_NONE; edge is its READER_SWIPE_EDGE_*
  // slot. Cleared at the start of every update().
  uint8_t wasEdgeSwipeAction(uint8_t& edge) const {
    edge = edgeActionSlot;
    return edgeAction;
  }
  // Edge light drag (SETTINGS.edgeLightGestures, any screen the main loop allows): a
  // contact that lands in the left / right edge band and then moves vertically
  // becomes a live drag that sets brightness / warmth. The main loop enables
  // each side only when the board can drive it. While a drag is engaged,
  // nothing else sees the contact: heldTouchPoint()/heldTouchZone() report
  // nothing, and its release reports no swipe and no tap.
  // A contact in the band that never moves vertically is an ordinary tap.
  enum class EdgeLightDrag : uint8_t { None, Brightness, Warmth };
  void setEdgeLightDrag(bool brightness, bool warmth) {
    edgeBrightnessEnabled = brightness;
    edgeWarmthEnabled = warmth;
  }
  // The engaged drag this frame, or None. travelPx is how far the finger has
  // moved UP (negative = down) since the drag engaged, spanPx the logical
  // screen height to scale it against, and released is true on the frame the
  // finger lifted (the drag's last report). Reported every frame while engaged.
  EdgeLightDrag edgeLightDrag(int& travelPx, int& spanPx, bool& released) const {
    if (edgeDragReport == EdgeLightDrag::None) return EdgeLightDrag::None;
    travelPx = edgeDragTravel;
    spanPx = edgeDragSpan;
    released = edgeDragReleased;
    return edgeDragReport;
  }

  // The bound swipe this frame, as a CrossPointSettings::READER_SWIPE index,
  // or READER_SWIPE_COUNT for none. Cleared at the start of every update().
  uint8_t wasReaderSwipe() const { return readerSwipe; }

  // Swipe recorded this frame, and only while swipesBackOnly is on (i.e. Full
  // Touch mode outside the reading screens). Nothing was injected for it, so a
  // consumer is free to give it a meaning of its own: paginated lists turn
  // Up/Down into a whole-page jump (TouchListNav::pageSwipe) and the tabbed
  // screens turn Right into "next tab" (TouchListNav::tabSwipeNext).
  //
  // Left is absent: there is no plain Back swipe any more (Back is an Edge
  // Swipe Action), and a screen that steps backwards reads the Back press --
  // see SettingsActivity's Back handler, which goes to the previous tab.
  // Cleared at the start of every update().
  enum class Swipe : uint8_t { None, Up, Down, Right };
  Swipe wasSwipe() const { return swipe; }
  // Same swipe, plus the logical point its contact came down on (the same
  // frame as wasTapPoint()), for screens that act on WHAT was swiped: a row's
  // swipe-to-delete (SwipeToDelete). Start is untouched when None.
  Swipe wasSwipe(int& startX, int& startY) const {
    if (swipe != Swipe::None) {
      startX = swipeStartX;
      startY = swipeStartY;
    }
    return swipe;
  }

  // Completed screen tap this frame, classified into left/middle/right thirds
  // of the logical screen. None while a home-key event fires (a bar contact
  // also reports as an edge tap and must not double-dispatch), and none for a
  // tap the Full Touch action bar consumed (see below).
  TapZone wasTapZone() const;

  // Completed screen tap this frame in logical screen coordinates for the
  // active orientation, i.e. the same frame the activity draws in. For
  // consumers that hit-test real UI geometry (the keyboard); wasTapZone() is
  // the coarse thirds classification the readers use. Same home-key exclusion.
  //
  // Also false for a tap the Full Touch action bar consumed. That tap has
  // already become a Back/Confirm/Left/Right press, so reporting it as a screen
  // tap as well would double-dispatch: the dictionary's tap-zone page turn, the
  // confirmation dialog's tap-anywhere-cancels, and the popups' tap-outside-
  // dismisses all fire on any point they do not recognise, and the bar's
  // buttons are exactly such points. Suppressing it here fixes all of them at
  // once, which is also the honest layering — the contact is spent.
  bool wasTapPoint(int& lx, int& ly) const;
  // This frame's completed tap never left the tight stationary slop. A tap may
  // roll up to the swipe threshold and still report wasTapPoint(); this tells a
  // deliberate tap from a finger roll (or an aborted drag). Only meaningful in
  // a frame where wasTapPoint() is true.
  bool wasStationaryTap() const { return gpio.wasStationaryTouchTap(); }
  // Spend this frame's tap on something outside the current activity (main.cpp's
  // status-bar tap opening the light panel), so the screen does not act on it too.
  void consumeScreenTap() const { tapConsumedByActionBar = true; }

  // Touch-down edge in the same coordinate space as wasTapPoint(), for screens
  // that act the moment a finger lands (the keyboard). The same contact still
  // reports wasTapPoint() on lift, so a consumer must ignore that tap itself.
  // False for home-pad contacts, which also report as edge screen points.
  bool wasTouchDownPoint(int& lx, int& ly) const;

  // Pressed-state feedback point: fires once per contact, on the frame the
  // finger has been down and stationary (within tap slop) for
  // PRESS_FEEDBACK_MS. Touch-down point, same coordinate space as
  // wasTapPoint(). The delay is the one phones use before drawing a pressed
  // state: a swipe or back-gesture leaves the slop well inside it, so it never
  // costs a panel refresh for a highlight nobody asked for, while a deliberate
  // press gets its feedback before the lift. A tap quicker than the delay
  // reports nothing here, only wasTapPoint() on lift.
  bool wasPressFeedbackPoint(int& lx, int& ly) const;
  static constexpr unsigned long PRESS_FEEDBACK_MS = 100;

  // Finger down and stationary past the SDK long-press threshold, in the same
  // coordinate space as wasTapPoint(). Fires once per contact, while the finger
  // is still down — the lift afterwards still reports as a tap, so a consumer
  // that acts on this MUST call suppressTouchContact() or the same key
  // double-dispatches.
  bool wasTouchLongPressPoint(int& lx, int& ly) const;

  // Completed two-finger pinch / spread this frame, on release: the finger
  // separation's change in percent (< 100 pinched in, > 100 spread) and the
  // gesture's midpoint in the same coordinate space as wasTapPoint(). A pinch
  // never also reports as a tap or swipe.
  bool wasPinchPoint(int& scalePercent, int& lx, int& ly) const;

  // Long-press analogue of wasTapZone(): the same event as
  // wasTouchLongPressPoint(), classified into the same left/middle/right
  // thirds. The point out-params let a consumer that needs the exact spot
  // (clip selection) keep it. Same suppressTouchContact() obligation.
  TapZone wasTouchLongPressZone(int& lx, int& ly) const;

  // Drop the remainder of the current contact after consuming a gesture.
  void suppressTouchContact() const { gpio.suppressTouchContact(); }

  // Zone a finger is CURRENTLY resting in, or None when nothing is down. The
  // level-state counterpart to wasTapZone()'s edge event, and the only touch
  // state a chord can be built from: a custom combo asks "is this zone held
  // while that key is down", which a one-shot tap event cannot answer.
  //
  // No tap-slop gate (it follows a moving finger) and no long-press threshold,
  // so it reports from the moment of contact. False while the contact is
  // suppressed or a second finger is down — see InputManager::isTouchHeldAt.
  TapZone heldTouchZone() const;

  // Where a finger is CURRENTLY resting, in the same logical coordinates as
  // wasTapPoint(); false when nothing is down. Same level-state rules as
  // heldTouchZone() (follows a moving finger, reports from first contact, and
  // a finger on an action-bar button doesn't count) -- for drag gestures.
  bool heldTouchPoint(int& lx, int& ly) const;

  // Where this frame's swipe ended, when it was dropped because the activity
  // owns swipes (setSwipesIgnored). Lets a drag tracker that missed the
  // finger's last frames (the clip selector, opened mid-drag) still read where
  // the drag ended.
  bool wasIgnoredSwipeEnd(int& lx, int& ly) const {
    if (!ignoredSwipeEnd) return false;
    lx = ignoredSwipeEndX;
    ly = ignoredSwipeEndY;
    return true;
  }

  // The readers' configurable home-key actions and main.cpp's Home route.
  HomeKeyGesture homeKeyGesture() const { return homeGesture; }
  // Held state of the same key, for chords (ReaderCombos).
  bool isHomeKeyDown() const { return gpio.isHomeKeyDown(); }
#endif

  // --- board-neutral touch surface -------------------------------------------
  // Declared on every board so screens shared across the X3/X4/X4C and the
  // X4 Pro (the plugin screens behind CROSSPOINT_SD_PLUGINS, TouchListNav)
  // need no #if of their own: on a board without a digitizer these fold away
  // to constants, so the touch branches cost nothing there.
#if !FREEINK_CAP_TOUCH
  // Mirrors the X4 Pro declaration above; always None without a digitizer.
  enum class Swipe : uint8_t { None, Up, Down, Right };
  Swipe wasSwipe() const { return Swipe::None; }
  Swipe wasSwipe(int&, int&) const { return Swipe::None; }
#endif

  // True when the board has a touch digitizer. Screens gate touch-only
  // affordances on it and keep their button-hint chrome otherwise.
  bool hasTouch() const {
#if FREEINK_CAP_TOUCH
    return gpio.hasTouch();
#else
    return false;
#endif
  }

  // Completed screen tap this frame in logical screen coordinates. Thin
  // board-neutral name for wasTapPoint(); false on a board without touch.
  bool wasScreenTapped(int& x, int& y) const {
#if FREEINK_CAP_TOUCH
    return wasTapPoint(x, y);
#else
    (void)x;
    (void)y;
    return false;
#endif
  }

  // "Go home" gesture: a short home-key tap on the X4 Pro (the bottom-edge
  // swipe is deliberately unused); boards without the key have none.
  bool wasHomeGesture() const {
#if FREEINK_CAP_TOUCH
    return homeGesture == HomeKeyGesture::Tap;
#else
    return false;
#endif
  }

  // Stationary contact held past the SDK long-press threshold, at the same
  // logical coordinates as wasScreenTapped(). Consuming it obliges the caller
  // to suppressTouchContact() — see wasTouchLongPressPoint().
  bool wasScreenLongPress(int& x, int& y) const {
#if FREEINK_CAP_TOUCH
    return wasTouchLongPressPoint(x, y);
#else
    (void)x;
    (void)y;
    return false;
#endif
  }

  // Board-neutral suppressTouchContact(), owed after wasScreenLongPress(); a
  // no-op on a board without a digitizer.
  void suppressScreenContact() const {
#if FREEINK_CAP_TOUCH
    suppressTouchContact();
#endif
  }

  // Touch-down edge and live contact position. Our touch classifier reports
  // completed gestures only (tap, long-press, swipe), so both are always false
  // here, and nothing can be dragged by finger. Kept as the board-neutral
  // seam to fill in if the classifier grows a contact-level API.
  bool wasScreenTouchDown(int& x, int& y) const {
    (void)x;
    (void)y;
    return false;
  }
  bool isScreenTouchHeld(int& x, int& y) const {
    (void)x;
    (void)y;
    return false;
  }
  // Raw release edge, including releases the tap classifier never reports
  // (swipe end, drag-off). Only meaningful alongside wasScreenTouchDown(), so
  // it is false for the same reason.
  bool wasScreenTouchReleased() const { return false; }

  void update() const {
    gpio.update();
#if FREEINK_CAP_TOUCH
    processTouchInput();
#endif
  }
  bool wasPressed(Button button) const;
  bool wasReleased(Button button) const;
  bool isPressed(Button button) const;
  bool wasAnyPressed() const;
  bool wasAnyReleased() const;
  unsigned long getHeldTime() const;
  unsigned long getHeldTime(Button button) const;
  // Places four labels in the four front hint slots, following the user's
  // button remap. `directional` says whether the left/right pair NAMES a
  // direction (Up/Down, Prev/Next): those follow the page-turn swap in INVERTED
  // and LANDSCAPE_CCW, so the label matching the physical direction stays under
  // the right button. Labels that name an ACTION instead (Forget/Retry) must
  // pass false -- swapping those puts the wrong action's name on a button, and
  // the button mapping itself never swaps.
  Labels mapLabels(const char* back, const char* confirm, const char* previous, const char* next,
                   bool directional = true) const;
  // Returns the raw front button index that was pressed this frame (or -1 if none).
  int getPressedFrontButton() const;
  // Resolves a logical button to the physical hardware index (used for BLE virtual injection).
  uint8_t getPhysicalButtonIndex(Button button) const;
  // True when the reading orientation puts the side keys the other way round
  // from portrait, so PageBack/PageForward trade physical keys. Side hint
  // labels follow it so each label stays on the key that fires it.
  static bool sidePageKeysFollowOrientation();

 private:
  HalGPIO& gpio;

#if FREEINK_CAP_TOUCH
  const GfxRenderer* renderer = nullptr;
  bool homeKeyDoubleTap = false;
  // Written by processTouchInput() via resolveHomeKeyGesture().
  mutable HomeKeyGesture homeGesture = HomeKeyGesture::None;
  mutable bool homeTapPending = false;
  mutable unsigned long homeTapAt = 0;
  HomeKeyGesture resolveHomeKeyGesture() const;
  bool tapActsAsConfirm = true;
  bool swipesBackOnly = false;
  bool swipesIgnored = false;
  bool confirmSwipeIgnored = false;
  bool pageSwipesIgnored = false;
  bool readerSwipeBindings = false;
  bool plainSwipesIgnored = false;
  bool edgeSwipeActions = false;
  bool edgeSwipeBackOnly = false;
  // SETTINGS.edgeSwipeAction(edge), minus everything but Back while paused.
  uint8_t activeEdgeAction(uint8_t edge) const;
  // Written by processTouchInput(); 0 = EDGE_ACTION_NONE.
  mutable uint8_t edgeAction = 0;
  mutable uint8_t edgeActionSlot = 0;
  // Edge light drag (see edgeLightDrag()). The candidate side is armed on the
  // press edge; engaged once the finger has travelled EDGE_DRAG_ENGAGE_PX
  // vertically. The report fields are this frame's output.
  bool edgeBrightnessEnabled = false;
  bool edgeWarmthEnabled = false;
  mutable EdgeLightDrag edgeDragSide = EdgeLightDrag::None;
  mutable bool edgeDragEngaged = false;
  mutable int16_t edgeDragStartX = 0;
  mutable int16_t edgeDragStartY = 0;
  mutable int16_t edgeDragAnchorY = 0;
  mutable EdgeLightDrag edgeDragReport = EdgeLightDrag::None;
  mutable int16_t edgeDragTravel = 0;
  mutable int16_t edgeDragSpan = 0;
  mutable bool edgeDragReleased = false;
  // Past the SDK's 28px tap slop, so a drag can never also start a long-press.
  static constexpr int EDGE_DRAG_ENGAGE_PX = 30;
  // Tracks the edge drag for this frame. Returns true on the release frame of
  // an engaged drag: the caller must drop that frame's swipe and tap.
  bool updateEdgeLightDrag() const;
  // Written by processTouchInput(); READER_SWIPE_COUNT (8) = none.
  mutable uint8_t readerSwipe = 8;
  // The bound READER_SWIPE slot for a swipe between two logical points, or
  // READER_SWIPE_COUNT when neither its edge slot nor its direction is bound.
  uint8_t resolveReaderSwipe(int sx, int sy, int ex, int ey, int screenW, int screenH) const;
  // The READER_SWIPE_EDGE_* slot a swipe between two logical points pulls in
  // from, or READER_SWIPE_COUNT when it does not start in an edge band moving
  // away from it. Shared by the reader's edge slots and the Edge Swipe Actions.
  static uint8_t classifyEdgeSwipe(int sx, int sy, int ex, int ey, int screenW, int screenH);
  // Written by the const processTouchInput(); the injected presses live in gpio
  // so these are the only pieces of per-frame touch state the manager owns.
  mutable Swipe swipe = Swipe::None;
  // Logical touch-down point of the recorded swipe (see wasSwipe(int&, int&)).
  mutable int16_t swipeStartX = 0;
  mutable int16_t swipeStartY = 0;
  // This frame's tap landed on an action-bar button and became that button's
  // press (or was spent via consumeScreenTap()); wasTapPoint()/wasTapZone()
  // must not also report it. Cleared at the
  // start of every update().
  mutable bool tapConsumedByActionBar = false;
  // See wasIgnoredSwipeEnd(). Cleared at the start of every update().
  mutable bool ignoredSwipeEnd = false;
  mutable int16_t ignoredSwipeEndX = 0;
  mutable int16_t ignoredSwipeEndY = 0;
  // See wasPressFeedbackPoint(). The event is cleared at the start of every
  // update(); the latch lasts the contact so the event fires only once.
  mutable bool pressFeedbackEvent = false;
  mutable bool pressFeedbackFired = false;
  mutable int16_t pressFeedbackX = 0;
  mutable int16_t pressFeedbackY = 0;

  // A touch point mapped into the logical frame, carried with the logical
  // screen size so callers can classify against it without re-deriving it.
  struct LogicalTouchPoint {
    int x;
    int y;
    int width;
    int height;
  };

  // Normalised GT911 point (native panel frame) -> logical screen point.
  LogicalTouchPoint toLogicalPoint(float nx, float ny) const;

  // Thirds classification shared by wasTapZone() and wasTouchLongPressZone(),
  // so a tap and a hold can never disagree about which zone was touched.
  static TapZone classifyZone(const LogicalTouchPoint& p);

  // Polls the SDK swipe/home-key detectors and injects the matching synthesized
  // button presses (see the X4 Pro mapping table in MappedInputManager.cpp).
  void processTouchInput() const;
#endif

  bool mapButton(Button button, bool (HalGPIO::*fn)(uint8_t) const) const;
};
