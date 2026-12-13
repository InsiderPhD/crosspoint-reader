#pragma once

#include <string>
#include <vector>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// Feature Guide: the ReleaseNotes items as a scrolling page. Opened once
// (Home, first visit after the guide changes) and from Settings > System >
// Feature Guide. Leaving it marks the current guide as seen.
//
// Heap: the wrapped lines (~60 short strings, ~3KB) are built once in
// onEnter for the current orientation and freed with the activity; the note
// text itself stays in flash.
class ReleaseNotesActivity final : public Activity {
 public:
  explicit ReleaseNotesActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ReleaseNotes", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  struct Line {
    std::string text;
    bool heading = false;
  };
  ButtonNavigator buttonNavigator;
  std::vector<Line> lines;
  int firstLine = 0;
  int linesPerPage = 1;

  void close();
  // Move one screenful; false (and no repaint) when already at that end.
  bool pageForward();
  bool pageBack();
};
