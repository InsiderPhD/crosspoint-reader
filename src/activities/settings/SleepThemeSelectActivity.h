#pragma once

#include <GfxRenderer.h>
#include <I18n.h>

#include <string>
#include <vector>

#include "../Activity.h"
#include "components/UITheme.h"
#include "util/ButtonNavigator.h"

class MappedInputManager;

/**
 * Picks the compiled sleep theme: one row per folder under /sleep-themes that
 * holds a theme.bin (plus the built-in themes), then a last row that
 * opens the theme store (SleepThemeDownloadActivity, which also updates
 * installed themes).
 *
 * Rows show the store's display name (store.name, saved by a store install),
 * the built-in screens' own names, or else the folder id.
 *
 * Confirm on a theme opens its preview (the preview.bmp a store install saved
 * in its folder; a built-in theme without one is drawn live; otherwise "No
 * preview available") with Back / Use, plus Delete when the theme is on the
 * card and Redownload (Download for a built-in that isn't), which fetches
 * that one theme from the store again.
 *
 * Themes come from the store or from the web UI's Sleep Themes page. With none
 * installed, or the configured one missing, the screen says so above the list.
 */
class SleepThemeSelectActivity final : public Activity {
 public:
  explicit SleepThemeSelectActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("SleepThemeSelect", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handlesDirectTouch() const override { return true; }
  // The preview's Use is only on the action bar (a tap on the picture does
  // nothing), so its Confirm slot must stay.
  bool tapActivatesConfirm() const override { return previewIndex < 0; }

 private:
  struct Entry {
    std::string id;    // folder name under /sleep-themes, the setting value
    std::string name;  // what the rows show (SleepThemeRenderer::displayName)
  };

  void discover();
  void addBuiltIns();
  void useTheme(const std::string& name);
  void handleSelection();
  void openPreview(int index);
  void closePreview();
  void loopPreview();
  void renderPreview();
  // A built-in theme with no picture on the card: the screen itself, drawn as
  // the device draws it at sleep, under the action bar.
  void renderLivePreview(const Entry& entry);
  void addTheme(const char* id);
  // The theme has a folder on the card (so Delete applies), not just a built-in.
  static bool onCard(const std::string& name);
  void confirmDelete(const Entry& entry);
  void deleteTheme(const std::string& name);
  void openStore();
  // The store, told to reinstall this one theme (Redownload / Download on the
  // preview's action bar).
  void redownload(const Entry& entry);
  // Points the cursor at the configured theme, or at the store row when that
  // theme isn't installed (so the way to get it is one Confirm away).
  void placeCursor();
  Rect listRect() const;
  // Themes, then the store row.
  int totalItems() const { return static_cast<int>(themes.size()) + 1; }
  int storeIndex() const { return totalItems() - 1; }

  ButtonNavigator buttonNavigator;
  // Rescanned on entry so themes installed since the last visit show up.
  // Always holds the built-in themes (SleepThemeRenderer::BUILT_IN_THEMES).
  std::vector<Entry> themes;
  // SETTINGS.sleepTheme names a folder that isn't here: the screen explains
  // and leads to the store instead of silently listing other themes.
  bool configuredMissing = false;
  int selectedIndex = 0;
  // Index into themes of the theme being previewed; -1 = showing the list.
  int previewIndex = -1;
};
