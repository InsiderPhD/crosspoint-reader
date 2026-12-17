#include "HalPowerManager.h"

#include <BoardConfig.h>
#include <Logging.h>
#include <PowerManager.h>
#include <WiFi.h>
#include <driver/gpio.h>
#if CONFIG_IDF_TARGET_ESP32S3
#include <driver/rtc_io.h>
#endif
#include <esp_bt.h>
#if FREEINK_DEVICE_PICCO
#include <esp_rtc_time.h>
#endif
#include <esp_sleep.h>
#include <esp_system.h>  // esp_restart()
#include <soc/gpio_num.h>

#include <cassert>

#include "HalFrontlight.h"
#include "HalGPIO.h"
#include "HalStorage.h"
#if FREEINK_DEVICE_PICCO
#include "PiccoBatteryLevel.h"
#endif

// GPIO13 (SPIWP) drives a battery-protection MOSFET on the X4 hardware.
// HIGH (default) = battery connected; LOW = battery disconnected.
// Pulling it LOW before deep sleep cuts quiescent draw from ~3-4mA to near zero.
static constexpr gpio_num_t GPIO_SPIWP = GPIO_NUM_13;

// Records a rejected deep-sleep entry across the esp_restart() that follows it,
// so the next boot can report it via takeAbortedSleepInfo(). RTC_NOINIT_ATTR
// survives esp_restart() (a warm reset, same RTC-memory domain) but holds
// garbage on a cold boot, hence the magic guard — same pattern as main.cpp's
// silentRebootMagic.
static constexpr uint32_t ABORTED_SLEEP_MAGIC = 0x41424f52;  // 'ABOR'

struct AbortedSleepRecord {
  bool aborted;
  int wakeupCause;
  int wakePinLevel;
};

static RTC_NOINIT_ATTR uint32_t abortedSleepMagic;
static RTC_NOINIT_ATTR AbortedSleepRecord abortedSleepRecord;

#if FREEINK_DEVICE_PICCO
// NOINIT, not RTC_DATA_ATTR: the level must also survive silent restarts, which
// reload RTC_DATA_ATTR from flash.
static RTC_NOINIT_ATTR PiccoBatteryLevel piccoBatteryLevel;
static portMUX_TYPE piccoBatteryLevelMux = portMUX_INITIALIZER_UNLOCKED;
#endif

HalPowerManager powerManager;  // Singleton instance

namespace {
// Upper bound on finishing an in-flight gauge capacity load before deep sleep.
// A full load is ~8 s from its first key; this only has to cover the remainder.
// If it is not enough the gauge is left open and the next boot closes it.
constexpr unsigned long GAUGE_CAPACITY_SLEEP_DRAIN_MS = 10000;

#if defined(FREEINK_BATTERY_HAS_DESIGN_CAPACITY)
const char* gaugeCapacityResultName(const BatteryMonitor::DesignCapacityResult result) {
  switch (result) {
    case BatteryMonitor::DesignCapacityResult::Pending:
      return "still pending";
    case BatteryMonitor::DesignCapacityResult::NotApplicable:
      return "not applicable to this board";
    case BatteryMonitor::DesignCapacityResult::GaugeUnreachable:
      return "skipped, gauge did not answer";
    case BatteryMonitor::DesignCapacityResult::NotNeeded:
      return "already set, nothing written";
    case BatteryMonitor::DesignCapacityResult::Loaded:
      return "loaded";
    case BatteryMonitor::DesignCapacityResult::Resealed:
      return "interrupted load closed and sealed";
    case BatteryMonitor::DesignCapacityResult::Incomplete:
      return "FAILED, retrying next boot";
  }
  return "unknown";
}
#endif
}  // namespace

