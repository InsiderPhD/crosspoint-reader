#include <BatteryMonitor.h>  // X3 USB/charging inference: gauge Current() via the SDK
#include <BoardConfig.h>     // hasHomeKey(): board-profile capability, not a runtime probe
#include <HalGPIO.h>
#include <Logging.h>
#include <Preferences.h>
#include <SPI.h>
#include <Wire.h>
#include <esp_sleep.h>

#if FREEINK_MCU_S3
// USB host detection via the USB Serial JTAG start-of-frame counter (no VBUS pin).
#include <soc/soc.h>
#include <soc/usb_serial_jtag_reg.h>
#endif

// Global HalGPIO instance
HalGPIO gpio;

namespace {
constexpr unsigned long VIRTUAL_BUTTON_REPRESS_DEBOUNCE_MS = 250;
// USB presence is sampled at most this often from update(). A probe costs a
// 1.5 ms busy-wait on the S3 boards and up to two BQ27220 I2C reads (through the
// SDK's BatteryMonitor) on the X3; paying that on every 10 ms loop tick bought
// nothing, since the only consumers are the battery icon and its plug/unplug
// repaint.
constexpr unsigned long USB_POLL_INTERVAL_MS = 1000;

#if FREEINK_MCU_S3
// The S3 boards' only USB probe is the start-of-frame counter, which a data host
// drives but a wall charger or power bank never does, so on its own the battery
// icon showed no bolt on anything but a computer. The charger's STAT line (GPIO21
// on X4 Pro / X4C, active-high per the board profile) does see a wall supply.
// It drops when the battery is full, so it is OR-ed with the SOF probe, never a
// replacement for it. BatteryMonitor's default constructor takes the pin and its
// polarity from the board profile; a CW2017 gauge reports charging as unknown,
// so isCharging() falls straight through to a digitalRead (no I2C).
bool chargerReportsCharging() {
  static const BatteryMonitor battery;
  return battery.isCharging();
}
#endif
}  // namespace

// The X3 fingerprint probe and its BQ27220 helpers are ESP32-C3 ONLY. They drive
// I2C on SDA=20/SCL=0, which is the Xteink C3 pinout; on the ESP32-S3 (X4 Pro)
// GPIO19/20 are the native USB D-/D+ lines carrying the CDC console and GPIO0 is
// a boot strap, so probing there takes USB down with it.
#if FREEINK_DEVICE_X3 || FREEINK_DEVICE_X4

namespace X3GPIO {

struct X3ProbeResult {
  bool bq27220 = false;
  bool ds3231 = false;
  bool qmi8658 = false;

  uint8_t score() const {
    return static_cast<uint8_t>(bq27220) + static_cast<uint8_t>(ds3231) + static_cast<uint8_t>(qmi8658);
  }
};

bool readI2CReg8(uint8_t addr, uint8_t reg, uint8_t* outValue) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) {
    return false;
  }
  if (Wire.requestFrom(addr, static_cast<uint8_t>(1), static_cast<uint8_t>(true)) < 1) {
    return false;
  }
  *outValue = Wire.read();
  return true;
}

bool readI2CReg16LE(uint8_t addr, uint8_t reg, uint16_t* outValue) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) {
    return false;
  }
  if (Wire.requestFrom(addr, static_cast<uint8_t>(2), static_cast<uint8_t>(true)) < 2) {
    while (Wire.available()) {
      Wire.read();
    }
    return false;
  }
  const uint8_t lo = Wire.read();
  const uint8_t hi = Wire.read();
  *outValue = (static_cast<uint16_t>(hi) << 8) | lo;
  return true;
}

bool probeBQ27220Signature() {
  uint16_t soc = 0;
  uint16_t voltageMv = 0;
  if (!readI2CReg16LE(I2C_ADDR_BQ27220, BQ27220_SOC_REG, &soc)) {
    return false;
  }
  if (soc > 100) {
    return false;
  }
  if (!readI2CReg16LE(I2C_ADDR_BQ27220, BQ27220_VOLT_REG, &voltageMv)) {
    return false;
  }
  return voltageMv >= 2500 && voltageMv <= 5000;
}

