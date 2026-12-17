#include "SettingsActivity.h"

#include <DevicePolicy.h>
#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <Logging.h>
#include <WiFi.h>

#include <algorithm>
#include <cstring>
#include <iterator>

#include "AboutActivity.h"
#include "BatteryActivity.h"
#include "BluetoothSettingsActivity.h"
#include "BookFusionSettingsActivity.h"
#include "ButtonRemapActivity.h"
#include "ClearCacheActivity.h"
#include "ControlCenterTilesActivity.h"
#include "CrossPointSettings.h"
#include "DictionarySelectActivity.h"
#include "DownloadUpdateFromUrlActivity.h"
#include "EdgeSwipeActionsActivity.h"
#include "FontDownloadActivity.h"
#include "FontLayoutPreviewActivity.h"
#include "FontSelectionActivity.h"
#include "FrontlightBrightnessActivity.h"
#include "FrontlightScheduleEditActivity.h"
#include "FrontlightScheduleListActivity.h"
#include "HardcoverPushActivity.h"
#include "KOReaderSettingsActivity.h"
#include "LanguageSelectActivity.h"
#include "ManualDateActivity.h"
#include "MappedInputManager.h"
#include "OpdsServerListActivity.h"
#include "OtaUpdateActivity.h"
#include "ReaderControlsActivity.h"
#include "ReaderMenuSettingsActivity.h"
#include "RecacheMetadataActivity.h"
#include "ReleaseNotesActivity.h"
#include "ResetStatsActivity.h"
#include "SdCardFontGlobals.h"
#include "SdFirmwareUpdateActivity.h"
#include "SettingsList.h"
#include "SilentRestart.h"
#include "SleepThemeSelectActivity.h"
#include "StatsDataActivity.h"
#include "StatusBarSettingsActivity.h"
#include "TimeZoneSelectActivity.h"
#include "activities/home/LibraryActivity.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/plugins/PluginCatalogActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/FirmwareFlasher.h"
#include "sleeptheme/SleepThemeRenderer.h"
#include "util/FrontlightScheduler.h"
#include "util/TimeUtils.h"
#include "util/TimeZoneRegistry.h"
#include "util/TouchListNav.h"

namespace {
// Device-only sections carved out of the web UI's categories. A key listed here
// goes to that section; every other row follows its SettingInfo::category.
enum class DeviceSection : uint8_t { ByCategory, Sleep, Controls, Library, Network, Clock };

struct KeySection {
  const char* key;
  DeviceSection section;
};

constexpr KeySection KEY_SECTIONS[] = {
    {"seamlessSleepScreen", DeviceSection::Sleep},
    {"gray16SleepCover", DeviceSection::Sleep},
    {"sleepFullRefresh", DeviceSection::Sleep},
    {"sleepTimeout", DeviceSection::Sleep},
    {"frontButtonFollowOrientation", DeviceSection::Controls},
    {"yoloSelection", DeviceSection::Controls},
    {"sideButtonLayout", DeviceSection::Controls},
    {"longPressChapterSkip", DeviceSection::Controls},
    {"longPressAction", DeviceSection::Controls},
    {"shortPwrBtn", DeviceSection::Controls},
    {"tiltPageTurn", DeviceSection::Controls},
    {"tiltNextPageOnly", DeviceSection::Controls},
    {"tiltSensitivity", DeviceSection::Controls},
    {"disablePageTurnGestures", DeviceSection::Controls},
    {"showButtonHints", DeviceSection::Controls},
    {"folderView", DeviceSection::Library},
    {"libraryHideFinished", DeviceSection::Library},
    {"finishedBookFolder", DeviceSection::Library},
    {"sortMode", DeviceSection::Library},
    {"groupSortMode", DeviceSection::Library},
    {"autosyncMode", DeviceSection::Network},
    {"dateFormat", DeviceSection::Clock},
    {"bootClockSync", DeviceSection::Clock},
};

// Root-list row for each section: what it holds, and its icon.
struct SectionRow {
  StrId name;
  StrId description;
  UIIcon icon;
};

constexpr SectionRow SECTION_ROWS[] = {
    {StrId::STR_CAT_DISPLAY, StrId::STR_CAT_DISPLAY_DESC, UIIcon::Monitor},
    {StrId::STR_SLEEP, StrId::STR_SLEEP_DESC, UIIcon::Moon},
    {StrId::STR_CAT_READER, StrId::STR_CAT_READER_DESC, UIIcon::Book},
    {StrId::STR_CAT_CONTROLS, StrId::STR_CAT_CONTROLS_DESC, UIIcon::Pointer},
    {StrId::STR_LIBRARY, StrId::STR_LIBRARY_SETTINGS_DESC, UIIcon::Library},
    {StrId::STR_CAT_NETWORK, StrId::STR_CAT_NETWORK_DESC, UIIcon::Wifi},
    {StrId::STR_CAT_STATS, StrId::STR_CAT_STATS_DESC, UIIcon::Stats},
    {StrId::STR_CAT_DATE_TIME, StrId::STR_CAT_DATE_TIME_DESC, UIIcon::Clock},
    {StrId::STR_CAT_SYSTEM, StrId::STR_CAT_SYSTEM_DESC, UIIcon::Cog},
    {StrId::STR_CAT_DEV, StrId::STR_CAT_DEV_DESC, UIIcon::Settings},
};

const SectionRow* sectionRowFor(const StrId name) {
  for (const auto& row : SECTION_ROWS) {
    if (row.name == name) return &row;
  }
  return nullptr;
}

DeviceSection deviceSectionForKey(const char* key) {
  if (key == nullptr) return DeviceSection::ByCategory;
  for (const auto& entry : KEY_SECTIONS) {
    if (std::strcmp(entry.key, key) == 0) return entry.section;
  }
  return DeviceSection::ByCategory;
}
}  // namespace

