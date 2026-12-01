#include "SleepThemeSelectActivity.h"

#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "CrossPointSettings.h"
#include "I18nKeys.h"
#include "MappedInputManager.h"
#include "SleepThemeDownloadActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "fontIds.h"
#include "sleeptheme/SleepThemeRenderer.h"
#include "util/TouchListNav.h"

void SleepThemeSelectActivity::onEnter() {
  Activity::onEnter();

  discover();
  placeCursor();
  requestUpdate();
}

void SleepThemeSelectActivity::placeCursor() {
  configuredMissing = SETTINGS.sleepTheme[0] != '\0' && !SleepThemeRenderer::isBuiltIn(SETTINGS.sleepTheme);
  selectedIndex = storeIndex();
  for (size_t i = 0; i < themes.size(); ++i) {
    if (strncmp(themes[i].id.c_str(), SETTINGS.sleepTheme, sizeof(SETTINGS.sleepTheme) - 1) == 0) {
      selectedIndex = static_cast<int>(i);
      configuredMissing = false;
      break;
    }
  }
  if (!configuredMissing && selectedIndex == storeIndex() && !themes.empty()) selectedIndex = 0;
}

void SleepThemeSelectActivity::onExit() { Activity::onExit(); }

void SleepThemeSelectActivity::discover() {
  themes.clear();
  themes.reserve(8);

  auto root = Storage.open(SleepThemeRenderer::THEMES_DIR);
  if (!root || !root.isDirectory()) {
    LOG_DBG("STS", "No %s directory on SD card", SleepThemeRenderer::THEMES_DIR);
    addBuiltIns();
    return;
  }

  root.rewindDirectory();
  char name[128];
  char path[192];
  for (auto entry = root.openNextFile(); entry; entry = root.openNextFile()) {
    entry.getName(name, sizeof(name));
    if (!entry.isDirectory() || name[0] == '.') continue;
    // The setting holds at most 31 characters; a longer folder could never be selected.
    if (strlen(name) >= sizeof(SETTINGS.sleepTheme)) {
      LOG_INF("STS", "Skipping theme '%s': folder name too long", name);
      continue;
    }
    snprintf(path, sizeof(path), "%s/%s/theme.bin", SleepThemeRenderer::THEMES_DIR, name);
    if (!Storage.exists(path)) continue;
    addTheme(name);
  }
  addBuiltIns();
}

void SleepThemeSelectActivity::addTheme(const char* id) {
  char name[SleepThemeRenderer::NAME_LEN];
  SleepThemeRenderer::displayName(id, name, sizeof(name));
  themes.push_back(Entry{id, name});
}

// The built-in themes are always choices: the device draws them itself until
// the store's copies are downloaded.
void SleepThemeSelectActivity::addBuiltIns() {
  for (const char* id : SleepThemeRenderer::BUILT_IN_THEMES) {
    const bool listed =
        std::any_of(themes.begin(), themes.end(), [id](const Entry& e) { return strcmp(e.id.c_str(), id) == 0; });
    if (!listed) addTheme(id);
  }
  std::sort(themes.begin(), themes.end(),
            [](const Entry& a, const Entry& b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
}

void SleepThemeSelectActivity::loop() {
  if (previewIndex >= 0) {
    loopPreview();
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  int tappedIndex;
  switch (TouchListNav::tapRow(mappedInput, listRect(), totalItems(), selectedIndex,
                               /*hasSubtitle=*/false, tappedIndex)) {
    case TouchListNav::TapResult::SelectionMoved:
      selectedIndex = tappedIndex;
      requestUpdate();
      return;
    case TouchListNav::TapResult::Activated:
      selectedIndex = tappedIndex;
      handleSelection();
      return;
    case TouchListNav::TapResult::None:
      break;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    handleSelection();
    return;
  }

  buttonNavigator.onNextRelease([this] {
    selectedIndex = ButtonNavigator::nextIndex(selectedIndex, totalItems());
    requestUpdate();
  });

  buttonNavigator.onPreviousRelease([this] {
    selectedIndex = ButtonNavigator::previousIndex(selectedIndex, totalItems());
    requestUpdate();
  });

  const int pageItems = GUI.listGeometry(listRect(), 0, /*hasSubtitle=*/false).pageItems;
  if (TouchListNav::pageSwipe(mappedInput, totalItems(), pageItems, selectedIndex)) {
    requestUpdate();
  }
}

void SleepThemeSelectActivity::handleSelection() {
  if (selectedIndex < 0 || selectedIndex >= totalItems()) return;
  if (selectedIndex == storeIndex()) {
    openStore();
    return;
  }
  openPreview(selectedIndex);
}

void SleepThemeSelectActivity::useTheme(const std::string& name) {
  {
    RenderLock lock(*this);
    strncpy(SETTINGS.sleepTheme, name.c_str(), sizeof(SETTINGS.sleepTheme) - 1);
    SETTINGS.sleepTheme[sizeof(SETTINGS.sleepTheme) - 1] = '\0';
    // Only reachable by an explicit choice, so not a hot write path.
    SETTINGS.saveToFile();
  }
  finish();
}

bool SleepThemeSelectActivity::onCard(const std::string& name) {
  char path[96];
  snprintf(path, sizeof(path), "%s/%s/theme.bin", SleepThemeRenderer::THEMES_DIR, name.c_str());
  return Storage.exists(path);
}

void SleepThemeSelectActivity::openPreview(const int index) {
  {
    RenderLock lock(*this);
    previewIndex = index;
  }
  requestUpdate();
}

void SleepThemeSelectActivity::closePreview() {
  {
    RenderLock lock(*this);
    previewIndex = -1;
  }
  requestUpdate();
}

void SleepThemeSelectActivity::loopPreview() {
  if (previewIndex >= static_cast<int>(themes.size())) {
    closePreview();
    return;
  }
  // Copied: a delete rescans (replaces) the list before it finishes.
  const Entry entry = themes[static_cast<size_t>(previewIndex)];
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    closePreview();
  } else if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    useTheme(entry.id);
  } else if (mappedInput.wasReleased(MappedInputManager::Button::Left) && onCard(entry.id)) {
    // On release: ConfirmationActivity cancels on a Left release, so acting on
    // the press would let this same press's release dismiss it.
    {
      RenderLock lock(*this);
      previewIndex = -1;
    }
    confirmDelete(entry);
  } else if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
    {
      RenderLock lock(*this);
      previewIndex = -1;
    }
    redownload(entry);
  }
}