bool probeDS3231Signature() {
  uint8_t sec = 0;
  if (!readI2CReg8(I2C_ADDR_DS3231, DS3231_SEC_REG, &sec)) {
    return false;
  }
  const uint8_t tensDigit = (sec >> 4) & 0x07;
  const uint8_t onesDigit = sec & 0x0F;

  return tensDigit <= 5 && onesDigit <= 9;
}

bool probeQMI8658Signature() {
  uint8_t whoami = 0;
  if (readI2CReg8(I2C_ADDR_QMI8658, QMI8658_WHO_AM_I_REG, &whoami) && whoami == QMI8658_WHO_AM_I_VALUE) {
    return true;
  }
  if (readI2CReg8(I2C_ADDR_QMI8658_ALT, QMI8658_WHO_AM_I_REG, &whoami) && whoami == QMI8658_WHO_AM_I_VALUE) {
    return true;
  }
  return false;
}

X3ProbeResult runX3ProbePass() {
  X3ProbeResult result;
  Wire.begin(X3_I2C_SDA, X3_I2C_SCL, X3_I2C_FREQ);
  Wire.setTimeOut(6);

  result.bq27220 = probeBQ27220Signature();
  result.ds3231 = probeDS3231Signature();
  result.qmi8658 = probeQMI8658Signature();

  Wire.end();
  pinMode(20, INPUT);
  pinMode(0, INPUT);
  return result;
}

}  // namespace X3GPIO

namespace {
constexpr char HW_NAMESPACE[] = "cphw";
constexpr char NVS_KEY_DEV_OVERRIDE[] = "dev_ovr";  // 0=auto, 1=x4, 2=x3
constexpr char NVS_KEY_DEV_CACHED[] = "dev_det";    // 0=unknown, 1=x4, 2=x3

enum class NvsDeviceValue : uint8_t { Unknown = 0, X4 = 1, X3 = 2 };

NvsDeviceValue readNvsDeviceValue(const char* key, NvsDeviceValue defaultValue) {
  Preferences prefs;
  if (!prefs.begin(HW_NAMESPACE, true)) {
    return defaultValue;
  }
  const uint8_t raw = prefs.getUChar(key, static_cast<uint8_t>(defaultValue));
  prefs.end();
  if (raw > static_cast<uint8_t>(NvsDeviceValue::X3)) {
    return defaultValue;
  }
  return static_cast<NvsDeviceValue>(raw);
}

void writeNvsDeviceValue(const char* key, NvsDeviceValue value) {
  Preferences prefs;
  if (!prefs.begin(HW_NAMESPACE, false)) {
    return;
  }
  prefs.putUChar(key, static_cast<uint8_t>(value));
  prefs.end();
}

HalGPIO::DeviceType nvsToDeviceType(NvsDeviceValue value) {
  return value == NvsDeviceValue::X3 ? HalGPIO::DeviceType::X3 : HalGPIO::DeviceType::X4;
}

HalGPIO::DeviceType detectDeviceTypeWithFingerprint() {
  // Explicit override for recovery/support:
  // 0 = auto, 1 = force X4, 2 = force X3
  const NvsDeviceValue overrideValue = readNvsDeviceValue(NVS_KEY_DEV_OVERRIDE, NvsDeviceValue::Unknown);
  if (overrideValue == NvsDeviceValue::X3 || overrideValue == NvsDeviceValue::X4) {
    LOG_INF("HW", "Device override active: %s", overrideValue == NvsDeviceValue::X3 ? "X3" : "X4");
    return nvsToDeviceType(overrideValue);
  }

  const NvsDeviceValue cachedValue = readNvsDeviceValue(NVS_KEY_DEV_CACHED, NvsDeviceValue::Unknown);
  if (cachedValue == NvsDeviceValue::X3 || cachedValue == NvsDeviceValue::X4) {
    LOG_INF("HW", "Using cached device type: %s", cachedValue == NvsDeviceValue::X3 ? "X3" : "X4");
    return nvsToDeviceType(cachedValue);
  }

  // No cache yet: run active X3 fingerprint probe and persist result.
  const X3GPIO::X3ProbeResult pass1 = X3GPIO::runX3ProbePass();
  delay(2);
  const X3GPIO::X3ProbeResult pass2 = X3GPIO::runX3ProbePass();

  const uint8_t score1 = pass1.score();
  const uint8_t score2 = pass2.score();
  LOG_INF("HW", "X3 probe scores: pass1=%u(bq=%d rtc=%d imu=%d) pass2=%u(bq=%d rtc=%d imu=%d)", score1, pass1.bq27220,
          pass1.ds3231, pass1.qmi8658, score2, pass2.bq27220, pass2.ds3231, pass2.qmi8658);
  const bool x3Confirmed = (score1 >= 2) && (score2 >= 2);
  const bool x4Confirmed = (score1 == 0) && (score2 == 0);

  if (x3Confirmed) {
    writeNvsDeviceValue(NVS_KEY_DEV_CACHED, NvsDeviceValue::X3);
    return HalGPIO::DeviceType::X3;
  }

  if (x4Confirmed) {
    writeNvsDeviceValue(NVS_KEY_DEV_CACHED, NvsDeviceValue::X4);
    return HalGPIO::DeviceType::X4;
  }

  // Conservative fallback for first boot with inconclusive probes.
  return HalGPIO::DeviceType::X4;
}

}  // namespace

