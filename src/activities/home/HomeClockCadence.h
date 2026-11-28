#pragma once

#include <atomic>

// How often Home redraws its live clock (ThemeMetrics::homeLiveClock). Each redraw is a panel
// refresh, and a Home screen nobody is using does not need one a minute: after kIdleAfterMs
// without user input the clock moves only on the minutes it shows as a multiple of
// kIdleStepMinutes (12:00, 12:10, ...). Any input brings the minute back.
// From Witchhunt Reader e60dbfef4 (HomeClockCadence.h, MinuteTick.h).
namespace HomeClockCadence {

constexpr unsigned long kIdleAfterMs = 10UL * 60UL * 1000UL;
constexpr int kIdleStepMinutes = 10;

// Whether the minute tick redraws Home, `sinceInputMs` after the last user input. `shownMinute` is
// the minute of the hour the clock would show, in local time, not one counted in UTC: a zone 45
// minutes off the hour would otherwise move it at :05, :15 and so on.
inline bool redraws(const unsigned long sinceInputMs, const int shownMinute) {
  if (sinceInputMs < kIdleAfterMs) return true;
  return shownMinute % kIdleStepMinutes == 0;
}

// Whether the next render pass draws the minute tick and nothing else. Such a frame moves only the
// clock, so it should not spend HalDisplay's FAST_REFRESH_SCRUB_LIMIT streak the way a menu paint
// does: counted, an idle Home took a full GC flash every 40 clock minutes for a digit. The loop
// task sets it and the render task takes it, so it is atomic. Any other request for the same frame
// makes it an ordinary one.
class ClockOnlyFrame {
 public:
  // The tick asked for a frame.
  void tick() { pending.store(true, std::memory_order_relaxed); }
  // Something other than the tick asked for a frame.
  void other() { pending.store(false, std::memory_order_relaxed); }
  // The render task starts a pass: whether it draws only the tick. Each request answers one pass.
  bool takeForPass() { return pending.exchange(false, std::memory_order_relaxed); }

 private:
  std::atomic<bool> pending{false};
};

}  // namespace HomeClockCadence