bool HalPowerManager::stepBatteryGaugeCapacityLoad() const {
  if (gaugeCapacityLoadDone) {
    return false;
  }
  if (!gpio.deviceIsX3()) {
    gaugeCapacityLoadDone = true;
    return false;
  }
#if defined(FREEINK_BATTERY_HAS_DESIGN_CAPACITY)
  // The SDK owns the whole sequence (BatteryMonitor.cpp, bq27220LoadStep): it
  // reads DesignCapacity() first and returns without a single write unless the
  // gauge needs the load, and it brings the I2C bus up itself.
  if (BatteryMonitor::loadDesignCapacity()) {
    if (!gaugeCapacityLoadStarted) {
      gaugeCapacityLoadStarted = true;
      gaugeCapacityLoadStartMs = millis();
      const auto report = BatteryMonitor::designCapacityReport();
      LOG_INF("PWR", "X3 gauge: design capacity reads %u mAh (FCC %u), loading %u mAh",
              static_cast<unsigned>(report.designCapacityBeforeMah),
              static_cast<unsigned>(report.fullChargeCapacityBeforeMah), static_cast<unsigned>(report.targetMah));
    }
    return true;
  }

  gaugeCapacityLoadDone = true;
  const auto report = BatteryMonitor::designCapacityReport();
  const unsigned long tookMs = gaugeCapacityLoadStarted ? millis() - gaugeCapacityLoadStartMs : 0;
  const bool failed = report.result == BatteryMonitor::DesignCapacityResult::GaugeUnreachable ||
                      report.result == BatteryMonitor::DesignCapacityResult::Incomplete;
  if (failed) {
    LOG_ERR("PWR", "X3 gauge: design capacity %s (target %u mAh, read %u mAh, %lu ms)",
            gaugeCapacityResultName(report.result), static_cast<unsigned>(report.targetMah),
            static_cast<unsigned>(report.designCapacityBeforeMah), tookMs);
  } else {
    LOG_INF("PWR", "X3 gauge: design capacity %s (target %u mAh, read %u mAh, %lu ms)",
            gaugeCapacityResultName(report.result), static_cast<unsigned>(report.targetMah),
            static_cast<unsigned>(report.designCapacityBeforeMah), tookMs);
  }
  if (gaugeCapacityLoadStarted) {
    // The gauge reinitialised: drop the cached percentage's freshness so the
    // next battery read samples the corrected state of charge.
    _batteryLastPollMs = 0;
  }
  return false;
#else
  // Built against an SDK revision without BatteryMonitor::loadDesignCapacity().
  gaugeCapacityLoadDone = true;
  LOG_INF("PWR", "X3 gauge: this SDK cannot load the design capacity, gauge left as is");
  return false;
#endif
}

void HalPowerManager::begin() {
  if (gpio.deviceIsX3()) {
    // X3 uses an I2C fuel gauge for battery monitoring.
    // I2C init must come AFTER gpio.begin() so early hardware detection/probes are finished.
    Wire.begin(X3_I2C_SDA, X3_I2C_SCL, X3_I2C_FREQ);
    Wire.setTimeOut(4);
    _batteryUseI2C = true;
#if FREEINK_MCU_C3
  } else {
    // X4: GPIO0 is the battery ADC input.
    // NOT on the S3 boards (X4 Pro, X4C), where GPIO0 is the Left side key AND the boot strap.
    // InputManager has already configured it as INPUT_PULLUP; re-declaring it as a
    // plain INPUT here would drop the pull-up and leave the button floating — and
    // that button is the strap used to reach the ROM bootloader for recovery.
    pinMode(BAT_GPIO0, INPUT);
#endif
  }
  // Mutex first: setPowerSaving() uses `normalFreq > 0` as its "begin() has run"
  // gate and takes modeMutex unconditionally after that check.
  modeMutex = xSemaphoreCreateMutex();
  assert(modeMutex != nullptr);
  normalFreq = getCpuFrequencyMhz();
  // Board charger setup (Picco SGM41562: stock charge voltage and limits, from
  // upstream CrossPoint); a no-op on boards without a configurable charger.
  if (BatteryMonitor::configureCharger()) LOG_INF("PWR", "Charger configured");
}