void SleepThemeSelectActivity::redownload(const Entry& entry) {
  startActivityForResult(std::make_unique<SleepThemeDownloadActivity>(renderer, mappedInput, entry.id),
                         [this](const ActivityResult&) {
                           discover();
                           placeCursor();
                           requestUpdate();
                         });
}

void SleepThemeSelectActivity::confirmDelete(const Entry& entry) {
  const std::string id = entry.id;
  startActivityForResult(
      std::make_unique<ConfirmationActivity>(renderer, mappedInput, tr(STR_SLEEP_THEME_DELETE_CONFIRM), entry.name),
      [this, id](const ActivityResult& result) {
        if (!result.isCancelled) deleteTheme(id);
        discover();
        placeCursor();
        requestUpdate();
      });
}

void SleepThemeSelectActivity::deleteTheme(const std::string& name) {
  char dir[96];
  snprintf(dir, sizeof(dir), "%s/%s", SleepThemeRenderer::THEMES_DIR, name.c_str());
  if (!Storage.removeDir(dir)) {
    LOG_ERR("STS", "Failed to remove %s", dir);
    return;
  }
  LOG_INF("STS", "Deleted sleep theme %s", name.c_str());
  // The setting must not name a folder that is gone (light and dark carry on
  // as the built-in screen): fall back to light.
  if (strncmp(SETTINGS.sleepTheme, name.c_str(), sizeof(SETTINGS.sleepTheme) - 1) == 0 &&
      !SleepThemeRenderer::isBuiltIn(SETTINGS.sleepTheme)) {
    strncpy(SETTINGS.sleepTheme, "light", sizeof(SETTINGS.sleepTheme) - 1);
    SETTINGS.saveToFile();
  }
}

// The store owns the WiFi lifecycle; this screen only rescans on return, since
// a theme may have been installed or deleted while it was away.
void SleepThemeSelectActivity::openStore() {
  startActivityForResult(std::make_unique<SleepThemeDownloadActivity>(renderer, mappedInput),
                         [this](const ActivityResult&) {
                           discover();
                           placeCursor();
                           requestUpdate();
                         });
}

// With no themes installed, or the configured one missing, the explanation
// takes this many UI_12 lines above the list.
constexpr int EMPTY_MESSAGE_LINES = 4;

// List body between the header and the button hints. Shared by render() and
// the tap hit-testing so the two can never disagree.
Rect SleepThemeSelectActivity::listRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  if (themes.empty() || configuredMissing) {
    contentTop += EMPTY_MESSAGE_LINES * renderer.getLineHeight(UI_12_FONT_ID) + metrics.verticalSpacing;
  }
  const int contentHeight =
      renderer.getScreenHeight() - contentTop - metrics.buttonHintsHeight - metrics.verticalSpacing;
  return Rect{0, contentTop, renderer.getScreenWidth(), contentHeight};
}

