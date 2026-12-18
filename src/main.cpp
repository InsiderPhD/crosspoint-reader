#include <Arduino.h>
#include <BluetoothHIDManager.h>
#include <BoardConfig.h>
#include <DevicePolicy.h>
#include <Epub.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <HalSystem.h>
#include <HalTiltSensor.h>
#include <I18n.h>
#include <Logging.h>
#include <SPI.h>
#include <WiFi.h>
#include <XteinkDetect.h>  // applyXteinkDisplayController(): per-batch panel controller
#include <builtinFonts/all.h>
#include <esp_log.h>
#include <esp_system.h>  // esp_reset_reason(): cold boot vs wake
#include <esp_task_wdt.h>

#include <algorithm>
#include <cstring>

#include "BookFusionTokenStore.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "DeepSleep.h"
#include "HardcoverTokenStore.h"
#include "KOReaderCredentialStore.h"
#include "MappedInputManager.h"
#include "ReadingStatsStore.h"
#include "RecentBooksStore.h"
#include "SdCardFontSystem.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"  // RenderLock::peek() for the BLE auto-restore render gate
#include "activities/boot_sleep/SleepGray16.h"
#include "activities/settings/SdFirmwareUpdateActivity.h"
#include "activities/util/EdgeLightIndicatorActivity.h"
#include "activities/util/FrontlightPanelActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "images/LoadingIcon.h"
#include "network/FirmwareFlasher.h"
#include "platform/Gray16Levels.h"
#include "platform/Gray16TextDemo.h"
#include "platform/UsbSerialJtagHandoff.h"
#include "util/ButtonNavigator.h"
#include "util/FrontlightScheduler.h"
#include "util/FrontlightToggle.h"
#include "util/ProgressAutoSync.h"
#include "util/ReaderBootGuard.h"
#if FREEINK_DEVICE_PICCO
#include <esp_heap_caps.h>
#endif
#include "util/HardcoverSync.h"
#include "util/HeapReport.h"
#include "util/HeapTrace.h"
#include "util/PluginEvents.h"
#include "util/PowerHistory.h"
#include "util/ReaderCombos.h"
#include "util/ScreenshotUtil.h"
#include "util/TimeUtils.h"
#include "util/WifiTimeSync.h"

#if !CROSSPOINT_TIGHT_HEAP
// Every foreground TLS session (downloads, syncs, OTA, plugins) runs on the
// loop task; the S3 build's handshake needs more than the stock 8KB. See
// CROSSPOINT_TLS_TASK_STACK_BYTES in DevicePolicy.h. The C3 keeps 8KB.
SET_LOOP_TASK_STACK_SIZE(CROSSPOINT_TLS_TASK_STACK_BYTES);
#endif

// Loop-task watchdog budget. Must exceed the longest legitimate single pass of
// loop(): worst-case renders (~30s), a big chapter's section build (~1-2 min).
// Chunked long-runners (HTTP downloads, firmware flashing) feed mid-pass.
constexpr uint32_t LOOP_WDT_TIMEOUT_MS = 300000;  // 5 minutes

// Boot-phase timing. Everything setup() does runs before the device answers a
// button, so a slow phase in here reads to the user as a dead device — and until
// now nothing said which phase. Each call prints the elapsed time for the phase
// that just finished plus the time since power-on, so one boot log attributes a
// slow boot instead of leaving it to guesswork.
//
// LOG_INF, not LOG_DBG, so it survives into gh_release_rc builds, and because
// every log line also lands in the RTC ring buffer that the crash report dumps —
// a boot that ends in a panic still shows where the time went.
//
// Costs one unsigned long of stack in setup() and compiles to nothing at all —
// not even the millis() call — on builds without INF logging (slim, gh_release).
// `phaseStartMs` names a local declared at the top of setup().
#if defined(ENABLE_SERIAL_LOG) && LOG_LEVEL >= 1
#define BOOT_PHASE(tag)                                                                   \
  do {                                                                                    \
    const unsigned long phaseNowMs = millis();                                            \
    LOG_INF("BOOT", "%-20s %5lu ms (t=%lu)", tag, phaseNowMs - phaseStartMs, phaseNowMs); \
    phaseStartMs = phaseNowMs;                                                            \
  } while (0)
#else
#define BOOT_PHASE(tag) ((void)0)
#endif

// Wake straight into the book without a boot screen (see setup()), unless Settings > Dev >
// Boot Logo on Wake is on (it is off by default). On the Picco too: the 16-level owed drive
// restored at boot is given back by whichever frame paints first (Ssd2677Driver::display ->
// exitGray16; the 16-level text path's clean base frame runs through display() as well), and
// the splash was that frame -- 2.3 s of a 6.1 s wake on the 2026-12-01 boot trace.
// -DCROSSPOINT_SILENT_READER_RESUME=0 removes the option entirely.
#ifndef CROSSPOINT_SILENT_READER_RESUME
#define CROSSPOINT_SILENT_READER_RESUME 1
#endif

MappedInputManager mappedInputManager(gpio);
GfxRenderer renderer(display);
ActivityManager activityManager(renderer, mappedInputManager);
FontDecompressor fontDecompressor;
SdCardFontSystem sdFontSystem;
FontCacheManager fontCacheManager(renderer.getFontMap(), renderer.getSdCardFonts());
static unsigned long allowSleepAt = 0;
// Read by the BLE input-mapping callback (NimBLE task context) to decide whether
// generic remote keys mean page-turn (reader) or menu navigation (elsewhere).
static volatile bool gBluetoothReaderContext = false;

void ensureSdFontLoaded() { sdFontSystem.ensureLoaded(renderer); }

// Fonts. Bookerly is the only built-in reader family (every other family comes from the SD
// card, see docs/sd-card-fonts.md); bookerly_10 is the default MEDIUM size so it stays outside
// OMIT_FONTS (slim build still gets a working reader font).
EpdFont bookerly10RegularFont(&bookerly_10_regular);
EpdFont bookerly10BoldFont(&bookerly_10_bold);
EpdFont bookerly10ItalicFont(&bookerly_10_italic);
EpdFontFamily bookerly10FontFamily(&bookerly10RegularFont, &bookerly10BoldFont, &bookerly10ItalicFont,
                                   &bookerly10BoldFont);
#ifndef OMIT_FONTS
EpdFont bookerly8RegularFont(&bookerly_8_regular);
EpdFont bookerly8BoldFont(&bookerly_8_bold);
EpdFont bookerly8ItalicFont(&bookerly_8_italic);
EpdFontFamily bookerly8FontFamily(&bookerly8RegularFont, &bookerly8BoldFont, &bookerly8ItalicFont, &bookerly8BoldFont);
EpdFont bookerly12RegularFont(&bookerly_12_regular);
EpdFont bookerly12BoldFont(&bookerly_12_bold);
EpdFont bookerly12ItalicFont(&bookerly_12_italic);
EpdFontFamily bookerly12FontFamily(&bookerly12RegularFont, &bookerly12BoldFont, &bookerly12ItalicFont,
                                   &bookerly12BoldFont);
EpdFont bookerly14RegularFont(&bookerly_14_regular);
EpdFont bookerly14BoldFont(&bookerly_14_bold);
EpdFont bookerly14ItalicFont(&bookerly_14_italic);
EpdFontFamily bookerly14FontFamily(&bookerly14RegularFont, &bookerly14BoldFont, &bookerly14ItalicFont,
                                   &bookerly14BoldFont);
#endif  // OMIT_FONTS

EpdFont smallFont(&notosans_8_regular);
EpdFontFamily smallFontFamily(&smallFont);

EpdFont ui10RegularFont(&ubuntu_10_regular);
EpdFont ui10BoldFont(&ubuntu_10_bold);
EpdFontFamily ui10FontFamily(&ui10RegularFont, &ui10BoldFont);

EpdFont ui12RegularFont(&ubuntu_12_regular);
EpdFont ui12BoldFont(&ubuntu_12_bold);
EpdFontFamily ui12FontFamily(&ui12RegularFont, &ui12BoldFont);

#ifndef CROSSPOINT_UI_FONT_LARGE
#define CROSSPOINT_UI_FONT_LARGE 0
#endif
#if CROSSPOINT_UI_FONT_LARGE
// Large UI build: every UI font ID is bound one size up (see setupDisplayAndFonts).
// Flash-resident like the others; unreferenced, so not linked, on other builds.
EpdFont ui14RegularFont(&ubuntu_14_regular);
EpdFont ui14BoldFont(&ubuntu_14_bold);
EpdFontFamily ui14FontFamily(&ui14RegularFont, &ui14BoldFont);
EpdFontFamily smallLargeFontFamily(&ui10RegularFont);
#endif

// measurement of power button press duration calibration value
unsigned long t1 = 0;
unsigned long t2 = 0;

// Definitions for SilentRestart.h. RTC_NOINIT survives ESP.restart() but not power loss.
RTC_NOINIT_ATTR uint32_t silentRebootMagic;
RTC_NOINIT_ATTR uint32_t silentRebootTarget;
constexpr uint32_t SILENT_REBOOT_MAGIC = 0xC1EAB007;
constexpr uint32_t SILENT_REBOOT_TARGET_HOME = 0;
constexpr uint32_t SILENT_REBOOT_TARGET_READER = 1;
constexpr uint32_t SILENT_REBOOT_TARGET_SETTINGS = 2;
constexpr uint32_t SILENT_REBOOT_TARGET_MAX = SILENT_REBOOT_TARGET_SETTINGS;

// Latched true once enterDeepSleep() commits to sleeping, before it tears down
// the current activity. WiFi activities call silentRestart() in onExit() to
// clear heap fragmentation on the way out, but deep sleep is a full chip reset
// on wake and already clears the heap, so rebooting here would just power the
// device back up against the user's sleep gesture. Never cleared:
// startDeepSleep() does not return, so a set latch only ends at the wakeup reset.
static bool deepSleepInProgress = false;

// Returns instead of rebooting when sleep supersedes the reboot; callers keep
// running in that case.
static void silentRestartTo(const uint32_t target, const char* targetName) {
  if (deepSleepInProgress) return;  // sleeping supersedes the heap-defrag reboot
  // The restart skips the reader's onExit() (KOSync and Nearby sync are pushed
  // over the reader and restart from their own onExit()), which is where the
  // open reading-stats session is normally ended and written. Close it here so
  // the session is logged and on SD; the reader begins a new one after reboot.
  // No-op when no session is open. No Hardcover push: it would start a worker
  // that the restart kills, and the next session end pushes anyway.
  READING_STATS.endSession(/*allowBackgroundSync=*/false);
  READING_STATS.flushCrossInkMirror();  // owed CrossInk copy; RAM-only, the reboot would lose it
  silentRebootTarget = target;
  silentRebootMagic = SILENT_REBOOT_MAGIC;
  LOG_DBG("MAIN", "Silent restart (target=%s)", targetName);
  delay(50);
  ESP.restart();
}

void silentRestart() { silentRestartTo(SILENT_REBOOT_TARGET_HOME, "home"); }

void silentRestartToReader() { silentRestartTo(SILENT_REBOOT_TARGET_READER, "reader"); }

void silentRestartToSettings() { silentRestartTo(SILENT_REBOOT_TARGET_SETTINGS, "settings"); }

void restartToHomeAfterStorageHandoff() {
  if (deepSleepInProgress) return;  // sleeping supersedes the storage handoff reboot
  // No SD writes here (unlike silentRestartTo): the card was just the host's,
  // and the reboot is what mounts it again.
  silentRebootTarget = SILENT_REBOOT_TARGET_HOME;
  silentRebootMagic = SILENT_REBOOT_MAGIC;
  LOG_DBG("MAIN", "Restart after storage handoff (target=home)");
  delay(50);
  handoffUsbOtgToSerialJtag();  // give the USB PHY back to Serial/JTAG for the next boot
  ESP.restart();
}

// Verify power button press duration on wake-up from deep sleep
// Pre-condition: isWakeupByPowerButton() == true
void verifyPowerButtonDuration() {
  if (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::SLEEP) {
    // Fast path for short press
    // Needed because inputManager.isPressed() may take up to ~500ms to return the correct state
    return;
  }

  // Give the user up to 1000ms to start holding the power button, and must hold for SETTINGS.getPowerButtonDuration()
  const auto start = millis();
  bool abort = false;
  // Subtract the current time, because inputManager only starts counting the HeldTime from the first update()
  // This way, we remove the time we already took to reach here from the duration,
  // assuming the button was held until now from millis()==0 (i.e. device start time).
  const uint16_t calibration = start;
  const uint16_t calibratedPressDuration =
      (calibration < SETTINGS.getPowerButtonDuration()) ? SETTINGS.getPowerButtonDuration() - calibration : 1;

  gpio.update();
  // Needed because inputManager.isPressed() may take up to ~500ms to return the correct state
  while (!gpio.isPressed(HalGPIO::BTN_POWER) && millis() - start < 1000) {
    delay(10);  // only wait 10ms each iteration to not delay too much in case of short configured duration.
    gpio.update();
  }

  t2 = millis();
  if (gpio.isPressed(HalGPIO::BTN_POWER)) {
    do {
      delay(10);
      gpio.update();
    } while (gpio.isPressed(HalGPIO::BTN_POWER) && gpio.getHeldTime() < calibratedPressDuration);
    abort = gpio.getHeldTime() < calibratedPressDuration;
  } else {
    abort = true;
  }

  if (abort) {
    // Button released too early. Returning to sleep.
    // IMPORTANT: Re-arm the wakeup trigger before sleeping again
    powerManager.startDeepSleep(gpio);
  }
}
constexpr char SLEEP_FRAME_FILE[] = "/.crosspoint/sleep_frame.bin";

