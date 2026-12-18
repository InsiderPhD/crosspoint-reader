#include "JsonSettingsIO.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <I18n.h>
#include <JsonText.h>
#include <Logging.h>
#include <ObfuscationUtils.h>
#include <TextDarkness.h>

#include <cstring>
#include <string>

#include "../lib/BookFusionSync/BookFusionTokenStore.h"
#include "BookSettings.h"
#include "BookmarkEntry.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "KOReaderCredentialStore.h"
#include "ReadingStatsStore.h"
#include "RecentBooksStore.h"
#include "SettingsList.h"
#include "WifiCredentialStore.h"
#include "activities/reader/ReaderMenuVisibility.h"
#include "util/PluginLocations.h"
#include "util/TimeZoneRegistry.h"

namespace {
// JSON keys for the custom combo slots, one pair per slot. String literals
// rather than a snprintf'd key: ArduinoJson stores a `const char*` key by
// reference, and these live in flash for the life of the firmware.
constexpr const char* kComboButtonsKeys[CrossPointSettings::READER_COMBO_SLOTS] = {
    "readerCombo0Buttons", "readerCombo1Buttons", "readerCombo2Buttons", "readerCombo3Buttons"};
constexpr const char* kComboActionKeys[CrossPointSettings::READER_COMBO_SLOTS] = {
    "readerCombo0Action", "readerCombo1Action", "readerCombo2Action", "readerCombo3Action"};
// Reader swipe bindings, in CrossPointSettings::READER_SWIPE order.
constexpr const char* kReaderSwipeKeys[CrossPointSettings::READER_SWIPE_COUNT] = {
    "readerSwipeLeft",     "readerSwipeRight",     "readerSwipeUp",      "readerSwipeDown",
    "readerEdgeSwipeLeft", "readerEdgeSwipeRight", "readerEdgeSwipeTop", "readerEdgeSwipeBottom"};
// Frontlight schedule slots, one key per field per slot, same reasoning.
constexpr uint8_t kFlSchedSlots = CrossPointSettings::FRONTLIGHT_SCHEDULE_SLOTS;
constexpr const char* kFlSchedEnabledKeys[kFlSchedSlots] = {"frontlightSched0Enabled", "frontlightSched1Enabled",
                                                            "frontlightSched2Enabled", "frontlightSched3Enabled"};
constexpr const char* kFlSchedStartKeys[kFlSchedSlots] = {"frontlightSched0Start", "frontlightSched1Start",
                                                          "frontlightSched2Start", "frontlightSched3Start"};
constexpr const char* kFlSchedEndKeys[kFlSchedSlots] = {"frontlightSched0End", "frontlightSched1End",
                                                        "frontlightSched2End", "frontlightSched3End"};
constexpr const char* kFlSchedBrightnessKeys[kFlSchedSlots] = {
    "frontlightSched0Brightness", "frontlightSched1Brightness", "frontlightSched2Brightness",
    "frontlightSched3Brightness"};
constexpr const char* kFlSchedWarmthKeys[kFlSchedSlots] = {"frontlightSched0Warmth", "frontlightSched1Warmth",
                                                           "frontlightSched2Warmth", "frontlightSched3Warmth"};
constexpr const char* kFlSchedDarkModeKeys[kFlSchedSlots] = {"frontlightSched0DarkMode", "frontlightSched1DarkMode",
                                                             "frontlightSched2DarkMode", "frontlightSched3DarkMode"};
}  // namespace

// Convert legacy settings.
void applyLegacyStatusBarSettings(CrossPointSettings& settings) {
  switch (static_cast<CrossPointSettings::STATUS_BAR_MODE>(settings.statusBar)) {
    case CrossPointSettings::NONE:
      settings.statusBarChapterPageCount = 0;
      settings.statusBarBookProgressPercentage = 0;
      settings.statusBarProgressBar = CrossPointSettings::HIDE_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::HIDE_TITLE;
      settings.statusBarBattery = 0;
      break;
    case CrossPointSettings::NO_PROGRESS:
      settings.statusBarChapterPageCount = 0;
      settings.statusBarBookProgressPercentage = 0;
      settings.statusBarProgressBar = CrossPointSettings::HIDE_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::CHAPTER_TITLE;
      settings.statusBarBattery = 1;
      break;
    case CrossPointSettings::BOOK_PROGRESS_BAR:
      settings.statusBarChapterPageCount = 1;
      settings.statusBarBookProgressPercentage = 0;
      settings.statusBarProgressBar = CrossPointSettings::BOOK_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::CHAPTER_TITLE;
      settings.statusBarBattery = 1;
      break;
    case CrossPointSettings::ONLY_BOOK_PROGRESS_BAR:
      settings.statusBarChapterPageCount = 1;
      settings.statusBarBookProgressPercentage = 0;
      settings.statusBarProgressBar = CrossPointSettings::BOOK_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::HIDE_TITLE;
      settings.statusBarBattery = 0;
      break;
    case CrossPointSettings::CHAPTER_PROGRESS_BAR:
      settings.statusBarChapterPageCount = 0;
      settings.statusBarBookProgressPercentage = 1;
      settings.statusBarProgressBar = CrossPointSettings::CHAPTER_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::CHAPTER_TITLE;
      settings.statusBarBattery = 1;
      break;
    case CrossPointSettings::FULL:
    default:
      settings.statusBarChapterPageCount = 1;
      settings.statusBarBookProgressPercentage = 1;
      settings.statusBarProgressBar = CrossPointSettings::HIDE_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::CHAPTER_TITLE;
      settings.statusBarBattery = 1;
      break;
  }
}

// ---- CrossPointState ----

void JsonSettingsIO::serializeState(const CrossPointState& s, String& json) {
  JsonDocument doc;
  doc["openEpubPath"] = s.openEpubPath;
  doc["readerTimeLeftBookPath"] = s.readerTimeLeftBookPath;
  doc["readerTimeLeftSeconds"] = s.readerTimeLeftSeconds;
  JsonArray recentArr = doc["recentSleepImages"].to<JsonArray>();
  for (int i = 0; i < CrossPointState::SLEEP_RECENT_COUNT; i++) recentArr.add(s.recentSleepImages[i]);
  doc["recentSleepPos"] = s.recentSleepPos;
  doc["recentSleepFill"] = s.recentSleepFill;
  doc["preferredSleepFolderPath"] = s.preferredSleepFolderPath;
  doc["recentSleepFolderHash"] = s.recentSleepFolderHash;
  doc["lastSleepFromReader"] = s.lastSleepFromReader;
  doc["lastKnownValidTimestamp"] = s.lastKnownValidTimestamp;
  doc["lastHardcoverSyncDay"] = s.lastHardcoverSyncDay;
  doc["kpReleaseNotesSeen"] = s.kpReleaseNotesSeen;
  doc["showBootScreen"] = s.showBootScreen;
  doc["bootImagePath"] = s.bootImagePath;

  JsonObject powerHistory = doc["powerHistory"].to<JsonObject>();
  powerHistory["activeSeconds"] = s.powerHistory.activeSeconds;
  powerHistory["cycleStartDay"] = s.powerHistory.cycleStartDay;
  powerHistory["readerPageTurns"] = s.powerHistory.readerPageTurns;
  powerHistory["lastPercent"] = s.powerHistory.lastPercent;
  powerHistory["chargePendingPercent"] = s.powerHistory.chargePendingPercent;
  powerHistory["hasCycleStartDay"] = s.powerHistory.hasCycleStartDay;
  powerHistory["cycleConfirmed"] = s.powerHistory.cycleConfirmed;
  powerHistory["chargePending"] = s.powerHistory.chargePending;
  JsonArray powerSamples = powerHistory["samples"].to<JsonArray>();
  for (uint8_t i = 0; i < s.powerHistory.sampleCount; ++i) {
    JsonArray sample = powerSamples.add<JsonArray>();
    sample.add(s.powerHistory.sampleActiveMinutes[i]);
    sample.add(s.powerHistory.samplePercents[i]);
  }

  json = "";
  JsonText::write(doc, json);
}