void HalPowerManager::setPowerSaving(bool enabled) {
  if (normalFreq <= 0) {
    return;  // invalid state
  }

  auto wifiMode = WiFi.getMode();
  if (wifiMode != WIFI_MODE_NULL) {
    // Wifi is active, force disabling power saving
    enabled = false;
  }

  // The BLE controller's timing budget assumes >=80MHz (Espressif's DFS floor
  // with BT enabled). At LOW_POWER_FREQ the controller drops advertisement
  // reports and misses connection events — and scan start/stop at 10MHz has
  // hard-frozen the device with no panic output (observed 2026-07-30, right
  // after the inactivity disconnect dropped back to low-power mid-scan-cycle).
  const int lowFreq =
      esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE ? LOW_POWER_FREQ : BLE_LOW_POWER_FREQ;

  // Serialised, including the setCpuFrequencyMhz() call itself. This used to run
  // lock-free ("a slightly stale lock state doesn't matter"), which held on
  // the single-core C3. It does not hold on the dual-core X4 Pro: a page turn
  // coming out of idle has the loop task on core 0 (main.cpp, on user input) and
  // the render task on core 1 (ActivityManager's HalPowerManager::Lock) both call
  // this within the same millisecond, both read isLowPower == true, and both enter
  // setCpuFrequencyMhz(). That reconfigures the PLL and walks Arduino's
  // APB-change callback list, neither of which is cross-core safe.
  xSemaphoreTake(modeMutex, portMAX_DELAY);
  const bool locked = lockCount > 0;

  if (!locked && enabled && (!isLowPower || appliedLowFreq != lowFreq)) {
    LOG_DBG("PWR", "Going to low-power mode (%d MHz)", lowFreq);
    if (setCpuFrequencyMhz(lowFreq)) {
      isLowPower = true;
      appliedLowFreq = lowFreq;
    } else {
      LOG_DBG("PWR", "Failed to set CPU frequency = %d MHz", lowFreq);
    }

  } else if ((!enabled || locked) && isLowPower) {
    LOG_DBG("PWR", "Restoring normal CPU frequency");
    if (setCpuFrequencyMhz(normalFreq)) {
      isLowPower = false;
    } else {
      LOG_DBG("PWR", "Failed to set CPU frequency = %d MHz", normalFreq);
    }
  }
  // Otherwise, no change needed
  xSemaphoreGive(modeMutex);
}

