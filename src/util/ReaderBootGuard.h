#pragma once

// Boot-loop guard for resuming a book at boot. setup() arms it before routing into
// the reader; the reader clears it on a clean exit. A boot that finds it still armed
// means the previous resume never exited cleanly (a crash, a watchdog reset, a hang
// the user reset out of), so it routes to Home instead of reopening the same book.
//
// Lives in RTC_NOINIT memory: it survives esp_restart(), panics and deep sleep (every
// "boot" on these boards is a deep-sleep wake) and only clears on a true power-on,
// where the previous session cannot loop. It replaced CrossPointState::
// readerActivityLoadCount, whose state.json round trip cost a card write per wake.
namespace ReaderBootGuard {
void arm();
void clear();
bool armed();
}  // namespace ReaderBootGuard