bool JsonSettingsIO::loadState(CrossPointState& s, const char* json) {
  JsonDocument doc;
  auto error = JsonText::parse(doc, json);
  if (error) {
    LOG_ERR("CPS", "JSON parse error: %s", error.c_str());
    return false;
  }

  s.openEpubPath = doc["openEpubPath"] | std::string("");
  s.readerTimeLeftBookPath = doc["readerTimeLeftBookPath"] | std::string("");
  s.readerTimeLeftSeconds = doc["readerTimeLeftSeconds"] | static_cast<uint32_t>(0);
  memset(s.recentSleepImages, 0, sizeof(s.recentSleepImages));
  JsonArrayConst recentArr = doc["recentSleepImages"];
  const int actualCount = recentArr.isNull() ? 0
                                             : std::min(static_cast<int>(recentArr.size()),
                                                        static_cast<int>(CrossPointState::SLEEP_RECENT_COUNT));
  for (int i = 0; i < actualCount; i++) s.recentSleepImages[i] = recentArr[i] | static_cast<uint16_t>(0);
  s.recentSleepPos = doc["recentSleepPos"] | static_cast<uint8_t>(0);
  if (s.recentSleepPos >= CrossPointState::SLEEP_RECENT_COUNT)
    s.recentSleepPos = actualCount > 0 ? s.recentSleepPos % CrossPointState::SLEEP_RECENT_COUNT : 0;
  s.recentSleepFill = doc["recentSleepFill"] | static_cast<uint8_t>(0);
  s.recentSleepFill = static_cast<uint8_t>(std::min(static_cast<int>(s.recentSleepFill), actualCount));
  // Migrate legacy single-image field from old state.json (pre-recency-buffer).
  // Only seeds the buffer if the new buffer is empty (fresh migration, not a resave).
  if (s.recentSleepFill == 0 && !doc["lastSleepImage"].isNull()) {
    const uint8_t legacy = doc["lastSleepImage"] | static_cast<uint8_t>(UINT8_MAX);
    if (legacy != UINT8_MAX) s.pushRecentSleep(static_cast<uint16_t>(legacy));
  }
  s.preferredSleepFolderPath = doc["preferredSleepFolderPath"] | std::string("");
  s.recentSleepFolderHash = doc["recentSleepFolderHash"] | static_cast<uint16_t>(0);
  s.lastSleepFromReader = doc["lastSleepFromReader"] | false;
  s.lastKnownValidTimestamp = doc["lastKnownValidTimestamp"] | static_cast<uint32_t>(0);
  s.lastHardcoverSyncDay = doc["lastHardcoverSyncDay"] | static_cast<uint32_t>(0);
  // KatiePoint key, deliberately not CrossInk's releaseNotesSeen: the two
  // firmwares number their notes differently and share state.json on a swap.
  s.kpReleaseNotesSeen = doc["kpReleaseNotesSeen"] | static_cast<uint16_t>(0);
  s.showBootScreen = doc["showBootScreen"] | true;
  s.bootImagePath = doc["bootImagePath"] | std::string("");

  s.powerHistory = {};
  JsonObjectConst powerHistory = doc["powerHistory"];
  if (!powerHistory.isNull()) {
    auto& history = s.powerHistory;
    history.activeSeconds = powerHistory["activeSeconds"] | static_cast<uint32_t>(0);
    history.cycleStartDay = powerHistory["cycleStartDay"] | static_cast<uint32_t>(0);
    history.readerPageTurns = powerHistory["readerPageTurns"] | static_cast<uint32_t>(0);
    history.lastPercent = powerHistory["lastPercent"] | static_cast<uint8_t>(UINT8_MAX);
    if (history.lastPercent > 100) history.lastPercent = UINT8_MAX;
    history.chargePendingPercent = powerHistory["chargePendingPercent"] | static_cast<uint8_t>(UINT8_MAX);
    if (history.chargePendingPercent > 100) history.chargePendingPercent = UINT8_MAX;
    history.hasCycleStartDay = powerHistory["hasCycleStartDay"] | false;
    history.cycleConfirmed = powerHistory["cycleConfirmed"] | false;
    history.chargePending = (powerHistory["chargePending"] | false) && history.chargePendingPercent <= 100;

    // Points must stay in awake-time order; drop anything a damaged file gives.
    JsonArrayConst powerSamples = powerHistory["samples"];
    uint16_t previousMinute = 0;
    for (JsonArrayConst sample : powerSamples) {
      if (history.sampleCount >= PowerHistoryState::SAMPLE_CAPACITY || sample.size() < 2) break;
      const uint16_t minute = sample[0] | static_cast<uint16_t>(0);
      const uint8_t percent = sample[1] | static_cast<uint8_t>(UINT8_MAX);
      if (percent > 100 || (history.sampleCount > 0 && minute < previousMinute)) continue;
      history.sampleActiveMinutes[history.sampleCount] = minute;
      history.samplePercents[history.sampleCount] = percent;
      history.sampleCount++;
      previousMinute = minute;
    }
  }
  return true;
}

// ---- CrossPointSettings ----

bool JsonSettingsIO::saveSettings(const CrossPointSettings& s, const char* path) {
  JsonDocument doc;
  serializeSettings(s, doc);
  String json;
  JsonText::write(doc, json);
  return Storage.writeFile(path, json);
}

void JsonSettingsIO::serializeSettings(const CrossPointSettings& s, JsonDocument& doc) {
  // UI language as its code ("EN", "DE", ...), the form upstream CrossPoint
  // stores. language.bin stays the source of truth on this firmware; this copy
  // is what survives a firmware swap (CrossInk renames language.bin away).
  doc["language"] = I18n::languageCode(I18N.getLanguage());

  auto saveOne = [&](const SettingInfo& info) {
    if (!info.key) return;
    // Dynamic entries (KOReader etc.) are stored in their own files — skip.
    if (!info.valuePtr && !info.stringOffset) return;

    // While a book's own reader settings are live in SETTINGS (BookSettings),
    // what is written here must still be the global value of each field.
    if (info.stringOffset) {
      const char* strPtr = BookSettings::globalString(s, (const char*)&s + info.stringOffset);
      if (info.obfuscated) {
        doc[std::string(info.key) + "_obf"] = obfuscation::obfuscateToBase64(strPtr);
      } else {
        doc[info.key] = strPtr;
      }
    } else {
      doc[info.key] = BookSettings::globalValue(s, info.valuePtr);
    }
  };
  forEachSetting(saveOne);

  // Front button remap — managed by RemapFrontButtons sub-activity, not in SettingsList.
  doc["frontButtonBack"] = s.frontButtonBack;
  doc["frontButtonConfirm"] = s.frontButtonConfirm;
  doc["frontButtonLeft"] = s.frontButtonLeft;
  doc["frontButtonRight"] = s.frontButtonRight;
  doc["readingSpeedSecondsPerPage"] = s.readingSpeedSecondsPerPage;
  // Older KatiePoint builds read Tight / Normal / Wide from "lineSpacing": keep a downgrade
  // working (0% and +10% -> Tight, +20% -> Normal, wider -> Wide). Loading ignores it while
  // "lineHeight" is present.
  doc["lineSpacing"] = static_cast<uint8_t>(s.lineSpacing <= CrossPointSettings::LINE_SPACING_110   ? 0
                                            : s.lineSpacing == CrossPointSettings::LINE_SPACING_120 ? 1
                                                                                                    : 2);

  // Theme — a DynamicEnum in SettingsList (the picker skips a retired value),
  // so the generic loop above skips it. Stored as the raw UI_THEME number.
  doc["uiTheme"] = s.uiTheme;

  // Reader-menu row visibility bitmask — managed by ReaderMenuSettingsActivity,
  // not SettingsList (one entry per row would put 25 toggles back in Settings).
  doc["readerMenuVisible"] = s.readerMenuVisible;
  doc["readerMenuLines"] = s.readerMenuInfo;

  // Bluetooth bonded remote metadata is not represented in SettingsList, but it
  // must survive reboot so the firmware can reconnect to the remembered device.
  doc["bleBondedDeviceAddr"] = s.bleBondedDeviceAddr;
  doc["bleBondedDeviceName"] = s.bleBondedDeviceName;
  doc["bleBondedDeviceAddrType"] = s.bleBondedDeviceAddrType;
  doc["bleBackSigIndex"] = s.bleBackSigIndex;
  doc["bleBackSigValue"] = s.bleBackSigValue;
  doc["bleFwdSigIndex"] = s.bleFwdSigIndex;
  doc["bleFwdSigValue"] = s.bleFwdSigValue;

  // Legacy single OPDS server: kept only until OpdsServerStore migrates it into
  // opds.json (which clears these), so an empty one is not written at all.
  if (s.opdsServerUrl[0] != '\0') {
    doc["opdsServerUrl"] = s.opdsServerUrl;
    doc["opdsUsername"] = s.opdsUsername;
    doc["opdsPassword_obf"] = obfuscation::obfuscateToBase64(s.opdsPassword);
  }

  // longPressAction and shortPwrBtn live in CrossPointSettings but appear in the
  // SettingsList as DynamicEnum (the UI display order doesn't match the storage
  // enum order). The generic loop above skips Dynamic entries because the
  // KOReader/OPDS ones are backed by their own stores — these two are special:
  // backed by SETTINGS but accessed via setter/getter shims. Persist them
  // directly so reboots don't snap them back to the defaults.
  doc["longPressAction"] = s.longPressAction;
  doc["shortPwrBtn"] = s.shortPwrBtn;

  // Per-button reader actions — managed by ReaderControlsActivity, not SettingsList.
  doc["readerShortPressBack"] = s.readerShortPressBack;
  doc["readerLongPressBack"] = s.readerLongPressBack;
  doc["readerShortPressConfirm"] = s.readerShortPressConfirm;
  doc["readerLongPressConfirm"] = s.readerLongPressConfirm;
  doc["readerShortPressLeft"] = s.readerShortPressLeft;
  doc["readerLongPressLeft"] = s.readerLongPressLeft;
  doc["readerShortPressRight"] = s.readerShortPressRight;
  doc["readerLongPressRight"] = s.readerLongPressRight;
  doc["readerShortPressSideUp"] = s.readerShortPressSideUp;
  doc["readerLongPressSideUp"] = s.readerLongPressSideUp;
  doc["readerShortPressSideDown"] = s.readerShortPressSideDown;
  doc["readerLongPressSideDown"] = s.readerLongPressSideDown;
  doc["readerShortPressPower"] = s.readerShortPressPower;
  doc["readerTapLeft"] = s.readerTapLeft;
  doc["readerTapMiddle"] = s.readerTapMiddle;
  doc["readerTapRight"] = s.readerTapRight;
  doc["readerHoldLeft"] = s.readerHoldLeft;
  doc["readerHoldMiddle"] = s.readerHoldMiddle;
  doc["readerHoldRight"] = s.readerHoldRight;
  doc["readerHoldMode"] = s.readerHoldMode;
  doc["readerHoldWordMode"] = s.readerHoldWordMode;
  doc["readerTapZoneLayout"] = s.readerTapZoneLayout;
  doc["readerTapZoneSplitStart"] = s.readerTapZoneSplitStart;
  doc["readerTapZoneSplitEnd"] = s.readerTapZoneSplitEnd;
  doc["controlCenterTiles"] = s.controlCenterTiles;
  doc["ccSession"] = s.controlCenterSession;
  {
    JsonArray saved = doc["ccSaved"].to<JsonArray>();
    for (const uint8_t v : s.controlCenterSaved) saved.add(v);
  }
  doc["readerShortPressHome"] = s.readerShortPressHome;
  doc["readerLongPressHome"] = s.readerLongPressHome;
  doc["readerDoubleTapHome"] = s.readerDoubleTapHome;
  doc["readerSlideSwitch"] = s.readerSlideSwitch;
  doc["autoPageTurnLast"] = s.autoPageTurnLast;
  doc["frontlightLastBrightness"] = s.frontlightLastBrightness;
  // Time zone + DST — picked on dedicated screens, so persisted by hand rather
  // than through SettingsList (that list stays resident for the whole session).
  doc["clockTimezone"] = s.clockTimezone;
  doc["clockDst"] = s.clockDst;
  // Outside Reader bar, set on its own status bar page: persisted by hand for
  // the same reason. The two retired settings it and the per-bar battery styles
  // replace are written back mirrored, so a card moved to older firmware still
  // shows the closest thing.
  doc["statusBarHeaderDatePos"] = s.statusBarHeaderDatePos;
  doc["statusBarHeaderClockPos"] = s.statusBarHeaderClockPos;
  doc["statusBarHeaderBatteryPos"] = s.statusBarHeaderBatteryPos;
  doc["statusBarHeaderBatteryStyle"] = s.statusBarHeaderBatteryStyle;
  doc["hideBatteryPercentage"] = s.legacyHideBatteryPercentage();
  doc["showClockOutsideReader"] = s.legacyShowClockOutsideReader();
  for (uint8_t swipe = 0; swipe < CrossPointSettings::READER_SWIPE_COUNT; swipe++) {
    doc[kReaderSwipeKeys[swipe]] = s.readerSwipeAction[swipe];
  }
  // Marks a file whose empty swipe slots mean "nothing" (see the load side).
  doc["readerSwipeNoneIsNone"] = 1;
  for (uint8_t slot = 0; slot < CrossPointSettings::READER_COMBO_SLOTS; slot++) {
    doc[kComboButtonsKeys[slot]] = s.readerComboButtons[slot];
    doc[kComboActionKeys[slot]] = s.readerComboAction[slot];
  }
  doc["readerActionsMigrated"] = s.readerActionsMigrated;
  for (uint8_t slot = 0; slot < kFlSchedSlots; slot++) {
    const auto& sched = s.frontlightSchedules[slot];
    doc[kFlSchedEnabledKeys[slot]] = sched.enabled;
    doc[kFlSchedStartKeys[slot]] = sched.startMinutes;
    doc[kFlSchedEndKeys[slot]] = sched.endMinutes;
    doc[kFlSchedBrightnessKeys[slot]] = sched.brightness;
    doc[kFlSchedWarmthKeys[slot]] = sched.warmth;
    doc[kFlSchedDarkModeKeys[slot]] = sched.darkMode;
  }
  doc["frontlightScheduleActive"] = s.frontlightScheduleActive;
  doc["frontlightScheduleRestoreBrightness"] = s.frontlightScheduleRestoreBrightness;
  doc["frontlightScheduleRestoreWarmth"] = s.frontlightScheduleRestoreWarmth;
  doc["frontlightScheduleRestoreDarkMode"] = s.frontlightScheduleRestoreDarkMode;
}