#endif  // FREEINK_DEVICE_X3 || FREEINK_DEVICE_X4

void HalGPIO::begin(const bool deferTouch) {
  // inputMgr.begin() brings up the board's own peripherals, including (on the
  // X4 Pro) the GT911 touch controller and its I2C bus on SDA=39/SCL=38.
  inputMgr.begin(deferTouch);

#if FREEINK_DEVICE_X3 || FREEINK_DEVICE_X4
  // C3-only hardware bring-up. Every line below names a pin that means something
  // different on the S3, so none of it may run on the X4 Pro:
  //  - SPI.begin() claims the X3/X4 panel pins. The X4 Pro's panel is on other
  //    GPIOs and the SDK's EpdBus already opens the bus from the board profile
  //    (EpdBus.cpp:89), so this call is redundant there as well as wrong.
  //  - the fingerprint probe drives I2C on SDA=20/SCL=0 (see the block above),
  //    which on the S3 tears down USB CDC and clobbers the touch bus that
  //    inputMgr.begin() has just configured.
  //  - BAT_GPIO0 (0) and UART0_RXD (20) are the S3's strap and USB D+ pins.
  SPI.begin(EPD_SCLK, SPI_MISO, EPD_MOSI, EPD_CS);

  _deviceType = detectDeviceTypeWithFingerprint();

  if (deviceIsX4()) {
    pinMode(BAT_GPIO0, INPUT);
    pinMode(UART0_RXD, INPUT);
  }
#endif
}

void HalGPIO::update() {
  previousVirtualButtonState = virtualButtonState;
  // Expose sub-frame presses (set and already released since the last latch)
  // for one full frame so activities see the press edge; the release edge
  // follows on the next update once the pending bit is consumed.
  virtualButtonState = desiredVirtualButtonState | pendingVirtualPresses;
  pendingVirtualPresses = 0;

  inputMgr.update();
  serviceBootPowerLatch();

  // An edge is reported for exactly one update(), as before; ticks that skip the
  // sample report no edge.
  usbStateChanged = false;
  const unsigned long now = millis();
  if (usbStateSampled && now - lastUsbPollMs < USB_POLL_INTERVAL_MS) {
    return;
  }

  const bool connected = sampleUsbConnected();
  usbStateChanged = (connected != lastUsbConnected);
  lastUsbConnected = connected;
  lastUsbPollMs = now;
  usbStateSampled = true;
}

bool HalGPIO::wasUsbStateChanged() const { return usbStateChanged; }

