#pragma once
#include <Logging.h>

#include <cassert>
#include <memory>
#include <string>
#include <utility>

#include "ActivityManager.h"  // for using the ActivityManager singleton
#include "ActivityResult.h"
#include "GfxRenderer.h"
#include "MappedInputManager.h"
#include "RenderLock.h"
#include "util/ScreenshotInfo.h"

class Activity {
  friend class ActivityManager;

 protected:
  std::string name;
  GfxRenderer& renderer;
  MappedInputManager& mappedInput;

  ActivityResultHandler resultHandler;
  ActivityResult result;

 public:
  explicit Activity(std::string name, GfxRenderer& renderer, MappedInputManager& mappedInput)
      : name(std::move(name)), renderer(renderer), mappedInput(mappedInput) {}
  virtual ~Activity() = default;
  virtual void onEnter();
  virtual void onExit();
  virtual void loop() {}
  // Called when a child started via startActivityForResult() finishes and this
  // activity is back on top (after the result handler runs). The button that
  // closed the child may still be held, so its release lands here next.
  virtual void onResume() {}

  virtual void render(RenderLock&&) {}

  // If immediate is true, the update will be triggered immediately.
  // Otherwise, it will be deferred until the end of the current loop iteration.
  virtual void requestUpdate(bool immediate = false);

  // Request an immediate render and block until it completes.
  virtual void requestUpdateAndWait();

  virtual bool skipLoopDelay() { return false; }
  virtual bool preventAutoSleep() { return false; }
  // True while the activity owns the raw SD card (USB Drive): main.cpp then runs
  // only its loop() -- no sleep, screenshots, shortcuts or navigation.
  virtual bool requiresExclusiveStorageLoop() const { return false; }
  virtual bool isReaderActivity() const { return false; }
  // True for activities that read raw touch events themselves (tap-zone and
  // home-key dispatch in the readers, tap hit-testing in the keyboard). The
  // main loop then disables the global tap-anywhere-is-Confirm injection (X4
  // Pro) so a consumed touch cannot also fire Confirm. Deliberately NOT tied to
  // isReaderActivity(): reader sub-screens (menu, chapter select, footnotes)
  // claim reader status for the Bluetooth lifecycle but are plain menus.
  virtual bool consumesTouchInput() const { return false; }
  // True for activities that hit-test taps against their own drawn UI (Full
  // Touch, CrossPointSettings::FULL_TOUCH_UI -- always on for the X4 Pro). The
  // main loop then disables the tap-anywhere-is-Confirm injection for them.
  // May be dynamic: return false while a modal without tap hit-testing is
  // open, so tap-activates-the-highlighted-option comes back for the modal.
  virtual bool handlesDirectTouch() const { return false; }
  // X4 Pro only. True for activities that follow a moving finger themselves
  // (MappedInputManager::heldTouchPoint), e.g. drag-to-select. The main loop
  // then drops swipe synthesis entirely -- a drag ends as a swipe, and its
  // injected Back/Confirm would land on this screen (or, once it has
  // finished, on the one beneath it).
  virtual bool ownsSwipes() const { return false; }
  // Touch boards. True where the screen-wide edge gestures must not run (the
  // edge light drag, SETTINGS.edgeLightGestures, and the edge swipe bindings
  // outside the reader): screens that track the finger themselves, and the
  // light panel, whose sliders a light drag would leave stale.
  virtual bool blocksEdgeGestures() const { return ownsSwipes(); }
  // Touch boards. True for the reading screens that dispatch Reader Controls'
  // swipe bindings (MappedInputManager::wasReaderSwipe). The main loop only
  // diverts bound swipes away from their usual button injection here, so a
  // reader that does not dispatch them (TXT) keeps every swipe working.
  virtual bool dispatchesReaderSwipes() const { return false; }
  // Touch boards. True for a reading screen where a drag across the text is a
  // highlight gesture (Hold Action = Look Up & Highlight). The main loop then
  // drops plain mid-screen swipes there so the two cannot be confused; edge
  // swipes still act (MappedInputManager::setPlainSwipesIgnored).
  virtual bool dragsHighlight() const { return false; }
  // X4 Pro only. True for overlays that close themselves on a home-key tap
  // (the light panel): main.cpp then skips its global tap-is-Go-Home, which
  // would otherwise close the book underneath as well.
  virtual bool handlesHomeTap() const { return false; }
  // X4 Pro Full Touch only. True while a tap on the highlighted element does
  // exactly what the action bar's Confirm slot would do, which makes that slot
  // a second way to run the same handler. ActionBar then leaves it out and the
  // remaining slots take its width, so a plain menu shows one wide "Back"
  // rather than "Back | Select" -- the rows themselves are the Select.
  //
  // Defaults to handlesDirectTouch() because that is precisely what those
  // screens do: the first tap moves the cursor to a row, a second tap on it
  // calls the same function the Confirm branch calls (TouchListNav::tapRow's
  // Activated case, or the hand-rolled equivalent).
  //
  // Override to false on a screen whose Confirm does something its drawn UI
  // cannot: the date/number spinners are that case here -- a second tap steps
  // the field's value and only Confirm commits it. Get this wrong and the user
  // is stranded: this board has no front buttons, and handlesDirectTouch() has
  // already switched off the tap-anywhere-is-Confirm injection, so the bar slot
  // is the only remaining way to reach Confirm.
  virtual bool tapActivatesConfirm() const { return handlesDirectTouch(); }
  // Bluetooth (BLE page-turner) is only allowed to stay up in activities that
  // actually use it — the reader and the Bluetooth settings screen. Everywhere
  // else the main loop shuts the stack down to return its heap.
  virtual bool keepsBluetoothActive() const { return isReaderActivity(); }
  virtual ScreenshotInfo getScreenshotInfo() const { return {}; }

  // Start a new activity without destroying the current one
  // Note: requestUpdate() will be invoked automatically once resultHandler finishes
  void startActivityForResult(std::unique_ptr<Activity>&& activity, ActivityResultHandler resultHandler);

  // Set the result to be passed back to the previous activity when this activity finishes
  void setResult(ActivityResult&& result);

  // Finish this activity and return to the previous one on the stack (if any)
  void finish();

  // Convenience method to facilitate API transition to ActivityManager
  // TODO: remove this in near future
  void onGoHome();
  void onSelectBook(const std::string& path);
};
