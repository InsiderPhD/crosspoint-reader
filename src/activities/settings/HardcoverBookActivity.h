#pragma once

#include <HardcoverSyncClient.h>

#include <string>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

struct Rect;

// Book context menu > Hardcover (Dev Mode). Shows which Hardcover book this
// EPUB is linked to and lets the user push it again from scratch or pick
// another book from the search results, in Hardcover's rank order. For the
// case where the matcher linked a book to the wrong entry.
//
// Flow: WiFi selection -> look up the link -> menu (Found book / Force Sync /
// Change Book) -> search + picker, or push -> result. Every network call runs
// behind one static frame with the framebuffer lent to TLS, as
// HardcoverPushActivity does.
class HardcoverBookActivity final : public Activity {
 public:
  HardcoverBookActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string path, std::string title)
      : Activity("HardcoverBook", renderer, mappedInput), path(std::move(path)), title(std::move(title)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return state == WORKING; }
  bool skipLoopDelay() override { return state == WORKING; }
  // Full Touch: the MENU rows are hit-tested by tapRow() in loop(). Without
  // this the main loop also injected Confirm for the same tap, so a first tap
  // on a row both moved the cursor and ran whatever Confirm then saw selected.
  // RESULT keeps tap-anywhere-is-Confirm (it only dismisses).
  bool handlesDirectTouch() const override { return state == MENU; }

 private:
  enum State { CONNECTING, WORKING, MENU, PICKING, RESULT };
  // What the WORKING frame is for; done inside one loop() pass.
  enum Task { LOOKUP, SEARCH, PUSH };
  enum Row { ROW_FOUND = 0, ROW_FORCE_SYNC, ROW_CHANGE_BOOK, ROW_RATE, ROW_COUNT };
  static constexpr size_t MAX_CANDIDATES = 5;

  std::string path;
  std::string title;
  std::string author;  // from the stats record, when there is one
  State state = CONNECTING;
  Task task = LOOKUP;
  int selectedRow = ROW_FORCE_SYNC;
  bool linked = false;
  HardcoverCandidate link;
  HardcoverCandidate candidates[MAX_CANDIDATES];
  size_t candidateCount = 0;
  const char* resultMessage = nullptr;  // translated; RESULT state
  char resultDetail[96] = {};
  ButtonNavigator buttonNavigator;

  void startWork(Task next);
  void activateRow();
  void runTask();
  void openPicker();
  void openRatingPicker();
  std::string ratingSubtitle() const;
  std::string describe(const HardcoverCandidate& book) const;
  Rect listRect() const;
};