bool HalGPIO::isUsbConnectedCached() const {
  if (usbStateSampled) {
    return lastUsbConnected;
  }
#if FREEINK_MCU_S3
  if (chargerReportsCharging()) {
    return true;
  }
#endif
  return isUsbConnected();
}

bool HalGPIO::sampleUsbConnected() {
#if FREEINK_MCU_S3
  // A wall charger has no host to clock SOF packets; the charger STAT pin is the
  // only thing that sees it. Cheap GPIO read, so it goes first.
  const bool charging = chargerReportsCharging();
  // A host clocks one start-of-frame per millisecond, so the 11-bit frame
  // counter has moved since the poll a second ago whenever a host is attached:
  // comparing against the previous poll's value answers without waiting.
  const uint32_t frame = REG_READ(USB_SERIAL_JTAG_FRAM_NUM_REG);
  const bool advanced = usbStateSampled && frame != lastUsbFrameNumber;
  lastUsbFrameNumber = frame;
  if (advanced || charging) {
    return true;
  }
  // Counter unchanged (or no previous poll to compare with): either no host, or
  // the gap between polls happened to be a whole number of 2048 ms counter
  // wraps. Settle it with the direct 1.5 ms probe rather than report a false
  // unplug. This is the only blocking path left and it runs at most once a
  // second, and only while the counter is not moving.
  const bool connected = isUsbConnected();
  lastUsbFrameNumber = REG_READ(USB_SERIAL_JTAG_FRAM_NUM_REG);
  return connected;
#else
  return isUsbConnected();
#endif
}

// --- Capacitive touch passthrough --------------------------------------------
// One-line forwarders. On X3/X4 the board profile has no touch controller, so
// the SDK compiles/short-circuits these to false and the whole layer is inert.

bool HalGPIO::hasTouch() const { return inputMgr.hasTouch(); }
void HalGPIO::beginTouch() { inputMgr.beginTouch(); }

bool HalGPIO::hasHomeKey() const { return BoardConfig::hasHomeKey(); }

bool HalGPIO::wasTouchTap(float& nx, float& ny) const { return inputMgr.wasTouchTap(nx, ny); }

bool HalGPIO::wasStationaryTouchTap() const { return inputMgr.wasStationaryTouchTap(); }

bool HalGPIO::wasTouchPressedAt(float& nx, float& ny) const { return inputMgr.wasTouchPressedAt(nx, ny); }

bool HalGPIO::wasSwipe(float& nxStart, float& nyStart, float& nxEnd, float& nyEnd) const {
  return inputMgr.wasSwipe(nxStart, nyStart, nxEnd, nyEnd);
}

bool HalGPIO::wasTouchLongPress(float& nx, float& ny) const { return inputMgr.wasTouchLongPress(nx, ny); }

bool HalGPIO::wasPinch(float& scale, float& nxCenter, float& nyCenter) const {
  unsigned long durationMs = 0;
  return inputMgr.wasMultiTouchPinch(scale, nxCenter, nyCenter, durationMs);
}

bool HalGPIO::wasHomeKeyTapped() const { return inputMgr.wasHomeKeyTapped(); }

bool HalGPIO::wasHomeKeyLongPressed() const { return inputMgr.wasHomeKeyLongPressed(); }

bool HalGPIO::isHomeKeyDown() const { return inputMgr.isHomeKeyDown(); }

bool HalGPIO::hasToggleSwitch() const { return inputMgr.hasToggleSwitch(); }

bool HalGPIO::isToggleSwitchOn() const { return inputMgr.isToggleSwitchOn(); }

bool HalGPIO::prepareForDeepSleep() { return inputMgr.prepareForDeepSleep(); }

bool HalGPIO::isTouchHeldAt(float& nx, float& ny) const { return inputMgr.isTouchHeldAt(nx, ny); }

bool HalGPIO::isTouchTapCandidate(float& nx, float& ny, unsigned long& heldMs) const {
  return inputMgr.isTouchTapCandidate(nx, ny, heldMs);
}

bool HalGPIO::wasTouchActivity() const { return inputMgr.wasTouchActivity(); }