void HalPowerManager::startDeepSleep(HalGPIO& gpio) const {
  // A gauge capacity load that has started must not be abandoned half way: the
  // BQ27220 would sit unsealed in CONFIG UPDATE, not gauging, for the whole
  // sleep. Step it to its sealed end first. Bounded twice over: the SDK caps
  // each wait, and this loop gives up after GAUGE_CAPACITY_SLEEP_DRAIN_MS. Only
  // ever runs when sleep is requested within seconds of a boot that needed the
  // load; otherwise it costs nothing.
  if (gaugeCapacityLoadStarted && !gaugeCapacityLoadDone) {
    const unsigned long drainStartMs = millis();
    while (stepBatteryGaugeCapacityLoad() && millis() - drainStartMs < GAUGE_CAPACITY_SLEEP_DRAIN_MS) {
      delay(20);
    }
    if (!gaugeCapacityLoadDone) {
      LOG_ERR("PWR", "X3 gauge: capacity load still open at sleep, next boot closes it");
    }
  }

  // Ensure that the power button has been released to avoid immediately turning back on if you're holding it
  while (gpio.isPressed(HalGPIO::BTN_POWER)) {
    delay(50);
    gpio.update();
  }

#if FREEINK_MCU_S3
  // No battery-disconnect latch on the S3 boards (GPIO13 is the display CS line —
  // see the X3/X4 branch below), so every gated peripheral must be cut
  // individually or it stays powered all through deep sleep: the GT911 touch
  // rail (GPIO2, active-LOW) and the SD card enable (GPIO5, active-LOW) alone
  // are milliamps of standby drain. powerDownRailsForSleep() drives each
  // assigned rail enable to its OFF level and latches it with gpio_hold_en();
  // the boot/init paths (holdPowerRails, InputManager, SdmmcBlockDevice,
  // EpdBus) all gpio_hold_dis before re-driving those pins after the wake
  // reset. Cutting the touch rail forfeits touch-to-wake — fine here, wake is
  // the power button via ext1 below.
  //
  // The SD card goes first. Cutting its enable alone does not unpower it: the
  // SDMMC host leaves CLK/CMD/D0 idling high on their internal pull-ups, which
  // back-feed the card's VDD through its bus pins for the whole sleep (upstream
  // measured 3.3 V on VDD with the enable driven off). shutdown() unmounts, stops
  // the host and floats those pads; the isolation below keeps them floating.
  Storage.shutdown();
  freeink::PowerManager::powerDownRailsForSleep();

  // The frontlight driver sits behind the master rail held up below, so its PWM
  // pads must be latched off too or they float high-Z for the whole sleep. Done
  // here rather than in enterDeepSleep() so every sleep entry is covered,
  // including the AfterUSBPower re-sleep in setup(), which runs after the saved
  // brightness has already been applied.
  halFrontlight.parkForDeepSleep();

  // The master peripheral rail (power.latch0, GPIO1) stays ON but must be
  // latched: an unheld output goes high-Z in deep sleep and would leave the
  // rail switch floating half-on. Keeping it up costs only µA — behind it sit
  // the BM8563 RTC, which keeps the wall clock through sleep, and the panel,
  // already commanded into DSLP (display.deepSleep()) with its RESET held HIGH
  // by powerDownRailsForSleep() so it cannot drift back out.
  const int8_t latch0 = BoardConfig::ACTIVE.power.latch0;
  if (latch0 >= 0) {
    const auto latchGpio = static_cast<gpio_num_t>(latch0);
    gpio_hold_dis(latchGpio);
    gpio_set_direction(latchGpio, GPIO_MODE_OUTPUT);
    gpio_set_level(latchGpio, 1);
    gpio_hold_en(latchGpio);
  }

  // Isolate floating GPIOs and make the rail holds persist through deep sleep.
  esp_sleep_config_gpio_isolate();
  gpio_deep_sleep_hold_en();
#else
  // Drive GPIO13 (SPIWP) LOW to disconnect the battery via the hardware protection circuit.
  // On battery power this triggers a full MCU shutdown; the power button is a hardware wake trigger.
  // On USB power, the software GPIO wakeup below still applies.
  gpio_set_direction(GPIO_SPIWP, GPIO_MODE_OUTPUT);
  gpio_set_level(GPIO_SPIWP, 0);

  // Isolate GPIOs and latch GPIO13 LOW through the deep sleep cycle so the battery stays disconnected.
  esp_sleep_config_gpio_isolate();
  gpio_deep_sleep_hold_en();
  gpio_hold_en(GPIO_SPIWP);
#endif
  // The EEGO A4's power key is active-HIGH with a weak external pull-down
  // (BoardConfig EEGO_A4 input profile): an internal pull-up leaves it mid-rail
  // and phantom-pressed, and an ANY_LOW wake would fire the moment sleep starts.
  const bool powerActiveHigh = BoardConfig::ACTIVE.input.powerActiveHigh;
  pinMode(InputManager::POWER_BUTTON_PIN, powerActiveHigh ? INPUT_PULLDOWN : INPUT_PULLUP);

  // Arm the wakeup trigger *after* the button is released (effective on USB power).
  // The RISC-V parts (C3) expose a dedicated GPIO deep-sleep wakeup; the Xtensa S3
  // has no such API and must go through the RTC's ext1 path instead. The X4 Pro's
  // power button (GPIO3) is RTC-capable, which ext1 requires.
#if CONFIG_IDF_TARGET_ESP32S3
  // The pinMode() pull-up above does NOT survive into deep sleep here. ext1 routes
  // the pad to the RTC mux, and the S3's RTC pad pull is a separate register from
  // the digital one (SOC_GPIO_SUPPORT_RTC_INDEPENDENT), so without this the wake
  // pin floats all night. A floating ANY_LOW pin wakes the device at random, and
  // since a power-button wake now boots straight through (see setup()), each one
  // is a full boot with the frontlight restored, awake until the sleep timeout,
  // then back to the sleep screen — invisible by morning. RTC_PERIPH is powered
  // down in sleep, so IDF latches this pull with the pad hold on sleep entry.
  const auto wakePin = static_cast<gpio_num_t>(InputManager::POWER_BUTTON_PIN);
  if (powerActiveHigh) {
    rtc_gpio_pullup_dis(wakePin);
    rtc_gpio_pulldown_en(wakePin);
  } else {
    rtc_gpio_pulldown_dis(wakePin);
    rtc_gpio_pullup_en(wakePin);
  }
  esp_sleep_enable_ext1_wakeup(1ULL << InputManager::POWER_BUTTON_PIN,
                               powerActiveHigh ? ESP_EXT1_WAKEUP_ANY_HIGH : ESP_EXT1_WAKEUP_ANY_LOW);
#else
  esp_deep_sleep_enable_gpio_wakeup(1ULL << InputManager::POWER_BUTTON_PIN, ESP_GPIO_WAKEUP_GPIO_LOW);
#endif
  // Enter Deep Sleep.
  //
  // Called through a volatile function pointer, NOT directly: IDF declares
  // esp_deep_sleep_start() __attribute__((noreturn)) (esp_sleep.h), so a direct
  // call lets the compiler prove the recovery below is unreachable and delete
  // it — the guard would compile away to nothing and we would never know. The
  // indirect call hides the attribute from the optimiser. (freeink-sdk d37a158
  // calls it directly and so may lose its copy of this guard to the same
  // optimisation.)
  static void (*volatile deepSleepStart)() = &esp_deep_sleep_start;
  deepSleepStart();

  // esp_deep_sleep_start() does not return in normal operation. Reaching this
  // line means the SoC rejected sleep entry — the commonest cause being a wake
  // source that is already asserted (the ext1 pin sitting LOW). Falling out of
  // here used to return into loop(), which leaves the device running at full
  // clock behind a sleep screen, deaf to everything but a fresh power press,
  // and — because lastActivityTime is never reset — re-attempting the whole
  // sleep sequence every iteration. From the outside that is indistinguishable
  // from a battery-drain bug, which is exactly what made previous drain hunts
  // unfalsifiable. Record the abort in RTC memory (RTC_NOINIT_ATTR survives the
  // warm reset below) and restart properly, so the next boot can say so.
  // Ported from freeink-sdk d37a158.
  abortedSleepRecord.aborted = true;
  abortedSleepRecord.wakeupCause = static_cast<int>(esp_sleep_get_wakeup_cause());
  abortedSleepRecord.wakePinLevel = digitalRead(InputManager::POWER_BUTTON_PIN);
  abortedSleepMagic = ABORTED_SLEEP_MAGIC;
  esp_restart();  // [[noreturn]], which satisfies this function's own contract
}