static void saveSleepFrameBuffer() {
  FsFile file;
  if (!Storage.openFileForWrite("SLP", SLEEP_FRAME_FILE, file)) return;
  file.write(renderer.getFrameBuffer(), renderer.getBufferSize());
  file.close();
}

#if FREEINK_DEVICE_PICCO
// The sleep frame back into the framebuffer without consuming the file (the
// charge-only wake may run again before the next real boot).
static bool peekSleepFrameBuffer() {
  FsFile file;
  if (!Storage.openFileForRead("SLP", SLEEP_FRAME_FILE, file)) return false;
  const size_t bufferSize = display.getBufferSize();
  const size_t bytesRead = file.read(display.getFrameBuffer(), bufferSize);
  file.close();
  return bytesRead == bufferSize;
}

// Set at the top of setup(): the power button was down when the chip came up.
static bool powerHeldAtBoot = false;
#endif

static bool loadSleepFrameBuffer() {
  FsFile file;
  if (!Storage.openFileForRead("SLP", SLEEP_FRAME_FILE, file)) return false;
  const size_t bufferSize = display.getBufferSize();
  const size_t bytesRead = file.read(display.getFrameBuffer(), bufferSize);
  file.close();
  if (bytesRead != bufferSize) {
    Storage.remove(SLEEP_FRAME_FILE);
    return false;
  }
  Storage.remove(SLEEP_FRAME_FILE);
  return true;
}