void HalGPIO::suppressTouchContact() { inputMgr.suppressTouchContact(); }

bool HalGPIO::isPressed(uint8_t buttonIndex) const {
  if (suppressedButtons() & (1 << buttonIndex)) return false;
  return inputMgr.isPressed(buttonIndex) || (virtualButtonState & (1 << buttonIndex));
}

bool HalGPIO::isAnyPressed() const {
  for (uint8_t buttonIndex = 0; buttonIndex <= BTN_POWER; ++buttonIndex) {
    if (isPressed(buttonIndex)) return true;
  }
  return false;
}

bool HalGPIO::wasPressed(uint8_t buttonIndex) const {
  if (suppressedButtons() & (1 << buttonIndex)) return false;
  const uint8_t virtualPressed = virtualButtonState & ~previousVirtualButtonState;
  return inputMgr.wasPressed(buttonIndex) || (virtualPressed & (1 << buttonIndex));
}

bool HalGPIO::wasAnyPressed() const {
  if (suppressedButtons() != 0) {
    // Rare (the first loop passes after boot): per-button, so the latched POWER
    // press does not count.
    for (uint8_t buttonIndex = 0; buttonIndex <= BTN_POWER; ++buttonIndex) {
      if (wasPressed(buttonIndex)) return true;
    }
    return false;
  }
  const uint8_t virtualPressed = virtualButtonState & ~previousVirtualButtonState;
  return inputMgr.wasAnyPressed() || (virtualPressed > 0);
}

bool HalGPIO::wasReleased(uint8_t buttonIndex) const {
  if (suppressedButtons() & (1 << buttonIndex)) return false;
  const uint8_t virtualRelease = previousVirtualButtonState & ~virtualButtonState;
  return inputMgr.wasReleased(buttonIndex) || (virtualRelease & (1 << buttonIndex));
}

bool HalGPIO::wasAnyReleased() const {
  if (suppressedButtons() != 0) {
    for (uint8_t buttonIndex = 0; buttonIndex <= BTN_POWER; ++buttonIndex) {
      if (wasReleased(buttonIndex)) return true;
    }
    return false;
  }
  const uint8_t virtualRelease = previousVirtualButtonState & ~virtualButtonState;
  return inputMgr.wasAnyReleased() || (virtualRelease > 0);
}

bool HalGPIO::isHeldNow(uint8_t buttonIndex, uint8_t confirmSamples) {
  constexpr unsigned long SAMPLE_GAP_MS = 10;
  // Raw values from the deciding sample, logged below: a negative verdict on the ADC
  // ladder is either a button that is not held or a divider reading outside the band
  // the firmware expects, and only the raw value tells them apart. The boot-time
  // callers run before any UI exists to report a misdetected combo.
  int raw1 = -1;
  int raw2 = -1;
  int classified1 = -1;
  int classified2 = -1;
  bool held = true;

  for (uint8_t i = 0; i < confirmSamples; i++) {
    if (i > 0) delay(SAMPLE_GAP_MS);
    if (buttonIndex == BTN_POWER) {
      if (!inputMgr.isPowerButtonPhysicallyPressed()) {
        held = false;
        break;
      }
      continue;
    }
    InputManager::ButtonAdcSample group1{};
    InputManager::ButtonAdcSample group2{};
    inputMgr.readButtonAdc(group1, group2);
    if (group1.raw < 0 && group2.raw < 0) {
      // No ADC ladder on this board (Picco: plain GPIO keys): the debounced
      // level the caller has just primed with update() is the only answer.
      return isPressed(buttonIndex);
    }
    raw1 = group1.raw;
    raw2 = group2.raw;
    classified1 = group1.button;
    classified2 = group2.button;
    if (group1.button != buttonIndex && group2.button != buttonIndex) {
      held = false;
      break;
    }
  }

  if (buttonIndex != BTN_POWER) {
    LOG_DBG("GPIO", "isHeldNow(btn=%u) -> %d (adc1 raw=%d btn=%d, adc2 raw=%d btn=%d)", buttonIndex, held ? 1 : 0, raw1,
            classified1, raw2, classified2);
  }
  return held;
}