HalPowerManager::AbortedSleepInfo HalPowerManager::takeAbortedSleepInfo() {
  AbortedSleepInfo info;
  if (abortedSleepMagic == ABORTED_SLEEP_MAGIC && abortedSleepRecord.aborted) {
    info.aborted = true;
    info.wakeupCause = abortedSleepRecord.wakeupCause;
    info.wakePinLevel = abortedSleepRecord.wakePinLevel;
  }
  // Clear so a stale record isn't reported again on a later boot, and stamp the
  // magic so an uninitialised cold-boot read reports false rather than trusting
  // a garbage `aborted` bit.
  abortedSleepRecord.aborted = false;
  abortedSleepMagic = ABORTED_SLEEP_MAGIC;
  return info;
}

#if FREEINK_DEVICE_PICCO
// 30 s poll: the SGM41562 status is I2C-only, so USB unplug and charge progress
// are only seen when the timer fires.
static constexpr uint64_t USB_HOLD_POLL_US = 30ULL * 1000 * 1000;

bool HalPowerManager::holdWhileUsbPowered(HalGPIO& gpio, void (*onStatus)(bool charging, uint16_t percent)) const {
  if (!gpio.isUsbConnected()) return false;
  LOG_DBG("PWR", "USB power present, holding in light sleep");
  const auto powerPin = static_cast<gpio_num_t>(BoardConfig::ACTIVE.input.power);
  // The press that requested sleep may still be down; it must not end the hold.
  while (digitalRead(powerPin) == LOW) delay(10);  // Picco power button is active-low
  static const BatteryMonitor battery;
  int lastCharging = -1;
  int lastPercent = -1;
  while (gpio.isUsbConnected()) {
    const bool charging = battery.isCharging();
    const uint16_t percent = getBatteryPercentage();
    if (static_cast<int>(charging) != lastCharging || percent != lastPercent) {
      lastCharging = charging;
      lastPercent = percent;
      onStatus(charging, percent);
    }
    esp_sleep_enable_timer_wakeup(USB_HOLD_POLL_US);
    gpio_wakeup_enable(powerPin, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    esp_light_sleep_start();
    gpio_wakeup_disable(powerPin);
    // gpio_wakeup_disable() keeps the LOW_LEVEL type, and a later pinMode() would
    // enable it as an interrupt that storms while the button is held.
    gpio_set_intr_type(powerPin, GPIO_INTR_DISABLE);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    if (digitalRead(powerPin) == LOW) return true;
  }
  return false;
}
#endif

uint16_t HalPowerManager::getBatteryPercentage() const {
  if (_batteryUseI2C) {
    const unsigned long now = millis();
    if (_batteryLastPollMs != 0 && (now - _batteryLastPollMs) < BATTERY_POLL_MS) {
      return _batteryCachedPercent;
    }

    // Read SOC directly from I2C fuel gauge (16-bit LE register).
    // On I2C error, keep last known value to avoid UI jitter/slowdowns.
    Wire.beginTransmission(I2C_ADDR_BQ27220);
    Wire.write(BQ27220_SOC_REG);
    if (Wire.endTransmission(false) != 0) {
      _batteryLastPollMs = now;
      return _batteryCachedPercent;
    }
    Wire.requestFrom(I2C_ADDR_BQ27220, (uint8_t)2);
    if (Wire.available() < 2) {
      _batteryLastPollMs = now;
      return _batteryCachedPercent;
    }
    const uint8_t lo = Wire.read();
    const uint8_t hi = Wire.read();
    const uint16_t soc = (hi << 8) | lo;
    _batteryCachedPercent = soc > 100 ? 100 : soc;
    _batteryLastPollMs = now;
    return _batteryCachedPercent;
  }
  // Default-construct: BatteryMonitor takes its ADC pin, divider and charge-status
  // pin from the active board profile. Do NOT pass BAT_GPIO0 here — that is the
  // C3's battery ADC, but GPIO0 on the X4 Pro is the Left nav button and the boot
  // strap, so an explicit pin would sample (and fight) the button. The X4 Pro reads
  // its charge from the CW2017 I2C gauge above and never reaches this path.
  static const BatteryMonitor battery;

  // Sample and smooth once per BATTERY_POLL_MS, not once per call. A status bar
  // calls this twice per draw (measure the label, then draw it) and several
  // screens call it more often, so smoothing per call made the EMA's speed depend
  // on how often the UI happened to redraw, and let the measured and drawn
  // percentages differ within one frame (CrossInk #904).
  const unsigned long now = millis();
  if (_batteryAdcPollStarted && (now - _batteryLastPollMs) < BATTERY_POLL_MS) {
    return _batteryCachedPercent / 10;
  }
  _batteryLastPollMs = now;
#if FREEINK_DEVICE_PICCO
  const BatteryMonitor::Status sample = battery.readStatus();
  // Sampled outside the lock (it is ADC and I2C work); the filter's fields must
  // change together, and both the loop and render tasks come through here. The
  // clock is read inside it so two callers cannot apply their times out of order.
  portENTER_CRITICAL(&piccoBatteryLevelMux);
  const uint16_t level = piccoBatteryLevel.update(sample, esp_rtc_get_time_us());
  portEXIT_CRITICAL(&piccoBatteryLevelMux);
  if (!_batteryAdcPollStarted || _batteryCachedPercent != 10 * level) {
    LOG_INF("PWR", "Battery %u%% (reading %u%%, %u mV, charger %d)", level, sample.percentage, sample.millivolts,
            sample.chargerStatus);
  }
  _batteryCachedPercent = 10 * level;
  _batteryAdcPollStarted = true;
#else
  const uint16_t percent = battery.readPercentage();
  if (!_batteryAdcPollStarted) {
    // Seed from the first sample. A flag rather than `cached == 0`, which
    // re-seeded on every call while the battery genuinely read 0%.
    _batteryCachedPercent = 10 * percent;
    _batteryAdcPollStarted = true;
  } else {
    _batteryCachedPercent = (_batteryCachedPercent * 9 + percent * 10) / 10;
  }
#endif
  return _batteryCachedPercent / 10;
}

HalPowerManager::Lock::Lock() {
  xSemaphoreTake(powerManager.modeMutex, portMAX_DELAY);
  ++powerManager.lockCount;
  xSemaphoreGive(powerManager.modeMutex);
  // Immediately restore normal CPU frequency if currently in low-power mode.
  // Harmless when another lock already holds full speed (no-op branch).
  powerManager.setPowerSaving(false);
}

HalPowerManager::Lock::~Lock() {
  xSemaphoreTake(powerManager.modeMutex, portMAX_DELAY);
  // Lock is non-copyable and non-movable, so every destructor pairs with exactly
  // one constructor and the count cannot underflow. Guard anyway: an unsigned
  // wrap would pin the CPU at full speed for the rest of the boot.
  bool underflow = false;
  if (powerManager.lockCount > 0) {
    --powerManager.lockCount;
  } else {
    underflow = true;
  }
  xSemaphoreGive(powerManager.modeMutex);
  if (underflow) {
    LOG_ERR("PWR", "Lock released with no lock held, ignored");
  }
}