namespace {
constexpr uint8_t TILT_SLEEP_MAX_ATTEMPTS = 3;
constexpr uint16_t TILT_SLEEP_RETRY_DELAY_MS = 10;

// Wherever the IMU's supply survives deep sleep, a sleep command that does not
// land leaves its sensor engine running until the next wake.
// HalTiltSensor::deepSleep() refuses within 15 ms of a wake() and can fail on an
// I2C NAK; one unchecked call silently lost both cases.
void putTiltSensorToSleepForDeepSleep() {
  if (!halTiltSensor.isAvailable()) {
    return;
  }

  for (uint8_t attempt = 0; attempt < TILT_SLEEP_MAX_ATTEMPTS; ++attempt) {
    if (halTiltSensor.deepSleep()) {
      return;
    }
    delay(TILT_SLEEP_RETRY_DELAY_MS);
  }
  LOG_ERR("MAIN", "Tilt sensor did not confirm sleep before deep sleep");
}

#if FREEINK_DEVICE_PICCO
// Sets the function bound to the slide switch (Reader Controls > Slide Switch,
// one of CrossPointSettings::isSwitchableReaderAction) to the switch's position:
// on = that function on. Runs at boot, on each move, and when the binding
// changes. It compares the position with the last one APPLIED rather than
// waiting for a change edge, so a move during sleep is caught at boot and a menu
// toggle of the same function is left alone until the switch next moves.
// Ported from upstream CrossPoint (#3947, #4234), remappable here.
void handleSlideSwitch() {
  static int appliedAction = -1;
  static int appliedOn = -1;
  if (!gpio.hasToggleSwitch()) return;
  const bool on = gpio.isToggleSwitchOn();
  const uint8_t action = SETTINGS.readerSlideSwitch;
  if (appliedAction == action && appliedOn == static_cast<int>(on)) return;
  appliedAction = action;
  appliedOn = on;

  switch (action) {
    case CrossPointSettings::READER_ACTION_DARK_MODE: {
      const uint8_t want = on ? CrossPointSettings::DARK_MODE_ON : CrossPointSettings::DARK_MODE_OFF;
      if (SETTINGS.darkMode == want) return;
      FrontlightScheduler::setDarkMode(want);  // arms the full refresh a polarity flip needs
      break;
    }
    case CrossPointSettings::READER_ACTION_HIDE_STATUS_BAR: {
      const uint8_t want = on ? 0 : 1;  // on = status bar shown
      if (SETTINGS.statusBarHidden == want) return;
      SETTINGS.statusBarHidden = want;
      // The page re-centres at draw time (no reflow); the shift would ghost
      // under a differential refresh.
      display.requestResync(1);
      break;
    }
    case CrossPointSettings::READER_ACTION_TOGGLE_PAGE_TURN_GESTURES: {
      const uint8_t want = on ? 1 : 0;  // the action is "Disable Page-Turn Gestures"
      if (SETTINGS.disablePageTurnGestures == want) return;
      SETTINGS.disablePageTurnGestures = want;
      break;
    }
    case CrossPointSettings::READER_ACTION_TOGGLE_FRONTLIGHT: {
      if (!halFrontlight.present() || (SETTINGS.frontlightBrightness > 0) == on) return;
      if (on) {
        SETTINGS.frontlightBrightness = SETTINGS.frontlightLastBrightness > 0 ? SETTINGS.frontlightLastBrightness
                                                                              : FrontlightToggle::FALLBACK_BRIGHTNESS;
      } else {
        SETTINGS.frontlightLastBrightness = SETTINGS.frontlightBrightness;
        SETTINGS.frontlightBrightness = 0;
      }
      halFrontlight.apply(SETTINGS.frontlightBrightness, SETTINGS.frontlightWarmth);
      break;
    }
    case CrossPointSettings::READER_ACTION_TOGGLE_BLUETOOTH:
    case CrossPointSettings::READER_ACTION_AUTO_PAGE_TURN:
      // Reader-only: EpubReaderActivity::applySlideSwitch reads the position
      // itself on entry and on each move. Nothing to do elsewhere.
      return;
    default:  // READER_ACTION_NONE: the switch does nothing
      return;
  }
  SETTINGS.saveToFile();
  activityManager.requestUpdate();
  LOG_INF("SWITCH", "Slide switch %s -> action %u", on ? "on" : "off", action);
}

// Charge strip along the bottom of the retained sleep screen.
void drawSleepChargeStrip(const bool charging, const uint16_t percent) {
  RenderLock lock;
  const int h = renderer.getLineHeight(SMALL_FONT_ID) + 12;
  const int y = renderer.getScreenHeight() - h;
  renderer.fillRect(0, y, renderer.getScreenWidth(), h, false);
  char text[48];
  snprintf(text, sizeof(text), "%s  %u%%", charging ? tr(STR_CHARGING) : tr(STR_CHARGED), percent);
  renderer.drawCenteredText(SMALL_FONT_ID, y + 6, text);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

// While USB powers the Picco, keep the sleep screen up in light sleep with a
// charge strip, as stock does, instead of deep-sleeping (deep sleep cannot watch
// the charger). The sleep frame is kept so unplugging can remove the strip: one
// framebuffer (48 KB) in PSRAM, freed when the hold ends. Returns true when the
// power button ended the hold. Ported from upstream CrossPoint (#3947).
void ignoreChargeStatus(bool, uint16_t) {}

bool holdSleepWhileUsbPowered() {
  if (!gpio.isUsbConnected()) return false;
  if (SleepGray16::isUp()) {
    // A 16-level sleep screen is up: a B/W charge strip or redraw would
    // replace it with its B/W frame, so hold without either.
    return powerManager.holdWhileUsbPowered(gpio, ignoreChargeStatus);
  }
  const size_t frameSize = renderer.getBufferSize();
  auto* const sleepFrame = static_cast<uint8_t*>(heap_caps_malloc(frameSize, MALLOC_CAP_SPIRAM));
  if (sleepFrame) memcpy(sleepFrame, renderer.getFrameBuffer(), frameSize);
  const bool buttonPressed = powerManager.holdWhileUsbPowered(gpio, drawSleepChargeStrip);
  if (sleepFrame) {
    if (!buttonPressed) {
      RenderLock lock;
      memcpy(renderer.getFrameBuffer(), sleepFrame, frameSize);
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    }
    heap_caps_free(sleepFrame);
  }
  return buttonPressed;
}

// Plugging a sleeping Picco in must not boot it. Nothing in deep sleep watches
// the charger (the SGM41562 is I2C-only and no pin is armed for it), so
// whatever wakes the chip -- a cold POWERON with USB, or an EXT1 wake on the
// power-key line without a press -- lands here. Deliberate wakes keep booting:
// a press latched at the top of setup(), a restart (ESP_RST_SW, which is also
// how a press during the hold below comes back), a flash or a USB-serial reset.
bool isChargerWake() {
  const auto reset = esp_reset_reason();
  const auto cause = esp_sleep_get_wakeup_cause();
  LOG_INF("MAIN", "Wake: reset=%d cause=%d usb=%d button=%d", static_cast<int>(reset), static_cast<int>(cause),
          gpio.isUsbConnected() ? 1 : 0, powerHeldAtBoot ? 1 : 0);
  if (powerHeldAtBoot || !gpio.isUsbConnected()) return false;
  if (reset == ESP_RST_POWERON) return true;
  return reset == ESP_RST_DEEPSLEEP && cause == ESP_SLEEP_WAKEUP_EXT1;
}

// The charge-only path: the sleep screen stays up with the charge strip (the
// same light-sleep hold enterDeepSleep() runs when sleeping while plugged in),
// then back to deep sleep on unplug, or a full boot on a power press. Never
// returns.
void chargeWhileAsleepIfPluggedIn() {
  if (!isChargerWake()) return;
  LOG_INF("MAIN", "Plugged in while asleep: charging with the sleep screen up");
  // setup() has already restored the saved frontlight (halFrontlight.apply above);
  // this is still a sleep, so put it out before the hold. A power press during the
  // hold restarts into a full boot, which restores the light again.
  halFrontlight.off();
  // A 16-level sleep screen cannot take a B/W strip: hold without one (and
  // without touching the glass), leaving its owed-drive file for the next boot.
  // Otherwise the sleep frame saved before sleeping redraws under the strip.
  const bool gray16Up = Storage.exists(SleepGray16::OWED_DRIVE_FILE);
  bool buttonPressed;
  if (gray16Up || !peekSleepFrameBuffer()) {
    buttonPressed = powerManager.holdWhileUsbPowered(gpio, ignoreChargeStatus);
  } else {
    buttonPressed = holdSleepWhileUsbPowered();
  }
  if (buttonPressed) {
    LOG_INF("MAIN", "Power pressed while charging: booting");
    esp_restart();
  }
  halFrontlight.off();
  gpio.prepareForDeepSleep();
  display.deepSleep();
  powerManager.startDeepSleep(gpio);
}
#endif
}  // namespace

// Enter deep sleep mode
void enterDeepSleep(bool fromTimeout) {
  HalPowerManager::Lock powerLock;  // Ensure we are at normal CPU frequency for sleep preparation

  // IDF/NimBLE logging routes through log_printfv -> newlib vfprintf, a ~2KB
  // transient stack frame. The sleep sequence already runs loopTask near its 8KB
  // limit (activity teardown -> progress/stats JSON -> SdFat SPI); an IDF log
  // firing at that depth overflowed it by 4 bytes (stack protection fault,
  // 2026-07-29 — only reachable with BLE up, which is the only source of IDF
  // logs in this path). We're powering off: drop IDF logs for the remainder.
  // Runtime-only; logging is back on the wake reboot.
  esp_log_level_set("*", ESP_LOG_NONE);

  APP_STATE.lastSleepFromReader = activityManager.isReaderActivity();

  // BLE cannot survive deep sleep; shut the stack down cleanly so the remote
  // disconnects instead of timing out, and NimBLE releases its heap.
  auto& btMgr = BluetoothHIDManager::getInstance();
  if (btMgr.isEnabled()) {
    LOG_INF("SLP", "Disabling Bluetooth before deep sleep");
    btMgr.disable();
  }

  // "Page as Sleep Screen" (seamlessSleepScreen) was retired in 2.0.1; the
  // wake always paints the page (or the logo, Dev > Boot Logo on Wake).
  constexpr bool isSeamless = false;
  APP_STATE.showBootScreen = !isSeamless;

  PowerHistory::commitBeforeSleep(gpio.isUsbConnectedCached());
  APP_STATE.saveToFile();

  // Plugin delivery and the Hardcover push below can take seconds; the light
  // would otherwise stay on through them. Settings are untouched, so the
  // outgoing activity still saves the user's chosen light state.
  halFrontlight.off();

#if CROSSPOINT_SD_PLUGINS
  // Plugin events: queue reader.session / sleep.enter while the reader is still
  // on screen, and deliver the ones whose handler opted in (bounded WiFi join).
  pluginevents::prepareSleep(/*allowNetwork=*/true);
#endif

  // Commit to sleeping before goToSleep() runs the outgoing activity's onExit():
  // a WiFi activity would otherwise silentRestart() here and reboot instead.
  deepSleepInProgress = true;
  activityManager.goToSleep(fromTimeout);

#if CROSSPOINT_SD_PLUGINS
  // The sleep screen is up: now the bounded WiFi join and event delivery that
  // prepareSleep() used to run before it (CrossInk 1e01dbf089).
  pluginevents::deliverSleepEvents();
#endif

  // Leaving the reader just ended its stats session, which may have queued a
  // background Hardcover push. The sleep screen is up; let the push finish
  // (bounded) rather than cutting power mid-request.
  HardcoverSync::finishBeforeSleep();

  // The CrossInk stats copy the day's saves owe (Share Stats with CrossInk), written once
  // here behind the sleep screen instead of on every reader exit.
  READING_STATS.flushCrossInkMirror();

  // The Picco keeps it on every sleep: plugging in while asleep redraws it under
  // the charge strip (chargeWhileAsleepIfPluggedIn).
  if (isSeamless || FREEINK_DEVICE_PICCO) {
    saveSleepFrameBuffer();
  }

  // The reader's exit push when it was deferred for this sleep (Sync on Sleep,
  // or Autosync "On Exit" ending in a sleep). Lends the framebuffer to TLS, so
  // it must come after saveSleepFrameBuffer.
  ProgressAutoSync::pushDeferredForSleep(renderer);

  // X3/X4: the only automatic Hardcover push. Lends the framebuffer to TLS, so
  // it must come after saveSleepFrameBuffer. No-op on auto-sync boards, whose
  // push was already waited for above.
  HardcoverSync::pushBeforeSleep(renderer);

#if FREEINK_DEVICE_PICCO
  // Before the USB hold, whose button exit restarts: a restart loses the
  // driver's copy of a 16-level sleep screen just as deep sleep does.
  SleepGray16::saveOwedDrive();
  if (holdSleepWhileUsbPowered()) {
    // The power button ended the plugged-in hold: that press is a wake. Boot
    // straight back up (the reader/home routing after a reset is the same as
    // after a deep-sleep wake) rather than arming ext1 on a pin that is
    // already held low.
    LOG_INF("SLP", "Power button pressed during USB hold, restarting instead of sleeping");
    esp_restart();
  }
  // TMA525C SET_POWER(SLEEP) and its pins pulled down; after the frontlight,
  // which shares its I2C bus.
  gpio.prepareForDeepSleep();
#elif FREEINK_DEVICE_EEGO_A4
  // GSLX680 sleep (0xE0 = 0x88), SDA/SCL floated and touch RST held low
  // (freeink-sdk/docs/eego-a4-support.md, "Deep sleep"). After halFrontlight.off()
  // above: the LM3630A shares that I2C bus.
  gpio.prepareForDeepSleep();
#endif
  putTiltSensorToSleepForDeepSleep();
  display.deepSleep();
  LOG_DBG("MAIN", "Entering deep sleep");

  powerManager.startDeepSleep(gpio);
}

void setupDisplayAndFonts(bool seamless = false) {
  // Own phase clock: this runs inside setup()'s sequence but is three distinct
  // costs (panel bring-up, built-in font registration, SD font discovery+load),
  // and "fonts" is the one that reaches the SD card for a user-supplied file.
  [[maybe_unused]] unsigned long phaseStartMs = millis();

#if !FREEINK_MCU_C3
  // Resolve the panel controller before display.begin() picks a driver. Xteink
  // ships two silicon variants behind one pinout — original units an SSD1677,
  // newer batches an UltraChip UC81xx — and the board profile names SSD1677. Drive
  // a UC81xx unit with SSD1677 commands and the panel simply never answers: BUSY
  // stays low, every wait returns 0 ms, and nothing appears even though the app
  // renders normally.
  //
  // GUARD RATIONALE (mirrors upstream): on the C3 X3/X4, HalGPIO::begin() probes
  // before its own SPI.begin(), and probing again here — after SPI owns the pins —
  // re-resets the panel mid-teardown and freezes the X3. On the S3 X4 Pro that
  // C3-only block is skipped entirely and SPI.begin() happens inside
  // display.begin(), so this is the only place the probe can run in time.
  static bool controllerResolved = false;
  if (!controllerResolved) {
    controllerResolved = true;
    if (freeink::applyXteinkDisplayController()) {
      LOG_DBG("MAIN", "Panel controller: UltraChip UC81xx variant detected");
    }
  }
#endif

  display.begin(seamless);
  renderer.begin();
  activityManager.begin();
  LOG_DBG("MAIN", "Display initialized");
  BOOT_PHASE("display.begin");

  // Initialize font decompressor for compressed reader fonts
  if (!fontDecompressor.init()) {
    LOG_ERR("MAIN", "Font decompressor init failed");
  }
  fontCacheManager.setFontDecompressor(&fontDecompressor);
  renderer.setFontCacheManager(&fontCacheManager);
  renderer.insertFont(BOOKERLY_10_FONT_ID, bookerly10FontFamily.withPointSize(10));
#ifndef OMIT_FONTS
  renderer.insertFont(BOOKERLY_8_FONT_ID, bookerly8FontFamily.withPointSize(8));
  renderer.insertFont(BOOKERLY_12_FONT_ID, bookerly12FontFamily.withPointSize(12));
  renderer.insertFont(BOOKERLY_14_FONT_ID, bookerly14FontFamily.withPointSize(14));
#endif  // OMIT_FONTS
#if CROSSPOINT_UI_FONT_LARGE
  // One size up under the same IDs, so every screen follows without knowing:
  // small 8pt -> 10pt, 10pt -> 12pt, 12pt -> 14pt. The themes' row heights are
  // scaled to match (uiFontScaled in BaseTheme.h).
  renderer.insertFont(UI_10_FONT_ID, ui12FontFamily);
  renderer.insertFont(UI_12_FONT_ID, ui14FontFamily);
  renderer.insertFont(SMALL_FONT_ID, smallLargeFontFamily);
#else
  renderer.insertFont(UI_10_FONT_ID, ui10FontFamily);
  renderer.insertFont(UI_12_FONT_ID, ui12FontFamily);
  renderer.insertFont(SMALL_FONT_ID, smallFontFamily);
#endif
  BOOT_PHASE("builtin fonts");

  // Discover and load SD card fonts
  sdFontSystem.begin(renderer);
  BOOT_PHASE("sd fonts");

  LOG_DBG("MAIN", "Fonts setup");
}

void setup() {
  t1 = millis();
  // Phase clock for BOOT_PHASE(). Every line below runs before the device can
  // answer a button, so this is the budget the user experiences as "boot time".
  [[maybe_unused]] unsigned long phaseStartMs = t1;

#if FREEINK_MCU_S3
  // FIRST statement in setup(), before serial, before gpio.begin(), before any
  // delay: on the S3 boards (X4 Pro, X4C) the master peripheral rail is a latch
  // on GPIO1 (power.latch0 in both profiles), and until firmware drives it HIGH the board
  // stays up only while the power button is physically bridging the rail. On USB
  // that goes unnoticed because VBUS holds everything up; on battery the device
  // dies the moment the button is released, which reads as "won't boot".
  // Anything that delays this — the 200 ms serial settle below included — is
  // that much longer the user has to keep holding the button.
  //
  // holdPowerRails() normally rides in on BoardConfig::selectDevice(), but that
  // is only called for the X3 (see below); the X4 Pro is DEFAULT_DEVICE and so
  // never passes through it. Calling it directly is idempotent with that path.
  //
  // X3/X4 are deliberately excluded: their latch is GPIO13 (the battery MOSFET
  // on X4, the SD rail on X3), those units self-latch through the button pull,
  // and asserting it early would change boot on shipping hardware to fix a bug
  // they do not have.
  BoardConfig::holdPowerRails();
#endif
#if FREEINK_DEVICE_PICCO
  // Latched before anything slow: a deliberate power-button wake is a short
  // press that is long released by the time bring-up reaches the charge-only
  // check below, and a press is what tells it apart from plugging in.
  pinMode(InputManager::POWER_BUTTON_PIN, INPUT_PULLUP);
  powerHeldAtBoot = digitalRead(InputManager::POWER_BUTTON_PIN) == LOW;
#endif

#ifdef ENABLE_SERIAL_LOG
  // Bring serial up FIRST, before any hardware init. The regular Serial.begin()
  // below sits after gpio/power/tilt/clock init, so a hang in any of those
  // produces an enumerated USB CDC port that never prints a byte — silence that
  // is indistinguishable from a dead device. Starting here means early bring-up
  // failures are visible. Costs a few ms and one duplicate begin(), which is
  // harmless. (Ordering matters on the X4 Pro, where all of that init is new.)
  Serial.begin(115200);
#if LOG_LEVEL >= 2
  // Dev builds only: let the host re-open the CDC endpoint before the first write so
  // the bring-up lines reach the monitor. Release builds carry ENABLE_SERIAL_LOG too
  // (LOG_LEVEL 1) and were paying these 200 ms on every boot and wake for lines that
  // also land in the RTC ring buffer the crash report dumps.
  delay(200);
#endif
  LOG_INF("BOOT", "=== setup() entry: serial up before hardware init ===");
  // Heap tracer (heaptrace env only; compiles to nothing elsewhere). Started
  // this early so the hooks see every allocation from hardware init onwards.
  HeapTrace::begin();
#endif

  // Watch the loop task: a wedged main loop (observed with the BLE controller
  // starved at low CPU frequency) otherwise leaves the device in limbo forever —
  // buttons are software-polled and deep sleep is software-entered, so neither
  // works, and the battery drains until a manual reset. With the watchdog, a
  // wedge panics (capturing a trace) and reboots into working firmware, where
  // the normal inactivity timeout then puts the device to sleep properly.
  // 5 minutes tolerates every legitimate long block of the loop task (renders,
  // section builds, syncs); the truly long runners (downloads, firmware
  // flashing) additionally feed the watchdog per chunk.
  {
    esp_task_wdt_config_t wdtConfig = {};
    wdtConfig.timeout_ms = LOOP_WDT_TIMEOUT_MS;
    wdtConfig.idle_core_mask = 0;
    wdtConfig.trigger_panic = true;
    if (esp_task_wdt_reconfigure(&wdtConfig) != ESP_OK) {
      esp_task_wdt_init(&wdtConfig);  // TWDT not pre-initialized in this build
    }
    enableLoopWDT();  // subscribes loopTask; the core feeds it every loop() pass
  }
  BOOT_PHASE("serial + wdt");

  HalSystem::begin();

  // Read-and-clear so a panic later in setup() doesn't loop into silent reboot.
  // Bound the target range too — RTC_NOINIT memory is uninitialized on cold boot.
  const bool isSilentReboot = (silentRebootMagic == SILENT_REBOOT_MAGIC);
  const uint32_t snapshotTarget =
      (isSilentReboot && silentRebootTarget <= SILENT_REBOOT_TARGET_MAX) ? silentRebootTarget : 0;
  silentRebootMagic = 0;
  silentRebootTarget = 0;

#if FREEINK_CAP_TOUCH
  // Buttons and the touch bus now, the controller later: the TMA525C's (Picco) and
  // GT911's (X4 Pro) power-on is 170-250 ms of fixed waits (reset holds, report
  // drain, probes) that nothing before the first page needs. loop() runs
  // gpio.beginTouch() once the first activity has entered, so those waits overlap
  // the page's render on the render task. The shared I2C bus (RTC, gauge, charger,
  // frontlight) is still begun here, by InputManager::beginTouchBus().
  gpio.begin(/*deferTouch=*/true);
#else
  gpio.begin();
#endif

#ifndef SIMULATOR
  // The connect screens only see WL_CONNECT_FAILED ("General failure"); the
  // driver's reason code says why (201 no AP, 202 auth fail, 15/204 handshake
  // timeout, 2 auth expired...). One registration for the session.
  WiFi.onEvent(
      [](arduino_event_id_t, arduino_event_info_t info) {
        LOG_INF("WIFI", "STA disconnected: reason %u, RSSI %d dBm",
                static_cast<unsigned>(info.wifi_sta_disconnected.reason),
                static_cast<int>(info.wifi_sta_disconnected.rssi));
      },
      ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
#endif

  // Lock in the runtime board profile right after hardware detection, before any
  // SDK driver reads BoardConfig::ACTIVE. The status-bar clock uses freeink::Rtc,
  // which reads the RTC address/bus from ACTIVE; without this, ACTIVE stays at the
  // X4 default until display init (setDisplayX3) and halClock.begin() would see "no
  // RTC". X4 is the default profile and is not selected here, so the X4 path is
  // unchanged. selectDevice() is idempotent, so the later setDisplayX3() is harmless.
  if (gpio.deviceIsX3()) {
    BoardConfig::selectDevice(BoardConfig::Board::XteinkX3);
  }
  BOOT_PHASE("gpio.begin");

  powerManager.begin();
  PowerHistory::begin(gpio.isUsbConnectedCached());
  // A rejected deep-sleep entry now restarts the device instead of dropping
  // back into loop() at full clock (HalPowerManager::startDeepSleep). Say so
  // once, here: without this line that failure is silent and looks exactly like
  // a battery-drain bug from the outside.
  if (const auto abortedSleep = HalPowerManager::takeAbortedSleepInfo(); abortedSleep.aborted) {
    LOG_ERR("BOOT", "Previous deep-sleep entry was REJECTED (wake cause %d, wake pin level %d); rebooted instead",
            abortedSleep.wakeupCause, abortedSleep.wakePinLevel);
  }
  halTiltSensor.begin();
  halClock.begin();
  // The RTC is the only date a device that never sees WiFi will ever have, so
  // seed the system clock from it before anything timestamps a session. No-op
  // on boards without one, or when the chip was never set.
  TimeUtils::seedClockFromRtc();
  BOOT_PHASE("power/tilt/clock");

#if defined(ENABLE_SERIAL_LOG) && LOG_LEVEL >= 2
  // Dev builds only, like the 200 ms CDC settle above: wait (up to 500 ms) for a
  // host to open the port so the boot lines reach the monitor. A release build on
  // a wall charger has USB power and no host, and would sit out the full 500 ms.
  if (gpio.isUsbConnected()) {
    Serial.begin(115200);
    const unsigned long start = millis();
    while (!Serial && (millis() - start) < 500) {
      delay(10);
    }
  }
  BOOT_PHASE("serial settle");
#endif

  LOG_INF("MAIN", "Hardware detect: %s", gpio.deviceIsX3() ? "X3" : "X4");

  // SD Card Initialization
  // We need 6 open files concurrently when parsing a new chapter
  if (!Storage.begin()) {
    LOG_ERR("MAIN", "SD card initialization failed");
    setupDisplayAndFonts();
    activityManager.goToFullScreenMessage("SD card error", EpdFontFamily::BOLD);
    return;
  }

  BOOT_PHASE("sd mount");

  HalSystem::checkPanic();

  // Language first: a settings save during the load (an import or a format
  // update) writes the language code, and an imported settings.json may in
  // turn set the language.
  I18N.loadSettings();
  SETTINGS.loadFromFile();
  // Control Center changes last until the device sleeps: a wake from sleep (or
  // any other boot) puts the Settings values back. Only our own silent restart
  // (a WiFi activity's exit) keeps them, as it is not a sleep.
  if (!isSilentReboot && SETTINGS.revertControlCenterSession()) {
    LOG_INF("MAIN", "Control Center changes reverted (%s)",
            esp_reset_reason() == ESP_RST_DEEPSLEEP ? "wake from sleep" : "boot");
    SETTINGS.saveToFile();
  }
  // Before the first paint, so a dark-mode boot isn't framed in white.
  display.setDarkBorder(SETTINGS.darkMode != 0);
  BOOT_PHASE("settings.json");
  APP_STATE.loadFromFile();
  // RECENT_BOOKS loads itself on first use (Home, Library); nothing at boot needs it.
  KOREADER_STORE.loadFromFile();
  UITheme::getInstance().reload();
  BOOT_PHASE("state/recents/i18n");
  // Frontlight (X4 Pro): restore the saved brightness/warmth now that settings
  // are loaded. No-op on boards without one.
  halFrontlight.begin();
  // Schedules first: a wake that lands past the end of a night window must
  // restore the daytime level before the light comes up, not flash the night
  // level and correct it a loop later. No-op until the clock is trustworthy.
  FrontlightScheduler::evaluate();
#if FREEINK_DEVICE_PICCO
  // A switch moved during sleep is applied before the light comes up and before
  // the first paint, so neither starts in the old state.
  handleSlideSwitch();
#endif
  halFrontlight.apply(SETTINGS.frontlightBrightness, SETTINGS.frontlightWarmth);
  ButtonNavigator::setMappedInputManager(mappedInputManager);
#if FREEINK_CAP_TOUCH
  mappedInputManager.setRenderer(&renderer);
#endif

  // Bluetooth HID page-turner remotes: a remote press is injected as a virtual
  // press of a physical side button, so activities see it as normal input. With
  // no learned mapping every press pages forward; a press matching the mapped
  // back-button signature pages back. The stack itself is only initialised when
  // the user enables Bluetooth.
  auto& btMgr = BluetoothHIDManager::getInstance();
  btMgr.setButtonInjector([](uint8_t buttonIndex, bool pressed) { gpio.setVirtualButtonState(buttonIndex, pressed); });
  btMgr.setReaderContextCallback([]() { return gBluetoothReaderContext; });
  // The page buttons live on side buttons that the user can swap, so resolve
  // them through the same mapping the reader uses rather than hardcoding.
  btMgr.setPageTurnButtonProvider([](bool pageForward) {
    return mappedInputManager.getPhysicalButtonIndex(pageForward ? MappedInputManager::Button::PageForward
                                                                 : MappedInputManager::Button::PageBack);
  });
  btMgr.setBondedDevice(SETTINGS.bleBondedDeviceAddr, SETTINGS.bleBondedDeviceName, SETTINGS.bleBondedDeviceAddrType);
  // The pairing screen stores the address the scan reported, which for a remote
  // using a Resolvable Private Address goes stale on the remote's own rotation
  // timer. When enable() corrects it from the bond store, persist the correction
  // so the next boot starts from the durable identity address. Guarded on a real
  // change: this must not turn into a settings write on every enable.
  btMgr.setBondedAddressUpdatedCallback([](const char* address, uint8_t addrType) {
    if (strcmp(SETTINGS.bleBondedDeviceAddr, address) == 0 && SETTINGS.bleBondedDeviceAddrType == addrType) {
      return;
    }
    strncpy(SETTINGS.bleBondedDeviceAddr, address, sizeof(SETTINGS.bleBondedDeviceAddr) - 1);
    SETTINGS.bleBondedDeviceAddr[sizeof(SETTINGS.bleBondedDeviceAddr) - 1] = '\0';
    SETTINGS.bleBondedDeviceAddrType = addrType;
    SETTINGS.saveToFile();
  });
  btMgr.setButtonMapping(SETTINGS.bleBackSigIndex, SETTINGS.bleBackSigValue, SETTINGS.bleFwdSigIndex,
                         SETTINGS.bleFwdSigValue);
  // Bluetooth starts off on every boot AND every wake from sleep. Re-arming the
  // auto-restore after a sleep brought the stack up (layout free, epub reload,
  // second page render, a ~2s blocking connect) on the X4 Pro's every power-on,
  // since there turning the device on IS a deep-sleep wake. The user's remote
  // intent lives only in the manager's RAM for the current session.

  const auto wakeupReason = gpio.getWakeupReason();
  switch (wakeupReason) {
    case HalGPIO::WakeupReason::PowerButton:
      // A power-button wake is taken at face value on every board.
      //
      // verifyPowerButtonWakeup() used to gate this, and it sleeps the device
      // again unless the button is STILL held when the check runs. That check
      // sits here, at the end of setup()'s hardware bring-up — after serial's
      // 200ms CDC settle, gpio.begin()'s fingerprint probe, the SD mount and
      // two JSON loads — so "still held" means held for one to two seconds,
      // plus up to another second of polling. On the X4 that is exactly what
      // a user feels as "I have to hold it for ages, or press it twice": the
      // second press lands inside the 1s poll window and is what actually
      // gets the device up.
      //
      // It was already dead as a duration gate — getPowerButtonDuration()
      // returns 10ms, having been cut from 400ms for this same reason — so all
      // that remained was an accidental hold gate measured in boot time, which
      // no setting describes and no user asked for.
      //
      // On the X4 Pro it was worse than unresponsive: with no battery-cut latch
      // there (GPIO13 is the display CS — see HalPowerManager::startDeepSleep)
      // a released short press read as spurious, the sleep it triggered was
      // answered by another cold POWERON, and the device booted on USB while
      // appearing dead on battery.
      //
      // Reinstating an anti-pocket-wake guard needs a hold gate that survives
      // to the check — latch the press in HalGPIO at boot, do not re-read the
      // pin once bring-up has already burned the hold time.
      LOG_DBG("MAIN", "Wakeup reason: power button; taken as intentional");
      break;
    case HalGPIO::WakeupReason::AfterUSBPower:
      // If USB power caused a cold boot, go back to sleep
      LOG_DBG("MAIN", "Wakeup reason: After USB Power");
#if !FREEINK_DEVICE_PICCO && !FREEINK_DEVICE_EEGO_A4
      powerManager.startDeepSleep(gpio);
#endif
      // EEGO A4: its post-flash reset reads as POWERON over native USB, so a
      // flash would be taken for a USB-power cold boot and sleep (upstream
      // CrossPoint main.cpp, AfterUSBPower).
      // Picco: chargeWhileAsleepIfPluggedIn() below, once the display is up,
      // keeps the sleep screen with a charge strip instead.
      break;
    case HalGPIO::WakeupReason::AfterFlash:
      // After flashing, just proceed to boot
    case HalGPIO::WakeupReason::Other:
    default:
      break;
  }

  // Recovery firmware mode: hold a side button together with the power button at boot to skip
  // directly to the SD-card firmware update screen. Useful on devices where USB flashing has been
  // locked down (e.g. recent X3 firmware).
  //
  // The C3 boards (X3/X4) use Up. The S3 boards (X4 Pro, X4C) wire Up to GPIO0, the ESP32-S3
  // boot strap, so holding it at reset lands in the ROM bootloader instead; they use the
  // non-strap Down key, matching upstream CrossPoint 2.0 and CrossInk.
  bool recoveryFirmwareMode = false;
#if FREEINK_MCU_S3
  constexpr auto recoveryButton = HalGPIO::BTN_DOWN;
  constexpr const char* recoveryButtonName = "DOWN";
#else
  constexpr auto recoveryButton = HalGPIO::BTN_UP;
  constexpr const char* recoveryButtonName = "UP";
#endif
  // Not on a single-slot partition table (a Picco still on Onyx's stock layout).
  if (firmware_flash::canSelfUpdate() && wakeupReason == HalGPIO::WakeupReason::PowerButton) {
    // This window sits between the wake gesture and the first paint, so every millisecond
    // here is dead time on a dark screen: the 500 ms it used to spend was ~15% of the time
    // to the logo, to answer one yes/no question (Witchhunt measured 501 -> 61 ms on the X4).
    //
    // The combo itself is read from fresh ADC samples (HalGPIO::isHeldNow), which need no
    // warm-up. This loop only primes the cache that isPressed() reads, because the "hold
    // Back at boot to skip resuming the reader" check further down consumes that cache and
    // nothing calls update() in between. The 5 ms debounce needs two agreeing samples, so a
    // handful of passes is enough; the half-second was never backed by a HalGPIO contract.
    const unsigned long primeStart = millis();
    while (millis() - primeStart < 60) {
      gpio.update();
      delay(10);
    }
#ifdef SIMULATOR
    const bool recoveryHeld = gpio.isPressed(recoveryButton);
#else
    const bool recoveryHeld = gpio.isHeldNow(recoveryButton);
#endif
    if (recoveryHeld) {
      recoveryFirmwareMode = true;
      LOG_INF("MAIN", "Recovery firmware mode (%s + POWER held at boot)", recoveryButtonName);
    }
  }
  BOOT_PHASE("bt cfg + btn settle");

  // First serial output only here to avoid timing inconsistencies for power button press duration verification
  LOG_DBG("MAIN", "Starting CrossPoint version " CROSSPOINT_VERSION);

  setupDisplayAndFonts(/*seamless=*/!APP_STATE.showBootScreen);
#if FREEINK_DEVICE_PICCO
  // Plugged in while asleep: charge with the sleep screen up instead of booting.
  // Before the owed-drive restore, so a 16-level sleep screen stays untouched.
  chargeWhileAsleepIfPluggedIn();
  // Before the first frame: a 16-level sleep screen's drive, carried across
  // the sleep, is given back by that frame.
  SleepGray16::restoreOwedDrive();
#endif
  // setupDisplayAndFonts() keeps its own phase clock; re-base ours so the boot
  // screen below is measured from where it actually returned.
  phaseStartMs = millis();

  // Where a non-silent boot routes once the screen is up. One predicate, used both for the
  // boot presentation just below and for the routing further down, so the two cannot disagree.
  const bool resumeReaderAtBoot = !isSilentReboot && !recoveryFirmwareMode && !HalSystem::isRebootFromPanic() &&
                                  !APP_STATE.openEpubPath.empty() && APP_STATE.lastSleepFromReader &&
                                  !mappedInputManager.isPressed(MappedInputManager::Button::Back) &&
                                  !ReaderBootGuard::armed();
  // Waking straight back into the book: paint NOTHING before the page. The panel is bistable,
  // so it still physically shows the sleep screen, and HalDisplay::begin() has just armed a
  // full resync (the X3's driver arms its mandatory full syncs on its own). Whichever frame
  // paints first consumes that expensive sync -- ~2.3 s on the X3 -- and a splash spends it on
  // a throwaway image and makes the page pay a second refresh on top. Letting the page itself
  // consume it removes one whole refresh from the wake (Witchhunt: X3 page on panel ~5.2 ->
  // ~4.7 s, X4 3.9 s instead of 6.8 s with the release wait below also gone). The trade: for
  // the time the book takes to open there is no on-screen acknowledgement of the wake press.
  //
  // Not after a flash (the logo is useful feedback there; the stale state would otherwise
  // route into the book with no logo).
  //
  // HARDWARE CHECK (Picco): the 16-level owed drive restored above is now handed back by the
  // page's first frame instead of the splash (both go through Ssd2677Driver::display, whose
  // exitGray16 runs the imported balance). Confirm the first page after a wake is clean in
  // both text modes and that the sleep cover leaves no ghost; if not, build with
  // -DCROSSPOINT_SILENT_READER_RESUME=0.
  //
  // HARDWARE CHECK (X3): Uc8253X3Driver::begin() arms TWO mandatory full syncs, the second
  // with a conditioning pass. The splash used to take the first and the page the second; now
  // the page takes the first and the FIRST PAGE TURN after a wake takes the second (a full
  // sync instead of FAST). Confirm that turn renders cleanly and that the wake-to-page time
  // drops by a full refresh; if the slow first turn is unacceptable, the SDK must arm one
  // sync (Witchhunt's does), or build with -DCROSSPOINT_SILENT_READER_RESUME=0.
  // HARDWARE CHECK (X4 family): the first paint must be a clean full flash, not the page
  // composited over the sleep screen (that is what the armed resync is for).
  const bool silentReaderResume = CROSSPOINT_SILENT_READER_RESUME && !SETTINGS.bootSplashOnWake && resumeReaderAtBoot &&
                                  wakeupReason != HalGPIO::WakeupReason::AfterFlash;
  if (!isSilentReboot) {
    if (APP_STATE.showBootScreen) {
      if (silentReaderResume) {
        LOG_DBG("MAIN", "Reader resume: no boot screen, the page takes the first refresh");
      } else {
        activityManager.goToBoot();
      }
    } else if (loadSleepFrameBuffer()) {
      // Seamless wake: buffer restored, replace moon icon with loading icon
      const auto pageHeight = renderer.getScreenHeight();
      renderer.drawImage(LoadingIcon, 0, pageHeight - LOADINGICON_HEIGHT, LOADINGICON_WIDTH, LOADINGICON_HEIGHT);
      renderer.displayBuffer(HalDisplay::HALF_REFRESH);
      APP_STATE.showBootScreen = true;
      APP_STATE.saveToFile();
    } else {
      // Frame buffer file missing — fall back to normal boot screen
      APP_STATE.showBootScreen = true;
      APP_STATE.saveToFile();
      activityManager.goToBoot();
    }
  } else {
    // The panel physically kept the pre-restart screen (e.g. the web server page)
    // through ESP.restart(), and the driver's implicit cold-start clean is only the
    // stock single-pass HALF — high-contrast content ghosts through it. Wipe with
    // the multi-flash FULL waveform so the destination paints on a clean panel.
    renderer.clearScreen();
    renderer.displayBuffer(HalDisplay::FULL_REFRESH);
  }
  BOOT_PHASE("boot screen");

  // Resuming a book: the store loads when the reader starts its session, after the first
  // page is on the panel (EpubReaderActivity::loop), so its ~250 ms (30 books on the
  // 2026-12-01 Picco trace) no longer sit between the wake press and the page. Every other
  // route needs it before its first screen (Home's stats themes, the sleep screen).
  if (!resumeReaderAtBoot) READING_STATS.ensureLoaded();
  BOOT_PHASE("reading stats");
  BF_TOKEN_STORE.loadFromFile();
  HC_TOKEN_STORE.loadFromFile();
#if CROSSPOINT_SD_PLUGINS
  // Plugin event subscriptions (a few small device.json reads; nothing when
  // the Plugins setting is off), so reader tracking is armed from the first page.
  pluginevents::refreshSubscriptions();
#endif

  // Silent NTP attempt against the last-connected WiFi network, on a background
  // task — non-blocking. Up to 3 SNTP retries, ~10s worst case, no UI shown.
  // If it succeeds, the header date "?" disappears and any reading recorded
  // during this boot lands on the correct calendar day.
  WifiTimeSync::startSilentBootAttempt();

  if (recoveryFirmwareMode) {
    // Skip normal home/reader routing: jump straight into the SD firmware picker.
    activityManager.replaceActivity(
        std::make_unique<SdFirmwareUpdateActivity>(renderer, mappedInputManager, /*recoveryMode=*/true));
  } else if (HalSystem::isRebootFromPanic()) {
    // If we rebooted from a panic, go to crash report screen to show the panic info
    activityManager.goToCrashReport();
  } else if (isSilentReboot && snapshotTarget == SILENT_REBOOT_TARGET_READER && !APP_STATE.openEpubPath.empty()) {
    // Back from a sync's (or other WiFi use's) silent restart: the position was
    // just settled, so Sync on Open would only fetch it again.
    APP_STATE.skipOpenPull = true;
    activityManager.goToReader(APP_STATE.openEpubPath);
  } else if (isSilentReboot && snapshotTarget == SILENT_REBOOT_TARGET_SETTINGS) {
    // Back out of the WiFi rows and the user is where they left off, not on Home.
    activityManager.goToSettings();
  } else if (isSilentReboot) {
    // target == home (or reader with no open book): land on home — don't fall
    // through to the sleep-wake "resume reader" logic, which fires on stale
    // openEpubPath + lastSleepFromReader from a prior session.
    activityManager.goHome();
  } else if (!resumeReaderAtBoot) {
    // Boot to home screen if no book is open, last sleep was not from reader, back button is held, or reader activity
    // crashed (ReaderBootGuard still armed) -- see the predicate above the boot screen.
    activityManager.goHome();
  } else {
    // Boot-loop guard: armed in RTC memory, cleared by the reader's clean exit, so a book
    // that takes the firmware down routes the next boot to Home. It used to be a state.json
    // field, which cost a card write here on every wake (~140 ms on the Picco) and a second
    // one when the reader restored the path this had just cleared.
    ReaderBootGuard::arm();
    // quietOpen: the splash (or, on a silent resume, the sleep screen) is already the
    // loading feedback; the reader's late popup would only add a panel refresh.
    activityManager.goToReader(APP_STATE.openEpubPath, /*quietOpen=*/true);
  }

  BOOT_PHASE("routing");

  // The wake press is usually STILL HELD here, and nothing on screen tells the user the
  // gesture was accepted, so they keep holding "to be sure". setup() used to block on its
  // release, which charged the user's hold straight to the boot (Witchhunt measured 1.3-3.0 s
  // of waiting on long-hold wakes). Arm HalGPIO's latch instead: POWER stays hidden from
  // activities and from loop()'s hold-to-sleep timer until the pin has read released for
  // 200 ms, so the leftover press, its release and the release bounce reach nobody.
  // Skipped on a silent reboot: the firmware triggered it, nothing is held.
  if (!isSilentReboot) gpio.suppressPowerUntilReleased();
  allowSleepAt = millis() + 2000;
  BOOT_PHASE("power latch");

  // This is boot up to the BOOT SCREEN, not to a usable screen. goToBoot() ran
  // its onEnter() inline (replaceActivity() only defers when there is already a
  // current activity), but the goHome()/goToReader() that follows it is queued
  // and does not enter until the first loop() pass. Home's cover work, and a
  // resumed book's metadata load and per-spine page scan, all land after this
  // line — see the timings in ReaderActivity::loadEpub and
  // EpubReaderActivity::buildBookPageCache. On a silent reader resume there was
  // no boot screen, so the reader entered inline above and its load is inside
  // the "routing" phase.
  LOG_INF("BOOT", "=== setup() complete in %lu ms (%s) ===", millis() - t1,
          silentReaderResume ? "reader entered, page pending" : "boot screen up; first activity still to enter");

  // Baseline for the heap attribution ladder: framebuffer, fonts, settings and
  // i18n are up, no book, no radios. Every later HeapReport::logBrief tag is
  // read as a delta from this line.
  HeapReport::logBrief("boot.done");
}

#if FREEINK_DEVICE_PICCO && defined(ENABLE_SERIAL_LOG)
// Dev-only (`CMD:GRAY16TEST`): the picco-gray-cal patch grid -- levels 0..15 in
// a 4x4 grid, level-15 corner markers -- through the panel's 16-level path, so
// a photo of the reader can be measured with picco-gray-cal/host/analyze.py.
// The geometry must match that tool's (its firmware's GEOM reply).
namespace gray16test {
constexpr uint16_t W = 800, H = 480;
constexpr int GRID_X0 = 70, GRID_Y0 = 55, PATCH_W = 150, PATCH_H = 85, GAP_X = 20, GAP_Y = 10;
constexpr int FID_X = 17, FID_Y = 10, FID_SIZE = 36;
// Long enough to fetch a camera; the wait loop feeds the loop watchdog itself.
constexpr unsigned long HOLD_MS = 10UL * 60 * 1000;

uint8_t levelAt(int x, int y) {
  const bool fx = (x >= FID_X && x < FID_X + FID_SIZE) || (x >= W - FID_X - FID_SIZE && x < W - FID_X);
  const bool fy = (y >= FID_Y && y < FID_Y + FID_SIZE) || (y >= H - FID_Y - FID_SIZE && y < H - FID_Y);
  if (fx && fy) return 15;
  const int gx = x - GRID_X0, gy = y - GRID_Y0;
  if (gx < 0 || gy < 0) return 0;
  const int col = gx / (PATCH_W + GAP_X), row = gy / (PATCH_H + GAP_Y);
  if (col >= 4 || row >= 4) return 0;
  if (gx - col * (PATCH_W + GAP_X) >= PATCH_W || gy - row * (PATCH_H + GAP_Y) >= PATCH_H) return 0;
  return static_cast<uint8_t>(row * 4 + col);
}

// The levels buffer for a test page, or nullptr (logged) when the 16-level path
// or the expected panel is missing. 192 KB: too big for internal RAM, so PSRAM;
// showAndHold() frees it right after the refresh (the driver keeps its own copy
// for the exit balance).
uint8_t* allocLevels() {
  if (!display.supportsGray16Image()) {
    LOG_ERR("G16", "16-level path unavailable (panel, or inverted output)");
    return nullptr;
  }
  if (display.getDisplayWidth() != W || display.getDisplayHeight() != H) {
    LOG_ERR("G16", "test pages are for %ux%u, panel is %ux%u", W, H, display.getDisplayWidth(),
            display.getDisplayHeight());
    return nullptr;
  }
  constexpr size_t bytes = static_cast<size_t>(W / 2) * H;
  auto* levels = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!levels) LOG_ERR("G16", "malloc failed: %u bytes", static_cast<unsigned>(bytes));
  return levels;
}

// Show `levels` (freed here), then hold it for a photo: nothing else may refresh
// the panel until a key, touch or serial line, or HOLD_MS.
void showAndHold(uint8_t* levels, bool fast = false) {
  RenderLock lock;  // the activity render task must not draw over it
  const unsigned long t0 = millis();
  const bool ok = display.displayGray16Image(levels, fast ? HalDisplay::FAST_REFRESH : HalDisplay::HALF_REFRESH, true);
  free(levels);
  levels = nullptr;
  if (!ok) {
    LOG_ERR("G16", "displayGray16Image refused");
    return;
  }
  LOG_INF("G16", "16-level grid shown in %lu ms; any key, touch or serial line returns (max %lu s)", millis() - t0,
          HOLD_MS / 1000);
  const unsigned long holdStart = millis();
  while (millis() - holdStart < HOLD_MS) {
    esp_task_wdt_reset();
    delay(20);
    gpio.update();
    if (gpio.wasAnyPressed() || gpio.wasTouchActivity() || logSerial.available() > 0) break;
  }
  while (logSerial.available() > 0) logSerial.read();
  lock.unlock();
  activityManager.requestUpdate();  // the redraw gives the drive back and clears (Ssd2677Driver::exitGray16)
  LOG_INF("G16", "returned after %lu s", (millis() - holdStart) / 1000);
}

// Page B of the turn test: patch i shows level 15 - i; page and markers as on A.
uint8_t turnLevelAt(int x, int y) {
  const int gx = x - GRID_X0, gy = y - GRID_Y0;
  if (gx >= 0 && gy >= 0) {
    const int col = gx / (PATCH_W + GAP_X), row = gy / (PATCH_H + GAP_Y);
    if (col < 4 && row < 4 && gx - col * (PATCH_W + GAP_X) < PATCH_W && gy - row * (PATCH_H + GAP_Y) < PATCH_H)
      return static_cast<uint8_t>(15 - (row * 4 + col));
  }
  return levelAt(x, y);
}

void run() {
  uint8_t* levels = allocLevels();
  if (!levels) return;
  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; x += 2) {
      levels[y * (W / 2) + x / 2] = static_cast<uint8_t>(levelAt(x, y) << 4 | levelAt(x + 1, y));
    }
  }
  showAndHold(levels);
}