// The visible sections, in display order. Dev is listed only while Dev Mode is
// on; it is toggled from System, so this runs again each time the root is shown.
void SettingsActivity::buildCategories() {
  struct Section {
    StrId name;
    const std::vector<SettingInfo>* rows;
  };
  const Section sections[] = {
      {StrId::STR_CAT_DISPLAY, &displaySettings}, {StrId::STR_SLEEP, &sleepSettings},
      {StrId::STR_CAT_READER, &readerSettings},   {StrId::STR_CAT_CONTROLS, &controlsSettings},
      {StrId::STR_LIBRARY, &librarySettings},     {StrId::STR_CAT_NETWORK, &networkSettings},
      {StrId::STR_CAT_STATS, &statsSettings},     {StrId::STR_CAT_DATE_TIME, &clockSettings},
      {StrId::STR_CAT_SYSTEM, &systemSettings},   {StrId::STR_CAT_DEV, &devSettings},
  };
  categoryNames.clear();
  categoryLists.clear();
  categoryNames.reserve(std::size(sections));
  categoryLists.reserve(std::size(sections));
  for (const auto& section : sections) {
    if (section.rows == &devSettings && !SETTINGS.devMode) continue;
    if (section.rows->empty()) continue;  // e.g. nothing left for this board
    categoryNames.push_back(section.name);
    categoryLists.push_back(section.rows);
  }
  categoryCount = static_cast<int>(categoryNames.size());
}

void SettingsActivity::openCategory(const int categoryIndex) {
  if (categoryIndex < 0 || categoryIndex >= categoryCount) return;
  openCategoryIndex = categoryIndex;
  currentSettings = categoryLists[categoryIndex];
  settingsCount = static_cast<int>(currentSettings->size());
  selectedSettingIndex = 0;
  requestUpdate();
}

void SettingsActivity::closeCategory() {
  rootSelectedIndex = openCategoryIndex;
  openCategoryIndex = ROOT;
  buildCategories();
  if (rootSelectedIndex >= categoryCount) rootSelectedIndex = categoryCount - 1;
  requestUpdate();
}

void SettingsActivity::activateSelected() {
  if (openCategoryIndex == ROOT) {
    openCategory(rootSelectedIndex);
    return;
  }
  toggleCurrentSetting();
  requestUpdate();
}