void HalGPIO::suppressPowerUntilReleased() {
  bootPowerSuppressed = true;
  bootPowerReleaseSeen = false;
  bootPowerReleasedAtMs = 0;
}

void HalGPIO::serviceBootPowerLatch() {
  if (!bootPowerSuppressed) return;
  // The raw pin rather than the debounced state, for the same reason the old
  // blocking wait read it: the 5 ms debounce is too short for release bounce.
  const unsigned long now = millis();
  if (inputMgr.isPowerButtonPhysicallyPressed()) {
    bootPowerReleaseSeen = false;
    return;
  }
  if (!bootPowerReleaseSeen) {
    bootPowerReleaseSeen = true;
    bootPowerReleasedAtMs = now;
    return;
  }
  if (now - bootPowerReleasedAtMs >= BOOT_POWER_RELEASE_STABLE_MS) {
    bootPowerSuppressed = false;
    LOG_DBG("GPIO", "Wake press released at %lu ms (boot was not blocked on it)", now);
  }
}

unsigned long HalGPIO::getHeldTime() const {
  // With no physical button pressed or edge visible this frame,
  // InputMgr::getHeldTime() reports the duration of the last COMPLETED press.
  // The per-button loop below already surfaces the physical timer whenever a
  // press is live or its release edge is latched, so seeding from it here
  // would only ever add that stale duration — which a virtual press (touch
  // tap, swipe, BLE remote) then inherits as its own held time.
  unsigned long heldTime = 0;

  for (uint8_t buttonIndex = 0; buttonIndex <= BTN_POWER; ++buttonIndex) {
    const unsigned long virtualHeldTime = getHeldTime(buttonIndex);
    if (virtualHeldTime > heldTime) {
      heldTime = virtualHeldTime;
    }
  }

  return heldTime;
}

unsigned long HalGPIO::getHeldTime(uint8_t buttonIndex) const {
  const uint8_t mask = (1 << buttonIndex);
  if (suppressedButtons() & mask) return 0;
  if (virtualButtonState & mask) {
    // A PULSE — a BLE remote click, a touch tap, a swipe — is set and released
    // between two update()s and update() then exposes it as "pressed" for one
    // frame so activities can see the edge. Its release is already recorded, so
    // the press is over: report the pulse's own duration (~0), never the time
    // since it arrived.
    //
    // Falling through to `millis() - virtualPressStart` here is what made a
    // single remote click fire LONG-press actions. The gap between the HID
    // notify (NimBLE task) and the frame where the loop task next looks is the
    // page render — 2.4-3.4s on an image page — so every click cleared the
    // reader's 700ms threshold and ran Skip Chapter Back / Sync instead of
    // turning the page. `desiredVirtualButtonState` is the honest "is it still
    // down" bit: setVirtualButtonState(false) clears it, while a genuinely held
    // button keeps it set and keeps the activity-driven timing below.
    if (!(desiredVirtualButtonState & mask)) {
      return virtualPressFinish[buttonIndex] >= virtualPressStart[buttonIndex]
                 ? virtualPressFinish[buttonIndex] - virtualPressStart[buttonIndex]
                 : 0;
    }
    // Still held. Prefer the notify-driven activity timestamp: BLE remotes
    // report "still held" via repeated HID frames, not a level signal.
    if (virtualLastActivityTime[buttonIndex] >= virtualPressStart[buttonIndex]) {
      return virtualLastActivityTime[buttonIndex] - virtualPressStart[buttonIndex];
    }
    return millis() - virtualPressStart[buttonIndex];
  }

  if ((previousVirtualButtonState & ~virtualButtonState) & mask) {
    return virtualPressFinish[buttonIndex] - virtualPressStart[buttonIndex];
  }

  if (inputMgr.isPressed(buttonIndex) || inputMgr.wasPressed(buttonIndex) || inputMgr.wasReleased(buttonIndex)) {
    return inputMgr.getHeldTime();
  }

  return 0;
}

