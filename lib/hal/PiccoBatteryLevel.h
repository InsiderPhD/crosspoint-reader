#pragma once

#include <BatteryEstimate.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <type_traits>

// The battery level the Picco shows. It has no fuel gauge, only a voltage that
// moves with load, charge current and rest. The SDK's BatteryEstimate smooths
// that; this adds the time between samples, history kept through deep sleep and
// restarts, and a displayed number that does not wander with what noise is left.
//
// Lives in RTC_NOINIT memory, so it must stay free of constructors and member
// initialisers: one would run at every boot and wipe the history. After a cold
// boot it holds garbage, which update() recognises by `magic`.
struct PiccoBatteryLevel {
  static constexpr uint32_t MAGIC = 0x50424C31;  // 'PBL1'; change with the layout
  // Points a reading must be off by to count as news rather than noise. One
  // anchor of the voltage curve: 35-60 mV over most of it.
  static constexpr int NEWS_PERCENT = 5;
  // Most time one sample may stand for, short of news after a long gap: it moves
  // the estimate a quarter of the way, so one reading at wake cannot set it.
  static constexpr uint32_t MAX_STEP_MS = 60000;
  // Charger reads that must fail in a row before a stale level is given up.
  static constexpr uint8_t CHARGER_MISS_LIMIT = 5;

  uint32_t magic;
  BatteryEstimate::State state;
  uint64_t sampledUs;  // RTC time of the last sample the filter could use
  uint8_t chargerMisses;
  uint8_t shown;
  bool newsPending;  // a long gap ended in a very different reading; wait for a second

  // Folds in one sample and returns the level to show (0 until the first good
  // sample). `nowUs` must keep counting through sleep: esp_rtc_get_time_us().
  uint16_t update(const BatteryMonitor::Status& sample, const uint64_t nowUs) {
    BatteryEstimate estimate;
    const bool cold = magic != MAGIC || shown > 100 || !estimate.restore(state);
    const bool voltageRead = sample.percentageKnown && sample.millivoltsKnown;
    const bool chargerRead = sample.externalPowerKnown && sample.chargingKnown;
    const bool usable = voltageRead && chargerRead;

    uint32_t elapsedMs = 0;
    bool restarted = cold;
    bool countGap = usable;
    if (cold || chargerRead) chargerMisses = 0;
    if (cold) {
      newsPending = false;
    } else {
      // A clock behind the record has restarted, so the gap is unknown: call it long.
      const uint64_t gapMs = nowUs >= sampledUs ? (nowUs - sampledUs) / 1000 : BatteryEstimate::REBASE_MS;
      const bool longGap = gapMs >= BatteryEstimate::REBASE_MS;
      if (longGap && voltageRead && !chargerRead && ++chargerMisses >= CHARGER_MISS_LIMIT) {
        // The filter holds its level while the charger is unreadable, right for a
        // glitch. A charger that stays silent would freeze it until nearly empty,
        // so go by the voltage alone instead, once per REBASE_MS.
        estimate = BatteryEstimate{};
        restarted = true;
        chargerMisses = 0;
      } else if (longGap && usable && std::abs(sample.percentage - estimate.percentage()) >= NEWS_PERCENT) {
        // Charged or drained while asleep, or one reading caught the dip of waking
        // up: believe it when the next one agrees. Until then no time passes, which
        // still lets a nearly empty battery through (the filter never delays that).
        if (newsPending) elapsedMs = BatteryEstimate::REBASE_MS;
        countGap = newsPending;
        newsPending = !newsPending;
      } else {
        elapsedMs = static_cast<uint32_t>(std::min<uint64_t>(gapMs, MAX_STEP_MS));
        if (usable) newsPending = false;
      }
    }

    const uint16_t percent = estimate.update(sample, elapsedMs);
    if (!estimate.known()) return percent;
    // An unusable sample leaves the clock alone, so the next good one sees the whole gap.
    if (restarted || countGap) sampledUs = nowUs;
    state = estimate.state();
    magic = MAGIC;
    shown = cold ? static_cast<uint8_t>(percent) : nextShown(percent);
    return shown;
  }

 private:
  // Down on battery, up on the cable, a point per sample; the other way only on news.
  uint8_t nextShown(const uint16_t percent) const {
    const int change = percent - shown;
    if (state.power == BatteryEstimate::Power::Full || std::abs(change) >= NEWS_PERCENT) {
      return static_cast<uint8_t>(percent);
    }
    const bool onCable =
        state.power == BatteryEstimate::Power::Charging || state.power == BatteryEstimate::Power::External;
    if (onCable && change > 0) return shown + 1;
    if (!onCable && change < 0) return shown - 1;
    return shown;
  }
};

static_assert(std::is_trivially_default_constructible_v<PiccoBatteryLevel>,
              "a constructor would wipe the RTC_NOINIT history at every boot");