void SettingsActivity::onEnter() {
  Activity::onEnter();

  // Build per-category vectors from the shared settings list
  for (auto* rows : {&displaySettings, &sleepSettings, &readerSettings, &controlsSettings, &librarySettings,
                     &networkSettings, &statsSettings, &clockSettings, &systemSettings, &devSettings}) {
    rows->clear();
  }

  // Each kept row is copied into its category list; the shared list itself is
  // visited, never stored, so it is not resident once this returns.
  auto addRow = [this](const SettingInfo& setting) {
    if (setting.category == StrId::STR_NONE_OPT) return;
    if (setting.visibleIf && !setting.visibleIf()) return;
    // Device-only override: hide the built-in fontFamily Enum so the FontFamily
    // Action (appended below) is the single picker entry. Web UI still sees the
    // Enum because CrossPointWebServer visits the same list itself.
    if (setting.type == SettingType::ENUM && setting.key && std::strcmp(setting.key, "fontFamily") == 0) return;
    // Device-only override: these reader settings are now edited through the
    // Font & Layout preview (with live sample text), so hide the redundant flat
    // rows from the device Settings list. They remain in the web UI, which
    // visits the same list itself.
    if (setting.key &&
        (std::strcmp(setting.key, "fontSize") == 0 || std::strcmp(setting.key, "lineHeight") == 0 ||
         std::strcmp(setting.key, "wordSpacing") == 0 || std::strcmp(setting.key, "characterSpacing") == 0 ||
         std::strcmp(setting.key, "paragraphIndent") == 0 || std::strcmp(setting.key, "paragraphAlignment") == 0 ||
         std::strcmp(setting.key, "screenMargin") == 0 || std::strcmp(setting.key, "extraParagraphSpacing") == 0 ||
         std::strcmp(setting.key, "bionicReading") == 0 || std::strcmp(setting.key, "textAaMode") == 0 ||
         std::strcmp(setting.key, "orientation") == 0)) {
      return;
    }
    // Device-only override: the "if found" contact is a free-text field with no
    // on-device keyboard entry path, so it is edited from the web UI only. The
    // web UI visits the same list itself, so it still sees this entry.
    if (setting.key && std::strcmp(setting.key, "returnContact") == 0) return;
    // Device-only override: the theme folder is a free-text field too; on the
    // device it is picked from the installed themes by the SleepTheme action row
    // inserted below.
    if (setting.key && std::strcmp(setting.key, "sleepTheme") == 0) return;
    switch (deviceSectionForKey(setting.key)) {
      case DeviceSection::Sleep:
        sleepSettings.push_back(setting);
        return;
      case DeviceSection::Controls:
        controlsSettings.push_back(setting);
        return;
      case DeviceSection::Library:
        librarySettings.push_back(setting);
        return;
      case DeviceSection::Network:
        networkSettings.push_back(setting);
        return;
      case DeviceSection::Clock:
        clockSettings.push_back(setting);
        return;
      case DeviceSection::ByCategory:
        break;
    }
    if (setting.category == StrId::STR_CAT_DISPLAY) {
      displaySettings.push_back(setting);
    } else if (setting.category == StrId::STR_CAT_READER) {
      readerSettings.push_back(setting);
    } else if (setting.category == StrId::STR_CAT_STATS) {
      statsSettings.push_back(setting);
    } else if (setting.category == StrId::STR_CAT_SYSTEM) {
      systemSettings.push_back(setting);
    } else if (setting.category == StrId::STR_CAT_DEV) {
      // Value settings tagged Dev land above the Dev tab's action rows appended
      // below. The tab itself is only shown when Dev Mode is on.
      devSettings.push_back(setting);
    }
    // Web-only categories (KOReader Sync, OPDS Browser) are skipped for device UI
  };
  forEachUiSetting(addRow);

  // Schedules sit right under the rows they time: brightness/warmth on a lit
  // board, Dark Mode on boards without a light (where they only drive it).
  {
    const bool light = FrontlightScheduler::controlsLight();
    auto after = displaySettings.end();
    for (auto it = displaySettings.begin(); it != displaySettings.end(); ++it) {
      if (light ? (it->valuePtr == &CrossPointSettings::frontlightBrightness ||
                   it->valuePtr == &CrossPointSettings::frontlightWarmth)
                : it->valuePtr == &CrossPointSettings::darkMode) {
        after = it + 1;
      }
    }
    displaySettings.insert(
        after, SettingInfo::Action(FrontlightScheduleEditActivity::titleId(), SettingAction::FrontlightSchedule));
  }
#if FREEINK_DEVICE_EEGO_A4
  displaySettings.push_back(SettingInfo::Action(StrId::STR_EEGO_A4_CALIBRATE_DISPLAY, SettingAction::CalibrateDisplay));
#endif

  // Sleep Theme sits where the sleep settings start, above Seamless Sleep.
  {
    auto at = sleepSettings.end();
    for (auto it = sleepSettings.begin(); it != sleepSettings.end(); ++it) {
      if (it->key && std::strcmp(it->key, "seamlessSleepScreen") == 0) {
        at = it;
        break;
      }
    }
    sleepSettings.insert(at, SettingInfo::Action(StrId::STR_SLEEP_THEME, SettingAction::SleepTheme));
  }

  // Append device-only ACTION items — button remap goes first in System
#if !FREEINK_CAP_TOUCH
  // X4 Pro has no front buttons; the remap wizard would wait forever for
  // presses that cannot happen.
  controlsSettings.insert(controlsSettings.begin(),
                          SettingInfo::Action(StrId::STR_REMAP_FRONT_BUTTONS, SettingAction::RemapFrontButtons));
#endif
  networkSettings.insert(networkSettings.begin(),
                         SettingInfo::Action(StrId::STR_WIFI_NETWORKS, SettingAction::Network));
  networkSettings.push_back(SettingInfo::Action(StrId::STR_KOREADER_SYNC, SettingAction::KOReaderSync));
  networkSettings.push_back(SettingInfo::Action(StrId::STR_BF_SYNC, SettingAction::BookFusionSync));
  controlsSettings.push_back(SettingInfo::Action(StrId::STR_READER_CONTROLS, SettingAction::ReaderControls));
#if FREEINK_CAP_TOUCH
  // Its four rows are edited on their own screen here; the web UI lists them
  // under their category (SettingsList.h), which the device skips.
  controlsSettings.push_back(SettingInfo::Action(StrId::STR_EDGE_SWIPE_ACTIONS, SettingAction::EdgeSwipeActions));
#endif
#if FREEINK_CAP_FRONTLIGHT
  // Only boards with a light have the Control Center.
  controlsSettings.push_back(SettingInfo::Action(StrId::STR_CONTROL_CENTER_BUTTONS, SettingAction::ControlCenterTiles));
#endif
  controlsSettings.push_back(SettingInfo::Action(StrId::STR_BT_PAGE_TURNER, SettingAction::Bluetooth));
#if CROSSPOINT_SD_PLUGINS
  // The Plugins master switch sits right above the plugin list it gates.
  {
    auto it = std::find_if(systemSettings.begin(), systemSettings.end(), [](const SettingInfo& info) {
      return info.valuePtr == &CrossPointSettings::pluginsEnabled;
    });
    if (it != systemSettings.end()) {
      SettingInfo toggle = std::move(*it);
      systemSettings.erase(it);
      systemSettings.push_back(std::move(toggle));
    }
  }
  systemSettings.push_back(SettingInfo::Action(StrId::STR_PLUGINS, SettingAction::Plugins));
#endif
  // Hidden on a single-slot partition table (a Picco still on Onyx's stock
  // layout): there is nowhere to flash an update but over the running app.
  if (firmware_flash::canSelfUpdate()) {
    systemSettings.push_back(SettingInfo::Action(StrId::STR_CHECK_UPDATES, SettingAction::CheckForUpdates));
    systemSettings.push_back(SettingInfo::Action(StrId::STR_SD_FIRMWARE_UPDATE, SettingAction::SdFirmwareUpdate));
  }
  systemSettings.push_back(SettingInfo::Action(StrId::STR_LANGUAGE, SettingAction::Language));
  systemSettings.push_back(SettingInfo::Action(StrId::STR_BATTERY, SettingAction::Battery));
  // Feature Guide: reopens the tour shown once on Home.
  systemSettings.push_back(SettingInfo::Action(StrId::STR_FEATURE_GUIDE, SettingAction::ReleaseNotes));
  // Stats tab device-only actions (date/timezone pickers). The daily goal +
  // min-session-length Enum entries are already populated above from
  // SettingsList — these actions go below them.
  clockSettings.push_back(SettingInfo::Action(StrId::STR_SET_DATE, SettingAction::SetDate));
  clockSettings.push_back(SettingInfo::Action(StrId::STR_TIME_ZONE, SettingAction::TimeZone));
  // Device-only row (no key, so it never reaches the resident SettingsList or
  // the JSON loop; JsonSettingsIO persists clockDst by hand). The order of the
  // values is TimeZoneRegistry::DstMode. Applied lazily by configureTimezone().
  clockSettings.push_back(SettingInfo::Enum(StrId::STR_CLOCK_DST, &CrossPointSettings::clockDst,
                                            {StrId::STR_CLOCK_DST_AUTO, StrId::STR_STATE_ON, StrId::STR_STATE_OFF}));
  // Data management: lossless JSON export/import (round-trip backup), a
  // one-way StoryGraph-compatible CSV of the book catalog, and a push of every
  // book's progress to Hardcover.
  statsSettings.push_back(SettingInfo::Action(StrId::STR_EXPORT_READING_STATS, SettingAction::ExportStats));
  statsSettings.push_back(SettingInfo::Action(StrId::STR_IMPORT_READING_STATS, SettingAction::ImportStats));
  statsSettings.push_back(SettingInfo::Action(StrId::STR_EXPORT_STORYGRAPH, SettingAction::ExportStoryGraph));
  statsSettings.push_back(SettingInfo::Action(StrId::STR_PUSH_TO_HARDCOVER, SettingAction::PushToHardcover));

  // --- Dev tools ---
  // These are all testing aids / risky operations, collected under a dedicated
  // Dev tab that is only shown when Dev Mode is enabled (see category assembly
  // below). Dev Mode itself is toggled from the System tab.
  // Clear Reading Cache: testing aid.
  devSettings.push_back(SettingInfo::Action(StrId::STR_CLEAR_READING_CACHE, SettingAction::ClearCache));
  // Recache Library: forces a full SD re-scan on the next library open. Safety
  // net for the rare case the library index misses a file added outside the
  // normal download/upload paths (its dir-mtime validation can't see SD-root
  // additions on FAT).
  devSettings.push_back(SettingInfo::Action(StrId::STR_RECACHE_LIBRARY, SettingAction::RecacheLibrary));
  // Recache Metadata: builds book.bin for any book that lacks it, so tags (and
  // other metadata) exist for books that have never been opened. Needed to make
  // Tag-folder mode complete. Slow (full parse per uncached book).
  devSettings.push_back(SettingInfo::Action(StrId::STR_RECACHE_METADATA, SettingAction::RecacheMetadata));
  // Refresh BookFusion Data lives in the BookFusion Sync submenu.
  // Download Update from URL: raw-writes firmware (bypasses image verify) — bricking
  // risk for casual users.
  devSettings.push_back(SettingInfo::Action(StrId::STR_DOWNLOAD_FROM_URL, SettingAction::DownloadFromUrl));
  // Reset Reading Stats: testing aid.
  devSettings.push_back(SettingInfo::Action(StrId::STR_RESET_READING_STATS, SettingAction::ResetStats));
  // About: read-only device diagnostics plus the support-file export. Dev tab
  // since 2.0.1; the Settings header already names the firmware version.
  devSettings.push_back(SettingInfo::Action(StrId::STR_ABOUT, SettingAction::About));

  readerSettings.push_back(SettingInfo::Action(StrId::STR_FONT_LAYOUT_PREVIEW, SettingAction::FontLayoutPreview));
  // Font Download lives HERE, not inside the Font & Layout preview: launched
  // from the preview, the whole live-preview state (prewarmed sample glyphs)
  // stayed resident under the download's TLS session and ate its heap
  // (observed on-device). From this list the route is as lean as it gets.
  readerSettings.push_back(SettingInfo::Action(StrId::STR_FONT_DOWNLOAD, SettingAction::FontDownload));
  readerSettings.push_back(SettingInfo::Action(StrId::STR_CUSTOMISE_STATUS_BAR, SettingAction::CustomiseStatusBar));
  readerSettings.push_back(SettingInfo::Action(StrId::STR_CUSTOMISE_READER_MENU, SettingAction::ReaderMenu));
  // Dictionary: always listed. It used to be hidden until a usable folder
  // existed under /dictionaries, which was right when the only way to get one
  // was to copy it there from a computer — but the picker now owns the
  // downloader, so hiding the row hides the only route to a first dictionary.
  readerSettings.push_back(SettingInfo::Action(StrId::STR_DICTIONARY, SettingAction::Dictionary));
  // Font family (built-in + SD) is edited inside the Font & Layout preview,
  // so it is not listed separately here.

  buildCategories();

  // Open on the section list.
  openCategoryIndex = ROOT;
  rootSelectedIndex = 0;
  selectedSettingIndex = 0;
  currentSettings = nullptr;
  settingsCount = 0;

  // Trigger first update
  requestUpdate();
}