bool JsonSettingsIO::loadSettings(CrossPointSettings& s, const char* json, bool* needsResave) {
  if (needsResave) *needsResave = false;
  JsonDocument doc;
  auto error = JsonText::parse(doc, json);
  if (error) {
    LOG_ERR("CPS", "JSON parse error: %s", error.c_str());
    return false;
  }
  return loadSettings(s, doc, needsResave);
}

bool JsonSettingsIO::loadSettings(CrossPointSettings& s, const JsonDocument& doc, bool* needsResave) {
  if (needsResave) *needsResave = false;
  auto clamp = [](uint8_t val, uint8_t maxVal, uint8_t def) -> uint8_t { return val < maxVal ? val : def; };

  // Legacy migration: if statusBarChapterPageCount is absent this is a pre-refactor settings file.
  // Populate s with migrated values now so the generic loop below picks them up as defaults and clamps them.
  if (doc["statusBarChapterPageCount"].isNull()) {
    applyLegacyStatusBarSettings(s);
  }

  auto loadOne = [&](const SettingInfo& info) {
    if (!info.key) return;
    // Dynamic entries (KOReader etc.) are stored in their own files — skip.
    if (!info.valuePtr && !info.stringOffset) return;

    if (info.stringOffset) {
      const char* strPtr = (const char*)&s + info.stringOffset;
      const std::string fieldDefault = strPtr;  // current buffer = struct-initializer default
      std::string val;
      if (info.obfuscated) {
        bool ok = false;
        val = obfuscation::deobfuscateFromBase64(doc[std::string(info.key) + "_obf"] | "", &ok);
        if (!ok || val.empty()) {
          val = doc[info.key] | fieldDefault;
          if (val != fieldDefault && needsResave) *needsResave = true;
        }
      } else {
        val = doc[info.key] | fieldDefault;
      }
      char* destPtr = (char*)&s + info.stringOffset;
      if (info.stringMaxLen == 0) {
        LOG_ERR("CPS", "Misconfigured SettingInfo: stringMaxLen is 0 for key '%s'", info.key);
        destPtr[0] = '\0';
        if (needsResave) *needsResave = true;
        return;
      }
      strncpy(destPtr, val.c_str(), info.stringMaxLen - 1);
      destPtr[info.stringMaxLen - 1] = '\0';
    } else {
      const uint8_t fieldDefault = s.*(info.valuePtr);  // struct-initializer default, read before we overwrite it
      uint8_t v = doc[info.key] | fieldDefault;
      if (info.type == SettingType::ENUM) {
        v = clamp(v, (uint8_t)info.enumValues.size(), fieldDefault);
      } else if (info.type == SettingType::TOGGLE) {
        v = clamp(v, (uint8_t)2, fieldDefault);
      } else if (info.type == SettingType::VALUE) {
        if (v < info.valueRange.min)
          v = info.valueRange.min;
        else if (v > info.valueRange.max)
          v = info.valueRange.max;
      }
      s.*(info.valuePtr) = v;
    }
  };
  forEachSetting(loadOne);

  // Plugins master switch: a file from before the key existed (an older
  // KatiePoint, or a pre-2.0 upstream settings.json) keeps plugins working
  // when plugin folders are already on the card, exactly as upstream migrates
  // it, so the value both firmwares write agrees.
  if (doc["pluginsEnabled"].isNull()) {
    s.pluginsEnabled = PluginLocations::anyPluginInstalledOnDisk() ? 1 : 0;
    if (needsResave) *needsResave = true;
  }

  // Files from before the folder / file name split carry one "bookfusionFileLayout":
  // 0 Title - Author, 1 Title, 2 Author/Title.
  if (doc["bookfusionFolder"].isNull() && doc["bookfusionFileName"].isNull() &&
      doc["bookfusionFileLayout"].is<uint8_t>()) {
    const uint8_t layout = doc["bookfusionFileLayout"].as<uint8_t>();
    s.bookfusionFolder = layout == 2 ? CrossPointSettings::BF_FOLDER_AUTHOR : CrossPointSettings::BF_FOLDER_ROOT;
    s.bookfusionFileName = layout == 0 ? CrossPointSettings::BF_NAME_TITLE_AUTHOR : CrossPointSettings::BF_NAME_TITLE;
    if (needsResave) *needsResave = true;
  }

  // Files from before the percentage table carry Tight / Normal / Wide as "lineSpacing".
  if (doc["lineHeight"].isNull() && doc["lineSpacing"].is<uint8_t>()) {
    s.lineSpacing = CrossPointSettings::lineSpacingFromLegacy(doc["lineSpacing"].as<uint8_t>());
    if (needsResave) *needsResave = true;
  }

  // Front button remap — managed by RemapFrontButtons sub-activity, not in SettingsList.
  using S = CrossPointSettings;
  s.frontButtonBack =
      clamp(doc["frontButtonBack"] | (uint8_t)S::FRONT_HW_BACK, S::FRONT_BUTTON_HARDWARE_COUNT, S::FRONT_HW_BACK);
  s.frontButtonConfirm = clamp(doc["frontButtonConfirm"] | (uint8_t)S::FRONT_HW_CONFIRM, S::FRONT_BUTTON_HARDWARE_COUNT,
                               S::FRONT_HW_CONFIRM);
  s.frontButtonLeft =
      clamp(doc["frontButtonLeft"] | (uint8_t)S::FRONT_HW_LEFT, S::FRONT_BUTTON_HARDWARE_COUNT, S::FRONT_HW_LEFT);
  s.frontButtonRight =
      clamp(doc["frontButtonRight"] | (uint8_t)S::FRONT_HW_RIGHT, S::FRONT_BUTTON_HARDWARE_COUNT, S::FRONT_HW_RIGHT);
  CrossPointSettings::validateFrontButtonMapping(s);
  CrossPointSettings::sanitizeReaderActions(s);
  s.readingSpeedSecondsPerPage = doc["readingSpeedSecondsPerPage"] | (uint16_t)0;

  // BLE bonded remote — plain char buffers, not in SettingsList (see save side).
  const char* bondedAddr = doc["bleBondedDeviceAddr"] | s.bleBondedDeviceAddr;
  if (bondedAddr != s.bleBondedDeviceAddr) {
    strncpy(s.bleBondedDeviceAddr, bondedAddr, sizeof(s.bleBondedDeviceAddr) - 1);
    s.bleBondedDeviceAddr[sizeof(s.bleBondedDeviceAddr) - 1] = '\0';
  }
  const char* bondedName = doc["bleBondedDeviceName"] | s.bleBondedDeviceName;
  if (bondedName != s.bleBondedDeviceName) {
    strncpy(s.bleBondedDeviceName, bondedName, sizeof(s.bleBondedDeviceName) - 1);
    s.bleBondedDeviceName[sizeof(s.bleBondedDeviceName) - 1] = '\0';
  }
  s.bleBondedDeviceAddrType = doc["bleBondedDeviceAddrType"] | s.bleBondedDeviceAddrType;
  s.bleBackSigIndex = doc["bleBackSigIndex"] | s.bleBackSigIndex;
  s.bleBackSigValue = doc["bleBackSigValue"] | s.bleBackSigValue;
  s.bleFwdSigIndex = doc["bleFwdSigIndex"] | s.bleFwdSigIndex;
  s.bleFwdSigValue = doc["bleFwdSigValue"] | s.bleFwdSigValue;

  // Legacy single OPDS server (see save side): read so OpdsServerStore can
  // migrate it. The password is obfuscated, or plaintext in a hand-made file.
  {
    const auto copyField = [](char* dest, const size_t size, const char* value) {
      strncpy(dest, value, size - 1);
      dest[size - 1] = '\0';
    };
    copyField(s.opdsServerUrl, sizeof(s.opdsServerUrl), doc["opdsServerUrl"] | "");
    copyField(s.opdsUsername, sizeof(s.opdsUsername), doc["opdsUsername"] | "");
    bool ok = false;
    std::string password = obfuscation::deobfuscateFromBase64(doc["opdsPassword_obf"] | "", &ok);
    if (!ok || password.empty()) password = doc["opdsPassword"] | std::string("");
    copyField(s.opdsPassword, sizeof(s.opdsPassword), password.c_str());
  }

  // Counterpart to the explicit save above: pull longPressAction / shortPwrBtn
  // directly because their SettingInfo entries are DynamicEnum (no valuePtr,
  // skipped by the generic loop). Clamp against the LONG_PRESS_ACTION_COUNT
  // and SHORT_PWRBTN_COUNT enums so a corrupted/stale value can't escape the
  // valid range.
  s.longPressAction =
      clamp(doc["longPressAction"] | (uint8_t)S::LONG_PRESS_REFRESH, S::LONG_PRESS_ACTION_COUNT, S::LONG_PRESS_REFRESH);
  s.shortPwrBtn = clamp(doc["shortPwrBtn"] | (uint8_t)S::PAGE_TURN, S::SHORT_PWRBTN_COUNT, S::PAGE_TURN);
  s.uiTheme = clamp(doc["uiTheme"] | (uint8_t)S::LYRA, S::UI_THEME_COUNT, S::LYRA);
  if (s.uiTheme == S::LYRA_LIBRARY) s.uiTheme = S::LYRA_3_COVERS;  // retired theme

  // Per-button reader actions — clamped to READER_ACTION_COUNT so stale/corrupt values don't escape.
  const auto clampAction = [&clamp](uint8_t v, uint8_t def) -> uint8_t {
    return clamp(v, S::READER_ACTION_COUNT, def);
  };
  s.readerShortPressBack =
      clampAction(doc["readerShortPressBack"] | (uint8_t)S::READER_ACTION_GO_HOME, S::READER_ACTION_GO_HOME);
  s.readerLongPressBack =
      clampAction(doc["readerLongPressBack"] | (uint8_t)S::READER_ACTION_FILE_BROWSER, S::READER_ACTION_FILE_BROWSER);
  s.readerShortPressConfirm =
      clampAction(doc["readerShortPressConfirm"] | (uint8_t)S::READER_ACTION_OPEN_MENU, S::READER_ACTION_OPEN_MENU);
  s.readerLongPressConfirm = clampAction(doc["readerLongPressConfirm"] | (uint8_t)S::READER_ACTION_FORCE_REFRESH,
                                         S::READER_ACTION_FORCE_REFRESH);
  s.readerShortPressLeft =
      clampAction(doc["readerShortPressLeft"] | (uint8_t)S::READER_ACTION_PAGE_BACK, S::READER_ACTION_PAGE_BACK);
  s.readerLongPressLeft =
      clampAction(doc["readerLongPressLeft"] | (uint8_t)S::READER_ACTION_NONE, S::READER_ACTION_NONE);
  s.readerShortPressRight =
      clampAction(doc["readerShortPressRight"] | (uint8_t)S::READER_ACTION_PAGE_FORWARD, S::READER_ACTION_PAGE_FORWARD);
  s.readerLongPressRight =
      clampAction(doc["readerLongPressRight"] | (uint8_t)S::READER_ACTION_NONE, S::READER_ACTION_NONE);
  s.readerShortPressSideUp =
      clampAction(doc["readerShortPressSideUp"] | (uint8_t)S::READER_ACTION_PAGE_BACK, S::READER_ACTION_PAGE_BACK);
  s.readerLongPressSideUp = clampAction(doc["readerLongPressSideUp"] | (uint8_t)S::READER_ACTION_SKIP_CHAPTER_BACK,
                                        S::READER_ACTION_SKIP_CHAPTER_BACK);
  s.readerShortPressSideDown = clampAction(doc["readerShortPressSideDown"] | (uint8_t)S::READER_ACTION_PAGE_FORWARD,
                                           S::READER_ACTION_PAGE_FORWARD);
  s.readerLongPressSideDown =
      clampAction(doc["readerLongPressSideDown"] | (uint8_t)S::READER_ACTION_SKIP_CHAPTER_FORWARD,
                  S::READER_ACTION_SKIP_CHAPTER_FORWARD);
  s.readerShortPressPower = clampAction(doc["readerShortPressPower"] | S::DEFAULT_READER_SHORT_PRESS_POWER,
                                        S::DEFAULT_READER_SHORT_PRESS_POWER);
  s.readerTapLeft = clampAction(doc["readerTapLeft"] | (uint8_t)S::READER_ACTION_PAGE_BACK, S::READER_ACTION_PAGE_BACK);
  s.readerTapMiddle =
      clampAction(doc["readerTapMiddle"] | (uint8_t)S::READER_ACTION_OPEN_MENU, S::READER_ACTION_OPEN_MENU);
  s.readerTapRight =
      clampAction(doc["readerTapRight"] | (uint8_t)S::READER_ACTION_PAGE_FORWARD, S::READER_ACTION_PAGE_FORWARD);
  s.readerHoldLeft =
      clampAction(doc["readerHoldLeft"] | (uint8_t)S::READER_ACTION_CREATE_CLIPPING, S::READER_ACTION_CREATE_CLIPPING);
  s.readerHoldMiddle = clampAction(doc["readerHoldMiddle"] | (uint8_t)S::READER_ACTION_CREATE_CLIPPING,
                                   S::READER_ACTION_CREATE_CLIPPING);
  s.readerHoldRight =
      clampAction(doc["readerHoldRight"] | (uint8_t)S::READER_ACTION_CREATE_CLIPPING, S::READER_ACTION_CREATE_CLIPPING);
  s.readerHoldMode = clamp(doc["readerHoldMode"] | (uint8_t)S::READER_HOLD_LOOKUP_HIGHLIGHT, S::READER_HOLD_MODE_COUNT,
                           S::READER_HOLD_LOOKUP_HIGHLIGHT);
  // The word gesture to go back to; a file from before it existed, or one in
  // a word mode, takes it from readerHoldMode. Range-checked by holdWordMode().
  s.readerHoldWordMode = doc["readerHoldWordMode"] | (uint8_t)S::READER_HOLD_LOOKUP_HIGHLIGHT;
  if (!s.holdZonesOn()) s.readerHoldWordMode = s.readerHoldMode;
  s.readerTapZoneLayout =
      clamp(doc["readerTapZoneLayout"] | (uint8_t)S::TAP_ZONES_SIDES, S::TAP_ZONE_LAYOUT_COUNT, S::TAP_ZONES_SIDES);
  // Range-checked where they are read (CrossPointSettings::tapZoneSplits).
  s.readerTapZoneSplitStart = doc["readerTapZoneSplitStart"] | (uint8_t)33;
  s.readerTapZoneSplitEnd = doc["readerTapZoneSplitEnd"] | (uint8_t)67;
  // Tiles shown. A file from the build that stored the hidden ones instead
  // (controlCenterHiddenTiles, the first seven tiles) is read through it.
  if (!doc["controlCenterTiles"].isNull()) {
    s.controlCenterTiles = (doc["controlCenterTiles"] | S::CC_TILES_DEFAULT) & S::CC_TILES_ALL;
  } else {
    s.controlCenterTiles = S::CC_TILES_DEFAULT & ~static_cast<uint32_t>(doc["controlCenterHiddenTiles"] | (uint8_t)0);
  }
  // The Control Center session; a saved value out of range drops its field
  // from the session rather than restoring it at the next wake or boot.
  s.controlCenterSession = (doc["ccSession"] | (uint16_t)0) & static_cast<uint16_t>((1u << S::CC_FIELD_COUNT) - 1);
  {
    static constexpr uint8_t kSavedMax[S::CC_FIELD_SAVED_COUNT] = {S::DARK_MODE_COUNT,  S::ORIENTATION_COUNT,      2, 2,
                                                                   textDarkness::COUNT, S::REFRESH_FREQUENCY_COUNT};
    JsonArrayConst saved = doc["ccSaved"].as<JsonArrayConst>();
    for (uint8_t f = 0; f < S::CC_FIELD_SAVED_COUNT; f++) {
      const uint8_t v = (saved && f < saved.size()) ? (saved[f] | (uint8_t)0xFF) : (uint8_t)0xFF;
      if (v < kSavedMax[f]) {
        s.controlCenterSaved[f] = v;
      } else {
        s.controlCenterSaved[f] = 0;
        s.controlCenterSession &= static_cast<uint16_t>(~(1u << f));
      }
    }
  }
  s.readerShortPressHome =
      clampAction(doc["readerShortPressHome"] | (uint8_t)S::READER_ACTION_BOOKMARK, S::READER_ACTION_BOOKMARK);
  s.readerLongPressHome =
      clampAction(doc["readerLongPressHome"] | (uint8_t)S::READER_ACTION_OPEN_MENU, S::READER_ACTION_OPEN_MENU);
  s.readerDoubleTapHome =
      clampAction(doc["readerDoubleTapHome"] | (uint8_t)S::READER_ACTION_OPEN_MENU, S::READER_ACTION_OPEN_MENU);
  for (uint8_t swipe = 0; swipe < S::READER_SWIPE_COUNT; swipe++) {
    const uint8_t fallback = S::defaultReaderSwipeAction(swipe);
    uint8_t action = clampAction(doc[kReaderSwipeKeys[swipe]] | fallback, fallback);
    if (S::isRetiredReaderAction(action)) action = S::READER_ACTION_NONE;
    s.readerSwipeAction[swipe] = action;
  }
  // Before readerSwipeNoneIsNone an empty up/down slot meant "do what the side
  // key does". It now means nothing, so an older file gets the side keys'
  // actions written in, and its swipes keep turning pages.
  if (doc["readerSwipeNoneIsNone"].isNull()) {
    if (s.readerSwipeAction[S::READER_SWIPE_UP] == S::READER_ACTION_NONE) {
      s.readerSwipeAction[S::READER_SWIPE_UP] = s.readerShortPressSideUp;
    }
    if (s.readerSwipeAction[S::READER_SWIPE_DOWN] == S::READER_ACTION_NONE) {
      s.readerSwipeAction[S::READER_SWIPE_DOWN] = s.readerShortPressSideDown;
    }
  }
  s.readerSlideSwitch = doc["readerSlideSwitch"] | (uint8_t)S::READER_ACTION_TOGGLE_FRONTLIGHT;
  if (!S::isSwitchableReaderAction(s.readerSlideSwitch)) s.readerSlideSwitch = S::READER_ACTION_TOGGLE_FRONTLIGHT;
  // Range-checked where it is used (EpubReaderActivity::applySlideSwitch).
  s.autoPageTurnLast = doc["autoPageTurnLast"] | (uint8_t)0;
  s.frontlightLastBrightness = clamp(doc["frontlightLastBrightness"] | (uint8_t)0, 101, 0);
  // Absent on a file from older firmware: stays NOT_CHOSEN, and the zone is
  // derived from the retired clockUtcOffsetQ / timeZonePreset loaded above.
  // An out-of-table index is handled the same way by TimeZoneRegistry::resolve().
  s.clockTimezone = doc["clockTimezone"] | TimeZoneRegistry::NOT_CHOSEN;
  s.clockDst = clamp(doc["clockDst"] | (uint8_t)TimeZoneRegistry::DST_AUTO, TimeZoneRegistry::DST_MODE_COUNT,
                     TimeZoneRegistry::DST_AUTO);
  // Custom combos. Absent keys leave the slot empty; sanitizeReaderCombos()
  // then drops unknown bits, one-button masks and duplicates, so nothing below
  // has to re-check a stored mask.
  for (uint8_t slot = 0; slot < S::READER_COMBO_SLOTS; slot++) {
    s.readerComboButtons[slot] = doc[kComboButtonsKeys[slot]] | (uint16_t)0;
    s.readerComboAction[slot] = doc[kComboActionKeys[slot]] | (uint8_t)S::READER_ACTION_NONE;
  }
  CrossPointSettings::sanitizeReaderCombos(s);
  s.readerActionsMigrated = doc["readerActionsMigrated"] | (uint8_t)0;
  // Frontlight schedules. Absent keys keep the struct defaults (a disabled
  // 21:00-07:00 slot), so a file from before this feature adds no windows.
  for (uint8_t slot = 0; slot < kFlSchedSlots; slot++) {
    auto& sched = s.frontlightSchedules[slot];
    const CrossPointSettings::FrontlightSchedule defaults{};
    sched.enabled = doc[kFlSchedEnabledKeys[slot]] | defaults.enabled;
    sched.startMinutes = doc[kFlSchedStartKeys[slot]] | defaults.startMinutes;
    sched.endMinutes = doc[kFlSchedEndKeys[slot]] | defaults.endMinutes;
    sched.brightness = doc[kFlSchedBrightnessKeys[slot]] | defaults.brightness;
    sched.warmth = doc[kFlSchedWarmthKeys[slot]] | defaults.warmth;
    sched.darkMode = doc[kFlSchedDarkModeKeys[slot]] | defaults.darkMode;
  }
  s.frontlightScheduleActive = doc["frontlightScheduleActive"] | (uint8_t)0;
  s.frontlightScheduleRestoreBrightness = doc["frontlightScheduleRestoreBrightness"] | (uint8_t)0;
  s.frontlightScheduleRestoreWarmth = doc["frontlightScheduleRestoreWarmth"] | (uint8_t)50;
  // Absent (file from before per-slot dark mode): the current setting, so a
  // window already running at upgrade time cannot flip dark mode when it ends.
  s.frontlightScheduleRestoreDarkMode = doc["frontlightScheduleRestoreDarkMode"] | s.darkMode;
  CrossPointSettings::sanitizeFrontlightSchedules(s);

  // Reader-menu visibility. Predating the per-row bitmask, a settings file
  // carries only the four coarse group toggles; fold those into the mask and
  // flag a resave. The legacy keys are gone from the settings list, so they have
  // to be read straight from the doc — absent means "was shown".
  if (doc["readerMenuVisible"].isNull()) {
    s.readerMenuVisible = ReaderMenuVisibility::maskFromLegacyToggles(
        doc["readerMenuBookmarks"] | static_cast<uint8_t>(1), doc["readerMenuClippings"] | static_cast<uint8_t>(1),
        doc["readerMenuBluetooth"] | static_cast<uint8_t>(1), doc["readerMenuSync"] | static_cast<uint8_t>(1));
    if (needsResave) *needsResave = true;
  } else {
    s.readerMenuVisible = doc["readerMenuVisible"].as<uint32_t>();
  }
  // Reader-menu info lines; absent (an older file) keeps the default.
  s.readerMenuInfo = doc["readerMenuLines"] | CrossPointSettings::READER_MENU_INFO_DEFAULT;

  // Sleep screens are themes now. A file from before carries the retired mode
  // ("sleepScreen", no longer in the settings list): switch to the store theme
  // that draws the same screen. Theme mode kept its sleepTheme as it was.
  if (!doc["sleepScreen"].isNull()) {
    const char* theme = CrossPointSettings::legacySleepThemeFor(doc["sleepScreen"] | static_cast<uint8_t>(0));
    // The retired stats card (sleepStatSlot1-3) sat on the logo screen: keep
    // it with the built-in theme that draws the same card.
    const bool hadStats = (doc["sleepStatSlot1"] | static_cast<uint8_t>(0)) != 0 ||
                          (doc["sleepStatSlot2"] | static_cast<uint8_t>(0)) != 0 ||
                          (doc["sleepStatSlot3"] | static_cast<uint8_t>(0)) != 0;
    if (hadStats && theme != nullptr) {
      if (strcmp(theme, "light") == 0) theme = "stats";
      if (strcmp(theme, "dark") == 0) theme = "stats-dark";
    }
    if (theme != nullptr) {
      strncpy(s.sleepTheme, theme, sizeof(s.sleepTheme) - 1);
      s.sleepTheme[sizeof(s.sleepTheme) - 1] = '\0';
    }
    if (needsResave) *needsResave = true;
  }

  // Status-bar position migration: a settings file that predates the per-element
  // position fields won't carry them. Derive each statusBar*Pos from the legacy
  // toggle/enum values — read straight from the doc, since those keys are no
  // longer in the settings list — then flag a resave to persist the new fields.
  if (doc["statusBarBatteryPos"].isNull()) {
    s.statusBarBattery = doc["statusBarBattery"] | s.statusBarBattery;
    s.statusBarTitle = doc["statusBarTitle"] | s.statusBarTitle;
    s.statusBarChapterPageCount = doc["statusBarChapterPageCount"] | s.statusBarChapterPageCount;
    s.statusBarBookProgressPercentage = doc["statusBarBookProgressPercentage"] | s.statusBarBookProgressPercentage;
    s.statusBarTimeLeft = doc["statusBarTimeLeft"] | s.statusBarTimeLeft;
    s.statusBarClock = doc["statusBarClock"] | s.statusBarClock;
    CrossPointSettings::migrateStatusBarPositions(s);
    if (needsResave) *needsResave = true;
  }

  // Per-bar battery styles and the Outside Reader bar replace Hide Battery % and
  // Clock Outside Reader. Those two are no longer in the settings list, so read
  // them straight from the doc; a file without the new keys is migrated from
  // them so nothing on screen changes, and resaved.
  s.hideBatteryPercentage =
      clamp(doc["hideBatteryPercentage"] | (uint8_t)S::HIDE_NEVER, S::HIDE_BATTERY_PERCENTAGE_COUNT, S::HIDE_NEVER);
  s.showClockOutsideReader = (doc["showClockOutsideReader"] | (uint8_t)0) ? 1 : 0;
  if (doc["statusBarBatteryStyle"].isNull()) {
    CrossPointSettings::migrateStatusBarBatteryStyles(s);
    if (needsResave) *needsResave = true;
  }
  if (doc["statusBarHeaderDatePos"].isNull()) {
    CrossPointSettings::migrateHeaderStatusBar(s);
    if (needsResave) *needsResave = true;
  } else {
    s.statusBarHeaderDatePos =
        clamp(doc["statusBarHeaderDatePos"] | (uint8_t)S::SB_POS_LEFT, S::STATUS_BAR_POS_COUNT, S::SB_POS_HIDE);
    s.statusBarHeaderClockPos =
        clamp(doc["statusBarHeaderClockPos"] | (uint8_t)S::SB_POS_HIDE, S::STATUS_BAR_POS_COUNT, S::SB_POS_HIDE);
    s.statusBarHeaderBatteryPos =
        clamp(doc["statusBarHeaderBatteryPos"] | (uint8_t)S::SB_POS_RIGHT, S::STATUS_BAR_POS_COUNT, S::SB_POS_HIDE);
    s.statusBarHeaderBatteryStyle = clamp(doc["statusBarHeaderBatteryStyle"] | (uint8_t)S::SB_BATTERY_ICON_AND_PERCENT,
                                          S::STATUS_BAR_BATTERY_STYLE_COUNT, S::SB_BATTERY_ICON_AND_PERCENT);
  }

  // Carry-over for a settings file written by a development build (never
  // released) that packed the top bar into the bottom field as positions 4..6.
  // The generic loop above has clamped those to Hide, so re-read each raw and
  // move it onto the matching top-bar field.
  {
    struct PackedPos {
      const char* bottomKey;
      uint8_t element;
    };
    static constexpr PackedPos kPacked[] = {
        {"statusBarBatteryPos", S::SB_ELEM_BATTERY},
        {"statusBarBookTitlePos", S::SB_ELEM_BOOK_TITLE},
        {"statusBarChapterTitlePos", S::SB_ELEM_CHAPTER_TITLE},
        {"statusBarBookPercentPos", S::SB_ELEM_BOOK_PERCENT},
        {"statusBarChapterPagePos", S::SB_ELEM_CHAPTER_PAGE},
        {"statusBarBookTimeLeftPos", S::SB_ELEM_BOOK_TIME_LEFT},
        {"statusBarChapterTimeLeftPos", S::SB_ELEM_CHAPTER_TIME_LEFT},
        {"statusBarClockPos", S::SB_ELEM_CLOCK},
        {"statusBarBookmarkPos", S::SB_ELEM_BOOKMARK},
        {"statusBarBluetoothPos", S::SB_ELEM_BLUETOOTH},
    };
    constexpr uint8_t PACKED_TOP_FIRST = S::STATUS_BAR_POS_COUNT;    // 4 = Top Left
    constexpr uint8_t PACKED_TOP_END = S::STATUS_BAR_POS_COUNT + 3;  // one past Top Right
    for (const auto& p : kPacked) {
      const uint8_t raw = doc[p.bottomKey] | static_cast<uint8_t>(0);
      if (raw >= PACKED_TOP_FIRST && raw < PACKED_TOP_END) {
        s.statusBarPosRef(p.element, true) = static_cast<uint8_t>(raw - PACKED_TOP_FIRST + S::SB_POS_LEFT);
        s.statusBarPosRef(p.element, false) = S::SB_POS_HIDE;
        if (needsResave) *needsResave = true;
      }
    }
  }

  LOG_DBG("CPS", "Settings loaded from file");

  return true;
}