void HalGPIO::setVirtualButtonState(uint8_t buttonIndex, bool pressed) {
  if (buttonIndex > BTN_POWER) {
    return;
  }

  const uint8_t mask = (1 << buttonIndex);
  const bool wasHeld = (desiredVirtualButtonState & mask) != 0;
  if (pressed == wasHeld) {
    return;
  }

  const unsigned long now = millis();

  if (pressed) {
    // BLE HID remotes can emit short release/press jitter for one physical click.
    // Suppress immediate re-presses so the reader doesn't render multiple fast
    // refreshes for what should be a single page turn.
    if (virtualPressFinish[buttonIndex] != 0 &&
        (now - virtualPressFinish[buttonIndex]) < VIRTUAL_BUTTON_REPRESS_DEBOUNCE_MS) {
      return;
    }

    desiredVirtualButtonState |= mask;
    pendingVirtualPresses |= mask;
    virtualPressStart[buttonIndex] = now;
    virtualLastActivityTime[buttonIndex] = now;
  } else {
    desiredVirtualButtonState &= ~mask;
    virtualPressFinish[buttonIndex] = (virtualLastActivityTime[buttonIndex] >= virtualPressStart[buttonIndex])
                                          ? virtualLastActivityTime[buttonIndex]
                                          : now;
    virtualLastActivityTime[buttonIndex] = 0;
  }
}

void HalGPIO::injectButtonPress(uint8_t buttonIndex) {
  setVirtualButtonState(buttonIndex, true);
  setVirtualButtonState(buttonIndex, false);
}

void HalGPIO::updateVirtualButtonActivity(uint8_t buttonIndex) {
  if (buttonIndex <= BTN_POWER) {
    virtualLastActivityTime[buttonIndex] = millis();
  }
}

void HalGPIO::clearVirtualButtons() {
  virtualButtonState = 0;
  desiredVirtualButtonState = 0;
  previousVirtualButtonState = 0;
  pendingVirtualPresses = 0;
  for (uint8_t buttonIndex = 0; buttonIndex <= BTN_POWER; ++buttonIndex) {
    virtualPressStart[buttonIndex] = 0;
    virtualPressFinish[buttonIndex] = 0;
    virtualLastActivityTime[buttonIndex] = 0;
  }
}

void HalGPIO::startDeepSleep() {
  // Ensure that the power button has been released to avoid immediately turning back on if you're holding it
  while (inputMgr.isPressed(BTN_POWER)) {
    delay(50);
    inputMgr.update();
  }
  // Arm the wakeup trigger *after* the button is released.
  // RISC-V parts (C3) have a dedicated GPIO deep-sleep wakeup; the Xtensa S3 does
  // not and must use the RTC ext1 path. The X4 Pro's power button (GPIO3) is
  // RTC-capable, which ext1 requires.
#if CONFIG_IDF_TARGET_ESP32S3
  esp_sleep_enable_ext1_wakeup(1ULL << InputManager::POWER_BUTTON_PIN, BoardConfig::ACTIVE.input.powerActiveHigh
                                                                           ? ESP_EXT1_WAKEUP_ANY_HIGH
                                                                           : ESP_EXT1_WAKEUP_ANY_LOW);
#else
  esp_deep_sleep_enable_gpio_wakeup(1ULL << InputManager::POWER_BUTTON_PIN, ESP_GPIO_WAKEUP_GPIO_LOW);
#endif
  // Enter Deep Sleep
  esp_deep_sleep_start();
}