void SettingsActivity::onExit() {
  Activity::onExit();

  UITheme::getInstance().reload();  // Re-apply theme in case it was changed
}

void SettingsActivity::loop() {
  const bool atRoot = openCategoryIndex == ROOT;
  const int count = atRoot ? categoryCount : settingsCount;
  int& selected = atRoot ? rootSelectedIndex : selectedSettingIndex;

  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    if (atRoot) {
      SETTINGS.saveToFile();
      onGoHome();
    } else {
      closeCategory();
    }
    return;
  }

  // Full Touch: the first tap on a row moves the cursor there, a tap on the
  // selected row opens the section or toggles/activates the setting.
  // The root is an icon + description list (like File Transfer); a section's
  // settings are single large-text rows.
  int tappedIndex;
  switch (TouchListNav::tapRow(mappedInput, listRect(), count, selected, /*hasSubtitle=*/atRoot, tappedIndex,
                               /*largeText=*/!atRoot)) {
    case TouchListNav::TapResult::SelectionMoved:
      selected = tappedIndex;
      requestUpdate();
      return;
    case TouchListNav::TapResult::Activated:
      selected = tappedIndex;
      activateSelected();
      return;
    case TouchListNav::TapResult::None:
      break;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    activateSelected();
    return;
  }

  buttonNavigator.onNextRelease([this, &selected, count] {
    selected = ButtonNavigator::nextIndex(selected, count);
    requestUpdate();
  });

  buttonNavigator.onPreviousRelease([this, &selected, count] {
    selected = ButtonNavigator::previousIndex(selected, count);
    requestUpdate();
  });

  // Full Touch: a vertical swipe turns a page, matching the plain list screens.
  const int pageItems = GUI.listGeometry(listRect(), selected, /*hasSubtitle=*/atRoot, /*largeText=*/!atRoot).pageItems;
  if (TouchListNav::pageSwipe(mappedInput, count, pageItems, selected)) {
    requestUpdate();
  }
}