// ---- KOReaderCredentialStore ----

namespace {
// v2: an empty serverUrl means the CrossPoint server, not sync.koreader.rocks.
// v3: the CrossPoint server type exists (v2 files could only say Standard/Extended).
// Same numbering and key names ("cfgVersion", "headers") as upstream CrossPoint
// and CrossInk, which share /.crosspoint/koreader.json: a file one of them wrote
// must not look like v1 here, or the v1 migration pins sync.koreader.rocks.
constexpr uint8_t KOREADER_CONFIG_VERSION = 3;
}  // namespace

bool JsonSettingsIO::saveKOReader(const KOReaderCredentialStore& store, const char* path) {
  JsonDocument doc;
  doc["username"] = store.getUsername();
  doc["password_obf"] = obfuscation::obfuscateToBase64(store.getPassword());
  doc["serverUrl"] = store.getServerUrl();
  doc["serverType"] = static_cast<uint8_t>(store.getServerType());
  doc["matchMethod"] = static_cast<uint8_t>(store.getMatchMethod());
  doc["sendMetadata"] = store.getSendMetadata();
  doc["syncClippings"] = store.getSyncClippings();
  doc["syncStats"] = store.getSyncStats();
  doc["syncOnSleep"] = store.getSyncOnSleep();
  doc["syncOnOpen"] = store.getSyncOnOpen();
  doc["syncBehavior"] = static_cast<uint8_t>(store.getSyncBehavior());
  JsonArray headers = doc["headers"].to<JsonArray>();
  for (const auto& header : store.getCustomHeaders()) {
    if (header.name.empty()) continue;
    JsonObject obj = headers.add<JsonObject>();
    obj["name"] = header.name;
    obj["value_obf"] = obfuscation::obfuscateToBase64(header.value);
  }
  doc["cfgVersion"] = KOREADER_CONFIG_VERSION;

  String json;
  JsonText::write(doc, json);
  return Storage.writeFile(path, json);
}

