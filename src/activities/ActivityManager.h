#pragma once

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <cassert>
#include <memory>
#include <string>
#include <vector>

#include "GfxRenderer.h"
#include "MappedInputManager.h"
#include "util/ScreenshotInfo.h"

class Activity;    // forward declaration
class RenderLock;  // forward declaration

/**
 * ActivityManager
 *
 * This mirrors the same concept of Activity in Android, where an activity represents a single screen of the UI. The
 * manager is responsible for launching activities, and ensuring that only one activity is active at a time.
 *
 * It also provides a stack mechanism to allow activities to launch sub-activities and get back the results when the
 * sub-activity is done. For example, the WebServer activity can launch a WifiSelect activity to let the user choose a
 * wifi network, and get back the selected network when the user is done.
 *
 * Main differences from Android's ActivityManager:
 * - No onPause/onResume, since we don't have a concept of background activities
 * - onActivityResult is implemented via a callback instead of a separate method, for simplicity
 */
class ActivityManager {
  friend class RenderLock;

 protected:
  GfxRenderer& renderer;
  MappedInputManager& mappedInput;
  std::vector<std::unique_ptr<Activity>> stackActivities;
  std::unique_ptr<Activity> currentActivity;

  void exitActivity(const RenderLock& lock);

  // Pending activity to be launched on next loop iteration
  std::unique_ptr<Activity> pendingActivity;
  enum class PendingAction { None, Push, Pop, Replace };
  PendingAction pendingAction = PendingAction::None;

  // Task to render and display the activity
  TaskHandle_t renderTaskHandle = nullptr;
  static void renderTaskTrampoline(void* param);
  [[noreturn]] virtual void renderTaskLoop();

  // Set by requestUpdateAndWait(); read and cleared by the render task after render completes.
  // Note: only one waiting task is supported at a time
  TaskHandle_t waitingTaskHandle = nullptr;

  // Mutex to protect rendering operations from race conditions
  // Must only be used via RenderLock
  SemaphoreHandle_t renderingMutex = nullptr;

  // Whether to trigger a render after the current loop()
  // This variable must only be set by the main loop, to avoid race conditions
  bool requestedUpdate = false;
  // Render-completion tracking for isQuietFor(). Every render-task notify bumps
  // renderRequestSeq; the render task stores the value it saw on waking into
  // renderDoneSeq once that render has finished, so the two are equal only
  // when no requested frame is still queued or being drawn.
  std::atomic<uint32_t> renderRequestSeq{0};
  std::atomic<uint32_t> renderDoneSeq{0};
  // millis() of the last button edge, held button or touch seen by loop().
  unsigned long lastInputMs = 0;
  void notifyRenderTask();
  // Set for the duration of goToSleep()'s teardown so a sleep request raised
  // from inside it (a still-held power button) is dropped instead of nesting.
  bool sleepInProgress = false;

  // Commit queued activity changes without running the outgoing activity's
  // loop() first. loop() and goToSleep() both drain through here.
  void processPendingActions();

 public:
  // True while goToSleep() tears the outgoing activity down: an onExit() that
  // runs now is the last thing before the sleep screen.
  bool isSleepInProgress() const { return sleepInProgress; }
  explicit ActivityManager(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : renderer(renderer), mappedInput(mappedInput), renderingMutex(xSemaphoreCreateMutex()) {
    assert(renderingMutex != nullptr && "Failed to create rendering mutex");
    stackActivities.reserve(10);
  }
  ~ActivityManager() { assert(false); /* should never be called */ };

  void begin();
  void loop();

  // True when the caller is running on the render task. Used to keep render-time code paths
  // from mutating shared state or doing SD writes that must only happen on the main task —
  // doing so races the main task and trips the storageMutex priority-disinherit assert.
  bool isOnRenderTask() const { return xTaskGetCurrentTaskHandle() == renderTaskHandle; }

  // Will replace currentActivity and drop all activities on stack
  void replaceActivity(std::unique_ptr<Activity>&& newActivity);

  // goTo... functions are convenient wrapper for replaceActivity()
  void goToFileTransfer();
  void goToSettings();
  void goToStats();
  void goToClippings();
  void goToFileBrowser(std::string path = {});
  void goToTagBrowser();
  void goToAuthorBrowser();
  void goToSeriesBrowser();
  void goToLibrary();
  // quietOpen: no late "Loading" popup for a cached open (boot resume: the splash or the
  // sleep screen is already on the panel and the popup would add a refresh before the page).
  void goToReader(std::string path, bool quietOpen = false);
  void goToSleep(bool fromTimeout = false);
  void goToBoot();
  void goToFullScreenMessage(std::string message, EpdFontFamily::Style style = EpdFontFamily::REGULAR);
  void goToCrashReport();
  void goHome();

  // This will move current activity to stack instead of deleting it
  void pushActivity(std::unique_ptr<Activity>&& activity);

  // Remove the currentActivity, returning the last one on stack
  // Note: if popActivity() on last activity on the stack, we will goHome()
  void popActivity();

  bool preventAutoSleep() const;
  bool requiresExclusiveStorageLoop() const;
  // USB Drive (FREEINK_CAP_USB_MSC builds); logs and does nothing elsewhere.
  void goToUsbDrive();
  // The reader is current or under a child screen (its menu, a picker).
  bool readerOnStack() const;
  bool isReaderActivity() const;
  // The Home screen itself, with nothing pushed over it and nothing pending.
  bool isAtHome() const;
  bool consumesTouchInput() const;
  bool handlesDirectTouch() const;
  bool ownsSwipes() const;
  bool blocksEdgeGestures() const;
  bool dispatchesReaderSwipes() const;
  bool dragsHighlight() const;
  bool handlesHomeTap() const;
  // Screens whose status-bar strip opens the light panel on a tap (Home, the
  // file browser, the library, Settings), as upstream CrossPoint does.
  bool statusBarOpensLightPanel() const;
  bool keepsBluetoothActive() const;
  // Shut the BLE stack down if the current activity does not need it. Called at
  // the transition point so the incoming screen allocates against the recovered
  // heap rather than competing with a stack that is about to be freed anyway.
  void releaseBluetoothIfUnused();
  bool skipLoopDelay() const;
  ScreenshotInfo getScreenshotInfo() const;

  // If immediate is true, the update will be triggered immediately.
  // Otherwise, it will be deferred until the end of the current loop iteration.
  void requestUpdate(bool immediate = false);

  // True when every requested render has reached the panel and no input (button
  // edge, held button, touch) has been seen for at least quietMs. For deferrable
  // SD writes from the main task, so they never sit in front of a page render or
  // the next button press. Main task only.
  bool isQuietFor(unsigned long quietMs) const;

  // Trigger a render and block until it completes.
  // Must NOT be called from the render task or while holding a RenderLock.
  void requestUpdateAndWait();
};

extern ActivityManager activityManager;  // singleton, to be defined in main.cpp