// `CMD:GRAY16TURN [turns]`: page A (the grid, patch i = level i) drawn clean,
// then `turns` fast turns -- one dissolve each, no full clears -- alternating B
// (patch i = level 15 - i) and A, the last one held for a photo. Every B patch
// sits on a different A level, so drift and ghosting show per patch; an odd
// count ends on B. The erase dose comes from GRAY16PASSES.
void turn(const String& arg) {
  const long turns = arg.isEmpty() ? 1 : arg.toInt();
  if (turns < 1 || turns > 30) {
    LOG_ERR("G16", "turns must be 1..30");
    return;
  }
  if (!display.setGray16Turn(255)) {
    LOG_ERR("G16", "setGray16Turn refused");
    return;
  }
  uint8_t* levels = allocLevels();
  if (!levels) return;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; x += 2)
      levels[y * (W / 2) + x / 2] = static_cast<uint8_t>(levelAt(x, y) << 4 | levelAt(x + 1, y));
  {
    RenderLock lock;
    const unsigned long t0 = millis();
    if (!display.displayGray16Image(levels, HalDisplay::HALF_REFRESH, true)) {
      LOG_ERR("G16", "page A refused");
      free(levels);
      return;
    }
    LOG_INF("G16", "turn test: page A shown in %lu ms", millis() - t0);
  }
  auto fill = [&](bool pageB) {
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; x += 2)
        levels[y * (W / 2) + x / 2] = pageB ? static_cast<uint8_t>(turnLevelAt(x, y) << 4 | turnLevelAt(x + 1, y))
                                            : static_cast<uint8_t>(levelAt(x, y) << 4 | levelAt(x + 1, y));
  };
  // All but the last turn, about a page-reading pause apart (shortened).
  for (long t = 1; t < turns; ++t) {
    delay(1500);
    fill(t % 2 == 1);
    RenderLock lock;
    const unsigned long t0 = millis();
    display.displayGray16Image(levels, HalDisplay::FAST_REFRESH, true);
    LOG_INF("G16", "turn %ld/%ld in %lu ms", t, turns, millis() - t0);
    esp_task_wdt_reset();
  }
  delay(1500);
  fill(turns % 2 == 1);
  showAndHold(levels, true);
  display.setGray16Turn(0);
}

