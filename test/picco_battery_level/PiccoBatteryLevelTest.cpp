// The Picco's battery level (lib/hal/PiccoBatteryLevel.h) used to be re-read
// from the bare voltage at every wake and restart, and followed it closely in
// between, so the percentage jumped about. Pinned here: the level survives a
// sleep or restart, never climbs on battery from noise, does not jump with the
// cable, still catches up after a long sleep once two readings agree, never
// trusts garbage memory, and does not freeze for good when the charger chip
// stops answering.

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "lib/hal/PiccoBatteryLevel.h"

static int testsPassed = 0;
static int testsFailed = 0;

#define ASSERT_EQ(a, b)                                                                                      \
  do {                                                                                                       \
    if ((a) != (b)) {                                                                                        \
      fprintf(stderr, "  FAIL: %s:%d: %s == %d, expected %d\n", __FILE__, __LINE__, #a, (int)(a), (int)(b)); \
      testsFailed++;                                                                                         \
      return;                                                                                                \
    }                                                                                                        \
  } while (0)

#define ASSERT_TRUE(cond)                                                \
  do {                                                                   \
    if (!(cond)) {                                                       \
      fprintf(stderr, "  FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      testsFailed++;                                                     \
      return;                                                            \
    }                                                                    \
  } while (0)

#define PASS() testsPassed++

namespace {
constexpr uint64_t SECOND = 1000000ULL;
constexpr uint64_t MINUTE = 60 * SECOND;
constexpr uint64_t HOUR = 60 * MINUTE;

BatteryMonitor::Status sample(uint16_t percent, uint16_t mv, bool usb = false, bool charging = false,
                              bool complete = false) {
  BatteryMonitor::Status s;
  s.supported = s.percentageKnown = s.millivoltsKnown = true;
  s.chargingKnown = s.externalPowerKnown = s.chargeCompleteKnown = true;
  s.percentage = percent;
  s.millivolts = mv;
  s.externalPower = usb;
  s.charging = charging;
  s.chargeComplete = complete;
  return s;
}

BatteryMonitor::Status chargerSilent(uint16_t percent, uint16_t mv) {
  BatteryMonitor::Status s = sample(percent, mv);
  s.chargingKnown = s.externalPowerKnown = s.chargeCompleteKnown = false;
  return s;
}

// What RTC memory holds after power loss.
PiccoBatteryLevel garbage(uint8_t fill) {
  PiccoBatteryLevel level;
  memset(static_cast<void*>(&level), fill, sizeof(level));
  return level;
}

void testColdBootIgnoresGarbage() {
  for (const uint8_t fill : {0x00, 0x5A, 0xFF}) {
    PiccoBatteryLevel level = garbage(fill);
    ASSERT_EQ(level.update(sample(74, 4010), 3 * SECOND), 74);
  }
  // The right magic over a state that makes no sense is not trusted either.
  PiccoBatteryLevel level = garbage(0xFF);
  level.magic = PiccoBatteryLevel::MAGIC;
  ASSERT_EQ(level.update(sample(74, 4010), 3 * SECOND), 74);
  level.shown = 200;
  ASSERT_EQ(level.update(sample(52, 3826), 5 * SECOND), 52);
  PASS();
}

void testShortSleepAndRestartKeepTheLevel() {
  PiccoBatteryLevel level = garbage(0);
  uint64_t now = 10 * SECOND;
  level.update(sample(74, 4010), now);
  // Back within a few minutes, read high after the rest: no jump.
  now += 2 * MINUTE;
  ASSERT_EQ(level.update(sample(80, 4065), now), 74);
  // A restart a second later reads low under boot load: no jump.
  now += SECOND;
  ASSERT_EQ(level.update(sample(66, 3930), now), 74);
  PASS();
}

void testLongSleepCatchesUp() {
  PiccoBatteryLevel level = garbage(0);
  level.update(sample(74, 4010), SECOND);
  ASSERT_EQ(level.update(sample(61, 3885), 9 * HOUR), 74);
  ASSERT_EQ(level.update(sample(61, 3885), 9 * HOUR + 2 * SECOND), 61);
  // Charged with the reader off, the same in the other direction.
  ASSERT_EQ(level.update(sample(95, 4229), 18 * HOUR), 61);
  ASSERT_EQ(level.update(sample(95, 4229), 18 * HOUR + 2 * SECOND), 95);
  // 2^32 ms (49.7 days) and a minute must not wrap round to a one-minute gap.
  const uint64_t late = 18 * HOUR + 2 * SECOND + (1ULL << 32) * 1000 + MINUTE;
  level.update(sample(40, 3764), late);
  ASSERT_EQ(level.update(sample(40, 3764), late + 2 * SECOND), 40);
  PASS();
}

void testOneOddReadingAtWakeDoesNotShow() {
  PiccoBatteryLevel level = garbage(0);
  level.update(sample(74, 4010), SECOND);
  // Caught mid-dip after a night asleep; the next reading is back to normal.
  ASSERT_EQ(level.update(sample(64, 3907), 9 * HOUR), 74);
  ASSERT_EQ(level.update(sample(73, 4000), 9 * HOUR + 2 * SECOND), 74);
  // An odd one on a later night starts the wait afresh.
  ASSERT_EQ(level.update(sample(64, 3907), 18 * HOUR), 74);
  PASS();
}

void testSmallDriftAcrossANightDoesNotJump() {
  PiccoBatteryLevel level = garbage(0);
  uint64_t now = SECOND;
  int shown = level.update(sample(74, 4010), now);
  now += 9 * HOUR;
  for (int i = 0; i < 40; ++i) {
    const int next = level.update(sample(70, 3971), now);
    ASSERT_TRUE(next == shown || next == shown - 1);
    shown = next;
    now += 20 * SECOND;
  }
  ASSERT_EQ(shown, 70);
  PASS();
}

void testLoadNoiseDoesNotShow() {
  PiccoBatteryLevel level = garbage(0);
  uint64_t now = SECOND;
  int shown = level.update(sample(74, 4010), now);
  // Page turns every 20 s whose readings swing by +-4 points.
  const int swing[] = {-4, 3, -2, 4, -3, 2, 1, -1};
  for (int i = 0; i < 180; ++i) {
    now += 20 * SECOND;
    const int next = level.update(sample(static_cast<uint16_t>(74 + swing[i % 8]), 4010), now);
    ASSERT_TRUE(next == shown || next == shown - 1);  // never up on battery
    ASSERT_TRUE(next >= 73);
    shown = next;
  }
  PASS();
}

void testCableDoesNotJump() {
  PiccoBatteryLevel level = garbage(0);
  uint64_t now = SECOND;
  level.update(sample(60, 3876), now);
  now += 2 * SECOND;
  ASSERT_EQ(level.update(sample(70, 3984, true, true), now), 60);
  now += 30 * SECOND;
  ASSERT_EQ(level.update(sample(70, 3984, true, true), now), 60);
  now += 2 * SECOND;
  ASSERT_EQ(level.update(sample(60, 3876), now), 60);
  // Charger says done: 100 at once, and unplugging does not knock it down.
  now += MINUTE;
  ASSERT_EQ(level.update(sample(98, 4290, true, false, true), now), 100);
  now += 2 * SECOND;
  ASSERT_EQ(level.update(sample(97, 4270), now), 100);
  PASS();
}

void testLowBatteryShowsAtOnce() {
  PiccoBatteryLevel level = garbage(0);
  level.update(sample(22, 3722), SECOND);
  ASSERT_EQ(level.update(sample(8, 3620), 3 * SECOND), 8);
  // Also as the first reading after a long sleep, which otherwise waits for a second.
  ASSERT_EQ(level.update(sample(3, 3420), 9 * HOUR), 3);
  PASS();
}

void testChargingOnlyClimbs() {
  PiccoBatteryLevel level = garbage(0);
  uint64_t now = SECOND;
  int shown = level.update(sample(40, 3764, true, true), now);
  const int swing[] = {-3, 2, -1, 3, 0, -2};
  for (int i = 0; i < 360; ++i) {  // three hours of the 30 s sleep-while-charging poll
    now += 30 * SECOND;
    const int next = level.update(sample(static_cast<uint16_t>(40 + i / 8 + swing[i % 6]), 3900, true, true), now);
    ASSERT_TRUE(next == shown || next == shown + 1);
    shown = next;
  }
  ASSERT_TRUE(shown >= 80 && shown <= 86);
  PASS();
}

void testFailedVoltageReadKeepsTheLevel() {
  PiccoBatteryLevel level = garbage(0);
  BatteryMonitor::Status failed = sample(0, 0);
  failed.percentageKnown = failed.millivoltsKnown = false;
  ASSERT_EQ(level.update(failed, SECOND), 0);  // nothing known yet, and nothing stored
  ASSERT_EQ(level.update(sample(74, 4010), 2 * SECOND), 74);
  ASSERT_EQ(level.update(failed, 9 * HOUR), 74);
  // The failed read did not use up the gap: the good one still catches up.
  ASSERT_EQ(level.update(sample(61, 3885), 9 * HOUR + 2 * SECOND), 74);
  ASSERT_EQ(level.update(failed, 9 * HOUR + 4 * SECOND), 74);
  ASSERT_EQ(level.update(sample(61, 3885), 9 * HOUR + 6 * SECOND), 61);
  PASS();
}

void testChargerGlitchHoldsButSilenceDoesNotFreeze() {
  PiccoBatteryLevel level = garbage(0);
  level.update(sample(74, 4010), SECOND);
  uint64_t now = 9 * HOUR;
  // One missed read after a long sleep, then the charger answers.
  ASSERT_EQ(level.update(chargerSilent(61, 3885), now), 74);
  now += 2 * SECOND;
  level.update(sample(61, 3885), now);
  now += 2 * SECOND;
  ASSERT_EQ(level.update(sample(61, 3885), now), 61);

  // A charger that never answers again, over a discharge read every 10 minutes.
  int shown = 61;
  for (int percent = 60; percent >= 20; --percent) {
    now += 10 * MINUTE;
    shown = level.update(chargerSilent(static_cast<uint16_t>(percent), 3800), now);
  }
  ASSERT_TRUE(shown >= 20 && shown <= 28);
  PASS();
}

void testClockRestartTakesTheReading() {
  PiccoBatteryLevel level = garbage(0);
  level.update(sample(74, 4010), 5 * HOUR);
  level.update(sample(61, 3885), SECOND);
  ASSERT_EQ(level.update(sample(61, 3885), 3 * SECOND), 61);
  PASS();
}
}  // namespace

int main() {
  testColdBootIgnoresGarbage();
  testShortSleepAndRestartKeepTheLevel();
  testLongSleepCatchesUp();
  testOneOddReadingAtWakeDoesNotShow();
  testSmallDriftAcrossANightDoesNotJump();
  testLoadNoiseDoesNotShow();
  testChargingOnlyClimbs();
  testCableDoesNotJump();
  testLowBatteryShowsAtOnce();
  testFailedVoltageReadKeepsTheLevel();
  testChargerGlitchHoldsButSilenceDoesNotFreeze();
  testClockRestartTakesTheReading();
  printf("PiccoBatteryLevel: %d passed, %d failed\n", testsPassed, testsFailed);
  return testsFailed ? 1 : 0;
}