bool JsonSettingsIO::loadKOReader(KOReaderCredentialStore& store, const char* json, bool* needsResave) {
  if (needsResave) *needsResave = false;
  JsonDocument doc;
  auto error = JsonText::parse(doc, json);
  if (error) {
    LOG_ERR("KRS", "JSON parse error: %s", error.c_str());
    return false;
  }

  store.username = doc["username"] | std::string("");
  bool ok = false;
  store.password = obfuscation::deobfuscateFromBase64(doc["password_obf"] | "", &ok);
  if (!ok || store.password.empty()) {
    store.password = doc["password"] | std::string("");
    if (!store.password.empty() && needsResave) *needsResave = true;
  }
  store.serverUrl = doc["serverUrl"] | std::string("");
  // Before v2 an empty serverUrl meant sync.koreader.rocks; the default is now
  // the CrossPoint server. Pin the old URL so an existing account keeps working.
  // "configVersion" was this fork's pre-release spelling.
  const uint8_t configVersion = doc["cfgVersion"] | (doc["configVersion"] | static_cast<uint8_t>(1));
  if (configVersion < 2) {
    // No account yet means nothing to strand: let it take the new default.
    if (store.serverUrl.empty() && !store.username.empty()) {
      store.serverUrl = KOReaderCredentialStore::legacyDefaultServerUrl();
      LOG_DBG("KRS", "Pre-v2 config used the old default server; pinning %s", store.serverUrl.c_str());
    }
  }
  if ((configVersion < KOREADER_CONFIG_VERSION || doc["cfgVersion"].isNull()) && needsResave) *needsResave = true;
  // Absent: the CrossPoint type for the CrossPoint server, standard KOSync for
  // anything else (as upstream). A v2 file could not say CrossPoint, so its
  // Standard on the CrossPoint server becomes CrossPoint (the server takes both).
  const JsonVariantConst typeValue = doc["serverType"];
  const KOReaderServerType urlType =
      store.usesDefaultServer() ? KOReaderServerType::CROSSPOINT : KOReaderServerType::KOSYNC;
  if (typeValue.isNull()) {
    store.serverType = urlType;
    if (needsResave) *needsResave = true;
  } else {
    const uint8_t type = typeValue.as<uint8_t>();
    store.serverType = type <= static_cast<uint8_t>(KOReaderServerType::OTHER) ? static_cast<KOReaderServerType>(type)
                                                                               : KOReaderServerType::KOSYNC;
    if (configVersion < 3 && store.serverType == KOReaderServerType::KOSYNC) store.serverType = urlType;
  }
  uint8_t method = doc["matchMethod"] | (uint8_t)0;
  store.matchMethod = static_cast<DocumentMatchMethod>(method);
  store.sendMetadata = doc["sendMetadata"] | false;
  store.syncClippings = doc["syncClippings"] | false;
  store.syncStats = doc["syncStats"] | false;
  store.syncOnSleep = doc["syncOnSleep"] | false;
  store.syncOnOpen = doc["syncOnOpen"] | false;
  // A file from before the setting keeps asking every time; new setups get Smart.
  const JsonVariantConst behaviorValue = doc["syncBehavior"];
  const uint8_t behavior = behaviorValue | static_cast<uint8_t>(KOReaderSyncBehavior::ASK_EVERY_TIME);
  store.syncBehavior = behavior <= static_cast<uint8_t>(KOReaderSyncBehavior::SMART)
                           ? static_cast<KOReaderSyncBehavior>(behavior)
                           : KOReaderSyncBehavior::ASK_EVERY_TIME;
  if (behaviorValue.isNull() && needsResave) *needsResave = true;
  for (auto& header : store.customHeaders) header = HttpHeader{};
  size_t headerIndex = 0;
  // "customHeaders" was this fork's pre-release spelling.
  const JsonArrayConst headerArray = doc["headers"].is<JsonArrayConst>() ? doc["headers"].as<JsonArrayConst>()
                                                                         : doc["customHeaders"].as<JsonArrayConst>();
  if (!doc["headers"].is<JsonArrayConst>() && doc["customHeaders"].is<JsonArrayConst>() && needsResave)
    *needsResave = true;
  for (JsonObjectConst headerObj : headerArray) {
    if (headerIndex >= store.customHeaders.size()) break;
    store.customHeaders[headerIndex].name = headerObj["name"] | "";
    store.customHeaders[headerIndex].value = obfuscation::deobfuscateFromBase64(headerObj["value_obf"] | "");
    headerIndex++;
  }

  LOG_DBG("KRS", "Loaded KOReader credentials for user: %s", store.username.c_str());
  return true;
}