// `CMD:GRAY16PASSES b1,b2,b3 w1,w2,w3 erase`: coarse-black and pull-back doses
// and the fast-turn erase, in frames.
void passes(const String& args) {
  long v[7];
  int n = 0, pos = 0;
  while (n < 7 && pos <= static_cast<int>(args.length())) {
    int end = pos;
    while (end < static_cast<int>(args.length()) && args[end] != ',' && args[end] != ' ') ++end;
    if (end == pos) {
      ++pos;
      continue;
    }
    v[n++] = args.substring(pos, end).toInt();
    pos = end + 1;
  }
  if (n != 7) {
    LOG_ERR("G16", "want b1,b2,b3 w1,w2,w3 erase");
    return;
  }
  const uint8_t black[3] = {static_cast<uint8_t>(v[0]), static_cast<uint8_t>(v[1]), static_cast<uint8_t>(v[2])};
  const uint8_t white[3] = {static_cast<uint8_t>(v[3]), static_cast<uint8_t>(v[4]), static_cast<uint8_t>(v[5])};
  RenderLock lock;
  // New doses are checked against the loaded level paths; an all-white table
  // is valid with any doses, and the GRAY16CELLS that follows replaces it.
  static constexpr uint8_t allWhite[16][3] = {};
  display.setGray16Levels(allWhite);
  if (!display.setGray16Passes(black, white, static_cast<uint8_t>(v[6]))) {
    LOG_ERR("G16", "setGray16Passes refused (doses 1..63, erase 0..63, and every level path must still net 0..39)");
    return;
  }
  LOG_INF("G16", "passes: black %ld/%ld/%ld white %ld/%ld/%ld erase %ld", v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
}

// Measured L* of the driver's default levels (photos of this reader,
// picco-gray-cal design-reader-final.json), for mapping glyph coverage.
constexpr float LEVEL_LSTAR[16] = {101.2f, 98.0f, 94.0f, 89.5f, 84.3f, 79.5f, 74.6f, 68.5f,
                                   64.3f,  59.2f, 54.6f, 50.6f, 47.3f, 42.0f, 37.7f, 31.8f};

// `CMD:GRAY16TEXT [path]`: the same paragraph anti-aliased with 16, 4 and 2
// levels, from a .ttf/.otf (default: the first in /fonts). See Gray16TextDemo.
void text(const String& path) {
  uint8_t* levels = allocLevels();
  if (!levels) return;
  if (!gray16demo::render(levels, W, H, path.isEmpty() ? nullptr : path.c_str(), LEVEL_LSTAR)) {
    free(levels);
    return;
  }
  showAndHold(levels);
}

// `CMD:GRAY16CELLS bi,wi,d ...`: 15 paths for patches 1..15 (patch 0 and the
// page stay white) as dose indices -- black 0..3, white 0..3 into the doses set
// by GRAY16PASSES, deep 0/1 -- loaded into the driver's level table and shown,
// so picco-gray-cal can measure the reader's own refresh form.
void cells(const String& args) {
  uint8_t paths[16][3] = {{0, 0, 0}};
  int n = 0;
  int pos = 0;
  while (pos < static_cast<int>(args.length()) && n < 15) {
    while (pos < static_cast<int>(args.length()) && args[pos] == ' ') ++pos;
    const int end = args.indexOf(' ', pos);
    const String tok = args.substring(pos, end < 0 ? args.length() : end);
    pos = end < 0 ? args.length() : end;
    if (tok.isEmpty()) break;
    const int c1 = tok.indexOf(','), c2 = c1 < 0 ? -1 : tok.indexOf(',', c1 + 1);
    if (c1 < 0 || c2 < 0) {
      LOG_ERR("G16", "bad cell '%s' (want bi,wi,d)", tok.c_str());
      return;
    }
    const long bi = tok.substring(0, c1).toInt(), wi = tok.substring(c1 + 1, c2).toInt(),
               d = tok.substring(c2 + 1).toInt();
    if (bi < 0 || bi > 3 || wi < 0 || wi > 3 || d < 0 || d > 1) {
      LOG_ERR("G16", "cell %d out of range: %ld,%ld,%ld (indices 0..3, 0..3, 0/1)", n + 1, bi, wi, d);
      return;
    }
    paths[n + 1][0] = static_cast<uint8_t>(bi);
    paths[n + 1][1] = static_cast<uint8_t>(wi);
    paths[n + 1][2] = static_cast<uint8_t>(d);
    ++n;
  }
  if (n != 15) {
    LOG_ERR("G16", "need 15 cells, got %d", n);
    return;
  }
  {
    RenderLock lock;
    if (!display.setGray16Levels(paths)) {
      LOG_ERR("G16", "setGray16Levels refused (a path nets outside 0..39 frames with the current doses)");
      return;
    }
  }
  LOG_INF("G16", "level table loaded");
  run();
}
// `CMD:TEXT16GRID [softPull]`: the level grid (patch i = level i) drawn
// through the reader's 16-level text turn: a first page with the patches
// permuted (patch i on level 15 - i), then the grid as a page turn -- one
// cross-dissolve from that page, then the coarse and pull passes -- held for
// a photo. softPull, if given, sets the in-turn pull-back on the soft level
// first (frames; 0 = off). picco-gray-cal measures the post-turn tones.
void textGrid(const String& arg) {
  if (!arg.isEmpty()) {
    const long n = arg.toInt();
    if (n < 0 || n > 63 || !display.setGray16TextSoftPull(static_cast<uint8_t>(n))) {
      LOG_ERR("G16", "soft pull %ld refused", n);
      return;
    }
  }
  uint8_t* levels = allocLevels();
  if (!levels) return;
  // Base and soft planes, 2 x 48 KB: PSRAM, freed below.
  auto* planes = static_cast<uint8_t*>(heap_caps_malloc(2 * (W / 8) * H, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!planes) {
    LOG_ERR("G16", "malloc failed: text planes");
    free(levels);
    return;
  }
  uint8_t* const base = planes;
  uint8_t* const soft = planes + (W / 8) * H;
  display.setGray16Turn(255);  // the second page must be a dissolve turn
  const uint16_t deepLevels = display.gray16DeepLevels();
  const int softLevel = display.gray16TextSoftLevel();
  auto draw = [&](const bool permuted) {
    memset(planes, 0xFF, 2 * (W / 8) * H);
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        const uint8_t l = permuted ? turnLevelAt(x, y) : levelAt(x, y);
        uint8_t& b = levels[y * (W / 2) + x / 2];
        b = (x & 1) ? static_cast<uint8_t>((b & 0xF0) | l) : static_cast<uint8_t>((b & 0x0F) | l << 4);
        const uint8_t bit = static_cast<uint8_t>(0x80 >> (x & 7));
        if ((deepLevels >> l) & 1) base[y * (W / 8) + x / 8] &= static_cast<uint8_t>(~bit);
        if (l == softLevel) soft[y * (W / 8) + x / 8] &= static_cast<uint8_t>(~bit);
      }
    const unsigned long t0 = millis();
    if (!display.beginGray16Text(base, soft)) return false;
    display.finishGray16Text(levels, true);
    LOG_INF("G16", "text page in %lu ms", millis() - t0);
    return true;
  };
  RenderLock lock;
  bool ok = draw(true);
  if (ok) {
    delay(1500);
    esp_task_wdt_reset();
    ok = draw(false);
  }
  free(planes);
  free(levels);
  display.setGray16Turn(static_cast<uint8_t>(std::max(1, SETTINGS.getRefreshFrequency() - 1)));
  if (!ok) {
    LOG_ERR("G16", "beginGray16Text refused");
    return;
  }
  LOG_INF("G16", "16-level grid shown (text turn); any key, touch or serial line returns (max %lu s)", HOLD_MS / 1000);
  const unsigned long holdStart = millis();
  while (millis() - holdStart < HOLD_MS) {
    esp_task_wdt_reset();
    delay(20);
    gpio.update();
    if (gpio.wasAnyPressed() || gpio.wasTouchActivity() || logSerial.available() > 0) break;
  }
  while (logSerial.available() > 0) logSerial.read();
  lock.unlock();
  activityManager.requestUpdate();
  LOG_INF("G16", "returned after %lu s", (millis() - holdStart) / 1000);
}
}  // namespace gray16test
#endif

