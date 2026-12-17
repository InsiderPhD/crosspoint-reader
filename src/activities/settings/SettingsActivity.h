#pragma once
#include <BoardConfig.h>
#include <I18n.h>

#include <functional>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

struct Rect;

enum class SettingType { TOGGLE, ENUM, ACTION, VALUE, STRING };

enum class SettingAction {
  None,
  RemapFrontButtons,
  ReaderControls,
  EdgeSwipeActions,
  ControlCenterTiles,
  ReaderMenu,
  CustomiseStatusBar,
  KOReaderSync,
  BookFusionSync,
  OPDSBrowser,
  Network,
  Bluetooth,
  ClearCache,
  RecacheLibrary,
  RecacheMetadata,
  CheckForUpdates,
  SdFirmwareUpdate,
  DownloadFromUrl,
  Language,
  Plugins,  // SD-card plugin catalogs (CROSSPOINT_SD_PLUGINS boards only)
  ResetStats,
  ExportStats,
  ImportStats,
  ExportStoryGraph,
  PushToHardcover,
  SetDate,
  TimeZone,
  FontFamily,
  FontDownload,
  FontLayoutPreview,
  Dictionary,
  SleepTheme,          // compiled HTML/CSS sleep theme picker
  FrontlightSchedule,  // dark mode only on boards without a light
  About,               // device diagnostics + support export
  ReleaseNotes,        // Feature Guide (tour of KatiePoint features)
  Battery,             // level + usage since the last charge
#if FREEINK_DEVICE_EEGO_A4
  CalibrateDisplay,  // measure this panel's drive voltage
#endif
};

struct SettingInfo {
  StrId nameId;
  SettingType type;
  uint8_t CrossPointSettings::* valuePtr = nullptr;
  std::vector<StrId> enumValues;
  SettingAction action = SettingAction::None;

  struct ValueRange {
    uint8_t min;
    uint8_t max;
    uint8_t step;
  };
  ValueRange valueRange = {};

  const char* key = nullptr;             // JSON API key (nullptr for ACTION types)
  StrId category = StrId::STR_NONE_OPT;  // Category for web UI grouping
  bool obfuscated = false;               // Save/load via base64 obfuscation (passwords)
  // Runtime hide (nullptr = shown): for a row whose feature depends on which
  // panel the boot probe found, in an image that serves more than one board.
  bool (*visibleIf)() = nullptr;

  // Direct char[] string fields (for settings stored in CrossPointSettings)
  size_t stringOffset = 0;
  size_t stringMaxLen = 0;

  // Dynamic accessors (for settings stored outside CrossPointSettings, e.g. KOReaderCredentialStore)
  std::function<uint8_t()> valueGetter;
  std::function<void(uint8_t)> valueSetter;
  std::function<std::string()> stringGetter;
  std::function<void(const std::string&)> stringSetter;

  SettingInfo& withObfuscated() {
    obfuscated = true;
    return *this;
  }
  SettingInfo& withVisibleIf(bool (*predicate)()) {
    visibleIf = predicate;
    return *this;
  }

  static SettingInfo Toggle(StrId nameId, uint8_t CrossPointSettings::* ptr, const char* key = nullptr,
                            StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::TOGGLE;
    s.valuePtr = ptr;
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo Enum(StrId nameId, uint8_t CrossPointSettings::* ptr, std::vector<StrId> values,
                          const char* key = nullptr, StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::ENUM;
    s.valuePtr = ptr;
    s.enumValues = std::move(values);
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo Action(StrId nameId, SettingAction action) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::ACTION;
    s.action = action;
    return s;
  }

  static SettingInfo Value(StrId nameId, uint8_t CrossPointSettings::* ptr, const ValueRange valueRange,
                           const char* key = nullptr, StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::VALUE;
    s.valuePtr = ptr;
    s.valueRange = valueRange;
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo String(StrId nameId, char* ptr, size_t maxLen, const char* key = nullptr,
                            StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::STRING;
    s.stringOffset = (size_t)ptr - (size_t)&SETTINGS;
    s.stringMaxLen = maxLen;
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo DynamicEnum(StrId nameId, std::vector<StrId> values, std::function<uint8_t()> getter,
                                 std::function<void(uint8_t)> setter, const char* key = nullptr,
                                 StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::ENUM;
    s.enumValues = std::move(values);
    s.valueGetter = std::move(getter);
    s.valueSetter = std::move(setter);
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo DynamicString(StrId nameId, std::function<std::string()> getter,
                                   std::function<void(const std::string&)> setter, const char* key = nullptr,
                                   StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::STRING;
    s.stringGetter = std::move(getter);
    s.stringSetter = std::move(setter);
    s.key = key;
    s.category = category;
    return s;
  }
};

// Settings is a hub, as in upstream CrossPoint: the root screen lists the
// sections, and opening one shows that section's rows. Both levels live in this
// one activity so the per-section vectors are built once, in onEnter().
class SettingsActivity final : public Activity {
  ButtonNavigator buttonNavigator;

  static constexpr int ROOT = -1;
  int openCategoryIndex = ROOT;  // ROOT = the section list is showing
  int rootSelectedIndex = 0;     // row focus on the section list
  int selectedSettingIndex = 0;  // row focus inside the open section
  int settingsCount = 0;

  // Per-category settings derived from shared list + device-only actions
  // The web UI groups by SettingInfo::category (Display / Reader / Statistics /
  // System / Dev); the device splits those further so no section is a long list.
  std::vector<SettingInfo> displaySettings;
  std::vector<SettingInfo> sleepSettings;
  std::vector<SettingInfo> readerSettings;
  std::vector<SettingInfo> controlsSettings;
  std::vector<SettingInfo> librarySettings;
  std::vector<SettingInfo> networkSettings;
  std::vector<SettingInfo> statsSettings;
  std::vector<SettingInfo> clockSettings;
  std::vector<SettingInfo> systemSettings;
  std::vector<SettingInfo> devSettings;
  const std::vector<SettingInfo>* currentSettings = nullptr;

  // The section list is rebuilt whenever the root is shown, because the Dev
  // section only appears while Dev Mode is on. categoryNames and categoryLists
  // run in parallel: categoryLists[i] is the settings vector under categoryNames[i].
  std::vector<StrId> categoryNames;
  std::vector<const std::vector<SettingInfo>*> categoryLists;
  int categoryCount = 0;

  void buildCategories();
  void openCategory(int categoryIndex);
  void closeCategory();
  void activateSelected();
  void toggleCurrentSetting();
#if FREEINK_DEVICE_EEGO_A4
  void calibrateDisplay();
#endif
  // Layout shared by render() and the tap hit-testing in loop().
  Rect listRect() const;

 public:
  explicit SettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Settings", renderer, mappedInput) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handlesDirectTouch() const override { return true; }
};