// ---- WifiCredentialStore ----

bool JsonSettingsIO::saveWifi(const WifiCredentialStore& store, const char* path) {
  JsonDocument doc;
  doc["lastConnectedSsid"] = store.getLastConnectedSsid();

  JsonArray arr = doc["credentials"].to<JsonArray>();
  for (const auto& cred : store.getCredentials()) {
    JsonObject obj = arr.add<JsonObject>();
    obj["ssid"] = cred.ssid;
    obj["password_obf"] = obfuscation::obfuscateToBase64(cred.password);
  }

  String json;
  JsonText::write(doc, json);
  return Storage.writeFile(path, json);
}

bool JsonSettingsIO::loadWifi(WifiCredentialStore& store, const char* json, bool* needsResave) {
  if (needsResave) *needsResave = false;
  JsonDocument doc;
  auto error = JsonText::parse(doc, json);
  if (error) {
    LOG_ERR("WCS", "JSON parse error: %s", error.c_str());
    return false;
  }

  store.lastConnectedSsid = doc["lastConnectedSsid"] | std::string("");

  store.credentials.clear();
  JsonArray arr = doc["credentials"].as<JsonArray>();
  for (JsonObject obj : arr) {
    if (store.credentials.size() >= store.MAX_NETWORKS) break;
    WifiCredential cred;
    cred.ssid = obj["ssid"] | std::string("");
    bool ok = false;
    const char* obfuscated = obj["password_obf"] | "";
    cred.password = obfuscation::deobfuscateFromBase64(obfuscated, &ok);
    if (!ok || cred.password.empty()) {
      cred.password = obj["password"] | std::string("");
      if (!cred.password.empty() && needsResave) *needsResave = true;
    }
    if (!ok && obfuscated[0] != '\0' && cred.password.empty()) {
      // A saved password this device cannot read (card copied from another
      // reader). Keeping it as an empty password would make the network look
      // open and fail with "General failure"; without it, picking the network
      // asks for the password.
      LOG_INF("WCS", "Saved password for %s is from another device; asking again", cred.ssid.c_str());
      continue;
    }
    store.credentials.push_back(cred);
  }

  LOG_DBG("WCS", "Loaded %zu WiFi credentials from file", store.credentials.size());
  return true;
}