// A button that is DOWN raises no press or release edge, so to an edge-only check a
// held finger reads as an idle device: holds past HalPowerManager::IDLE_POWER_SAVING_MS
// (a page-edge drag, a long chord, keyboard repeat) ran at the idle clock. Level check.
static bool anyButtonHeld() {
#ifdef SIMULATOR
  // The simulator's HalGPIO shim has no isAnyPressed(); same answer, per button.
  for (uint8_t buttonIndex = 0; buttonIndex <= HalGPIO::BTN_POWER; ++buttonIndex) {
    if (gpio.isPressed(buttonIndex)) return true;
  }
  return false;
#else
  return gpio.isAnyPressed();
#endif
}

#if FREEINK_CAP_TOUCH
// Runs an Edge Swipe Action (CrossPointSettings::EDGE_SWIPE_ACTION) other than
// Back, which MappedInputManager injects as a press. `edge` is the
// READER_SWIPE_EDGE_* slot it came from, so the light panel hangs from it.
static void runEdgeSwipeAction(const uint8_t action, const uint8_t edge) {
  using S = CrossPointSettings;
  switch (action) {
    case S::EDGE_ACTION_HOME:
      if (!activityManager.isAtHome()) activityManager.goHome();
      break;
    case S::EDGE_ACTION_FILE_BROWSER:
      activityManager.goToFileBrowser();
      break;
    case S::EDGE_ACTION_STATS:
      activityManager.goToStats();
      break;
#if FREEINK_CAP_FRONTLIGHT
    case S::EDGE_ACTION_LIGHT_PANEL:
      activityManager.pushActivity(std::make_unique<FrontlightPanelActivity>(
          renderer, mappedInputManager, /*readerActions=*/false, panelAnchorForSwipe(edge)));
      break;
    case S::EDGE_ACTION_TOGGLE_FRONTLIGHT:
      FrontlightToggle::toggle();
      break;
#endif
    case S::EDGE_ACTION_DARK_MODE:
      FrontlightScheduler::setDarkMode(SETTINGS.darkMode ? 0 : 1);  // arms the full refresh
      SETTINGS.saveToFile();
      activityManager.requestUpdate();
      break;
    case S::EDGE_ACTION_REFRESH:
      display.requestResync(1);
      activityManager.requestUpdate();
      break;
    default:
      break;
  }
}
#endif

#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
// Edge light drag (SETTINGS.edgeLightGestures): turns the finger's vertical
// travel into a live brightness / warmth level, applied as a PWM duty change on
// every sample; EdgeLightIndicatorActivity shows the level on screen.
// The level is relative to where it stood when the drag engaged, so a drag
// nudges it rather than jumping to the finger's position. Settings are written
// once, on release, and only if the level moved (SPIFFS write throttling).
// Loop task only; state is static because one finger means one drag at a time.
static void applyEdgeLightDrag() {
  // Three quarters of the screen height takes the level across its whole
  // 0-100 range, so a full sweep fits in one comfortable thumb stroke.
  static constexpr int FULL_RANGE_NUM = 3;
  static constexpr int FULL_RANGE_DEN = 4;
  static bool active = false;
  static uint8_t base = 0;

  int travel = 0;
  int span = 0;
  bool released = false;
  const MappedInputManager::EdgeLightDrag drag = mappedInputManager.edgeLightDrag(travel, span, released);
  if (drag == MappedInputManager::EdgeLightDrag::None) {
    active = false;
    return;
  }

  const bool isBrightness = drag == MappedInputManager::EdgeLightDrag::Brightness;
  uint8_t& level = isBrightness ? SETTINGS.frontlightBrightness : SETTINGS.frontlightWarmth;
  if (!active) {
    active = true;
    base = level;
    // The card on that edge shows the level while the finger is down and
    // closes itself on release (EdgeLightIndicatorActivity).
    if (!released) {
      activityManager.pushActivity(
          std::make_unique<EdgeLightIndicatorActivity>(renderer, mappedInputManager, !isBrightness));
    }
  }

  const int fullRangePx = std::max(1, span * FULL_RANGE_NUM / FULL_RANGE_DEN);
  const int want = std::clamp(static_cast<int>(base) + travel * 100 / fullRangePx, 0, 100);
  if (want != level) {
    level = static_cast<uint8_t>(want);
    halFrontlight.apply(SETTINGS.frontlightBrightness, SETTINGS.frontlightWarmth);
  }

  if (released) {
    active = false;
    LOG_DBG("FLIGHT", "Edge drag set %s %u -> %u", isBrightness ? "brightness" : "warmth", base, level);
    // saveToFile() also captures frontlightLastBrightness for the light toggle.
    if (level != base) SETTINGS.saveToFile();
  }
}
#endif

#if FREEINK_MCU_C3 && !defined(SIMULATOR)
// X3 (UC8253): the driver keeps the panel's booster up after every refresh unless the
// caller asked for turnOff (Uc8253X3Driver::display), so a static page holds the HV
// rails for as long as the device sits idle. Drop them once the user has been idle for
// PANEL_IDLE_POWER_OFF_MS, and again after each frame drawn while it stays idle (a
// Home clock tick). Controller RAM survives POF, so the next refresh keeps its
// differential baseline and FAST mode; it pays the PON ramp, ~130 ms measured by
// Witchhunt, which is why the window is two minutes and not the S3 block's three
// seconds: a pause between pages must not cost every turn after it. Never waits for
// the render task (Try lock) and never while a frame may still be going out. Power,
// not speed. Loop task only.
static void powerOffX3PanelWhenIdle(const unsigned long lastActivityMs) {
  static constexpr unsigned long PANEL_IDLE_POWER_OFF_MS = 120UL * 1000UL;
  static constexpr unsigned long PANEL_SETTLE_MS = 2000;
  static unsigned long offAfterRefreshMs = 0;
  static unsigned long offAfterActivityMs = 0;
  static bool off = false;
  if (!gpio.deviceIsX3()) return;
  if (millis() - lastActivityMs < PANEL_IDLE_POWER_OFF_MS) return;
  if (display.msSinceLastRefresh() < PANEL_SETTLE_MS) return;
  const unsigned long refreshMs = display.lastRefreshMs();
  if (off && offAfterRefreshMs == refreshMs && offAfterActivityMs == lastActivityMs) return;
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return;
  display.powerOffBetweenFrames();
  offAfterRefreshMs = refreshMs;
  offAfterActivityMs = lastActivityMs;
  off = true;
}
#endif