void HalGPIO::verifyPowerButtonWakeup(uint16_t requiredDurationMs, bool shortPressAllowed) {
  if (shortPressAllowed) {
    // Fast path - no duration check needed
    return;
  }
  // TODO: Intermittent edge case remains: a single tap followed by another single tap
  // can still power on the device. Tighten wake debounce/state handling here.

  // Calibrate: subtract boot time already elapsed, assuming button held since boot
  const uint16_t calibration = millis();
  const uint16_t calibratedDuration = (calibration < requiredDurationMs) ? (requiredDurationMs - calibration) : 1;

  const auto start = millis();
  inputMgr.update();
  // inputMgr.isPressed() may take up to ~500ms to return correct state
  while (!inputMgr.isPressed(BTN_POWER) && millis() - start < 1000) {
    delay(10);
    inputMgr.update();
  }
  if (inputMgr.isPressed(BTN_POWER)) {
    do {
      delay(10);
      inputMgr.update();
    } while (inputMgr.isPressed(BTN_POWER) && inputMgr.getHeldTime() < calibratedDuration);
    if (inputMgr.getHeldTime() < calibratedDuration) {
      startDeepSleep();
    }
  } else {
    startDeepSleep();
  }
}

bool HalGPIO::isUsbConnected() const {
#if FREEINK_DEVICE_PICCO
  // The SGM41562 reports its input rail directly, which also sees a wall
  // charger (no host, so no start-of-frame packets). One I2C read; fall back to
  // the SOF probe below only if the charger did not answer.
  {
    static const BatteryMonitor battery;
    bool known = false;
    const bool present = battery.isExternalPowerPresent(&known);
    if (known) return present;
  }
#endif
#if FREEINK_MCU_S3
  // The S3 boards (X4 Pro, X4C) have no VBUS sense line, and UART0_RXD/GPIO20 (the X4's detect pin)
  // is the S3's native USB D+, so reading it as a GPIO is meaningless. Infer host
  // presence the way upstream does: a connected USB host emits a start-of-frame
  // packet every 1 ms, so a start-of-frame counter that advances means a live host.
  //
  // This must not simply return false: callers gate real behaviour on it, and
  // main.cpp only starts serial logging when it reports true — a hardcoded false
  // makes the device boot completely silently, which is indistinguishable from a
  // hang and cost a long debugging session to find.
  const uint32_t first = REG_READ(USB_SERIAL_JTAG_FRAM_NUM_REG);
  delayMicroseconds(1500);  // one SOF interval plus margin
  return REG_READ(USB_SERIAL_JTAG_FRAM_NUM_REG) != first;
#else
  if (deviceIsX3()) {
    // X3: GPIO20 is the I2C SDA line there, not a USB-detect input, so infer
    // USB/charging from the BQ27220 Current() register (0x0C, signed mA):
    // positive current means charging. The read goes through the SDK's
    // BatteryMonitor rather than raw Wire, because the SDK brings the gauge's
    // bus up before it reads; a raw read issued before anything had called
    // Wire.begin() only produced I2C errors. Caveat, unchanged: a full battery
    // on the cable draws no charge current and reads as "not connected".
    static const BatteryMonitor battery;
#if defined(FREEINK_BATTERY_HAS_CURRENT_READ)
    for (uint8_t attempt = 0; attempt < 2; ++attempt) {
      int16_t currentMa = 0;
      if (battery.readCurrentMilliamps(currentMa)) {
        return currentMa > 0;
      }
      delay(2);
    }
    return false;
#else
    // Older SDK: no raw current read. isCharging() is the same Current() sign
    // on a board with a gauge and no charger IC; it just cannot retry, because
    // it reports a failed read as "not charging".
    return battery.isCharging();
#endif
  }
  // U0RXD/GPIO20 reads HIGH when USB is connected
  return digitalRead(UART0_RXD) == HIGH;
#endif
}

HalGPIO::WakeupReason HalGPIO::getWakeupReason() const {
  const auto wakeupCause = esp_sleep_get_wakeup_cause();
  const auto resetReason = esp_reset_reason();

  const bool usbConnected = isUsbConnected();

  if ((wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON && !usbConnected) ||
      (wakeupCause == ESP_SLEEP_WAKEUP_GPIO && resetReason == ESP_RST_DEEPSLEEP && usbConnected)) {
    return WakeupReason::PowerButton;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_UNKNOWN && usbConnected) {
    return WakeupReason::AfterFlash;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON && usbConnected) {
    return WakeupReason::AfterUSBPower;
  }
  return WakeupReason::Other;
}