// ---- RecentBooksStore ----

bool JsonSettingsIO::saveRecentBooks(const RecentBooksStore& store, const char* path) {
  JsonDocument doc;
  JsonArray arr = doc["books"].to<JsonArray>();
  for (const auto& book : store.getBooks()) {
    JsonObject obj = arr.add<JsonObject>();
    obj["path"] = book.path;
    obj["title"] = book.title;
    obj["author"] = book.author;
    obj["coverBmpPath"] = book.coverBmpPath;
    obj["progressPercent"] = book.progressPercent;
  }
  JsonArray shelved = doc["shelved"].to<JsonArray>();
  for (const auto& path : store.getShelvedPaths()) shelved.add(path);
  JsonArray pinned = doc["pinned"].to<JsonArray>();
  for (const auto& path : store.getPinnedPaths()) pinned.add(path);

  String json;
  JsonText::write(doc, json);
  return Storage.writeFile(path, json);
}

bool JsonSettingsIO::loadRecentBooks(RecentBooksStore& store, const char* json) {
  JsonDocument doc;
  auto error = JsonText::parse(doc, json);
  if (error) {
    LOG_ERR("RBS", "JSON parse error: %s", error.c_str());
    return false;
  }

  store.recentBooks.clear();
  JsonArray arr = doc["books"].as<JsonArray>();
  for (JsonObject obj : arr) {
    if (store.getCount() >= 10) break;
    RecentBook book;
    book.path = obj["path"] | std::string("");
    book.title = obj["title"] | std::string("");
    book.author = obj["author"] | std::string("");
    book.coverBmpPath = obj["coverBmpPath"] | std::string("");
    book.progressPercent = obj["progressPercent"] | int8_t(-1);
    store.recentBooks.push_back(book);
  }

  store.shelvedPaths.clear();
  JsonArray shelved = doc["shelved"].as<JsonArray>();
  store.shelvedPaths.reserve(shelved.size());
  for (JsonVariant v : shelved) {
    if (store.shelvedPaths.size() >= RecentBooksStore::MAX_SHELVED_BOOKS) break;
    const char* path = v.as<const char*>();
    if (path != nullptr && path[0] != '\0') store.shelvedPaths.emplace_back(path);
  }
  store.pinnedPaths.clear();
  JsonArray pinned = doc["pinned"].as<JsonArray>();
  store.pinnedPaths.reserve(pinned.size());
  for (JsonVariant v : pinned) {
    if (store.pinnedPaths.size() >= RecentBooksStore::MAX_PINNED_BOOKS) break;
    const char* path = v.as<const char*>();
    if (path != nullptr && path[0] != '\0') store.pinnedPaths.emplace_back(path);
  }

  LOG_DBG("RBS", "Recent books loaded from file (%d entries)", store.getCount());
  return true;
}

// ---- ReadingStatsStore ----

bool JsonSettingsIO::saveReadingStats(const ReadingStatsStore& store, const char* path) {
  JsonDocument doc;
  // v7 adds per-session bookId so the Sessions UI can show which book each
  // session was for, and allows dayOrdinal=0 entries for sessions recorded
  // without a valid clock (user can later set the date from the UI).
  // v8 adds timeOfDayMs, the lifetime morning/afternoon/evening/night split
  // the dashboard theme's "reader type" badge reads. Older files load with all
  // four buckets at zero, which reads as "New Reader" until time accrues.
  doc["formatVersion"] = 8;

  JsonArray days = doc["readingDays"].to<JsonArray>();
  for (const auto& day : store.getReadingDays()) {
    JsonObject dayObj = days.add<JsonObject>();
    dayObj["dayOrdinal"] = day.dayOrdinal;
    dayObj["readingMs"] = day.readingMs;
  }

  JsonArray legacyDays = doc["legacyReadingDays"].to<JsonArray>();
  for (const auto& day : store.legacyReadingDays) {
    JsonObject dayObj = legacyDays.add<JsonObject>();
    dayObj["dayOrdinal"] = day.dayOrdinal;
    dayObj["readingMs"] = day.readingMs;
  }

  JsonArray sessionLog = doc["sessionLog"].to<JsonArray>();
  for (const auto& session : store.getSessionLog()) {
    JsonObject sessionObj = sessionLog.add<JsonObject>();
    sessionObj["dayOrdinal"] = session.dayOrdinal;
    sessionObj["sessionMs"] = session.sessionMs;
    if (!session.bookId.empty()) {
      sessionObj["bookId"] = session.bookId;
    }
    // Optional: absent for sessions logged before progress was recorded.
    if (session.endProgressPercent != ReadingSessionLogEntry::PROGRESS_UNKNOWN) {
      sessionObj["endProgress"] = session.endProgressPercent;
    }
  }

  JsonArray timeOfDay = doc["timeOfDayMs"].to<JsonArray>();
  for (size_t i = 0; i < READING_TIME_BUCKET_COUNT; i++) {
    timeOfDay.add(store.timeOfDayMs[i]);
  }

  JsonArray books = doc["books"].to<JsonArray>();
  for (const auto& book : store.getBooks()) {
    JsonObject obj = books.add<JsonObject>();
    obj["bookId"] = book.bookId;
    obj["path"] = book.path;
    JsonArray knownPaths = obj["knownPaths"].to<JsonArray>();
    for (const auto& knownPath : book.knownPaths) {
      knownPaths.add(knownPath);
    }
    obj["title"] = book.title;
    obj["author"] = book.author;
    obj["coverBmpPath"] = book.coverBmpPath;
    obj["chapterTitle"] = book.chapterTitle;
    obj["totalReadingMs"] = book.totalReadingMs;
    obj["sessions"] = book.sessions;
    obj["lastSessionMs"] = book.lastSessionMs;
    obj["firstReadAt"] = book.firstReadAt;
    obj["lastReadAt"] = book.lastReadAt;
    obj["completedAt"] = book.completedAt;
    obj["lastProgressPercent"] = book.lastProgressPercent;
    obj["chapterProgressPercent"] = book.chapterProgressPercent;
    obj["completed"] = book.completed;

    JsonArray bookDays = obj["readingDays"].to<JsonArray>();
    for (const auto& day : book.readingDays) {
      JsonObject dayObj = bookDays.add<JsonObject>();
      dayObj["dayOrdinal"] = day.dayOrdinal;
      dayObj["readingMs"] = day.readingMs;
    }
  }

  String json;
  JsonText::write(doc, json);
  return Storage.writeFile(path, json);
}