void loop() {
  static unsigned long maxLoopDuration = 0;
  const unsigned long loopStartTime = millis();
  static unsigned long lastMemPrint = 0;

#if FREEINK_CAP_TOUCH
  // Activities that own touch input (the readers' tap zones, the keyboard's
  // tap hit-testing) opt out of the global tap-anywhere-is-Confirm
  // convenience; every other screen — including the reader's own menus — gets
  // it.
  const bool activityOwnsTouch = activityManager.consumesTouchInput();
  // Full Touch mode: converted screens hit-test taps against their drawn UI,
  // so the tap injection is disabled for them too. One-frame lag on modal
  // open/close is safe: the contact that opens a modal is suppressed by the
  // opener.
  const bool directTouch = CrossPointSettings::FULL_TOUCH_UI && activityManager.handlesDirectTouch();
  mappedInputManager.setTapActsAsConfirm(!activityOwnsTouch && !directTouch);
  // Full Touch injects no plain swipe (Back is an Edge Swipe Action) everywhere except
  // the actual reading screens, whose swipe/tap actions the user configures
  // explicitly in Reader Controls. Those are the activities that are BOTH
  // isReaderActivity AND consumesTouchInput — reader sub-screens (menu,
  // chapters, bookmarks) claim reader status only for the Bluetooth lifecycle
  // and are plain UI, so the no-injection rule applies to them like any other
  // screen. The up/down/right swipes on those screens are recorded rather than
  // injected: lists that actually paginate turn a page with up/down
  // (TouchListNav::pageSwipe) and the tabbed screens take the next tab from
  // right (TouchListNav::tabSwipeNext).
  const bool onReadingScreen = activityManager.isReaderActivity() && activityOwnsTouch;
  mappedInputManager.setSwipesBackOnly(CrossPointSettings::FULL_TOUCH_UI && !onReadingScreen);
  mappedInputManager.setSwipesIgnored(activityManager.ownsSwipes());
  mappedInputManager.setConfirmSwipeIgnored(onReadingScreen);
  mappedInputManager.setPageSwipesIgnored(onReadingScreen && SETTINGS.disablePageTurnGestures);
  mappedInputManager.setReaderSwipeBindings(onReadingScreen && activityManager.dispatchesReaderSwipes());
  // Look Up & Highlight: a drag on the text highlights, so plain swipes are off
  // on the reading page. Edge swipes are untouched (Back must stay reachable).
  mappedInputManager.setPlainSwipesIgnored(onReadingScreen && activityManager.dragsHighlight());
  // Edge Swipe Actions (Back included) everywhere but the screens that track
  // the finger themselves and the light panel.
  mappedInputManager.setEdgeSwipeActions(!activityManager.blocksEdgeGestures());
  mappedInputManager.setEdgeSwipeBackOnly(SETTINGS.disableEdgeGestures);
  // Edge light drag: every screen but those that track the finger themselves
  // (and the light panel), and only the sides this board can drive (warmth
  // needs the second PWM channel).
  {
    const bool edgeLight = SETTINGS.edgeLightGestures && !SETTINGS.disableEdgeGestures && halFrontlight.present() &&
                           !activityManager.blocksEdgeGestures();
    mappedInputManager.setEdgeLightDrag(edgeLight, edgeLight && halFrontlight.hasWarmth());
  }
  // Only the reading screen has a double-tap action, so only it pays the
  // double-tap wait on a single tap -- and not even there with None bound.
  mappedInputManager.setHomeKeyDoubleTap(onReadingScreen &&
                                         SETTINGS.readerDoubleTapHome != CrossPointSettings::READER_ACTION_NONE);
#endif
  // Latches buttons (gpio.update()) and, on X4 Pro, classifies touch swipes
  // into synthesized button presses.
  mappedInputManager.update();

  // Hold-to-sleep needs a POWER press that BEGAN after boot. Boot no longer waits for
  // the wake press to be released, so without this a wake held past allowSleepAt would
  // read as a sleep gesture. HalGPIO's boot latch hides the wake press until it has
  // been released for 200 ms, so its edge can never set this. Tracked here, before
  // any early return below, so a press edge seen on a pass that returns early still
  // counts.
  static bool powerPressFresh = false;
  if (gpio.wasPressed(HalGPIO::BTN_POWER)) powerPressFresh = true;
  if (!gpio.isPressed(HalGPIO::BTN_POWER)) powerPressFresh = false;

  if (activityManager.requiresExclusiveStorageLoop()) {
    // USB Drive handed the raw SD card to the host (ported from upstream
    // CrossPoint). Nothing else may run while its filesystem is detached: no
    // screenshots, sleep (which writes state to SD), shortcuts or navigation.
    // The activity times the handoff out and restarts, never sleeping detached.
    activityManager.loop();
    delay(activityManager.preventAutoSleep() ? 10 : 50);
    return;
  }

#if FREEINK_CAP_TOUCH
  // Home key off the reading screen is Home, on every screen including the
  // reader's own menus. (The reading screen dispatches its configurable
  // tap/double-tap/hold actions itself.) Already at Home it is a no-op rather
  // than a rebuild and repaint of the same screen.
  if (!onReadingScreen && mappedInputManager.homeKeyGesture() == MappedInputManager::HomeKeyGesture::Tap &&
      !activityManager.isAtHome() && !activityManager.handlesHomeTap()) {
    activityManager.goHome();
  }
#endif

  halTiltSensor.update(SETTINGS.tiltPageTurn, SETTINGS.orientation, activityManager.isReaderActivity(),
                       SETTINGS.tiltSensitivity);

  // X3: make sure the BQ27220 fuel gauge holds the cell's real capacity (it
  // reverts to TI's 3000 mAh default when it loses power). One short step per
  // pass until the HAL reports it is finished; every other board answers false
  // on the first call. Under the render lock so a step never overlaps the
  // themes' gauge reads, and never waited for.
  static bool gaugeCapacityPending = true;
  if (gaugeCapacityPending) {
    RenderLock lock(RenderLock::Mode::Try);
    if (lock.ownsLock()) {
      gaugeCapacityPending = powerManager.stepBatteryGaugeCapacityLoad();
    }
  }

  // Frontlight schedules: once a minute, switch the light at a window edge.
  // Boards without a light only get the dark-mode half. A slot that flips dark mode needs
  // the current screen repainted (the scheduler already armed a full refresh).
  {
    const uint8_t darkBefore = SETTINGS.darkMode;
    FrontlightScheduler::tick();
    if (SETTINGS.darkMode != darkBefore) activityManager.requestUpdate();
  }
#if FREEINK_DEVICE_PICCO
  handleSlideSwitch();
#endif

  // Bluetooth HID maintenance: inactivity timeout and bonded-remote reconnect.
  // Cheap no-ops while Bluetooth is disabled.
  gBluetoothReaderContext = activityManager.isReaderActivity();
  auto& btMgr = BluetoothHIDManager::getInstance();
  // wasTouchActivity() is compiled to false on boards without a touch panel.
  const bool physicalInputDetected = gpio.wasAnyPressed() || gpio.wasAnyReleased() || gpio.wasTouchActivity();
  // Bluetooth only runs where it's used: the reader and the Bluetooth settings
  // screen. Everywhere else the stack is shut down so its heap (and the
  // fragmentation it causes) goes back to the rest of the firmware. Autosync now
  // coexists with the remote: when a background push fires the reader tears the
  // BLE stack down for the WiFi session and auto-restores it afterwards (see
  // EpubReaderActivity::runAutosyncNow), so nothing needs to be locked out here.
  const bool bleAllowedHere = activityManager.keepsBluetoothActive();
  // The stack goes down for many reasons (leaving the reader, a section-build
  // memory pause, a WiFi sync, deep sleep). When it does, the "Bluetooth wanted"
  // session flag survives so the stack can be brought back without a manual
  // re-toggle. The restore itself lives in the reader (EpubReaderActivity, driven
  // off beginAutoRestoreAttempt()), because on the heap-tight X3 re-enabling with a
  // book open requires releasing the resident chapter layout first — something only
  // the reader can do. Here we only power the stack DOWN when it's not allowed.
  if (btMgr.isEnabled() && !bleAllowedHere) {
    // Leaving the reader/BT settings: power the stack down immediately so its
    // ~56KB is back in the heap before whatever comes next (home browsing, and
    // especially a book open with its spine/section cache builds).
    LOG_INF("MAIN", "Disabling Bluetooth (outside reader/settings)");
    btMgr.disable();
  }
  btMgr.checkAutoReconnect(physicalInputDetected);
  const bool bleRecentActivity = btMgr.isEnabled() && btMgr.hasRecentActivity();

  renderer.setFadingFix(SETTINGS.fadingFix);
  // The renderer needs to know dark mode is coming so it can exempt content
  // images from the whole-screen invert that applies it.
  renderer.setDarkMode(SETTINGS.darkMode != 0);
  // The border ring outside the framebuffer isn't inverted with the page; on
  // panels whose border follows the waveform (Picco) it would frame a dark page
  // in white.
  display.setDarkBorder(SETTINGS.darkMode != 0);
  // Suppress images whenever Bluetooth is in play — the stack being UP *or* the user
  // wanting it (auto-restore may have it momentarily down for a section build). Two
  // reasons: (1) a connected remote leaves ~10-20KB free and the JPEG decoder wants
  // ~36KB, so the decode would fail ten times per page; (2) more importantly, the
  // decode fragments the heap into the 20-30KB zone where a following BLE controller
  // init HANGS (frozen device). Gating on "wanted" means the decoder never runs while
  // a remote is in use, so the heap stays defragmented and auto-restore's enable()
  // always finds a clean contiguous block. Suppression is render-time only (layout
  // reserved the space at build time), so it neither invalidates the section cache
  // nor changes the page — the image area is simply left blank.
#if CROSSPOINT_BLE_EXCLUSIVE
  renderer.setImagesSuppressed(btMgr.isEnabled() || btMgr.isBluetoothWanted());
#else
  // Roomy board: the JPEG decoder's ~36KB is not in competition with the BLE
  // stack here, and there is no controller-init cliff to keep the heap
  // defragmented for, so book images render with a remote connected.
  renderer.setImagesSuppressed(false);
#endif

  if (Serial && millis() - lastMemPrint >= 10000) {
    LOG_INF("MEM", "Free: %d bytes, Total: %d bytes, Min Free: %d bytes, MaxAlloc: %d bytes", ESP.getFreeHeap(),
            ESP.getHeapSize(), ESP.getMinFreeHeap(), ESP.getMaxAllocHeap());
    lastMemPrint = millis();
  }

  // Handle incoming serial commands,
  // nb: we use logSerial from logging to avoid deprecation warnings
  if (logSerial.available() > 0) {
    String line = logSerial.readStringUntil('\n');
    if (line.startsWith("CMD:")) {
      String cmd = line.substring(4);
      cmd.trim();
      if (cmd == "SCREENSHOT" && renderer.isRenderable()) {
        HeapTrace::OutputLock traceLock;  // keep @HT lines out of the binary dump
        const uint32_t bufferSize = display.getBufferSize();
        logSerial.printf("SCREENSHOT_START:%d\n", bufferSize);
        uint8_t* buf = display.getFrameBuffer();
        logSerial.write(buf, bufferSize);
        logSerial.printf("SCREENSHOT_END\n");
      }
#ifdef CROSSPOINT_HEAP_TRACE
      else if (cmd.startsWith("HEAPTRACE")) {
        HeapTrace::handleCommand(cmd.length() > 10 ? cmd.c_str() + 10 : nullptr);
      }
#endif
#ifdef ENABLE_SERIAL_LOG
      // Dev-only: `CMD:BTN <BACK|CONFIRM|LEFT|RIGHT|UP|DOWN|POWER>` presses a
      // logical button through the same virtual-button overlay the BLE remote
      // uses, so a serial session can drive the UI for timing captures.
      else if (cmd.startsWith("BTN ")) {
        const String name = cmd.substring(4);
        int idx = -1;
        if (name == "BACK")
          idx = mappedInputManager.getPhysicalButtonIndex(MappedInputManager::Button::Back);
        else if (name == "CONFIRM")
          idx = mappedInputManager.getPhysicalButtonIndex(MappedInputManager::Button::Confirm);
        else if (name == "LEFT")
          idx = mappedInputManager.getPhysicalButtonIndex(MappedInputManager::Button::Left);
        else if (name == "RIGHT")
          idx = mappedInputManager.getPhysicalButtonIndex(MappedInputManager::Button::Right);
        else if (name == "UP")
          idx = HalGPIO::BTN_UP;
        else if (name == "DOWN")
          idx = HalGPIO::BTN_DOWN;
        else if (name == "POWER")
          idx = HalGPIO::BTN_POWER;
        if (idx >= 0) {
          gpio.injectButtonPress(static_cast<uint8_t>(idx));
          LOG_INF("CMD", "Injected button %s (%d)", name.c_str(), idx);
        } else {
          LOG_ERR("CMD", "Unknown button: %s", name.c_str());
        }
      }
#if FREEINK_DEVICE_PICCO
      // Dev-only: `CMD:GRAY16TEST` shows the 16-level test grid (see gray16test).
      else if (cmd == "GRAY16TEST") {
        gray16test::run();
      } else if (cmd == "TEXT16GRID" || cmd.startsWith("TEXT16GRID ")) {
        gray16test::textGrid(cmd.length() > 10 ? cmd.substring(11) : String());
      } else if (cmd.startsWith("TEXT16SOFT ")) {
        // Dev tuning: frames of the 16-level text turn's in-waveform pull-back
        // (0 = off: the pull pass does it, with the brief black flash).
        const long n = cmd.substring(11).toInt();
        RenderLock lock;
        const bool ok = n >= 0 && n <= 63 && display.setGray16TextSoftPull(static_cast<uint8_t>(n));
        LOG_INF("G16", "text soft pull %ld frames: %s", n, ok ? "set" : "refused");
        gray16test::cells(cmd.substring(12));
      } else if (cmd.startsWith("GRAY16PASSES ")) {
        gray16test::passes(cmd.substring(13));
      } else if (cmd == "GRAY16TURN" || cmd.startsWith("GRAY16TURN ")) {
        String arg = cmd.length() > 10 ? cmd.substring(11) : String();
        arg.trim();
        gray16test::turn(arg);
      } else if (cmd == "GRAY16TEXT" || cmd.startsWith("GRAY16TEXT ")) {
        String path = cmd.length() > 10 ? cmd.substring(11) : String();
        path.trim();
        gray16test::text(path);
      }
#endif
#endif
    }
  }

  // Touch counts as activity: without it a touch-only session would hit the
  // sleep timer under the user's finger (sub-threshold drags inject no press).
  // A held button counts too (anyButtonHeld): edge-only, a long press crossed the
  // idle threshold mid-hold and the action it released into ran at 10 MHz.
  const bool userInputDetected =
      gpio.wasAnyPressed() || gpio.wasAnyReleased() || anyButtonHeld() || gpio.wasTouchActivity();

#if FREEINK_DEVICE_EEGO_A4
  // The A4's panel fuzzes and shows earlier screens when left powered, so it is
  // powered down between frames on every screen, as its stock firmware and
  // upstream CrossPoint (main.cpp idleDisplayWhileAwake) do. The driver times
  // the power-off itself, 500 ms after the last refresh; this only gives it the
  // chance, and never while the render task holds the panel.
  {
    RenderLock idleLock(RenderLock::Mode::Try);
    if (idleLock.ownsLock()) display.controllerIdle();
  }
#endif

  // Check for any user activity (button press or release) or active background work
  static unsigned long lastActivityTime = millis();
  if (userInputDetected || halTiltSensor.hadActivity() || activityManager.preventAutoSleep() || bleRecentActivity) {
    lastActivityTime = millis();         // Reset inactivity timer
    powerManager.setPowerSaving(false);  // Restore normal CPU frequency on user activity
  }

  // POWER+DOWN (screenshot) and POWER+Confirm (RAM investigator) are DEFAULTS,
  // not reservations: a user who binds either grip to a custom combo gets their
  // binding instead. Only inside a reader, which is the only place a combo
  // dispatches -- everywhere else the built-in stays, so the "take a reading on
  // any screen, including mid-render states no menu can reach" property these
  // chords exist for survives being remapped.
  const bool userChordWins = activityManager.isReaderActivity() && ReaderCombos::userComboHeld(mappedInputManager);

  static bool screenshotButtonsReleased = true;
  static bool screenshotComboActive = false;
  if (!userChordWins && gpio.isPressed(HalGPIO::BTN_POWER) && gpio.isPressed(HalGPIO::BTN_DOWN)) {
    screenshotComboActive = true;
    // Both POWER chords draw straight to the framebuffer rather than going
    // through the render task, so they need their own isRenderable() gate -- a
    // session that released the buffer (web server) has nothing to draw into.
    if (screenshotButtonsReleased && renderer.isRenderable()) {
      screenshotButtonsReleased = false;
      {
        RenderLock lock;
        ScreenshotUtil::takeScreenshot(renderer);
      }
    }
    return;
  }
  if (screenshotComboActive) {
    if (gpio.isPressed(HalGPIO::BTN_POWER)) return;
    if (gpio.wasReleased(HalGPIO::BTN_POWER)) {
      screenshotButtonsReleased = true;
      screenshotComboActive = false;
      return;
    }
    screenshotButtonsReleased = true;
    screenshotComboActive = false;
  }

  // RAM investigator: POWER + Confirm, alongside the POWER + DOWN screenshot
  // chord. Handled here rather than in an activity so a heap reading can be
  // taken on any screen, including mid-render states no menu can reach.
  //
  // Deliberately NOT POWER + UP: that is the recovery-firmware chord checked
  // during setup() on the C3 boards (see above), and putting a second meaning
  // on it invites a mis-press near the SD firmware update path. Confirm is resolved through
  // MappedInputManager so the chord follows the user's front-button remapping.
  static bool heapReportButtonsReleased = true;
  static bool heapReportComboActive = false;
  const bool heapReportChordHeld = !userChordWins && gpio.isPressed(HalGPIO::BTN_POWER) &&
                                   mappedInputManager.isPressed(MappedInputManager::Button::Confirm);
  if (heapReportChordHeld) {
    heapReportComboActive = true;
    if (heapReportButtonsReleased && renderer.isRenderable()) {
      heapReportButtonsReleased = false;
      {
        RenderLock lock;
        HeapReport::dump(renderer);
      }
    }
    return;
  }
  if (heapReportComboActive) {
    if (gpio.isPressed(HalGPIO::BTN_POWER)) return;
    if (gpio.wasReleased(HalGPIO::BTN_POWER)) {
      heapReportButtonsReleased = true;
      heapReportComboActive = false;
      return;
    }
    heapReportButtonsReleased = true;
    heapReportComboActive = false;
  }

  const unsigned long sleepTimeoutMs = SETTINGS.getSleepTimeoutMs();
  // Keep Awake (Control Center) holds off auto-sleep until the next sleep or boot.
  if (!SETTINGS.keepAwake && millis() - lastActivityTime >= sleepTimeoutMs) {
    LOG_DBG("SLP", "Auto-sleep triggered after %lu ms of inactivity", sleepTimeoutMs);
    enterDeepSleep(true);
    // This should never be hit as `enterDeepSleep` calls esp_deep_sleep_start
    return;
  }

  // Sleep requires a 500ms hold so that a short press can be used by UI elements
  // (e.g. the sort menu) without accidentally putting the device to sleep.
  // getPowerButtonDuration() (10ms) is intentionally kept short for wake-from-sleep
  // verification only; the sleep trigger needs its own, longer threshold.
  // powerPressFresh: only a press that began after boot (see the top of loop()).
  static constexpr unsigned long SLEEP_HOLD_MS = 500;
  if (powerPressFresh && millis() >= allowSleepAt && gpio.isPressed(HalGPIO::BTN_POWER) &&
      gpio.getHeldTime() > SLEEP_HOLD_MS) {
    // If a POWER chord is potentially being pressed (screenshot / RAM
    // investigator, or a user-defined combo), don't sleep. The user combo has
    // already run by now -- it fires within ~60ms -- but the keys are still
    // down, and a chord must not turn into a sleep just because it was held a
    // beat too long. ReaderCombos answers false unless a Power combo actually
    // exists, so nothing changes for a device that has none.
    if (gpio.isPressed(HalGPIO::BTN_DOWN) || mappedInputManager.isPressed(MappedInputManager::Button::Confirm) ||
        ReaderCombos::powerComboHeld(mappedInputManager)) {
      return;
    }
    enterDeepSleep();
    // This should never be hit as `enterDeepSleep` calls esp_deep_sleep_start
    return;
  }

  // Refresh the battery icon when USB is plugged or unplugged.
  // Placed after sleep guards so we never queue a render that won't be processed.
  if (gpio.wasUsbStateChanged()) {
    PowerHistory::noteExternalPower(gpio.isUsbConnectedCached());
    activityManager.requestUpdate();
  }

#if FREEINK_MCU_S3
  // Collapse the panel's analog rails once no refresh has happened for a few
  // seconds. Between refreshes the UC8179 otherwise sits powered (PON with no
  // matching POF), holding VCOM/VGH/VGL applied for as long as a static screen
  // is up — which shows up as the classic left-powered image drift/artifacts.
  // Keyed to msSinceLastRefresh(), NOT the activity/sleep timer: activities
  // with preventAutoSleep() (downloads, web server, WiFi flows) reset the
  // activity timer every pass and would otherwise never let the rails drop
  // under their long static screens. Controller RAM survives POF, so the next
  // paint only pays a PON and still diffs against its retained OLD plane.
  //
  // Skipped rather than queued while the render task holds the lock: blocking
  // the loop task behind a ~1 s page render for an opportunistic power-off is
  // a bad trade. The next pass retries.
  if (display.msSinceLastRefresh() > 3000 && !RenderLock::peek()) {
    RenderLock lock;
    display.powerOffIdle();
  }
#endif
#if FREEINK_MCU_C3 && !defined(SIMULATOR)
  // X3 booster off after two idle minutes; see powerOffX3PanelWhenIdle. No-op on the X4.
  powerOffX3PanelWhenIdle(lastActivityTime);
#endif
#if FREEINK_MCU_S3

  // Static-screen maintenance: fast/partial waveforms (and the AA gray overlay
  // even more so) are not DC-balanced, and the residual charge they leave
  // relaxes into random speckle over minutes on a static screen — with the
  // rails already collapsed, so this is bistability decay, not a powered
  // panel. Page turns and menu paints scrub it; a screen nobody touches never
  // gets scrubbed. Arm a full GC flash and repaint the current activity
  // through its normal render path (NOT a raw framebuffer redisplay, which
  // would flatten AA text and grayscale covers to B/W). Costs one full-refresh
  // flash per interval; the sleep timer is untouched, so a forgotten device
  // still auto-sleeps on schedule.
  {
    static constexpr unsigned long STATIC_SCREEN_MAINT_MS = 5UL * 60UL * 1000UL;
    static unsigned long lastMaintRequestMs = 0;
    if (display.msSinceLastRefresh() > STATIC_SCREEN_MAINT_MS &&
        millis() - lastMaintRequestMs > STATIC_SCREEN_MAINT_MS && !RenderLock::peek()) {
      lastMaintRequestMs = millis();
      LOG_DBG("SLP", "Static-screen maintenance: full-refresh repaint");
      display.requestResync(1);
      activityManager.requestUpdate();
    }
  }
#endif

  // Long-press Back from any activity returns to the home screen. Fires once per hold
  // cycle (resets on release) so a continued hold doesn't keep retriggering, and
  // individual activities don't need their own copy of this gesture.
  static bool longBackHomeFired = false;
  if (mappedInputManager.isPressed(MappedInputManager::Button::Back)) {
    if (!longBackHomeFired && mappedInputManager.getHeldTime() >= 1000UL) {
      longBackHomeFired = true;
      activityManager.goHome();
    }
  } else {
    longBackHomeFired = false;
  }

#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
  // A tap on the status-bar strip of Home / the browsers / Settings opens the
  // light panel, where upstream CrossPoint users look for it. (Its top-edge swipe
  // is deliberately not ported.) The tap is spent here so the screen beneath
  // does not act on it too.
  if (halFrontlight.present() && activityManager.statusBarOpensLightPanel()) {
    int tapX = 0;
    int tapY = 0;
    if (mappedInputManager.wasScreenTapped(tapX, tapY) && tapY < UITheme::getInstance().getMetrics().homeTopPadding) {
      mappedInputManager.consumeScreenTap();
      activityManager.pushActivity(std::make_unique<FrontlightPanelActivity>(renderer, mappedInputManager));
    }
  }
#endif

#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
  applyEdgeLightDrag();
#endif
#if FREEINK_CAP_TOUCH
  // Edge Swipe Actions other than Back (which MappedInputManager injects).
  {
    uint8_t edge = 0;
    const uint8_t edgeAction = mappedInputManager.wasEdgeSwipeAction(edge);
    if (edgeAction != CrossPointSettings::EDGE_ACTION_NONE) runEdgeSwipeAction(edgeAction, edge);
  }
#endif

  const unsigned long activityStartTime = millis();
  activityManager.loop();
#if FREEINK_CAP_TOUCH
  // Deferred touch bring-up (see gpio.begin in setup()): the first activity has
  // entered and kicked its first render, so the controller's fixed waits now run
  // under the page instead of in front of it. Touch reports nothing until this
  // returns; buttons work throughout.
  {
    static bool touchStarted = false;
    if (!touchStarted) {
      touchStarted = true;
      const unsigned long touchStartMs = millis();
      gpio.beginTouch();
      LOG_INF("BOOT", "touch init (deferred) %lu ms (t=%lu)", millis() - touchStartMs, millis());
    }
  }
#endif
#if CROSSPOINT_SD_PLUGINS
  // Plugin reader events from the pages the render task painted.
  pluginevents::pollReader();
#endif
  const unsigned long activityDuration = millis() - activityStartTime;
  // Time spent inside the activity's loop() is not idle time: a long blocking pass (a
  // section build, a sync) that ends with preventAutoSleep() false would otherwise read
  // as that much inactivity on the next pass and sleep or downclock the device at once.
  // lastActivityTime was stamped before the pass, so this never moves it past now.
  lastActivityTime += activityDuration;

  const unsigned long loopDuration = millis() - loopStartTime;
  if (loopDuration > maxLoopDuration) {
    maxLoopDuration = loopDuration;
    if (maxLoopDuration > 50) {
      LOG_DBG("LOOP", "New max loop duration: %lu ms (activity: %lu ms)", maxLoopDuration, activityDuration);
    }
  }

  // skipLoopDelay() dereferences the current activity, which the render task
  // may be drawing from right now. Read it under the render lock, but never
  // wait for it: one non-blocking attempt, and if the render task holds the
  // lock, give it the CPU for a tick instead of spinning through the tail (and
  // possibly dropping the clock for "idle") while a page is being rendered.
  bool skipLoopDelay = false;
  {
    RenderLock lock(RenderLock::Mode::Try);
    if (!lock.ownsLock()) {
      delay(10);
      return;
    }
    skipLoopDelay = activityManager.skipLoopDelay();
  }

  // Add delay at the end of the loop to prevent tight spinning
  // When an activity requests skip loop delay (e.g., webserver running), use yield() for faster response
  // Otherwise, use longer delay to save power
  if (skipLoopDelay) {
    powerManager.setPowerSaving(false);  // Make sure we're at full performance when skipLoopDelay is requested
    yield();                             // Give FreeRTOS a chance to run tasks, but return immediately
  } else {
    if (millis() - lastActivityTime >= HalPowerManager::IDLE_POWER_SAVING_MS) {
      // If we've been inactive for a while, increase the delay to save power
      powerManager.setPowerSaving(true);  // Lower CPU frequency after extended inactivity
      delay(50);
    } else {
      // Short delay to prevent tight loop while still being responsive
      delay(10);
    }
  }
}