void SettingsActivity::toggleCurrentSetting() {
  const int selectedSetting = selectedSettingIndex;
  if (currentSettings == nullptr || selectedSetting < 0 || selectedSetting >= settingsCount) {
    return;
  }

  const auto& setting = (*currentSettings)[selectedSetting];

  if (setting.type == SettingType::TOGGLE && setting.valuePtr != nullptr) {
    // Toggle the boolean value using the member pointer
    const bool currentValue = SETTINGS.*(setting.valuePtr);
    SETTINGS.*(setting.valuePtr) = !currentValue;
    SETTINGS.settingSetByUser(setting.valuePtr);
  } else if (setting.type == SettingType::ENUM) {
    if (setting.valuePtr != nullptr) {
      const uint8_t currentValue = SETTINGS.*(setting.valuePtr);
      SETTINGS.*(setting.valuePtr) = (currentValue + 1) % static_cast<uint8_t>(setting.enumValues.size());
      SETTINGS.settingSetByUser(setting.valuePtr);
    } else if (setting.valueGetter && setting.valueSetter) {
      const uint8_t currentValue = setting.valueGetter();
      setting.valueSetter((currentValue + 1) % static_cast<uint8_t>(setting.enumValues.size()));
    } else {
      return;
    }
  } else if (setting.type == SettingType::VALUE && setting.valuePtr != nullptr) {
#if FREEINK_CAP_FRONTLIGHT
    if (setting.valuePtr == &CrossPointSettings::frontlightBrightness) {
      // Too many useful levels to tap-cycle — the dim end alone wants five rungs
      // — so this row opens the picker, which previews each level live and
      // returns the chosen one. See util/FrontlightLevels.h.
      startActivityForResult(std::make_unique<FrontlightBrightnessActivity>(
                                 renderer, mappedInput, SETTINGS.frontlightBrightness, SETTINGS.frontlightWarmth),
                             [](const ActivityResult& result) {
                               if (const auto* picked = std::get_if<FrontlightResult>(&result.data)) {
                                 SETTINGS.frontlightBrightness = picked->brightness;
                                 SETTINGS.saveToFile();
                               }
                               // Also covers the cancel path: the picker already
                               // restored the light, this just keeps the two in step.
                               halFrontlight.apply(SETTINGS.frontlightBrightness, SETTINGS.frontlightWarmth);
                             });
      return;
    }
#endif
    const int8_t currentValue = SETTINGS.*(setting.valuePtr);
    if (currentValue + setting.valueRange.step > setting.valueRange.max) {
      SETTINGS.*(setting.valuePtr) = setting.valueRange.min;
    } else {
      SETTINGS.*(setting.valuePtr) = currentValue + setting.valueRange.step;
    }
#if FREEINK_CAP_FRONTLIGHT
    // Warmth takes effect immediately so the user can judge the mix while cycling.
    if (setting.valuePtr == &CrossPointSettings::frontlightWarmth) {
      halFrontlight.apply(SETTINGS.frontlightBrightness, SETTINGS.frontlightWarmth);
    }
#endif
  } else if (setting.type == SettingType::ACTION) {
    auto resultHandler = [this](const ActivityResult&) { SETTINGS.saveToFile(); };

    switch (setting.action) {
      case SettingAction::RemapFrontButtons:
        startActivityForResult(std::make_unique<ButtonRemapActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::ReaderControls:
        startActivityForResult(std::make_unique<ReaderControlsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::EdgeSwipeActions:
        startActivityForResult(std::make_unique<EdgeSwipeActionsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::ControlCenterTiles:
        // Saves its own changes on exit.
        startActivityForResult(std::make_unique<ControlCenterTilesActivity>(renderer, mappedInput),
                               [](const ActivityResult&) {});
        break;
      case SettingAction::ReaderMenu:
        startActivityForResult(std::make_unique<ReaderMenuSettingsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::CustomiseStatusBar:
        startActivityForResult(std::make_unique<StatusBarSettingsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::KOReaderSync:
        startActivityForResult(std::make_unique<KOReaderSettingsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::BookFusionSync:
        startActivityForResult(std::make_unique<BookFusionSettingsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::OPDSBrowser:
        startActivityForResult(std::make_unique<OpdsServerListActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::Network:
        startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput, false),
                               [](const ActivityResult&) {
                                 SETTINGS.saveToFile();
                                 // Every other WiFi consumer is a parent activity whose own onExit()
                                 // disconnects and silent-restarts. This row only saves credentials, and
                                 // popping the child runs just the child's onExit(), which deliberately
                                 // leaves the radio to its parent -- so nothing ever released the
                                 // driver (tens of KB of heap, plus the radio itself). The scan alone
                                 // brings it up, so tear down whether or not the user joined a network.
                                 if (WiFi.getMode() == WIFI_MODE_NULL) return;
                                 WiFi.disconnect(false);
                                 delay(30);
                                 // Runs from the loop task with no lock held: take the render lock so
                                 // the restart cannot cut the render task off mid-refresh.
                                 RenderLock lock;
                                 silentRestartToSettings();
                               });
        break;
      case SettingAction::Bluetooth:
        startActivityForResult(std::make_unique<BluetoothSettingsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::ClearCache:
        startActivityForResult(std::make_unique<ClearCacheActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::RecacheLibrary:
        // Non-destructive: drop the library index so the next library open does a
        // full SD re-scan. Confirm first (matches every other action launching an
        // activity); on confirm, invalidate.
        startActivityForResult(std::make_unique<ConfirmationActivity>(renderer, mappedInput, tr(STR_RECACHE_LIBRARY),
                                                                      tr(STR_LIBRARY_RECACHED)),
                               [this](const ActivityResult& res) {
                                 if (!res.isCancelled) LibraryActivity::invalidateIndexCache();
                                 SETTINGS.saveToFile();
                               });
        break;
      case SettingAction::RecacheMetadata:
        startActivityForResult(std::make_unique<RecacheMetadataActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::CheckForUpdates:
        startActivityForResult(std::make_unique<OtaUpdateActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::SdFirmwareUpdate:
        startActivityForResult(std::make_unique<SdFirmwareUpdateActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::DownloadFromUrl:
        startActivityForResult(std::make_unique<DownloadUpdateFromUrlActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::Language:
        startActivityForResult(std::make_unique<LanguageSelectActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::ReleaseNotes:
        startActivityForResult(std::make_unique<ReleaseNotesActivity>(renderer, mappedInput), nullptr);
        break;
      case SettingAction::About:
        // Changes no setting, so no save-on-return handler.
        startActivityForResult(std::make_unique<AboutActivity>(renderer, mappedInput), nullptr);
        break;
      case SettingAction::Battery:
        // Read-only, like About.
        startActivityForResult(std::make_unique<BatteryActivity>(renderer, mappedInput), nullptr);
        break;
      case SettingAction::Plugins:
#if CROSSPOINT_SD_PLUGINS
        startActivityForResult(std::make_unique<PluginCatalogActivity>(renderer, mappedInput), resultHandler);
#endif
        break;
      case SettingAction::ResetStats:
        startActivityForResult(std::make_unique<ResetStatsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::ExportStats:
        startActivityForResult(std::make_unique<StatsDataActivity>(renderer, mappedInput, StatsDataMode::ExportJson),
                               resultHandler);
        break;
      case SettingAction::ImportStats:
        startActivityForResult(std::make_unique<StatsDataActivity>(renderer, mappedInput, StatsDataMode::ImportJson),
                               resultHandler);
        break;
      case SettingAction::ExportStoryGraph:
        startActivityForResult(
            std::make_unique<StatsDataActivity>(renderer, mappedInput, StatsDataMode::ExportStoryGraph), resultHandler);
        break;
      case SettingAction::PushToHardcover:
        startActivityForResult(std::make_unique<HardcoverPushActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::SetDate:
        startActivityForResult(std::make_unique<ManualDateActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::TimeZone:
        startActivityForResult(std::make_unique<TimeZoneSelectActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::FontFamily:
        startActivityForResult(std::make_unique<FontSelectionActivity>(renderer, mappedInput, &sdFontSystem.registry()),
                               [this](const ActivityResult&) {
                                 SETTINGS.saveToFile();
                                 ensureSdFontLoaded();
                               });
        break;
      case SettingAction::Dictionary:
        startActivityForResult(std::make_unique<DictionarySelectActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::SleepTheme:
        startActivityForResult(std::make_unique<SleepThemeSelectActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::FontDownload:
        startActivityForResult(std::make_unique<FontDownloadActivity>(renderer, mappedInput),
                               [this](const ActivityResult&) { ensureSdFontLoaded(); });
        break;
      case SettingAction::FontLayoutPreview:
        // The preview persists its own settings and restores the renderer to
        // Portrait on exit; just reload the (possibly changed) active font.
        startActivityForResult(std::make_unique<FontLayoutPreviewActivity>(renderer, mappedInput),
                               [this](const ActivityResult&) { ensureSdFontLoaded(); });
        break;
      case SettingAction::FrontlightSchedule:
        // The list saves its own slots and re-evaluates the schedules on exit.
        startActivityForResult(std::make_unique<FrontlightScheduleListActivity>(renderer, mappedInput),
                               [](const ActivityResult&) {});
        break;
#if FREEINK_DEVICE_EEGO_A4
      case SettingAction::CalibrateDisplay:
        startActivityForResult(
            std::make_unique<ConfirmationActivity>(renderer, mappedInput, tr(STR_EEGO_A4_CALIBRATE_DISPLAY),
                                                   tr(STR_EEGO_A4_CALIBRATE_DISPLAY_PROMPT)),
            [this](const ActivityResult& res) {
              if (!res.isCancelled) calibrateDisplay();
            });
        break;
#endif
      case SettingAction::None:
        // Do nothing
        break;
    }
    return;  // Results will be handled in the result handler, so we can return early here
  } else {
    return;
  }

  SETTINGS.saveToFile();
}

#if FREEINK_DEVICE_EEGO_A4
// Blocks the loop task for about 30 s. The render lock keeps every other paint off the panel until
// the readings are done; the settings list repaints once it is released.
void SettingsActivity::calibrateDisplay() {
  RenderLock lock;
  renderer.clearScreen();
  GUI.drawPopup(renderer, tr(STR_EEGO_A4_CALIBRATING_DISPLAY));
  const uint8_t median = display.calibrateVcom();
  if (median) {
    LOG_INF("SET", "Display calibration saved: VCOM 0x%02X", static_cast<unsigned>(median));
  } else {
    LOG_ERR("SET", "Display calibration failed; previous setting kept");
  }
  renderer.clearScreen();
  GUI.drawPopup(renderer, median ? tr(STR_DONE) : tr(STR_EEGO_A4_CALIBRATE_DISPLAY_FAILED));
  delay(1500);
}
#endif

Rect SettingsActivity::listRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight = renderer.getScreenHeight() - (metrics.topPadding + metrics.headerHeight +
                                                          metrics.buttonHintsHeight + metrics.verticalSpacing * 2);
  return Rect{0, contentTop, renderer.getScreenWidth(), contentHeight};
}

void SettingsActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto pageWidth = renderer.getScreenWidth();

  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect headerRect{0, metrics.topPadding, pageWidth, metrics.headerHeight};

  if (openCategoryIndex == ROOT) {
    GUI.drawHeader(renderer, headerRect, "KatiePoint: " CROSSPOINT_VERSION);
    const auto& names = categoryNames;
    GUI.drawList(
        renderer, listRect(), categoryCount, rootSelectedIndex,
        [&names](int index) { return std::string(I18N.get(names[index])); },
        [&names](int index) {
          const SectionRow* row = sectionRowFor(names[index]);
          return row ? std::string(I18N.get(row->description)) : std::string();
        },
        [&names](int index) {
          const SectionRow* row = sectionRowFor(names[index]);
          return row ? row->icon : UIIcon::None;
        });

    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OPEN), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    if (SETTINGS.darkMode) renderer.invertScreen();
    renderer.displayBuffer();
    return;
  }

  GUI.drawHeader(renderer, headerRect, I18N.get(categoryNames[openCategoryIndex]));

  const auto& settings = *currentSettings;
  GUI.drawList(
      renderer, listRect(), settingsCount, selectedSettingIndex,
      [&settings](int index) { return std::string(I18N.get(settings[index].nameId)); }, nullptr, nullptr,
      [&settings](int i) {
        const auto& setting = settings[i];
        std::string valueText = "";
        if (setting.type == SettingType::TOGGLE && setting.valuePtr != nullptr) {
          const bool value = SETTINGS.*(setting.valuePtr);
          valueText = value ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
        } else if (setting.type == SettingType::ENUM) {
          uint8_t value = 0;
          if (setting.valuePtr != nullptr) {
            value = SETTINGS.*(setting.valuePtr);
          } else if (setting.valueGetter) {
            value = setting.valueGetter();
          }
          if (value < setting.enumValues.size()) {
            valueText = I18N.get(setting.enumValues[value]);
          }
        } else if (setting.type == SettingType::VALUE && setting.valuePtr != nullptr) {
          const uint8_t value = SETTINGS.*(setting.valuePtr);
#if FREEINK_CAP_FRONTLIGHT
          if (setting.valuePtr == &CrossPointSettings::frontlightBrightness) {
            // Picker row, so show the level the way the picker labels it.
            valueText = value ? std::to_string(value) + "%" : tr(STR_STATE_OFF);
          } else
#endif
            valueText = std::to_string(value);
        } else if (setting.type == SettingType::ACTION && setting.action == SettingAction::TimeZone) {
          char buf[TimeZoneRegistry::OFFSET_BUFFER_SIZE];
          valueText = TimeUtils::getCurrentTimeZoneLabel(buf, sizeof(buf));
        } else if (setting.type == SettingType::ACTION && setting.action == SettingAction::SleepTheme) {
          if (SETTINGS.sleepTheme[0] != '\0') {
            char name[SleepThemeRenderer::NAME_LEN];
            SleepThemeRenderer::displayName(SETTINGS.sleepTheme, name, sizeof(name));
            valueText = name;
          } else {
            valueText = tr(STR_NONE_OPT);
          }
        } else if (setting.type == SettingType::ACTION && setting.action == SettingAction::FontFamily) {
          if (SETTINGS.sdFontFamilyName[0] != '\0') {
            valueText = SETTINGS.sdFontFamilyName;
          } else {
            static const StrId builtinFontNames[] = {StrId::STR_BOOKERLY};
            const uint8_t f = SETTINGS.fontFamily;
            if (f < sizeof(builtinFontNames) / sizeof(builtinFontNames[0])) {
              valueText = I18N.get(builtinFontNames[f]);
            }
          }
        }
        return valueText;
      },
      true, nullptr, nullptr, /*largeText=*/true);

  // Draw help text
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_TOGGLE), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  // Always use standard refresh for settings screen
  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