bool JsonSettingsIO::loadReadingStats(ReadingStatsStore& store, const char* json) {
  JsonDocument doc;
  auto error = JsonText::parse(doc, json);
  if (error) {
    LOG_ERR("RST", "JSON parse error: %s", error.c_str());
    return false;
  }

  store.books.clear();
  store.legacyReadingDays.clear();
  store.readingDays.clear();
  store.sessionLog.clear();
  for (uint64_t& bucket : store.timeOfDayMs) {
    bucket = 0;
  }
  store.dirty = false;

  const uint32_t formatVersion = doc["formatVersion"] | static_cast<uint32_t>(1);

  auto appendReadingDays = [](std::vector<ReadingDayStats>& destination, JsonArray source) {
    for (JsonVariant value : source) {
      ReadingDayStats day;
      if (value.is<JsonObject>()) {
        JsonObject obj = value.as<JsonObject>();
        day.dayOrdinal = obj["dayOrdinal"] | static_cast<uint32_t>(0);
        day.readingMs = obj["readingMs"] | static_cast<uint64_t>(0);
      } else {
        day.dayOrdinal = value | static_cast<uint32_t>(0);
        day.readingMs = 0;
      }
      if (day.dayOrdinal != 0) {
        destination.push_back(day);
      }
    }
  };

  appendReadingDays(store.readingDays, doc["readingDays"].as<JsonArray>());
  if (formatVersion >= 2) {
    appendReadingDays(store.legacyReadingDays, doc["legacyReadingDays"].as<JsonArray>());
    if (formatVersion < 6 && store.legacyReadingDays.empty()) {
      store.legacyReadingDays = store.readingDays;
    }
  } else {
    store.legacyReadingDays = store.readingDays;
  }

  if (formatVersion >= 4) {
    for (JsonObject sessionObj : doc["sessionLog"].as<JsonArray>()) {
      ReadingSessionLogEntry session;
      session.dayOrdinal = sessionObj["dayOrdinal"] | static_cast<uint32_t>(0);
      session.sessionMs = sessionObj["sessionMs"] | static_cast<uint32_t>(0);
      // v7 added bookId; pre-v7 falls back to empty and gets filled in by the
      // best-effort migration below once we've loaded all the books.
      session.bookId = sessionObj["bookId"] | std::string("");
      // Optional key (no format bump: older firmware ignores it). Out-of-range
      // values read as unknown rather than replaying a bogus percent.
      const int endProgress = sessionObj["endProgress"] | -1;
      session.endProgressPercent = (endProgress >= 0 && endProgress <= 100) ? static_cast<uint8_t>(endProgress)
                                                                            : ReadingSessionLogEntry::PROGRESS_UNKNOWN;
      if (session.sessionMs == 0) {
        continue;  // 0-duration is meaningless either way
      }
      // v7+ allows dayOrdinal=0 (unsynced session, user can date it later).
      // For older formats we kept the old drop-if-no-date guard so we don't
      // surface entries that the writer would have rejected.
      if (formatVersion < 7 && session.dayOrdinal == 0) {
        continue;
      }
      store.sessionLog.push_back(session);
    }
  } else {
    store.dirty = true;
  }

  if (formatVersion >= 8) {
    JsonArray timeOfDay = doc["timeOfDayMs"].as<JsonArray>();
    size_t bucket = 0;
    for (JsonVariant value : timeOfDay) {
      if (bucket >= READING_TIME_BUCKET_COUNT) {
        break;
      }
      store.timeOfDayMs[bucket++] = value | static_cast<uint64_t>(0);
    }
  }

  JsonArray books = doc["books"].as<JsonArray>();
  for (JsonObject obj : books) {
    ReadingBookStats book;
    book.bookId = obj["bookId"] | std::string("");
    book.path = obj["path"] | std::string("");
    if (book.path.empty()) {
      continue;
    }
    for (JsonVariant value : obj["knownPaths"].as<JsonArray>()) {
      const std::string knownPath = value | std::string("");
      if (!knownPath.empty()) {
        book.knownPaths.push_back(knownPath);
      }
    }
    book.title = obj["title"] | std::string("");
    book.author = obj["author"] | std::string("");
    book.coverBmpPath = obj["coverBmpPath"] | std::string("");
    book.chapterTitle = obj["chapterTitle"] | std::string("");
    book.totalReadingMs = obj["totalReadingMs"] | static_cast<uint64_t>(0);
    book.sessions = obj["sessions"] | static_cast<uint32_t>(0);
    book.lastSessionMs = obj["lastSessionMs"] | static_cast<uint32_t>(0);
    book.firstReadAt = obj["firstReadAt"] | static_cast<uint32_t>(0);
    book.lastReadAt = obj["lastReadAt"] | static_cast<uint32_t>(0);
    book.completedAt = obj["completedAt"] | static_cast<uint32_t>(0);
    book.lastProgressPercent = obj["lastProgressPercent"] | static_cast<uint8_t>(0);
    book.chapterProgressPercent = obj["chapterProgressPercent"] | static_cast<uint8_t>(0);
    book.completed = obj["completed"] | false;
    if (formatVersion >= 2) {
      appendReadingDays(book.readingDays, obj["readingDays"].as<JsonArray>());
    }
    if (formatVersion < 3 || book.bookId.empty()) {
      store.dirty = true;
    }
    store.books.push_back(std::move(book));
  }

  if (formatVersion < 6) {
    store.convertLegacyReadingDaysToUnassigned();
    store.dirty = true;
  }

  // v6 sessionLog entries didn't carry a bookId. Best-effort: attach the book
  // that had the most reading on that day, so the Sessions UI has something
  // sensible to show. Leaves bookId empty when no book matched the day at all
  // (the UI renders that as "Unknown book").
  if (formatVersion < 7) {
    for (auto& session : store.sessionLog) {
      if (!session.bookId.empty() || session.dayOrdinal == 0) {
        continue;
      }
      const ReadingBookStats* best = nullptr;
      uint64_t bestMs = 0;
      for (const auto& book : store.books) {
        for (const auto& day : book.readingDays) {
          if (day.dayOrdinal == session.dayOrdinal && day.readingMs > bestMs) {
            bestMs = day.readingMs;
            best = &book;
          }
        }
      }
      if (best != nullptr) {
        session.bookId = best->bookId;
      }
    }
    store.dirty = true;
  }

  store.rebuildAggregatedReadingDays();
  LOG_DBG("RST", "Reading stats loaded from file (%d books)", static_cast<int>(store.books.size()));
  return true;
}

bool JsonSettingsIO::loadReadingStatsFromFile(ReadingStatsStore& store, const char* path) {
  if (!Storage.exists(path)) {
    return false;
  }
  // Not Storage.readFile(): its 50 000-byte ceiling silently refused a stats
  // file that had grown to 50 KB (30 books, 97 days, the 256-entry session
  // log), the store then came up empty, and the next endSession() overwrote a
  // year of history with a 2 KB file (2026-11-26). The stats file is the one
  // JSON on the card that grows for the life of the device, so it gets its own
  // ceiling. ArduinoJson copies every string, so parsing takes roughly the
  // file size again on the heap; the ceiling is where the C3 boards would OOM
  // in the parser anyway, and ReadingStatsStore::loadFromFile() preserves the
  // file when a load fails for any reason.
  static constexpr size_t STATS_MAX_BYTES = 256 * 1024;
  std::string json;
  if (!Storage.readFileToString("RST", path, STATS_MAX_BYTES, json)) {
    LOG_ERR("RST", "Could not read %s", path);
    return false;
  }
  return loadReadingStats(store, json.c_str());
}

// ---- BookFusionTokenStore ----

bool JsonSettingsIO::saveBookFusion(const BookFusionTokenStore& store, const char* path) {
  JsonDocument doc;
  doc["access_token_obf"] = obfuscation::obfuscateToBase64(store.getToken());

  String json;
  JsonText::write(doc, json);
  return Storage.writeFile(path, json);
}

bool JsonSettingsIO::loadBookFusion(BookFusionTokenStore& store, const char* json) {
  JsonDocument doc;
  auto error = JsonText::parse(doc, json);
  if (error) {
    LOG_ERR("BFS", "JSON parse error: %s", error.c_str());
    return false;
  }

  bool ok = false;
  std::string token = obfuscation::deobfuscateFromBase64(doc["access_token_obf"] | "", &ok);
  if (ok && !token.empty()) {
    store.setToken(token);
    LOG_DBG("BFS", "Loaded BookFusion token (%zu chars)", token.size());
  } else {
    LOG_DBG("BFS", "No valid BookFusion token found");
    store.clearToken();
  }

  return true;
}

// ---- Bookmarks ----

bool JsonSettingsIO::saveBookmarks(const std::vector<BookmarkEntry>& bookmarks, const char* path) {
  JsonDocument doc;
  JsonArray arr = doc["bookmarks"].to<JsonArray>();

  LOG_DBG("BKM", "Saving %zu bookmarks to file", bookmarks.size());
  for (const auto& bookmark : bookmarks) {
    JsonObject obj = arr.add<JsonObject>();
    obj["xpath"] = bookmark.xpath;
    obj["percentage"] = bookmark.percentage;
    obj["summary"] = bookmark.summary;
    // Only written when set: files stay byte-identical for unnamed bookmarks, and
    // firmware that predates names reads the rest of the entry unchanged.
    if (!bookmark.name.empty()) {
      obj["name"] = bookmark.name;
    }
    if (bookmark.bookFusionId != 0) {
      obj["bf_id"] = bookmark.bookFusionId;
    }
  }

  String json;
  JsonText::write(doc, json);
  return Storage.writeFile(path, json);
}

bool JsonSettingsIO::loadBookmarks(std::vector<BookmarkEntry>& bookmarks, const char* json) {
  JsonDocument doc;
  auto error = JsonText::parse(doc, json);
  if (error) {
    LOG_ERR("BKM", "JSON parse error: %s", error.c_str());
    return false;
  }

  JsonArray arr = doc["bookmarks"].as<JsonArray>();
  bookmarks.clear();
  bookmarks.reserve(arr.size());
  for (JsonObject obj : arr) {
    bookmarks.emplace_back();
    auto& bookmark = bookmarks.back();
    bookmark.xpath = obj["xpath"] | std::string("");
    bookmark.percentage = obj["percentage"] | static_cast<float>(0);
    bookmark.summary = obj["summary"] | std::string("");
    bookmark.name = obj["name"] | std::string("");
    bookmark.bookFusionId = obj["bf_id"] | 0u;
    if (bookmark.name.size() > BookmarkEntry::MAX_NAME_LENGTH) {
      bookmark.name.resize(BookmarkEntry::MAX_NAME_LENGTH);
    }
  }

  LOG_DBG("BKM", "Loaded %zu bookmarks from file", bookmarks.size());
  return true;
}