void SleepThemeSelectActivity::renderPreview() {
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Entry& entry = themes[static_cast<size_t>(previewIndex)];

  char path[96];
  snprintf(path, sizeof(path), "%s/%s/%s", SleepThemeRenderer::THEMES_DIR, entry.id.c_str(),
           SleepThemeRenderer::PREVIEW_FILE);
  // A built-in theme has no picture until its store copy is downloaded: show
  // the screen the device draws instead.
  if (SleepThemeRenderer::isBuiltIn(entry.id.c_str()) && !Storage.exists(path)) {
    renderLivePreview(entry);
    return;
  }

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, entry.name.c_str());

  const int top = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int height = pageHeight - top - metrics.buttonHintsHeight - metrics.verticalSpacing;
  // Dark mode inverts the whole screen afterwards: draw the negative so the
  // picture comes out as the theme really looks.
  if (!SleepThemeRenderer::drawPreview(renderer, path, metrics.contentSidePadding, top,
                                       pageWidth - 2 * metrics.contentSidePadding, height, SETTINGS.darkMode)) {
    renderer.drawCenteredText(UI_10_FONT_ID, (pageHeight - renderer.getLineHeight(UI_10_FONT_ID)) / 2,
                              tr(STR_SLEEP_THEME_NO_PREVIEW));
  }

  const bool onCardNow = onCard(entry.id);
  const auto labels =
      mappedInput.mapLabels(tr(STR_BACK), tr(STR_SLEEP_THEME_USE_SHORT), onCardNow ? tr(STR_DELETE) : "",
                            onCardNow ? tr(STR_SLEEP_THEME_REDOWNLOAD) : tr(STR_DOWNLOAD));
  // Delete is an action on the Left slot: touch boards only draw (and hit-test)
  // that slot when the screen asks for all of them.
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4, /*allSlots=*/true);
}

void SleepThemeSelectActivity::renderLivePreview(const Entry& entry) {
  // The whole screen, as SleepActivity paints it: cover-crop is laid out by the
  // firmware around the open book's cover (the logo screen when there is none),
  // the others are the logo screen with or without the stats card. Drawn in the
  // UI's orientation rather than the sleep orientation: it is a preview.
  if (strcmp(entry.id.c_str(), "cover-crop") != 0 || !SleepThemeRenderer::draw(renderer, entry.id.c_str())) {
    SleepThemeRenderer::drawFallback(renderer, entry.id.c_str());
  }
  // render() inverts the whole screen in dark mode: pre-invert the picture so
  // it comes out as the theme really looks, and only the action bar follows
  // dark mode.
  if (SETTINGS.darkMode) renderer.invertScreen();
  // Not on the card (or it would have a preview to show), so nothing to delete;
  // the store's copy can be fetched.
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SLEEP_THEME_USE_SHORT), "", tr(STR_DOWNLOAD));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4, /*allSlots=*/true);
}

void SleepThemeSelectActivity::render(RenderLock&&) {
  renderer.clearScreen();

  if (previewIndex >= 0 && previewIndex < static_cast<int>(themes.size())) {
    renderPreview();
    if (SETTINGS.darkMode) renderer.invertScreen();
    renderer.displayBuffer();
    return;
  }

  const auto pageWidth = renderer.getScreenWidth();
  const auto metrics = UITheme::getInstance().getMetrics();

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_SLEEP_THEME));

  if (themes.empty() || configuredMissing) {
    const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID);
    char message[160];
    if (configuredMissing) {
      snprintf(message, sizeof(message), tr(STR_SLEEP_THEME_MISSING), SETTINGS.sleepTheme);
    } else {
      snprintf(message, sizeof(message), "%s", tr(STR_NO_SLEEP_THEMES));
    }
    const auto lines = renderer.wrappedText(UI_12_FONT_ID, message, pageWidth - 2 * 24, EMPTY_MESSAGE_LINES);
    int y = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
    for (const auto& line : lines) {
      renderer.drawCenteredText(UI_12_FONT_ID, y, line.c_str(), true);
      y += lineHeight;
    }
  }

  GUI.drawList(
      renderer, listRect(), totalItems(), selectedIndex,
      [this](int index) -> std::string {
        if (index == storeIndex()) return tr(STR_SLEEP_THEME_STORE);
        return themes[static_cast<size_t>(index)].name;
      },
      nullptr, nullptr,
      [this](int index) -> std::string {
        if (index == storeIndex()) return "";
        const bool active = strncmp(themes[static_cast<size_t>(index)].id.c_str(), SETTINGS.sleepTheme,
                                    sizeof(SETTINGS.sleepTheme) - 1) == 0;
        return active ? tr(STR_SELECTED) : "";
      },
      true);

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), selectedIndex == storeIndex() ? tr(STR_OPEN) : tr(STR_SELECT),
                                            tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
