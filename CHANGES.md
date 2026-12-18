# CrossPoint Reader — Feature & Fix Summary

A running technical log of what this fork adds on top of upstream CrossPoint, newest first.

---

## 2.1.0-rc2 — Sync on Open (2026-12-18, pre-release)

- **Sync on Open**: a switch in each sync service's settings, off by default — Sync Server → Sync on Open (`koreader.json` `syncOnOpen`) and BookFusion → Sync on Open (`bookfusionSyncOnOpen`). Opening a book, or waking into one, shows the saved page straight away; then (once the boot clock sync has released the radio, on a wake) the reader pulls the book's position from its service (`EpubReaderActivity::runOpenPull`, `ProgressAutoSync::pullKOReaderBlocking` / `pullBookFusionBlocking`) and, when another device saved a newer one, asks "Jump to page X?". KOReader: newer means a later server `timestamp` than this device's last sync, or further on when there is none. BookFusion: any position ahead of this page, or one behind it written after the last sync; BookFusion keeps the furthest position and a push from behind gets the server's record back (stored as this device's baseline), so the baseline cannot tell. Not run for a Sync Book open, an open at a clipping, or the reopen after a sync's silent restart (`CrossPointState::skipOpenPull`). Skipped when the boot clock sync ran and could not reach the network; when it never ran (Sync Clock on Boot off) the pull tries, and the join now gives up ~2 s after the driver rules the network out (`connectSilently`, which autosync shares). Declining is remembered per remote record (KOReader: the last-sync timestamp; BookFusion: `open_declined_at` in the book's sidecar), so the same position is not asked about again. Each decision logs at info level (`[OPEN]`). On the C3 boards the pull releases the book for the TLS session like autosync, so keys wait a few seconds while it runs.

- **Look Up & Highlight turns plain swipes off** *(touch boards)*: with that Hold Action a drag on the text is a highlight, so a mid-screen swipe on the reading page now does nothing instead of turning the page only when it happened to start off the text (`Activity::dragsHighlight`, `MappedInputManager::setPlainSwipesIgnored`). Taps and the side keys turn pages. Edge swipes always work: a pull in from an edge with an action stays an edge swipe even when it starts on a word near the margin (`MappedInputManager::isActiveEdgeSwipe`, checked by `EpubReaderActivity::handleDragClip`).

- `SETTINGS_LIST_UNCONDITIONAL_COUNT` 131 → 132 (`bookfusionSyncOnOpen`).

**Files changed**: `src/activities/reader/EpubReaderActivity.*`, `src/util/{ProgressAutoSync,WifiTimeSync}.*`, `src/activities/settings/{KOReaderSettingsActivity,BookFusionSettingsActivity}.*`, `lib/BookFusionSync/BookFusionBookIdStore.*`, `lib/KOReaderSync/KOReaderCredentialStore.h`, `src/{CrossPointSettings.h,CrossPointState.h,JsonSettingsIO.cpp,SettingsList.h,main.cpp}`, `src/MappedInputManager.*`, `src/activities/{Activity.h,ActivityManager.*}`, `lib/I18n/translations/english.yaml`.

---

## 2.1.0-rc1 — Reader Controls maps, Gestures and Control Center tiles (2026-12-17, pre-release)

Prepared as 2.0.2-rc3, which was never published; released as 2.1.0-rc1. The "Later in this release" section below supersedes earlier bullets where they disagree.

### Reader Controls opens on a list of layers

Settings → Controls → Reader Controls lists what this board has: **Taps** and **Swipes** (touch boards), **Buttons**, **Switch** (Picco), **Custom Combos** and **Hold Action Applies to Tap Zones** (touch boards). Each of the first three opens a picture of the device with every control's action written where the control is; tap or select one to change it (`GestureMapActivity`, `ReaderMapActivity`, `ReaderTapsActivity`, `ReaderSwipesActivity`, `ReaderButtonsActivity`). The escape guard still applies: a change that would leave no way to the book menu or Home is refused with a popup (`hasReaderEscape` / `ensureReaderEscape`). `ReaderGesturesActivity` and the per-button submenu are gone.

- **Taps**: the zone layout (left / middle / right or top / middle / bottom) and each zone's tap. The dotted dividers can be dragged to resize the zones (`readerTapZoneSplitStart` / `readerTapZoneSplitEnd`, percent, at least 10 % per zone; `CrossPointSettings::tapZoneSplits`, read by `MappedInputManager::classifyZone`).
- **Hold Action Applies to Tap Zones**: ON gives each zone its own hold action, picked on the Taps map; OFF keeps the single Hold Action (Look Up & Highlight and the other word modes). The word mode is kept in `readerHoldWordMode`, so switching back restores it.
- **Swipes**: up, down, left and right, drawn as a cross. Defaults: up = previous page, down = next page, left and right = None. None now does nothing: an unbound swipe on the reading page is dropped instead of being injected as a side-key press. Settings files from before this build get their empty up/down slots filled from the side keys once (`readerSwipeNoneIsNone` marker). Swipes that start at a screen edge belong to Edge Swipe Actions; the reader's four edge slots are retired (the fields stay, read as None).
- **Buttons**: one box per physical button, "Power / Press: Menu / Hold: Sleep", with a line to where the button is. Boxes sit inside the device outline on the button's side; on the X4 Back and Confirm move to the left column so the screen reads as a grid, and on the EEGO A4 Power moves to the left column clear of the side keys. Lines turn at right angles in the gap between the outline and the boxes, so none runs under a box. Up/Down/Left/Right move between rows by position. The X4 Pro home key also has Double (double press). Holds that are fixed (Power = Sleep, home key = book menu) are shown but not editable.
- Chip labels on the Taps, Swipes and Edge Swipe Actions maps use the Buttons map's font size; a label too wide for its zone wraps onto two lines ("Tap:" over the action).

### Edge Swipe Actions *(touch boards)*

Settings → Controls → Edge Swipe Actions binds a swipe from each screen edge, on every screen including the reader: Back, Home, File Browser, Statistics, Control Center, light on/off, dark mode, full refresh or None. Defaults: left = Back, top = Control Center. Back can never be lost: with no edge set to Back the left edge acts as Back (`ensureEdgeBack`). Screens that track the finger (picture viewer, clip selector, the Control Center itself) ignore them (`Activity::blocksEdgeGestures`, renamed from `blocksEdgeLightDrag`).

### Control Center

- **Control Center Buttons** (Settings → Controls, boards with a light): Show / Hide for each tile (`controlCenterHiddenTiles`, one bit per `CC_TILE_*`, numbered the same on every board). The panel lays out only the tiles left on; with all hidden it has no tile row.
- **New Edge tile** *(touch boards)* pauses Edge Swipe Actions (all but Back) and the edge light drag (`disableEdgeGestures`).
- **Bluetooth tile** is always shown; outside the EPUB reader it is greyed out and ignores taps, since enabling the remote needs the reader's heap release.
- **Changes from the Control Center last until a reboot.** Dark mode, Rotate, Page-Turn Gestures and Edge Gestures set from the panel survive sleep but go back to their Settings values on a cold boot (power on, restart, crash, flash); an internal silent restart keeps them (`controlCenterSession`, `revertControlCenterSession`, called after `SETTINGS.loadFromFile()` when `esp_reset_reason() != ESP_RST_DEEPSLEEP`). A change from Settings or the web UI is permanent (`settingSetByUser`). Bluetooth was already session-only.

### Faster return Home

- **Share Stats with CrossInk** (Statistics, off by default): keeps CrossInk's `global_stats.bin` / `stats_v5.bin` in step. When on, the mirror is written once at sleep instead of on every reader exit (`ReadingStatsStore::flushCrossInkMirror`); when off, CrossInk's files are neither written nor absorbed at boot.
- Leaving a book rewrites `settings.json` only when the reading-speed estimate changed (`ReaderUtils::saveReadingSpeedIfChanged`), saving ~300 ms on the X3.

### Also

- The Control Center tile that opens a reader-only action (Rotate, Font & Layout, Bluetooth) hands it back to the reader, as before; the tile row's slots now map to tile ids (`slotTile`), so hidden tiles leave no gaps.
- `FrontlightToggle.h` is included on every frontlight board (the EEGO A4 build failed without it).

**Files changed**: `src/activities/settings/{GestureMapActivity,ReaderMapActivity,ReaderTapsActivity,ReaderSwipesActivity,ReaderButtonsActivity,EdgeSwipeActionsActivity,ControlCenterTilesActivity}.*` (new), `src/activities/settings/{ReaderControlsActivity,SettingsActivity}.*`, `src/activities/util/FrontlightPanelActivity.*`, `src/{CrossPointSettings,JsonSettingsIO,MappedInputManager,ReadingStatsStore}.*`, `src/SettingsList.h`, `src/activities/{Activity.h,ActivityManager.*}`, `src/activities/reader/{EpubReaderActivity,TxtReaderActivity,XtcReaderActivity}.*`, `src/activities/reader/ReaderUtils.h`, `src/network/CrossPointWebServer.cpp`, `src/main.cpp`, `lib/I18n/translations/english.yaml`.

### Later in this release

- **More Control Center tiles** (`65c00a7f`): Keep Awake, Hide Status Bar, Auto Page Turn, Bionic, Swap Side Keys, Rotate 180, Text Darkness, Refresh Frequency, Screenshot, Sync Progress and Bookmark Page; the first seven are on by default. Tile visibility is now a shown-tiles bitmask (`controlCenterTiles`); older files are read through `controlCenterHiddenTiles`. The session tracks each changed field with its saved value (`ccSession` / `ccSaved`). Keep Awake holds off auto-sleep until the next sleep or boot.
- **Control Center changes end at sleep** (`92b21358`), not only at a cold boot: a wake restores the Settings values. Only the internal silent restart keeps them.
- **Clearer Reader Controls maps** (`5473e7fe`): the device is drawn in the screen's shape, chips size to their text, up to two lines of help text. Taps: a zone's Tap and Hold share one box, and Hold Zones / Hold Action move onto the map. Buttons: the Picco slide switch is on the map; groups no longer overlap on the Picco and EEGO A4, and on the X4 Pro the home key group moves to the left column clear of Power and the right key (`ReaderButtonsActivity::layout`, `moveRows`). Button labels are Up / Down / Left / Right / Home. Edge Swipe Actions is renamed **Gestures**.
- **Highlight values for sleep themes** (`4a193884`): `highlight.text`, `.chapter`, `.book`, `.author`, one of the five newest highlights of the most recently read book with any, picked at random each sleep. The clippings file is streamed; only the chosen clip is kept.
- **EEGO A4 display calibration** (`70a2040f`, from upstream #4813 / #4277): Settings → Display → Calibrate Display measures and saves the panel's drive voltage (also at sleep on USB power, +~9 s); smoothed-text and picture pages draw in one refresh; unchanged black is redriven each page turn (off in dark mode); image pages keep both grey levels. Fenced to the EEGO A4.
- **Steady Picco battery percentage** (`0c03d853`): goes through the SDK's `BatteryEstimate` filter with history in RTC memory (32 bytes); the shown level only falls on battery and only climbs on the cable, a point at a time, unless 5+ points away. `test/run_picco_battery_level_test.sh`.
- **freeink-sdk** moves to Free-Ink main as of 2026-12-16 (`3a3934a9`): EEGO A4 VCOM calibration history, waits that survive a missing BUSY signal, list labels readable beside a long value.
- `SETTINGS_LIST_UNCONDITIONAL_COUNT` 128 → 131, silencing the "Settings list emitted 133 entries" boot warning.

### Since 2.0.2-rc2, already committed

- **Edge Swipe Light Control** *(touch + light boards, off by default)*: drag up or down the left edge for brightness, the right edge for warmth.
- **PDF books from BookFusion** download as `Title.pdf` and convert to an EPUB on first open; the PDF converter drops running headers and footers, keeps ligature words whole and peaks at far less heap.
- **Plugin Hub compatibility** and the **16-Level Text** tone fix, below.
- Test runners for the font tone and 16-level text tests.

### Plugin Hub compatibility *(boards with plugin support)*

Upstream's plugins now come from the [Plugin Hub](https://github.com/crosspoint-reader/crosspoint-plugin-hub). Its 52 plugins and the Hub's own `plugin.js` / `device.json` were checked against this firmware's plugin host, web endpoints and `device.json` reader; these are the differences that broke something.

- **The Hub's web page listed nothing.** Its community catalog is 38 KB, over the 32 KB relay cap. Upstream answers that with `502 relay failed; large bodies need /api/fetch` and the Hub falls back to downloading the catalog to SD; this firmware answered `413 response too large`, which the Hub shows as an error. `/api/relay` now uses upstream's status and wording (`CrossPointWebServerPlugins.cpp`).
- **Host errors carry the status.** A failed `api.relay` / `api.crypto` / `api.writeFile` call throws `<path> <status>: <detail>` with `err.status` and `err.result`, as upstream's host does, and `loadPlugins()` resolves `true` / `false` and takes upstream's `beforeLoad` callback. A job completion the device rejects with a 4xx is dropped instead of retried forever (`plugin-host.js`).
- **`deviceId` on `/api/status?plugin=<name>`.** SHA-256 of a per-device secret and the plugin name, as upstream derives it; `tesserae` requires it and `leaf` and `sleep-dashboard` use it. The secret is 32 random bytes in NVS (`lib/DeviceSecret`, upstream's library), created on first use.
- **`{event.end_percent}`** on `reader.exit` and `sleep.enter`: progress at the bottom of the page on screen, 100 only on the book's last page. `miniflux`, `readeck` and `sleep-dashboard` send it; it used to substitute as an empty value.
- **Bundle installs are staged.** A plugin store entry downloads every file as `<name>.new` and swaps them in only when all have arrived. Before, a failed update rolled back by deleting the files it had already overwritten, which left an installed plugin without them. An update also goes to the folder the plugin is already installed in, whichever root that is, instead of creating a second copy.
- **`.installing` marker.** The Hub writes it before the first file of an install and removes it after the last; a folder holding it is skipped by discovery and not served, as upstream does (`PluginLocations`).
- **`api.writeFile` takes 256 KB files**, the limit upstream and the Hub assume; the cap used to be applied to the base64 text, which is 192 KB of file.
- **Getting the Hub.** The first row of Settings → System → Plugins is **Plugin Hub** until a `pluginhub` folder is installed: Confirm downloads its four files from the repository's `stable` branch; holding Confirm hides the row (`pluginHubPromptHidden`). The web Plugins page has an **Install Plugin Hub** card under the same condition.
- **Built-in services are left out of on-device plugin stores.** `bookfusion` and `dictionaries` rows no longer appear in a store catalog on the reader, where picking one could only fail.

Still not supported, by design: plugins on the C3 boards (X3 / X4), the `bookfusion` and `dictionaries` plugins (the firmware has both built in), and `protected-content` / `mec-livros` (no decrypt-on-read path, no `/api/book-key`).

**Files changed**: `lib/DeviceSecret/*` (new), `src/network/{CrossPointWebServer.cpp,CrossPointWebServerPlugins.cpp}`, `src/network/html/{PluginsPage.html,js/plugin-host.js,shared/PluginInstall.js.inc}`, `src/activities/plugins/PluginCatalogActivity.*`, `src/util/{PluginEvents.*,PluginLocations.*,ScreenshotInfo.h}`, `src/activities/reader/{EpubReaderActivity,TxtReaderActivity,XtcReaderActivity}.cpp`, `src/{CrossPointSettings.h,SettingsList.h}`, `lib/I18n/translations/english.yaml` (`STR_PLUGIN_HUB*`, `STR_INSTALL_PLUGIN_HUB`), `test/plugin_host/PluginHostTest.mjs`, `docs/{sd-plugins.md,plugin-events.md,webserver-endpoints.md}`, `USER_GUIDE.md`.

### 16-Level Text was thin and soft at the edges *(Picco)*

16-Level Text gave each glyph pixel the ink/paper mix for its coverage, linear in reflectance. In lightness that leaves a half-covered pixel little more than a quarter of the way from paper to ink, and with the panel's measured levels (paper L* 70.6, ink 7.9) every pixel covered 53–82 % printed one mid gray (level 6, L* 42.6) and only a pixel covered 99 % printed black. Strokes one or two pixels wide never reached black, so the page was thinner and softer than the same page in Default. The tone now follows the 2-bit glyph format the 4-tone modes draw (cut at 25 / 50 / 75 % coverage): no ink up to 12.5 %, full ink from 87.5 %, even steps of lightness between (`gray16::textTone`). Black starts at 83 % coverage, the table uses twelve of the sixteen levels instead of ten, and a 2-bit font's two grays print at L* 54.4 and 25.8 instead of 61.4 and 42.6. The text base's split moved from 8/15 to 9/15 coverage (`TEXT_BASE_COVERAGE`), where the deep and the other levels meet without a step back toward white. Picture pages on the Picco take the same table for their text. Layout and the section cache are untouched.

Unchanged: the X4 Pro's 16-level picture pages (`coverageLevels`, still the reflectance mix for the text beside a picture) and the `CMD:GRAY16TEXT` dev page.

**Files changed**: `src/platform/Gray16Levels.h`, `test/gray16_text_levels/Gray16TextLevelsTest.cpp` (new), `test/run_gray16_text_levels_test.sh` (new).

---

## 2.0.2-rc2 — Larger UI and the EEGO A4 (2026-12-13, pre-release)

### Larger UI text on every board

Every UI font is bound one size up under the same font IDs (8/10/12 pt become 10/12/14 pt; `-DCROSSPOINT_UI_FONT_LARGE=1` in `[base]`, `main.cpp` `setupDisplayAndFonts`), and the list, subtitle and menu row heights scale by the same 6/5 (`uiFontScaled` in `BaseTheme.h`). Ubuntu 14 pt regular and bold are new built-in fonts. Setting the flag to 0 restores the old sizes.

### Settings, Statistics and Clippings open on a list of sections

- **Settings** is a hub instead of a tab ribbon: Display, Sleep, Reader, Controls, Library, Network & Sync, Statistics, Date & Time, System and Dev (Dev Mode only), each with an icon and a one-line description. Open a section for its rows; Back returns to the list. The web settings page keeps its five categories (`SettingInfo::category`); only the device splits them further.
- **Statistics** works the same way: Overview, Profile, Books, Week, Month, Rhythm, Sessions, Year and Library. Month has a day cursor (Left/Right a day, Up/Down a week, Confirm lists that day's books); Year shows one year's months as bars with a month cursor, and Confirm opens that month's calendar. On touch boards the month or year sits between ‹ › arrows.
- **Clippings** lists Books and Vocabulary as sections.

### Feature Guide replaces What's New

Settings → System → **Feature Guide** is a short tour of what this fork adds and how to use it: BookFusion, Hardcover, Reader Controls, picture zoom, statistics, sleep themes and the Bluetooth page turner. It shows once on the first Home visit after this update (`RELEASE_NOTES_REVISION` 4 → 5; the `kpReleaseNotesSeen` state key is kept). Touch builds get their own wording for the controls and picture pages.

### Control Center (boards with a light)

The Light Panel is now the Control Center: brightness and warmth plus quick tiles for dark mode, full refresh, rotate, touch page turns, Font & Layout and Bluetooth (Bluetooth in the EPUB reader only; Font & Layout not over an XTC book). In a book it opens with a swipe down from the top edge; on Home, the file browser, the library and Settings a tap on the status bar opens it. Opened by a swipe from another edge it hangs from that edge, as a narrow sheet with vertical sliders on the left or right.

### Reader swipes and four new reader actions (touch boards)

Reader Controls can bind eight swipes: left, right, up, down, and a swipe starting at each screen edge (`readerSwipeLeft` … `readerEdgeSwipeBottom`). An unbound swipe keeps its usual meaning, and a binding to something the board lacks never swallows the swipe. Only the top-edge swipe is bound by default, to the Control Center. New actions for any button, tap zone or swipe: Bookmark list, Clipping list, Go to %, and Font & Layout (EPUB only).

### Picture viewer on touch boards

Drag to pan, pinch or double-tap to zoom, + / − buttons bottom right, an arrow pad bottom left (pans a third of a screen when zoomed, steps between pictures at fit size) and ✕ top left. While you are zooming or panning each view is one B/W decode and a fast refresh; the grayscale pass follows after 1.2 s of quiet. The JPEG and PNG decoders stop once they are below the screen and the PNG one skips off-screen columns, so a zoomed view decodes less of the file.

### New defaults (fresh installs only)

An existing `settings.json` keeps its values. Embedded Style is off. The reader status bar hides Chapter Title and Chapter Page Count. The reader menu hides Footnotes, Button Hints, Frontlight Brightness, Frontlight Warmth, Show Page QR, Nearby Position Sync, Book Settings and Go to Page (Show All brings them back). A short Power press in a book syncs the position instead of turning the page (the Picco still opens the menu). On touch boards Hold Action is Look Up & Highlight and a home pad tap adds a bookmark.

### Home themes

Lyra Carousel shows Library as the last cover in the carousel instead of a menu icon. The Dashboard theme drops the button hints strip on Home and gives the space to the page.

### Downloads write to the card in larger blocks

`HttpDownloader` batches the 2 KB transport chunks into multi-sector SD writes. Boards with PSRAM use one heap block for the transfer. The C3 has no heap to spare, so it takes up to 16 KB from the framebuffer arena the TLS session already runs in (`TlsFramebufferBorrow::acquireScratch`), after the handshake, and hands it back if the session asks; with no buffer the chunks go straight through as before. Each transfer logs a `Transfer:` line with the body rate and the card's share of the time. No speed figure is claimed here: compare those lines with `CROSSPOINT_DOWNLOAD_ARENA_WRITE_BUFFER=0`.

### Touch and Wi-Fi fixes

- The KOReader Apply / Upload choice and the BookFusion sync direction rows hit-test their rows on Full Touch boards instead of a tap anywhere running the highlighted one.
- With Yolo Selection on, the cursor moves to a row once a finger has rested on it for 100 ms (`MappedInputManager::wasPressFeedbackPoint`), and only a stationary tap activates: a tap that rolled is treated as a first tap.
- A Wi-Fi scan refused straight after a failed connect is retried a bounded number of times before an empty list is shown.
- The Wi-Fi Transmit Power choice is capped by the board profile's limit.

### New board: EEGO Reader A4 (experimental)

`[env:eego_a4]` builds a separate image, `eego_a4_firmware.bin`, for the EEGO Reader A4: ESP32-S3 N16R8, UC8279C 768×552 panel, GSLX680 touch, PCF8563 RTC, SD on its own SPI bus, and an optional LM3630A frontlight probed at runtime so one image serves both variants. It runs the Full Touch UI (only Up, Down and Power are buttons). Board-specific work in this firmware: chrome stays clear of the panel's rounded corners and the bezel-hidden bottom rows (`HalDisplay::getCornerClearanceTop/Bottom`, `getBottomBezelInset`); button hints are placed for its keys; the active-high Power key wakes it from deep sleep (`HalPowerManager`); the touch controller is put to sleep with the device; Wi-Fi is capped at the stock 15 dBm. The SDK doc (`freeink-sdk/docs/eego-a4-support.md`) lists the pin map and says hardware validation is incomplete. OTA picks `eego_a4_firmware.bin` from this release on.

### SDK

`freeink-sdk` moves to Free-Ink main as of 2026-12-13 (62 commits: UC8179 / UC8279 refresh and gray-level work, windowed partial refresh, the EEGO A4 profile). On top of it, the LM3630A brightness slider runs geometrically from 5 mA full scale at 1% to the unchanged 17 mA at 100%, so the dim end is usable in a dark room, and `InputManager::wasStationaryTouchTap()` tells a deliberate tap from a finger roll.

### Also in this build, new since 2.0.2-rc1

- **BookFusion home theme** (UI Theme → BookFusion) in the style of the app's Bookshelf.
- **Text Anti-Aliasing** is one choice: None / Default / 16-Level (16-Level where the panel draws it).
- **Reading Guide Lines** (Settings → Reader): dotted rules under each line or in columns.
- **Cover sidecars**: `Title.jpg` beside a book wins over the book's own cover, the web Files page can set one, and a packaged `META-INF/thumbnail.jpg` is used for thumbnails.
- **Edit book metadata** from the web Files page (title, authors, series, tags, publisher, language, description).
- **PDF books**: a `.pdf` opened from the file browser is converted once into a reflowable EPUB beside it (text only, `docs/pdf.md`). Table of contents entries jump to their headings and page numbers set close to the text are dropped.
- **Vocabulary list**: Save to Vocabulary (Manual / Automatic) in the reader settings, listed in Clippings → Vocabulary, stored in `/.crosspoint/vocab.tsv`.

## 2.0.2-rc1 — Date Format and sleep theme fixes (2026-12-01, pre-release)

### Rate a finished book on Hardcover

When you page past the end of a book and a Hardcover token is saved, the reader asks once: 5 stars down to 1, or Not now. The choice is written to the book's Hardcover sidecar (`rating`, `rating_pending`, `rating_asked`) and sent with the next push as `update_user_book(rating)`, so it works with no connection at the time; a book whose progress is already current gets a one-request push for the rating alone, and the auto and sleep pushes treat a queued rating as pending work. Not now (or Back) records that the question was asked, and it is never repeated for that book. Whole stars only for now. Two fixes found while testing it: a push that re-matches the book no longer drops the queued rating (the re-match rebuilt the link from scratch), and a title with a bracketed tag such as "(A Hunger Games Novel)" now keys the same as Hardcover's plain title, so it stops re-matching on every push. The book's Hardcover screen (book context menu → Hardcover, a Dev Mode entry) has a **Rate** row with the current rating as its subtitle, for rating or re-rating any book; with a stats record to push, the rating goes up immediately.

### Hardcover set-up on the device

Push to Hardcover without a token now shows where to get one, the way the BookFusion sign-in screen does: the `hardcover.app/account/api` address, the four token scopes the sync needs (`read:me`, `read:catalog`, `read:library`, `write:library`; checked against Hardcover's per-operation scope table), a QR code that opens the new-key form with those scopes pre-ticked, and where to paste the key (web UI → Settings → Hardcover). A step-by-step guide lives in `docs/user-guide/hardcover.md`, linked from the README.

### Date Format setting

Settings → Statistics → **Date Format**: Day/Month/Year (default) or Month/Day/Year (US). It applies wherever a date is printed as digits: the status bar date, the stats screens' day labels, Set Date, book and session dates (`TimeUtils::formatDate` / `formatShortDate` and the two stats day formatters). Sleep themes format their own dates from their template variables and are unchanged. Key `dateFormat`.

### Sleep theme names and built-in previews

- The Sleep Theme picker, its preview header, the delete prompt and the Settings row show the store's display name ("Page with a moon") instead of the folder id ("page-overlay"). A store install (device or web UI) now saves the catalog name as `store.name` in the theme folder (`SleepThemeRenderer::NAME_FILE`, read by `SleepThemeRenderer::displayName`); themes installed before this show the folder id until they are updated or reinstalled. The built-in screens have their own names (Sleeping, light / dark, Sleeping with stats, Book cover, full screen).
- The built-in themes had no preview until their store copy was downloaded ("No preview available"). The picker now draws the screen itself, as the device draws it at sleep, under the Back / Use bar.
- The preview's action bar gains **Reinstall** (Download for a built-in that isn't on the card): it opens the store for that one theme and reinstalls it as soon as the catalog has loaded (`SleepThemeDownloadActivity` reinstall id), then Back returns to the picker. A theme the store doesn't have says so.

## 2.0.1 — SPEEEEEED edition (2026-12-01)

Press the power button, wait for readable text (wake into the open book, logo off, measured with the `BOOT_PHASE` boot log):

| Board | Before | After |
|---|---|---|
| BOOX Picco | 6.1 s | 3.5 s |
| X4 Pro | 4.3 s | 2.9 s |
| X3 | 7.3 s | 3.0 s |

setup() itself: Picco 3846 → ~900 ms, X4 Pro 1836 → ~610 ms, X3 1416 → 528 ms. What remains is e-ink refresh time: one full refresh for the page (1.7–2 s on every panel) plus the grey passes of the chosen text mode.

### Settings tidy

The Settings header reads "KatiePoint: v2.0.1-…" instead of "Settings". About, Wi-Fi Transmit Power and Show Hidden Files moved to the Dev tab; Sync Clock on Boot sits in Statistics with Set Date and Time Zone; the System tab's OPDS Browser row is gone (OPDS lives under File Transfer on the Home screen, where it already was). "Page as Sleep Screen" (`seamlessSleepScreen`) is retired now that sleep screens are themes: the key still round-trips in settings.json but is no longer honoured, and the wake always paints the page.

### Faster wake into the book

Measured on a Picco with `BOOT_PHASE` logging (2026-12-01): press to readable text was 6.1 s. Five pieces of that are gone or moved off the boot path. The boot splash can be skipped on a wake that resumes a book, on the Picco too (`CROSSPOINT_SILENT_READER_RESUME` now compiles in for every board; the page's own first frame hands back the 16-level owed drive, 2.3 s). A boot resume opens the book quietly, without the late "Loading" popup refresh that fired 300 ms into a cached open. The 200 ms serial settle after `Serial.begin()` and the up-to-500 ms wait for a USB host are dev-build only (`LOG_LEVEL >= 2`); release builds carried the first on every boot and the second on every boot from a wall charger. The `x4pro` and `picco` environments now build at info logging like `gh_release` and `x4c`, so their release images skip both waits too. The reader boot-loop guard moved from `state.json` (`readerActivityLoadCount`, a card write per wake plus a second when the reader restored the path) to RTC memory (`ReaderBootGuard`, survives restarts and deep sleep, clears on power-on). The reading-stats store is not loaded at boot when the boot resumes a book: the reader starts its session, and loads the store, from `loop()` once the first page is up; Home and the sleep screen call `READING_STATS.ensureLoaded()` themselves. Measured after: setup() 3.8 s → 1.4 s, page on glass 6.1 s → 4.8 s; the page's base frame absorbed the 16-level sleep cover's owed balance (~1.5 s). So the 16-level sleep screen now steps aside when none of its images has a 16-level source (a BookFusion book whose cover never got a gray build): the 4-shade passes draw the same 2-bit cover and the wake owes nothing. Both behaviours are settings. Settings → Dev → Boot Logo on Wake (`bootSplashOnWake`) is off by default, so a wake goes straight into the page; turning it on (Dev Mode) paints the logo first at the cost of a second full refresh, 1.7–1.8 s on every board. Settings → Display → 16-Level Sleep Cover (`gray16SleepCover`, on by default, listed on 16-level panels only) off keeps the 4-shade cover on every book, and the wake owes nothing. On the touch boards (Picco TMA525C, X4 Pro GT911) the touch controller's power-on (170–250 ms of fixed waits in the SDK bring-up) moved off the boot path: `gpio.begin(deferTouch)` configures the buttons and begins the controller's I2C bus (shared with the RTC, gauge, charger and Picco frontlight, so those still find it), and the main loop runs `gpio.beginTouch()` after the first activity has entered, so the waits overlap the first page's render; touch reports nothing until then, buttons work throughout (SDK: `InputManager::begin(bool deferTouch)`, `beginTouchBus()`, `Wire.setClock` in the GT911/TMA525C bring-ups since the bus may already be begun).
 The X4 Pro's SD mount no longer power-cycles the card enable on its first attempt (the OEM 80 ms off + 120 ms on was 200 of its 269 ms; a wake finds the card already off, so only a 20 ms settle is owed); the retries keep the OEM cycle, and the log says which attempt mounted (SDK `SdmmcBlockDevice`).

### Sync Clock on Boot toggle

Settings → System → Sync Clock on Boot (`bootClockSync`, default on) gates the silent NTP attempt the firmware makes against the last-used Wi-Fi network on every boot and wake. Turned off, the radio never comes up at boot, so the first seconds are quicker and the ~40 KB the Wi-Fi stack holds stays free; the clock is then set the next time Wi-Fi is used for anything else (sync, web server, Sync Now). Until then the date reads "?" and reading time lands on the last known day, so leave it on if you care about per-day statistics on a board without an RTC.

### SD font set at the 8/10/12/14 ladder

`lib/EpdFont/scripts/sd-fonts.yaml` is rebuilt from upstream's: the 28 Latin, Greek, Cyrillic, Korean and Japanese families plus OpenDyslexic and JetBrains Mono, all at this firmware's 8/10/12/14 pt (Hebrew, Arabic and the Indic families stay out until the firmware can shape and lay them out). The output is the [`sd-fonts` release](https://github.com/InsiderPhD/crosspoint-reader/releases/tag/sd-fonts) for manual or web-page install; Font Download keeps reading upstream's `crosspoint-fonts` catalog, which the device matches to the ladder by rank. `fontconvert_sdcard.py` gains the `hebrew`, `arabic` and `ipa-chars` presets, explicit `(0xXXXX-0xYYYY)` ranges and upstream's wider `reading` preset so the shared yaml builds, and stores a glyph whose bitmap does not fit the record (OpenDyslexic Bold U+1E04 is 296 rows tall) as a blank advance instead of failing the family. The build's download and output folders are ignored.

## 2.0.0 — November 2026

Finalises 2.0.0-rc1 to rc5. Tested on the X3, X4, X4 Pro, X4C and BOOX Picco. KatiePoint 2.0 catches up with upstream CrossPoint 2.0.0 and CrossInk 2.0, keeps this fork's own UI, and makes it easy to swap between the three firmwares on one SD card.

**Coming from 1.x:** settings move to `/.crosspoint/katiepoint-settings.json` (imported from `settings.json` on first boot; the shared keys are written back in upstream's numbering), "Normal" line spacing becomes the +20% step, a single OPDS server moves into `opds.json`, the sleep-screen stats modes become the `stats` / `stats-dark` sleep themes, and `reading_stats.json` is imported once into the Witchhunt-shared `reading-stats.bin` slot file. **From any earlier build, rc5 included,** every book re-indexes once (section cache v53, `book.bin` v15, CSS cache v10). See `docs/swapping-firmware.md`.

### Swap with CrossPoint and CrossInk

- `koreader.json`, `opds.json` and `wifi.json` share their format with the other two firmwares; CrossInk's renamed cache folders are adopted back, so the reading position survives a swap.
- Cache files and clippings carry fork markers, so none of the three firmwares misreads another's files. Every image refuses a `.bin` built for a different board; a failed SD update shows the flasher's result code.
- Wi-Fi passwords and tokens saved on a different reader (shared SD card) are ignored and asked for again instead of failing with a confusing error. The firmware's own root folders stay out of the Library.
- A What's New screen on first boot after an update, also under Settings → System → Release Notes. The About screen shows the FreeInk SDK commit.

### Reading and layout

- **Line spacing as a percentage** in 7 steps that match upstream; widow and orphan control; more CSS selectors, small caps, fieldset boxes and static GIFs; heading sizes on the X3/X4 while memory allows.
- **Build while you read.** The first page of an unindexed chapter appears right away and the rest is laid out in 40 ms slices behind the page. The web uploader offers Split Long Chapters and Optimize Selected.
- **Fonts.** Bookerly (8/10/12/14 pt, one step larger than before) is the only built-in reader family; Inter, OpenDyslexic and the monospace family moved to the SD font catalog (`lib/EpdFont/scripts/sd-fonts.yaml`) and install via Settings → Reader → Font Download, the web Fonts page or `/fonts`. 4-bit SD fonts (`fontconvert_sdcard.py --4bit`, `build-sd-fonts.py --4bit`) carry 16 tones on the 16-level panels. Saved `fontFamily` values for the removed families fall back to Bookerly.
- **Text Darkness** (Normal / Dark / Darker) remaps the anti-aliased edge tones at render time, no re-index. One **Images** row (Display / Display (B&W) / Placeholder / Suppress) replaces the Images enum and the Image Grayscale toggle; the stored keys are unchanged.
- **Reader controls:** Select Chapter and Rotate 180° as assignable actions; Tilt "next page only" and a tilt sensitivity (Low / Normal / High); the status bar can be centred and gains Chapter % and Date; the reader menu shows chapter, time left and reading speed on their own lines with a Status Bar row; a Delete Clippings action for the button boards. Power pages dictionary definitions when it is the page-turn key.
- **Dictionary:** every entry and synonym is shown, XDXF dictionaries work, French elided words and words in CJK brackets are found, a word inside a definition can be looked up, a word the chosen dictionary lacks is tried in the other installed dictionaries, and the definition has a touch close target.
- Highlights stay in place after a layout change, the reading pace is relearned after one, and the reader keeps reading after an EPUB contents jump.

### 16 shades of grey

- **X3.** Settings → Reader → **16-Level Text** (off by default) draws each page as a stack of 16-level planes (about 1.3 s a turn). Pictures are converted at 16 tones (`.px4` cache) and the sleep cover uses them. Text gains the extra tones with a 4-bit SD font only.
- **X4 Pro with a UC8179 panel.** Sleep covers and picture pages at 16 levels with jpirnay's calibration. UC8279 units (most recent ones) are unchanged.
- **Picco.** Picture pages ride the non-flashing 16-level text turn, 16-Level Text keeps 16 levels of anti-aliasing on TrueType fonts, and both paths honour dark mode (the composed page is complemented level by level).
- **Sleep covers.** The 8-bit cover carries the source tones instead of a lifted 1-bit shadow (`GRAY8_COVER_STAMP`, old ones regenerate). A BookFusion book without an 8-bit cover builds one from the EPUB's own cover unless that is a progressive JPEG (decodes at 1/8 only; `JpegToBmpConverter::jpegFileIsProgressive`), so BookFusion's art is never swapped for a blur. Bottom-up BMP sleep images draw again. Progressive JPEG covers that came out as a grid of dark squares decode correctly (existing covers regenerate via BookFusion → Regenerate Cover or by deleting the book's cache folder).

### Home, sleep and stats

- **Licorice** home theme: clock, a Today card (opens Stats), a live tile with a folder and a random clipping, and the book row. Bookshelf gets a Clippings card; every theme a Clippings home item.
- **Sleep screens are themes:** light, dark, stats, stats-dark and cover-crop are built in; the theme store previews a theme before installing; plugins can publish values for them (`sleep-vars.json`). The sleep frame is painted before plugin sleep delivery and the frontlight goes out as soon as sleep starts, also while charging asleep.
- **Stats:** battery insights, reading rhythm, a Library tab; the live store is the Witchhunt-shared `reading-stats.bin` plus a `.kp.bin` sidecar and a CrossInk mirror. The JSON import has a 256 KB read cap and keeps a malformed file as `.corrupt.json`, never overwriting it (fixes the 50 KB read-cap wipe).

### Sync

- **CrossPoint Sync:** Smart Sync keeps the furthest position, positions land on the same text across devices, clippings sync, sign-up from the device, Sync Book in the book menus and Sync Books in File Transfer, reading stats with a cross-device streak and a session log that records the start and end position of each session. **Sync on Sleep** pushes the open book's position whenever the device sleeps from the reader. Clipping sync replies are spooled to the card and parsed from there, so a 4 KB clip from another device no longer fails every sync on the C3. A failed clippings sync no longer cancels the position sync.
- **BookFusion (experimental):** highlights are mirrored both ways. A sync pulls highlights made on the web or phone into the book's clippings (BookFusion's UTF-16 offsets converted to codepoint offsets, text search as the fallback), deletes the BookFusion highlight of a clip deleted here (`.bfdeleted` journal) and removes a clip whose highlight was deleted on BookFusion. The Sync screen's chooser gains Sync highlights only, and Apply pulls before taking the position. Quick Sync (the reader long press) pushes only, a finished book syncs as 100% instead of being refused, the Wi-Fi connect step makes the one NTP attempt, early exits drop the radio, and the popups draw in dark-mode colours with one line per synced item. Sync settings submenu and a matching web card; Regenerate Cover remembers each book's cover link; the web uploader's BookFusion page; download failures say why and where.
- **TLS on the C3 boards:** 2 KB TLS records (max_fragment_length) and 4096-bit RSA peers, which fixes the X3's "-1" sync on a fragmented heap. **Wi-Fi transmit power** setting (Default / 15 / 8.5 / 5 / 2 dBm).
- **Hardcover:** Book menu → Hardcover (Dev Mode) to force a push or pick another matched book.

### Touch boards (X4 Pro, Picco)

- **Hold Action → Look Up & Highlight:** hold a word for its definition, keep holding and drag to clip; a tap on text turns the page. **Select Text** with handles and a Look Up / Clip toolbar. **Ask** lists Look Up / Clip / Select Text / Delete Highlight for a hold; a hold on a highlighted word offers to delete that clipping.
- A key or zone still held when a confirmation opens cannot answer it. Swipe a row left to delete it in Browse Files, Tags/Authors/Series and bookmarks. Pause Page-Turn Gestures reader action. Light panel quick tiles: dark mode, full refresh, rotate, touch page turns and Bluetooth.
- The touch UI keys off "this board has touch", Home reads Back on the press edge under Full Touch, and at least one reachable control always opens the book menu or goes Home.

### OPDS, plugins and web

- **OPDS:** several catalogs, OPDS 2 (JSON), a description preview before downloading, a download folder per catalog, OpenSearch description documents (calibre-web, COPS, Kavita) and Basic auth sent only after a 401 challenge from the catalog's own origin. Logins are never sent to another site after a redirect.
- **Plugins (X4 Pro / X4C / Picco):** catalog paging and preview, uninstall, update checks, reading and sleep events, lazy job allocation, capped WebSocket slots, downloads restart when the server ignores Range, headless `/plugins-run`.
- **USB Drive mode** (File Transfer → USB Drive) on the S3 boards. `/api/opds` and `/api/wifi` with matching Settings cards. WebDAV: `~HHHH` short aliases recognised, stale PUT state reset, failed copies rejected. Credential files are blocked from the web, plugin and WebDAV file routes.

### BOOX Picco (experimental)

Runs the Full Touch UI (Home is a swipe up from the bottom edge; a short Power press opens the reader menu), side keys as Up/Down, frontlight brightness and warmth with a dark-room minimum, and a slide switch that can toggle the frontlight, dark mode, Bluetooth, Auto Page Turn, the status bar or page-turn gestures. Images are app-only (`write-flash 0xE0000`) and run on Onyx's stock table or the optional two-slot table (`pio run -e picco-relayout -t upload`) that enables OTA and SD updates; the app-only upload fails closed. GPIO5 is the hall sensor and is left unassigned, so a magnetic case no longer reads as a held button. Dark mode no longer shows a white bezel ring. See `docs/picco.md`.

### Performance

Witchhunt ports: `book.bin` v15 with a ZIP stat per spine entry, section v53 with a 6-byte RenderStyle, byte-wise glyph blits, packed plane tiles, `lib/JsonText`, AsciiParse instead of `sscanf`, SdFat patches 0003–0006, silent reader resume at boot, X3 panel power-off when idle, strip grey-pass abort, TOC memo, panel prewarm on a turn, dither tables. Two JPEG cover thumbnails from one decode, the Dashboard cover drawn from a cached copy at its box size, two-slot in-place `progress.bin` saves, 2 KiB IPC task stacks on the S3 boards. The X4 Pro UC8279 panel is detected correctly (the rc2 hotfix), TLS tasks get a 16 KB stack on the PSRAM boards, and crash reports name the task and its stack bounds.

## 1.13.0-rc1 — October 2026 (pre-release)

A catch-up release: it pulls in a large batch of upstream CrossPoint and CrossInk changes rather than adding new features of this fork's own. Tested on X3 and X4 Pro; the X4 and X4C images build but have not been run on hardware.

### Sync and settings follow-ups to the port

- **BookFusion sync screen.** Progress cards for BookFusion and This device (percentage, bar, chapter, Ahead badge, bookmark and highlight counts, last sync time). The reader menu's Sync: Push and Sync: Pull rows are one **Sync with BookFusion** / **Sync with KOReader** row that fetches, shows both sides, then offers Apply remote or Upload local.
- **Bookmarks ride along with BookFusion sync.** Quick Sync and Push send new bookmarks as they already send highlights (`bf_id` kept in the bookmark file). No delete or rename propagation.
- **Hardcover.** Quick Sync and Push also push the open book to Hardcover when a token is set. A book Hardcover already has as Read is no longer reopened as a re-read by a partial push from the device.
- **Clock.** Clock format, time zone, daylight saving and sync rows show on every board; boards without an RTC sync over NTP. Header and reader-menu clocks honour the 12/24h format.
- **Lists.** Hold Up/Down pages the Calibre, BookFusion and KOReader settings lists, the network mode list and Font & Layout. Overflowing tab ribbons (Stats, Settings) keep the selected tab centred.
- **Bluetooth.** A link that drops during GATT setup is reported as a lost connection, not as "not a remote".


### Upstream and CrossInk feature port (October 2026)

Hand-ported onto this fork's own UI from `upstream/develop` and `crossink/development`, plus integrations between the new features and existing ones. Section cache v48, `book.bin` v13, CSS cache v8, TXT index v4: every book re-indexes once.

- **Reading layout.** Word Spacing (50-200%), Character Spacing (+/-1.5 px) and Paragraph Indent in Font & Layout, applied to EPUB body, tables, on-page footnotes, dictionary pages and TXT. Inline images flow within a line. Publisher borders, shading, page breaks and `white-space: pre`. Heading and block font sizes on PSRAM boards (built-in families only).
- **Per-book settings.** Reader menu > Book Settings overrides layout settings for one book (sidecar in the book's cache dir, never written to `settings.json`); Use Global Settings clears them. Image Grayscale toggle, global and per book. Go to Page for books with a publisher page list.
- **Fonts.** TrueType/OpenType reader fonts on X4 Pro and X4C (`/fonts/Name.ttf` or `/fonts/Name/`), rasterised with `stb_truetype` into PSRAM; web upload of `.ttf`/`.otf`. Compiles to nothing on X3/X4.
- **Files.** Rename files from Browse Files and from every book menu, carrying progress, bookmarks, clippings, sync links, recents and stats (also over the web UI and WebDAV). Named bookmarks. JPEG and PNG in the image viewer. Book Info shows format, size, folder and date added.
- **Library.** Flat-memory CLX1 index (`/.crosspoint/library.clx*`) behind the existing Library and Tags/Authors/Series views, with a cancellable, resumable scan; finished tick; Hide Finished Books; Stats > Library tab (finished this month/year, top authors and tags).
- **Footnotes.** The Footnotes action highlights the markers on the page; step, Confirm to follow, Back to return. On-page footnotes unchanged.
- **Status bars.** Hub with three fully customisable bars: Outside Reader (Date, Clock, Battery), Reader Top, Reader Bottom. Per-bar Battery Style; status Text Size. Replaces Hide Battery % and Clock Outside Reader (migrated on read).
- **Clock.** One Time Zone (104 zones) with Daylight Saving Auto/On/Off replaces the UTC offset and the old zone preset (migrated on read).
- **Sleep and boot.** Sleep image folder chosen in Browse Files; Page Overlay sleep mode (PNG alpha or BMP over the current page); custom boot image.
- **Touch (X4 Pro).** Hold Action: Shortcut (per-zone actions, as before), Dictionary (hold a word, drag for a phrase) or Highlight (hold and drag to clip).
- **Sync and dictionary.** KOSync Server Type (Standard/Extended) and Send Book Details; KOSync position for text outside `p`/`li`; phrase lookup in the dictionary selector; wolfSSL input buffer kept per connection. BookFusion browser recognises a renamed book by id.
- **Other.** About screen with a privacy-safe support export; Track Reading Stats toggle; OPDS category counts and optional server file names; web file sorting; queued page turns during a render; hold Up/Down pages the WiFi, Bluetooth and status bar lists.
- **Not ported.** Hold-to-wake (reverted), KOSync multi-account profiles (reverted), filename fallback font, edge calibration, adaptive inflate chunk, BookFusion bookmark-name sync (no endpoint), CrossInk stable page numbers.

### Upstream and CrossInk efficiency sync (October 2026)

Hand-ported from `upstream/develop` (to `aad48b40d`) and `crossink/development` (to `67100e666`). No new features; fork features untouched.

- **SD I/O.** ZIP central directory read in 1KiB chunks instead of ~13 locked reads per entry; page serialization staged in a 2KB buffer (section files byte-identical); `HalFile` block `Print::write` override (no more one locked write per byte through a `Print&`); SdFat separate FAT-sector cache plus a stale-cache-after-failed-read fix (+512B DRAM); NCX/NAV TOC streamed into the parser with no temp file; 50ms per-image delay removed; unchanged `state.json` writes skipped by CRC.
- **Heap.** Ditherers one nothrow block each (OOM is a handled error, not an abort); SD-font kern class tables streamed from SD instead of resident, interval tables shared across styles, prewarm scan in a fixed array (~2.1KB .bss, zero heap per page), rebuildable SD-font caches released on reader exit; spine size-target lookup chunked to 8KB; settings list reserved at its exact size; `ButtonNavigator` no longer allocates per poll; recents rotate in place; no-op CSS rules not stored (CSS cache v6).
- **Speed.** Per-glyph rasterizer (`GlyphBitmap.h`); byte-aligned `fillRect`; 1-bpp BMP fast path; binary-search `truncatedText`; bounded in-RAM cumulative spine sizes (4KB max, lazy) with binary search; Loading popup skipped when the book cache is current; light-mode popups refresh once.
- **Power.** USB presence sampled once a second (was a 1.5ms busy-wait per loop tick on S3, I2C per tick on X3); tilt IMU asleep outside the reader; WiFi torn down on leaving Settings > WiFi Networks; idle OPDS browser can auto-sleep; modem sleep held off for every `HttpDownloader` transfer (skipped while BLE is up); main-loop tail yields to an in-progress render.
- **Fixes.** WebDAV GET sent one byte; WebDAV PUT/MOVE keep the old file until the new one is in place; `settings.json` saved atomically with `.bak` recovery; power-hold sleep from a WiFi activity rebooted instead of sleeping; NTP serialised through esp-netif SNTP with a DNS-cache clear; an unreadable book is no longer reopened on wake (new "Failed to index" popup); paragraph indent/margin no longer re-applied mid-paragraph after a soft flush (**section cache v45, one-time re-cache**); trailing junk after `</html>`; negative SdFat reads in ZipFile; SD-font ligature use-after-free, kern class bounds, zero-width spaces on a cache miss; Unicode variation selectors ignored; progressive JPEGs with separated scans; FAT32 names cut mid UTF-8; KOSync percentage positions.
- **Build.** `[env:simulator]`; `board_upload.maximum_size` matches the 6.5MB OTA slot; `-DESP32_ARDUINO_NO_RGB_BUILTIN`; duplicate wolfSSL defines dropped; `CROSSPOINT_VERSION` defined only for sources that use it.
- **X3 battery gauge.** Firmware side (BQ27220 design-capacity load, SDK-routed USB detect) is fenced and inert until the matching freeink-sdk change lands and the submodule pointer is bumped.

### Two reader status bars and status bar options from CrossInk

- **Top and bottom status bars, customised separately.** *Customise Status Bar* is now a hub with a **Bottom Status Bar** page and a **Top Status Bar** page; on each, every element (including the bookmark and Bluetooth icons CrossInk does not have) has its own Hide / Left / Center / Right picker for that bar, so the two layouts are independent and one element can appear on both. The top bar gets a second set of position fields (`statusBarTop*Pos`, all Hide by default, so an existing `settings.json` reads back unchanged and no migration runs); `STATUS_BAR_POS` stays at its four values and `STATUS_BAR_ELEMENT` + `CrossPointSettings::statusBarPos(element, topBar)` / `statusBarPosRef` / `statusBarElementPlaced` are the one lookup path the themes, readers and settings screen share. The hub keeps the shared settings (Percentage Format, Top Margin, XTC bar, clock). `UITheme::getStatusBarHeight(StatusBarSide)` / `getTopStatusBarHeight()` reserve the top strip only when something is placed there (0 by default, so no section cache is invalidated for anyone who does not use it); `BaseTheme::drawStatusBarSide(drawSide, configSide, ...)` is the one draw routine, with `drawStatusBar` a bottom-bar wrapper whose geometry is byte-identical to before (the auto page-turn banner's offset arithmetic depends on it). The EPUB reader adds the top strip to its top margin (the viewport change re-keys the section cache), the TXT reader adds it to `linesPerPage` (its page index already keys on that), and the hide-status-bar re-centring now moves half the *difference* between the two strips. Settings screen previews the top bar directly under its header and keeps the list clear of both previews.
- **Top progress bar** with its own Book / Chapter / Hide and thickness, drawn along the top edge above the top bar's text lane; configured on the Top Status Bar page.
- **Percentage Format** — `10%` / `10.1%` / `10.12%` for the Book Progress % element (one setting for both bars).
- **XTC Status Bar: Both.** `XTC_STATUS_BAR_BOTH` paints each bar where it belongs; the legacy `Top` keeps painting the bottom bar's layout along the top edge, as CrossInk's `xtcStatusBarConfigPosition` does. The overlay no longer fakes the top position with a bottom padding.
- **Clock Outside Reader** (*Customise Status Bar*, `showClockOutsideReader`): the time follows the date on the header top line, from the same timestamp, and only while that timestamp is live.
- Not ported: CrossInk's Stable Page Numbers element (no reference-page infrastructure here) and tap-on-the-bar-to-hide (we have the bindable Hide Status Bar action and the X4 Pro hold zones).

**Files changed**: `src/CrossPointSettings.{h,cpp}`, `src/JsonSettingsIO.cpp`, `src/components/UITheme.*`, `src/components/themes/BaseTheme.*`, `src/activities/reader/{EpubReaderActivity.cpp,TxtReaderActivity.cpp,XtcReaderActivity.cpp}`, `src/activities/settings/StatusBarSettingsActivity.*`, `src/SettingsList.h`, `src/util/HeaderDateUtils.cpp`, `lib/I18n/translations/english.yaml`, `USER_GUIDE.md`.

### Bluetooth test box shows Back and Forward separately

- The live press test on the Bluetooth Page Turner screen was one line with a total press count, which could not tell a mis-mapped remote (every press paging forward) from a working one. After the first press it now splits into a **Page Back** tile and a **Page Forward** tile, each with its own count; the tile for the direction just pressed is filled for 4s. `BluetoothHIDManager::lastPressWasBack()` publishes the decode result alongside the press signature (same volatile cross-task pattern, written before the input stamp so the loop task never pairs a fresh stamp with a stale direction). The Bluetooth-off and no-press-yet states keep the single hint box, since the waiting text doubles as the reconnect hint.

**Files changed**: `lib/hal/BluetoothHIDManager.{h,cpp}`, `src/activities/settings/BluetoothSettingsActivity.{h,cpp}`, `lib/I18n/translations/english.yaml`, `USER_GUIDE.md`.

### Adaptive lift for dark covers

- **Why.** On the home and library screens a 2-bit cover is drawn with only its brightest level as white (`GfxRenderer::drawBitmap`, BW mode: `val < 3` is black), and the 2-bit Atkinson quantizer puts that level at source gray >= 140. A dark cover whose title sits at 80–130 therefore rendered as a black block.
- **What.** `lib/GfxRenderer/CoverToneCurve.{h,cpp}` (new): a 32-bin `LumaHistogram` filled by a pre-pass over the source image, and a `CoverToneCurve` that bakes a per-cover contrast stretch into a 256-byte table — black point at the 2nd percentile, gain chosen so the 90th percentile lands at 230, capped at 3x, faded in by the cover's mean (full below 90, identity at or above 150). Integer-only; a light cover gets the identity table, a dark cover with an already-white title is left alone because its bright percentile is already at the top. Both converters apply the table per pixel ahead of the ditherer, so the 1-bit thumbs, the 2-bit thumbs and the full `cover.bmp` all see it.
- **Pre-pass cost.** JPEG: a `JPEG_SCALE_EIGHTH` decode (DC-only IDCT) into the histogram, then the decoder is closed and re-opened for the real pass — no extra allocation, a fraction of the real pass. PNG has no reduced decode, so it is a full first inflate (`rewindToFirstIdat` re-seeks the first IDAT and re-inits the `InflateReader`); accepted because covers convert once and are cached. A pre-pass failure logs and falls back to the identity curve rather than failing the conversion.
- **Cache.** Thumb and cover BMPs are keyed on existence only, so already-generated covers keep their old tone until their `thumb_*.bmp` / `cover*.bmp` are deleted from the book's `.crosspoint/epub_*/` directory.
- Host test: `test/run_cover_tone_curve_test.sh`.

**Files changed**: `lib/GfxRenderer/CoverToneCurve.{h,cpp}` (new), `lib/JpegToBmpConverter/JpegToBmpConverter.cpp`, `lib/PngToBmpConverter/PngToBmpConverter.cpp`, `test/cover_tone_curve/CoverToneCurveTest.cpp` (new), `test/run_cover_tone_curve_test.sh` (new).

## 1.12.0 — October 2026

### Plugins: native lists, README info screen, headless runner, 4096-bit TLS *(X4 Pro / X4C)*

- **The plugin screens now draw with the firmware's own lists.** `PluginCatalogActivity` and the new `PluginInfoActivity` are plain `Activity` state machines on `GUI.drawList` / `drawHeader` / `drawButtonHints`, the surface Settings and the BookFusion browser use, so they follow the active theme (row heights, icons, the page-counter strip, dark mode) and the Full Touch two-tap model via `TouchListNav` like every other list. The FreeInkUI scaffolding that existed only for them is gone: `UiListActivity`, `UiAppHost`, `UiAppHelpers`, `CatalogScreens`, `UIScale`, `UIThemeTokens`, the 32px search icon, and the `FreeInkUI` / `Icons` library deps from the S3 envs. Browsing rows show a folder icon for XML containers, a file icon for downloads and an arrow for the Previous/Next page rows; a plugin store's Installed/Update badge sits in the row value column. On a searchable catalog the top row's Up/Left slot is Search (drawn in the X4 Pro action bar too). During a download Back, a tap, or the home gesture cancels.
- **Browser-only plugins open an info screen.** A plugin folder without a `device.json` used to be an inert row. Selecting it now pushes `PluginInfoActivity`: title, description and `README.md` flattened to plain text and word-wrapped, paged with Up/Down or a swipe. READMEs over 24 KB are skipped (logged under `PINFO`). Every picker row now offers Open.
- **"Plugin not set up" instead of a transport error.** A manifest with a `config.file` that is missing (or unparseable) now stops before the request with a message pointing at the web Plugins tab (`STR_PLUGIN_NOT_CONFIGURED`); keys the file leaves out substitute as empty values, the "server default" convention plugin READMEs document. Previously the device sent the literal `{cfg.width}` braces to the server and showed "Failed to fetch feed".
- **4096-bit RSA server certificates.** wolfSSL's SP math was capped at 3072 bits (`SP_INT_BITS`), so a host with a 4096-bit key failed every handshake with `MP_INIT_E` (-110) before the plugin could load. `scripts/patch_wolfssl.py` now adds `WOLFSSL_SP_4096` when the env defines `CROSSPOINT_WOLFSSL_SP_4096`, set on `x4pro` and `x4c`. RSA temporaries are sized to the key in use, so 2048-bit hosts pay only a few hundred bytes of larger fixed-size integers; the C3 boards stay at 3072 until the extra is measured there (add the define in `platformio.local.ini` to try it). The patch script now patches only the env being built, so switching envs no longer rewrites the other envs' wolfSSL settings and forces a rebuild.
- **`api.dir` for browser plugins.** `/api/plugins` now reports each plugin's folder (`dir`) and the plugin host passes it to `plugin.js` as `api.dir`. The current Plugin Store (1.1.3) keeps its catalog list in `api.dir + '/config.json'`; without the field its refresh threw before drawing anything, which is why the store card showed its catalog URL but never a plugin list or Uninstall buttons.
- **Plugin TLS flag actually applied.** `scripts/patch_wolfssl.py` read `CPPDEFINES`, which pre-build scripts see before PlatformIO folds the project's `build_flags` in, so the 4096-bit override silently stayed off; it now reads the env's resolved `build_flags` option.
- **`GET /plugins-run`.** Upstream's headless runner page: the plugin host with its container hidden and `loadPlugins(null)`, so an external script can enqueue `/api/plugin-jobs` work and keep this page open to have it executed without the full Plugins tab.

**Files changed**: `src/activities/plugins/{PluginCatalogActivity.*,PluginInfoActivity.* (new)}`, `src/network/html/RunnerPage.html` (new), `src/network/CrossPointWebServer.*`, `src/MappedInputManager.h` (comments), `scripts/patch_wolfssl.py`, `platformio.ini`, `lib/I18n/translations/english.yaml` (`STR_PLUGIN_WEB_ONLY_HINT`, `STR_PLUGIN_NOT_CONFIGURED`), `docs/sd-plugins.md`, `USER_GUIDE.md`; removed `src/activities/UiListActivity.*`, `src/components/{UiAppHost.*,UiAppHelpers.h,CatalogScreens.*,UIScale.h,UIThemeTokens.h,icons/search32.h}`.

### Bookshelf home: pinned books

**Pin to Shelf** / **Unpin from Shelf** in every book menu (Home long-press, Library, Tags/Authors, file browser) on the Bookshelf theme. Pinned books take the first shelf slots in pin order, whatever has been opened since, each wearing a small ribbon over its head; the selector (and so the Continue Reading card) still starts on the newest real recent, so a pinned book never steals the card from the current read. Up to 8 pins, persisted as a `pinned` array in `recent.json` next to the shelved list; shelving or deleting a book unpins it, pinning a shelved book un-shelves it. A pinned book that is not a recent gets its title, author and cover from its metadata cache (file name and spine-out when there is none) and progress "Not started". The menu row is offered only on a theme whose metrics set `homePinnedBooks`.

**Files changed**: `src/RecentBooksStore.*`, `src/JsonSettingsIO.cpp`, `src/components/BookContextMenu.*`, `src/components/UITheme.*`, `src/components/themes/BaseTheme.h`, `src/components/themes/bookshelf/BookshelfTheme.*`, `src/activities/home/{HomeActivity.*,LibraryActivity.cpp,GroupBrowserActivity.cpp,FileBrowserActivity.cpp}`, `lib/I18n/translations/english.yaml`.

### Bookshelf home: the shelf fills itself from the library

The shelf only ever showed the recents store, which holds the last 10 books opened on the device, so a few **Shelve Book** actions left permanent gaps. When the Bookshelf theme has fewer recent books than slots, `HomeActivity::backfillFromLibrary` now tops the shelf up from the library (`LibraryScan`'s persisted index, so a file read plus one directory stat each once the Library has been opened). Picks skip books already on the shelf and books the user has shelved, rank by a hash of the path so the same books stand there from visit to visit (and keep their cached shelf covers), and prefer books with a metadata cache, probing at most three per empty slot; anything still short stands spine-out under its file name. Fillers show "Not started" and become real recents when opened. To make Shelve stick, the recents store keeps a bounded (16) list of shelved paths in `recent.json`; opening a book takes it off again. Every Shelve action (Home, Library, Tags/Authors, file browser) goes through the new `RECENT_BOOKS.shelveBook()`. Themes opt in with `ThemeMetrics::homeBackfillFromLibrary`; the single-tile and carousel homes stay recents-only.

**Files changed**: `src/activities/home/HomeActivity.*`, `src/RecentBooksStore.*`, `src/JsonSettingsIO.cpp`, `src/components/themes/BaseTheme.h`, `src/components/themes/bookshelf/BookshelfTheme.h`, the Shelve case in `LibraryActivity`, `GroupBrowserActivity` and `FileBrowserActivity`.

### BookFusion downloads: reasons, resume and a failure log

- **The failure screen now says why.** `HttpDownloader` splits its old catch-all `HTTP_ERROR` into connect / HTTP-status / empty-body / truncated causes (plus the existing SD-write and cancelled ones) and keeps the last HTTP status, and the BookFusion browser turns that into a sentence: dead Wi-Fi, a rejected pre-signed link (401/403/416), a 404, a 5xx, a dropped transfer, or a full/missing SD card. The error screen word-wraps instead of running off the panel.
- **Interrupted downloads resume.** The EPUB now lands in `<name>.epub.part` and is renamed on success, so a half file is never visible to the library. An in-session retry, or selecting the same book days later, sends `Range: bytes=N-` and appends the 206 body to what is already on the card; a 200 (range ignored) restarts cleanly, a 416 discards the stale partial. An SD write failure stops the retry loop immediately instead of burning two more transfers.
- **A detailed failure log on the SD card.** Every BookFusion download opens a section in `/.crosspoint/download_failure.log` (book, file, heap and Wi-Fi snapshot); a failure appends the transport report: redacted URL, result, HTTP status, response headers or the SDK's failure stage, bytes this session / on disk, chunk timing (first/last/max gap/rate), what is left on the card, and heap before/after. The screen tells the user where it is. Rotated to `.old` at 96 KB.
- **A complete file is no longer rejected for being smaller than the API said.** BookFusion's reader endpoint streams the EPUB chunked, with no Content-Length, at roughly half the book-level `download_size` the API reports; the old 87.5%-of-expected cross-check called that a truncated download three times in a row (first thing the new log caught). The size cross-check now applies only to an unframed body that ends on connection close. In its place the browser checks the downloaded file is structurally a ZIP (local header at 0, end-of-central-directory record in the tail, `src/util/ZipFileCheck.*`) before renaming it. A framed body that disagrees with the expected size is logged as a warning. The log also records whether a Range request was sent and whether the server honoured it (BookFusion's endpoint does not: it answers 200 and the transfer restarts).
- **Request headers were being dropped.** `SecureHttpClient::begin()` clears the header list, and the downloader added the BookFusion `Accept`/`Referer` pair (and SD plugins' own headers) *before* calling it. `begin()` now runs first.

**Files changed**: `src/network/{HttpDownloader.*,DownloadFailureLog.*}`, `src/util/ZipFileCheck.*`, `src/activities/settings/BookFusionBrowserActivity.*`, `lib/I18n/translations/english.yaml`.

### Frontlight schedules ("night shift")

**Settings > Display > Frontlight Schedule** on frontlight boards: up to four daily windows, each with its own brightness and warmth. A window that ends at or before it starts crosses midnight. The scheduler is edge-triggered — on entering a window it captures the current level as the restore point and switches to the schedule's; on leaving it puts the restore point back — so a manual change inside a window sticks until the window ends. The restore point and the active slot are persisted, because deep sleep is a reboot: waking inside a window must not re-capture the schedule's own level, and waking after it must still restore the daytime one. Evaluated at boot (before the light is first driven, so no wrong-level flash) and every 30 s from the main loop; idle until the clock is trustworthy. Windows are set on the hour from a 24-row list; brightness reuses the reader menu's level picker and warmth a 10% list, both previewed live. A generic `ListPickerActivity` (title + rows + optional cursor callback) backs the hour and warmth lists.

**Files changed**: `src/util/FrontlightScheduler.*`, `src/activities/settings/{FrontlightScheduleListActivity,FrontlightScheduleEditActivity}.*`, `src/activities/util/ListPickerActivity.*`, `src/activities/ActivityResult.h`, `src/activities/settings/SettingsActivity.*`, `src/{CrossPointSettings.*,JsonSettingsIO.cpp,main.cpp}`, `src/util/TimeUtils.*`, `lib/I18n/translations/english.yaml`.

## 1.9.0 — September 2026 (Cease and Desist Edition)

### Custom button combos for reader actions

**Reader Controls** gains chord bindings — two inputs held together run a reader action — with a capture wizard that records the chord rather than asking for it to be described. On the X4 Pro, which has no front buttons, a chord is a held screen zone (or the home key) plus a side key. Combo bit numbers are persisted, and dispatch swallows the whole chord so neither input's own binding also fires.

**Files changed**: `src/util/ReaderCombos.*`, `src/activities/settings/{ReaderComboListActivity,ReaderComboWizardActivity,ReaderControlsActivity,ReaderActionSelectActivity}.*`, `src/MappedInputManager.*`, `lib/hal/HalGPIO.*`, `src/{CrossPointSettings.*,JsonSettingsIO.cpp}`, the Epub and XTC readers. SDK: `InputManager::isHomeKeyDown()`.

### Image pages

- **Grayscale images no longer depend on text anti-aliasing**, a page whose images are not cached yet paints text and placeholder boxes before the decode, and partially offscreen images are clipped instead of dropped.
- **An image page reads its decoded payload from SD once per render** instead of once per grayscale band, held in 16KB chunks and falling back to streaming on a fragmented heap.
- **Photos keep their polarity in dark mode**: the image rectangle is pre-inverted so the whole-screen invert cancels over it.
- **Absolute grayscale planes on UC8279 panels**, so an image page no longer depends on what the panel displayed a moment earlier.

### Display and battery

- The SDK is merged with upstream `main`. Its Xteink boards default to a 10 MHz display SPI clock; `FREEINK_XTEINK_DISPLAY_SPI_HZ` restores the 20 MHz that 1.8.0 shipped with.
- **X4 Pro sleep drain**: deep sleep now unmounts the SD card and floats its bus pads (the SDMMC pull-ups back-fed the card's VDD), and latches the frontlight PWM pads off (they floated while the held master rail kept the LED driver powered — measured 10% battery overnight). The wake path releases the frontlight pad hold, or the light would stay dark until a power cycle.

### BookFusion

- **Regenerate Cover** re-downloads one book's API cover and rebuilds every thumbnail height and the sleep-screen covers from it, since BookFusion EPUBs carry unreliable embedded covers.

## 1.8.0 — September 2026

*(1.7.7 and 1.7.8 were pre-release betas; 1.7.9 was withdrawn and re-cut as this release. Everything logged below shipped in 1.8.0.)*

### Hand a position to the reader next to you

Two people reading the same book on two readers, or one person with two devices, had no way to move a position between them that did not involve an account and a server. Both open the book, both open **Nearby Position Sync** from the reader menu, one presses Share — the other is shown the incoming position beside its own and confirms before anything is applied.

It runs on ESP-NOW, so there is no network to join and no credentials to hold: the two radios talk directly. The wire format is CrossInk's (`CIBP`, protocol 1), so a CrossPoint reader and a CrossInk X3/X4/X4 Pro will exchange positions with each other. Books are matched by document hash, and a mismatch is named rather than silently ignored — "Different book" and "Version mismatch" are distinct outcomes on screen.

The accepted position is written to `progress.bin` by the sync screen itself and the device then silent-reboots back into the book. That is deliberate: bringing the radio up fragments the heap far past what resuming a laid-out chapter in place can survive on the C3. Writing the file first is what makes the reboot safe, and it is why the screen does not hand a result back to the reader the way every other popped activity does — the activity manager runs `onExit()`, and therefore the reboot, before a result handler would see it. A paired Bluetooth remote is dropped for the duration; ESP-NOW needs both the radio and the ~56KB the NimBLE stack was holding.

**Files changed**: `src/activities/reader/{NearbyBookPositionSyncActivity.*,EpubReaderUtils.*}`, `src/activities/reader/EpubReaderActivity.cpp`.

### Every reader-menu row, hidden or shown, one at a time

Four coarse toggles — Clippings, Bookmarks, Sync, Bluetooth — covered eight of the menu's rows and left the other eighteen unmanageable. **Settings → Reader → Customise Reader Menu** now lists every row the menu can build and switches each one independently.

The choices live in a single persisted `uint32` bitmask rather than twenty-six settings fields. Bit numbers are owned by `ReaderMenuVisibility::kRows` and are **persisted**: append with the next free bit, never renumber. Every bit defaults on, including ones no row has claimed yet, so a row added in a later firmware appears without needing a settings migration.

Visibility is only ever a **veto**. A row switched on here still has to clear the menu's own conditions — a dictionary configured, a bonded remote, a sync backend linked to this book — before it shows. Rows the hardware cannot offer at all (frontlight brightness, warmth) are left out of the customise list too, because there is nothing to decide about a light the board does not have. Sync is now two rows, Push Progress and Pull Progress, which is what the menu was already doing under one label.

**Files changed**: `src/activities/reader/ReaderMenuVisibility.*`, `src/activities/settings/ReaderMenuSettingsActivity.*`, `src/activities/reader/EpubReaderMenuActivity.*`, `src/{CrossPointSettings.h,JsonSettingsIO.cpp,SettingsList.h}`.

### Search a BookFusion library instead of paging it

Browsing was list-and-sort only, so finding one known book in a large library meant walking pages of covers. The browser takes a free-text query and sends it as `query` — server-side matching, the same parameter the KOReader plugin uses — with the header showing what was searched and an explicit "No books match that search" rather than an empty grid.

**Files changed**: `lib/BookFusionSync/BookFusionSyncClient.*`, `src/activities/settings/BookFusionBrowserActivity.*`, `src/activities/util/KeyboardEntryActivity.h`, `src/components/icons/search24.h`.

### X4 Pro: tap zones along whichever axis suits your grip

The reader's three tap zones were always columns — left, middle, right. **Tap zones** in Reader Controls now also cuts them as bands: top, middle, bottom, for hands that rest at the bottom of the panel.

The three action slots are the same slots in either layout, so switching the axis rebinds nothing: the top band takes what the left column had and the bottom band what the right column had, which keeps the defaults reading "back before, forward after". Tap and hold share one `classifyZone()`, so the two can never disagree about which zone was touched, and the point is classified in the active orientation's frame — "top" is the top of the page as drawn, in every rotation.

**Files changed**: `src/MappedInputManager.*`, `src/CrossPointSettings.h`, `src/activities/settings/ReaderControlsActivity.*`.

### Holding power in a book sleeps it instead of crashing

Holding the power button while reading crashed with a stack protection fault. The decoded dump showed roughly twenty-two nested copies of one frame, each carrying `HalPowerManager::Lock`'s "already held" log call, with the twenty-third `vfprintf` running past the canary.

`goToSleep()` queued the sleep-screen swap and then called `loop()`, whose first statement runs the *current* activity. The swap is deferred — a manager cannot delete the activity that is calling it — so that ran the **outgoing** activity again. The reader saw the power button still held, re-fired its sleep action, and recursed about eight times a second until the 8KB loop task stack was gone. Auto-sleep never tripped it, because nothing is held when an inactivity timeout fires.

The pending-action drain is now split out of `loop()`, so a caller that has just queued an activity change never re-runs the outgoing activity. A re-entrancy guard sits behind it: both sleep entry points are triggered by a held button, so a sleep request raised from inside the first one's teardown is dropped rather than nested.

### A short press wakes the X4

Waking wanted the power button held for a second or two, or pressed several times.

`verifyPowerButtonWakeup()` puts the device straight back to sleep unless the button still reads as pressed when it runs, and the call sat at the *end* of `setup()`'s hardware bring-up — after serial's CDC settle, the input fingerprint probe, the SD mount and two JSON loads. "Still held" therefore meant held for as long as bring-up happened to take. A normal press was long released by then and the device slept again, which reads as nothing having happened; pressing again worked only because the second press landed inside the one-second poll window. As a *duration* gate it was already dead — the threshold had been cut to 10ms for this same complaint — so what remained was an accidental hold gate measured in boot time that no setting describes.

A power-button wake is now taken at face value on every board, as the X4 Pro branch already did. This gives up the anti-pocket-wake guard; reinstating one needs the press latched in `HalGPIO` at boot rather than the pin re-read after bring-up has already spent the hold.

### Sleep entry stops stalling, and the panel powers down properly

"The X4 will not turn on" turned out to be sleep *entry*, not wake. A power command issued to an already-powered-down controller never produces a BUSY edge, so the wait ran to its ceiling: 30 seconds on every X4 sleep, spent with the sleep image already on the glass and the loop task still inside `enterDeepSleep()` polling no input — indistinguishable, from the outside, from a device ignoring its power button. The X3 hit the same bug as a 1000ms stall on a redundant `POWER_ON`. X4 sleep entry drops from 39.4s to 10.6s.

The booster park before deep sleep was restored alongside it, after an X4 Pro lost 3% of its battery in an hour asleep: clearing the screen-on flag on an activation that had *not* powered the panel down made the power-off path skip the park, leaving the charge pump biased behind the Pro's held-up master rail.

### The home pad counts as touching the screen

`wasTouchActivity()` is the coarse "the user touched the panel" signal that resets the idle timer and restores CPU frequency, and it only reported screen contacts. A home-pad contact never becomes one — both the GT911 and GSLX680 paths route a bar touch to the home-key events and clear the press — so a session driven only by the home pad, on a reader with a home-key action bound, reset nothing and slept under the user's finger.

### Clip selection keeps its Back label in landscape

The side-button hint boxes use portrait-fixed coordinates but, unlike the front hints, do not force the frame themselves. Left in the reader's landscape frame they landed on the physical bottom edge on top of the front hint bar, hiding its Back label, with the lower box running past the 480px landscape height and clipping. They are now drawn in portrait explicitly, like the reader does it.

### Paragraph gaps that survive a rotation

Two layout faults, compounding, worst in landscape.

CSS **collapses** the margins of adjacent siblings: the gap between two blocks is `max(previous margin-bottom, this margin-top)`, never their sum. The parser added both, so the near-universal `p { margin: 1em 0 }` paid twice — and with the Paragraph Spacing setting on top, that put roughly two and a half line heights between every paragraph. On a ~27-line portrait page that reads as merely loose; on a ~15-line landscape page the gaps dominate the screen, which is where it was noticed. The previous block's bottom margin is already in the page's running Y, so only the *excess* the next block's top margin asks for is added now. Anything that is not a text block — an image, a rule, a page break — resets the carry, so nothing collapses across it, and padding (which never collapses in CSS) stays a plain addition.

Percentage **vertical** margins resolved against the viewport width. That is the CSS rule, and it is the wrong one here: the same book reflows into a column roughly 440px wide in portrait and 760px in landscape, so a `margin-bottom: 2%` paragraph gap grew by ~70% in the orientation with the least vertical room to spare. They now resolve against the column's **short axis** — the width in portrait, so portrait renders exactly as before, and the height in landscape. On a rotated panel those are the same number, which is what makes the spacing survive the rotation. Horizontal percentages still resolve against the real column width, where the CSS rule is what the author meant.

Section cache format **v42** and **v43**.

**Files changed**: `lib/Epub/Epub/blocks/BlockStyle.h`, `lib/Epub/Epub/parsers/ChapterHtmlSlimParser.*`, `lib/Epub/Epub/Section.cpp`, `docs/file-formats.md`.

### One page counter, in one place, on every screen that pages

A scroll bar is easy to miss. Two screens already said "3 / 7" in words, each with its own hard-coded 30px strip and its own idea of where it went. Every scrollable surface now gives up the **same** bottom strip of its content rect for a centred `n / m`: reserved unconditionally, so a list that grows past one page never shoves its own rows up, and painted only when there is more than one page.

The mechanism sits in `BaseTheme`, so `drawList` carries it for free in both themes and windows its rows above the strip. The screens that page their own content — the cover grid, the TOC, the clipping list, the reader menu, the stats tabs — draw it into the same rect they laid that content out in. BookFusion keeps its own wording, because a server that did not say how many pages there are needs to render "7+".

Two things had to move with it, or a screen would page by one count and draw by another. Every hand-rolled `rect.height / rowHeight` now goes through the theme's `listGeometry()` — which is also what the Full Touch tap hit-test uses, so a swipe moves by exactly the rows that were drawn. And the fixed forms (manual date, session date edit, reading date selection, book reading adjustment) size their rect with `listRectHeightForRows()`, because they have exactly as many rows as fields and an unaccounted-for strip would have cost them a field rather than a page.

`UITheme::getHintReserve()` replaces the reader menu's open-coded orientation switch with one answer to "which edges do the button hints occupy": portrait bottom, inverted top, a side band in landscape — and on the X4 Pro just the action bar's height, in every orientation, because that bar is drawn in the logical frame.

**Files changed**: `src/components/{UITheme,ActionBar}.*`, `src/components/themes/BaseTheme.*`, `src/components/themes/lyra/LyraTheme.*`, and the list, grid and form screens.

### X4 Pro: one click, one action

Logical Left/Right on this board are the action bar's **outer slots** — what the mapping table and Reader Controls' own "Left"/"Right" rows both say they are. The reader bound them to Up/Down instead, on the theory that those slots stood for the vertical swipes. They cannot: a vertical swipe injects the **side key's** own index here, so one press ran the Left/Right binding *and* the side binding. Nothing short-circuited it, because most reader actions — Sync, Open Menu, Bookmark, Refresh, Skip Chapter Back — report "not handled". A single remote click could turn the page twice, or turn the page and start a WiFi sync.

Two label fixes ride along, both from the same root: a slot on this board is a **tap target**, not a caption under a physical button. The action bar now drops a slot whose label is a bare direction ("Left"/"Right" name a button that does not exist here, and the pair only duplicated the side keys' scrolling), while a slot carrying a real action — Disconnect, Retry — is untouched. The date and number spinners label their pair **"-"** and **"+"**, which is what the tap does, and skip the orientation swap that would otherwise print the signs backwards.

**Files changed**: `src/activities/reader/EpubReaderActivity.cpp`, `src/MappedInputManager.cpp`, `src/components/ActionBar.cpp`, the four spinner screens.

### A paired remote survives sleep

The standing "I am using a remote" intent is what brings the BLE stack back after every system-driven teardown, and it lived only in RAM. Deep sleep is a cold boot on this chip, so a paired remote was dead in the book after every sleep until the user re-toggled Bluetooth by hand.

It now rides in **RTC memory**, written through a change callback on the manager and re-armed at boot when a bonded remote exists. Deliberately not a setting: RTC data is re-initialised from flash on every reset *except* a deep-sleep wake, so a power-on, a reflash, a panic reboot and a silent restart all start with Bluetooth off — which is what a device with no remote should get — and it costs no SPIFFS write. Nothing is enabled at boot either; the flag only tells the reader's auto-restore that it *may* bring the stack up once a chapter is resident. (On X3/X4 running on battery there is nothing to preserve: deep sleep disconnects the battery, so RTC memory dies with the rail and every wake is a fresh boot by definition.)

Auto-restore also stops retrying a **memory** refusal on the five-second clock. That path has already freed everything it owns, so the retry only freed the chapter and reloaded the book once per cycle for nothing; it now holds off for the same long interval the degraded-heap render guard uses.

**Files changed**: `src/main.cpp`, `lib/hal/BluetoothHIDManager.*`, `src/{CrossPointSettings.h,JsonSettingsIO.cpp}`, `src/activities/reader/EpubReaderActivity.cpp`.

### Cover artwork from a file beside the book

Plenty of sideloaded EPUBs carry no artwork at all, or name a cover that does not decode, and sat in the library as blank tiles. Whoever put the book on the card can now fetch the cover from the catalogue that has it and drop it next to the book — `/Books/Title.epub` → `/Books/Title.jpg` — and the thumbnail builder falls back to that file (`.jpg`, `.jpeg`, `.png`) once the embedded cover has failed. A book that does carry usable artwork keeps using its own.

The zero-byte "no cover here" sentinel needed a way out for this to work. It exists so a book with no artwork is not re-examined on every paint, but a sidecar can arrive long after the book was first listed, and the sentinel would have hidden it forever. An empty thumb now costs one stat and a sidecar re-check rather than being final.

**Files changed**: `lib/Epub/Epub.*`.

### The X4 Pro action bar stops offering "Select"

Full Touch turned the bottom hint strip into real tap targets, and every menu
inherited the button boards' pair: **Back | Select**. On a screen where the rows
themselves are tappable, that second slot ran exactly the handler a tap on the
highlighted row already runs — a button whose only job was to duplicate the list
it sat under.

The bar now leaves it out. `Activity::tapActivatesConfirm()` defaults to
`handlesDirectTouch()`, which is precisely the set of screens that hit-test taps
against their own drawn UI (first tap moves the cursor, second tap activates),
and `ActivityManager` publishes it to `ActionBar` before each render, so no
screen threads a flag through its render path. A plain menu is left with one
full-width **Back**; Home, which has no Back, shows no bar at all. Screens that
opted into all four slots keep their Left/Right actions and just lose the middle
one — the Bluetooth device list still offers Disconnect and Retry.

The exception is the screens where Confirm has no on-screen equivalent: the date
and number spinners (manual date, session date edit, reading date selection,
book reading adjustment) step the highlighted field on a second tap and commit
only from the bar, and clip selection uses taps to move the word range. Those
five override the virtual back to false. Getting that wrong strands the user —
this board has no front buttons, and `handlesDirectTouch()` has already switched
off the tap-anywhere-is-Confirm injection — so the rule is documented at the
virtual itself.

X4 Pro Full Touch only; the button boards still label all four front buttons.

**Files changed**: `src/activities/Activity.h`, `src/activities/ActivityManager.cpp`,
`src/components/ActionBar.{h,cpp}`, the five opt-out activity headers.

### A line of text is one heap allocation, not five vectors

A resident page holds roughly 25-30 laid-out lines, and each one used to carry five parallel containers — `std::vector<std::string>` words plus per-word x-positions, styles and the two bionic arrays. That is on the order of **250 small heap blocks per page load**, and it was the single largest driver of fragmentation on the C3. Fragmentation is the failure that matters here: free bytes can look healthy while the section builder still cannot find the 32KB contiguous window miniz needs, which is exactly the state a resident BLE stack puts the heap in.

`TextBlock` now takes **one** allocation — an offset table plus a NUL-terminated text blob, with typed views bound over it. Words come back as `const char*` and go straight to `drawText` with no `std::string` materialised on the way. The two bionic arrays are omitted from the arena entirely when no word on the line has a split, so bionic reading costs zero per-word RAM when it is off. The arena is taken with `makeUniqueNoThrow`, so an OOM produces an invalid block the caller drops rather than an `abort()` under `-fno-exceptions`.

Two smaller changes ride along on the same path:

- **Page elements move from `shared_ptr` to `unique_ptr`.** A block is produced by the layout and handed to exactly one `PageLine`; the atomic refcount and per-object control block bought nothing on a single-core RISC-V part.
- **`ParsedText`'s word list becomes a `std::deque`.** A CJK paragraph splits every character, and a vector of a few thousand `std::string`s reallocates its whole element array into one 64-128KB contiguous block — precisely the request that fails on a fragmented heap. A deque grows in ~512B nodes, so the largest request stays ~2KB regardless of token count.

Separately, `Epub::load()` now **releases the resolved CSS rule map** once loading finishes. It is only needed while section caches are being built, and `Section::createSectionFile()` reloads it on demand; holding it pinned tens of KB for a whole reading session, worst on a warm resume into an already-cached chapter where the builder never runs and so never cleared it.

Section cache format **v41**. Ported from upstream crosspoint #2547 and #2814.

**Files changed**: `lib/Epub/Epub/blocks/TextBlock.*`, `lib/Epub/Epub/{Page,ParsedText,Section}.*`, `lib/Epub/Epub/parsers/ChapterHtmlSlimParser.*`, `lib/Epub/Epub.cpp`, `src/activities/reader/EpubReaderActivity.cpp`.

### Bluetooth asks for a restart instead of taking one

The BLE controller wants one contiguous block of at least 30KB. Once a session has been torn down, small allocations left scattered through the working region cap the largest block far below that — measured on-device at ~17KB largest with ~82KB *free*. Nothing the firmware can free fixes that; only a fresh heap does. By the time `enable()` is called from the reader the chapter layout, the `Epub` and the glyph cache have already been handed back, so there is genuinely nothing left to give up.

The reader briefly answered that by saving progress and rebooting itself, once per boot. That is now gone: a memory refusal puts up **"Restart the device to free memory"** and leaves the decision with the reader. Restarting a device out from under someone mid-page costs them the thing they were doing for a mechanism they never asked for, and it does it blind — a fresh heap is not guaranteed to be enough either, so the reboot can spend the interruption and still land on the same refusal.

`RTC_NOINIT` flag, the once-per-boot guard and the boot-time re-arm are removed with it. The standing "Bluetooth wanted" flag is unaffected: it is persisted in settings, so a paired remote still comes back by itself once a chapter is resident.

**Files changed**: `src/SilentRestart.h`, `src/main.cpp`, `src/activities/reader/EpubReaderActivity.cpp`, `lib/I18n/translations/english.yaml`.

### A heap attribution ladder

`HeapReport::logBrief()` is a one-line probe — free, largest block, live block count — cheap enough to sit at lifecycle transitions rather than only behind the POWER chord's full region map. Tagged readings at `boot.done`, `reader.enter`, `reader.entered` and `reader.section` turn a single serial capture into a delta per subsystem.

`capture()` also reports **allocated and free block counts** now. That is the number that moves when an allocation's *shape* changes: collapsing several per-object vectors into one arena can leave free bytes identical while halving the live block count, and so the fragmentation pressure. Reading it on the same page of the same book before and after a change is the most direct evidence available on-device.

**Files changed**: `src/util/HeapReport.*`, `src/main.cpp`, `src/activities/reader/EpubReaderActivity.cpp`.

### Pre-release firmware channel (Dev tab)

*Settings -> Check for updates* reads GitHub's `/releases/latest`, which is defined to skip prereleases — that is how stable devices are kept off beta and X4 Pro builds, and it stays the default. The new **Enable Pre-Releases** toggle switches the check to the release **list** and offers the newest entry carrying this build's asset, so a C3 falls through an x4pro-only beta rather than being handed an image it cannot boot.

The toggle sits on the **Dev** tab and is read gated on `devMode` as well as its own value, so leaving Dev Mode cannot strand a device on the beta channel with no visible switch. (Value settings tagged Dev now render on that tab at all, which they previously did not.)

`ReleaseJsonParser` gained a `releaseList` mode for the array shape: it walks the array in GitHub's order (newest `created_at` first), discards the partial state of any release without a matching asset, and locks in the first that has one. An empty or asset-less list reports `NO_UPDATE` rather than a parse error, because that is a normal outcome for this channel and not a malformed payload. Note `isUpdateNewer()` is unchanged and still correct semver, so `1.7.9-rc1` is **not** newer than `v1.7.9`.

**Files changed**: `lib/JsonParser/ReleaseJsonParser.*`, `src/network/OtaUpdater.cpp`, `src/{CrossPointSettings,SettingsList}.h`, `src/activities/settings/SettingsActivity.cpp`, `test/release_json_parser/ReleaseJsonParserTest.cpp`, `lib/I18n/translations/english.yaml`.

### A session can hand the 48KB framebuffer back to the heap

E-ink is bistable: once a screen has been refreshed the panel holds that image with no buffer behind it. For a session that paints its final screen and then stops drawing, the framebuffer is 48KB of pure dead weight — on this board the difference between roughly 20KB and 68KB free.

`GfxRenderer::releaseFrameBuffer()` gives it back and `isRenderable()` says whether drawing is still legal. The release is deliberately **one-way**: there is no realloc wrapper, because reallocating relocates the 48KB and progressively fragments a heap with no PSRAM behind it. Callers must therefore be sessions that restart on exit.

The web server is the first (and so far only) caller. Without those 48KB it starts near 20KB free, and a few page-load fetches take it low enough that lwIP cannot get pbufs and a single TCP write inside a response stalls for tens of seconds — long enough to trip the loop watchdog mid-response. `CrossPointWebServerActivity` already reboots on the way out, which is what makes a one-way release acceptable.

Everything that can draw from the main loop is gated: the render task drops requests centrally in `ActivityManager` (so the waiter notification still fires and `requestUpdateAndWait()` cannot deadlock), and the two POWER chords plus the serial `SCREENSHOT` command carry their own checks because they write straight to the buffer.

**Files changed**: `lib/GfxRenderer/GfxRenderer.*`, `lib/hal/HalDisplay.*`, `src/activities/ActivityManager.cpp`, `src/main.cpp`, `src/activities/network/CrossPointWebServerActivity.cpp`.

### Pages no longer lose words with a Bluetooth remote connected

With the BLE stack resident, free heap sits near 10KB and the font cache's per-page ~3KB group-decompression buffer stops fitting. The glyphs in the group that missed then paint as blanks — whole words vanishing from an otherwise normal page, only with a page-turner connected.

Two changes, both aimed at that one allocation:

- **The group scratch is now persistent and shared.** `prewarmCache()` used to `malloc`/`free` a temp buffer per group; it now takes the largest group's worth once, up front — largest block first, before the page buffers carve up the heap — and reuses the same grow-only block `getBitmap()`'s fallback path already keeps. `clearPageCache()` releases the per-page glyph buffers between pages but deliberately holds the scratch, because handing back the biggest contiguous block only to ask for it again is exactly what fails here. `clearCache()` still frees everything for the heap-critical paths (section builds, TLS).
- **The page retries once when it still doesn't fit.** `allocFailures` in the cache stats is ground truth — the prewarm has just reported that this page *will* paint incomplete — so the reader pauses the BLE stack (~50KB), defers its auto-restore so the ~5s retry can't re-enter the same tight heap, and lays the page out again. One retry only; a second failure means the heap is short for another reason and looping would just stall the page turn.

Also fixes a latent out-of-bounds read: `getGroupIndex()` returns a sentinel for glyphs no group owns, which the prewarm then used to index `fontData->groups`.

**Files changed**: `lib/EpdFont/FontDecompressor.*`, `lib/GfxRenderer/FontCacheManager.*`, `lib/hal/BluetoothHIDManager.h`, `src/activities/reader/EpubReaderActivity.cpp`.

### Reader Controls: Sleep and Mark Finished retired

Two bindable reader actions are gone from **Settings → Reader Controls**. **Sleep** (8) was redundant — a long press of **Power** is hard-wired to sleep on every board, so binding a second control to it only cost a slot. **Mark Finished** (14) survives as **Mark as Read** in the Book Options popup, which is where the rest of the per-book actions already live.

Enum values 8 and 14 stay **reserved** rather than being renumbered: `settings.json` stores the raw number, so reusing them would silently repoint every existing binding above the gap. `CrossPointSettings::isRetiredReaderAction()` keeps the picker from offering them, and `sanitizeReaderActions()` (run from `JsonSettingsIO::loadSettings`) rewrites any slot still holding one — or any out-of-range value — to `READER_ACTION_NONE`, so a settings file from an older firmware can't leave a button bound to an action that no longer dispatches. The legacy `longPressAction` / `shortPwrBtn` migration now maps its Sleep cases to None for the same reason.

**Files changed**: `src/CrossPointSettings.{h,cpp}`, `src/JsonSettingsIO.cpp`, `src/activities/settings/ReaderControlsActivity.cpp`, `src/activities/reader/{EpubReaderActivity,XtcReaderActivity}.cpp`, `lib/I18n/translations/english.yaml`, `README.md`, `USER_GUIDE.md`.

### Dictionary lookup

Offline **StarDict** word lookup while reading, backported from upstream CrossPoint. Dictionaries live in `/dictionaries/<folder>/` (or the hidden `/.dictionaries/`) on the SD card and are selected in **Settings → Reader → Dictionary**; the row and the reader-menu **Look Up** row both hide themselves when nothing usable is installed. `READER_ACTION_DICTIONARY` (24) makes Look Up bindable to any button, tap zone or hold.

Reads `.idx` + `.dict`/`.dict.dz` with optional `.syn` synonyms, binary-searching lazily built `.qidx`/`.sidx` sampled-offset sidecars so no index is held in RAM. A miss retries dictionary synonyms then mini stemming. `sametypesequence=h` dictionaries lay out through `ChapterHtmlSlimParser` for real headings/bold/italics/lists, falling back to `htmlToPlainText` whenever the heap gate declines.

Three fork-specific decisions:

- **No second word selector.** Upstream ships `DictionaryWordSelectActivity`; we already had a better one in `ClipSelectionActivity` (pooled 14-byte `WordRef`s, cross-page cursor, tap hit-testing). It gained a `singleWordMode` flag that returns a `WordPickResult` instead of running `ClipTextBuilder`, so there is still exactly one word selector to keep working.
- **No `initWithRing()` backport.** Upstream hands the inflate reader a caller-owned 32KB window. Our `InflateReader::init(true)` already prefers an outstanding `InflateScratchLease` before it mallocs, so `DictionaryLookup::run()` just holds the framebuffer lease across the index build and the lookup — the contiguous window comes from the framebuffer, which fragmentation cannot reach.
- **Bluetooth and lookups are mutually exclusive on the C3.** The lease covers the inflate window only; the `.dz` chunk table, the definition buffer and the styled page set still compete with the ~50KB the BLE stack holds. `openDictionaryLookup()` refuses up front with "Turn off Bluetooth to look up words" rather than failing after the user has picked a word. Deliberately *not* a `BleMemoryPause` — that would drop a paired page-turner mid-sentence. Fenced by `CROSSPOINT_BLE_EXCLUSIVE`, so the X4 Pro is unaffected.

No cache-format change: nothing here touches `book.bin` or `section.bin`, so existing `.crosspoint` caches survive the update.

**Files added**: `src/util/{DictZip,Dictionary,DictionaryRegistry,DictHtmlPages,DictionaryLookup,HtmlToPlainText}.*`, `src/activities/reader/DictionaryDefinitionActivity.*`, `src/activities/settings/DictionarySelectActivity.*`, `docs/dictionary.md`, `test/html_to_plain_text/` + `test/run_html_to_plain_text_test.sh`.
**Files changed**: `src/CrossPointSettings.h`, `src/SettingsList.h`, `src/activities/ActivityResult.h`, `src/activities/reader/{ClipSelectionActivity,EpubReaderActivity,EpubReaderMenuActivity}.*`, `src/activities/settings/{SettingsActivity,ReaderControlsActivity}.*`, `src/util/StringUtils.h`, `lib/I18n/translations/english.yaml`.

### X4 Pro support (experimental)

Initial port to the **Xteink X4 Pro** — an ESP32-S3 board, so it ships as a **separate binary** (`pio run -e x4pro`) rather than as an addition to the C3 image. `freeink-sdk`'s `BoardConfig.h` refuses to link devices from two MCU families, so `[env:x4pro]` unsets `FREEINK_DEVICE_X3`/`FREEINK_DEVICE_X4` and the RISC-V-only `WOLFSSL_SP_RISCV32`, and switches SD to the native SDMMC block-device interface.

The board has no front buttons, so `MappedInputManager` synthesizes the four front roles from screen swipes (left = Back, right = Confirm, up/down = Up/Down) and deliberately bypasses `SETTINGS.frontButton*` — a stale or imported remap can never make Back or Confirm unreachable. The two side keys are Left/Right in menus and PageBack/PageForward in the readers. The home-pad hold is hard-wired to the reader menu so the menu (and its Go Home row) always stays reachable.

Also: deep-sleep rail shutdown (`powerDownRailsForSleep`) for the gated GT911/SD rails, and PWM frontlight support.

**Files changed**: `platformio.ini`, `src/MappedInputManager.*`, `lib/hal/HalPowerManager.*`, `lib/hal/HalGPIO.*`, `lib/hal/HalDisplay.*`, plus device fences across the activity layer.

### Full Touch mode

Opt-in tap hit-testing for the X4 Pro (**Settings → System → Full Touch Mode**, off by default). With it off, a tap is a Confirm on the current selection. With it on, `TouchListNav` dispatches taps against the real drawn geometry: tap an unselected row to move the cursor, tap the selected row to activate. Vertical swipes page whole lists, a right swipe steps tabs, a left swipe is Back — and on tabbed screens Back steps back through the tabs before closing.

The list rect, item count and subtitle flag passed to `TouchListNav::tapRow()` must match the activity's `drawList()` call, or hit-testing and rendering disagree. Activities that consume touch themselves override `handlesDirectTouch()`.

Readers are unaffected: tap zones (left/middle/right thirds), hold zones and the home pad keep their own configurable actions, all bindable from Reader Controls.

**Files changed**: `src/util/TouchListNav.h`, `src/components/UITheme.*`, `src/components/themes/*`, most of `src/activities/settings/`, `src/activities/home/`, `src/activities/reader/`.

### Frontlight

Brightness (0–100%, 10% steps) and, on warm/cool boards, a warmth mix that splits the total between the two LED strings at constant brightness. Exposed in **Settings → Display** and as in-place cycling rows in the reader menu, so the light can be changed without leaving the page. Fenced behind `FREEINK_CAP_FRONTLIGHT` / `FREEINK_CAP_WARMLIGHT`, so the JSON keys don't round-trip on hardware that can never drive them.

**Files changed**: `lib/hal/HalFrontlight.*`, `src/SettingsList.h`, `src/activities/reader/EpubReaderMenuActivity.*`, `platformio.ini` (FrontlightManager dep).

### Per-element status bar

The status bar's show/hide toggles and Book/Chapter enums are replaced by one position picker per element: **Hide → Left → Center → Right**. Battery, book title, chapter title, book %, chapter page count, book/chapter time-left, clock, a new **bookmark indicator** (drawn only on bookmarked pages) and a new **Bluetooth indicator** (Down / Up / Connected) can each sit in any cluster.

Added alongside: a **Top Margin** setting (0–20 px, 4 px steps) between body text and the bar, and a **Hide Status Bar** reader action. Hiding keeps the bar's strip reserved during layout so the section cache stays valid — the reader skips drawing it and re-centres the page by redistributing the margin at draw time.

`migrateStatusBarPositions()` derives the new fields from the legacy toggles the first time a settings file without them is loaded.

**Files changed**: `src/CrossPointSettings.*`, `src/SettingsList.h`, `src/JsonSettingsIO.cpp`, `src/activities/settings/StatusBarSettingsActivity.cpp`, `src/components/themes/BaseTheme.*`, `src/components/icons/bookmark.h`, `src/components/icons/bluetooth*.h`.

### Reader menu revamp

Two-line summary at the top: reading speed, chapter position + time left, book % + time left on line one; clock, date, an "autosync off" notice when the boot NTP check failed, and today's reading against the daily goal on line two.

**Reading Speed** and **Mark as Read** rows are gone (speed now lives in the summary; Mark Finished is a bindable reader action and a Book Options entry). Dark Mode, Button Hints, Orientation and Frontlight cycle **in place** without closing the menu. Sync rows are resolved per book via `ProgressAutoSync::providerFor()` and labelled for the backend that will actually handle them (*Sync: Push to BookFusion*, *Pull from KOReader*, …), appearing only when a provider exists. Clippings / Bookmarks / Bluetooth / Sync groups can each be hidden from **Settings → Reader**.

**Files changed**: `src/activities/reader/EpubReaderMenuActivity.*`, `src/activities/reader/EpubReaderActivity.*`, `lib/I18n/translations/english.yaml`.

### BLE page turner: two-button mapping and auto-restore

The press detector learns each remote's report *shape* rather than decoding HID keycodes, and now tracks up to three shapes per device (multi-function remotes send more than one; sharing one idle mask between them made the detector go blind). Idle is anchored on quiescence — the frame before a gap in the traffic is the one the report came to rest on — which stops a learning window that closes mid-hold from learning a *pressed* frame as idle and inverting every signature for the session.

On top of that: a **mapping wizard** (each step captures the same button twice, which is what exposes a one-button toggle remote that alternates codes), so a mapped remote gets **page back** as well as forward, while unmapped remotes keep the any-button-pages-forward behaviour. Stale mappings are detected against the learned idle frame and surfaced as a **Re-map** prompt. First-time setup is guided end to end: enable → scan → pair → map → live press test.

**Bluetooth now restores itself.** `maybeAutoRestoreBluetooth()` brings the stack back once the reader is idle with a chapter resident, a few seconds past the last page turn, and past a WiFi settle gate — the same heap the manual toggle frees, freed the same way. Progress Autosync therefore no longer costs the remote for the rest of the session.

**Files changed**: `lib/hal/BluetoothHIDManager.*`, `src/activities/settings/BluetoothSettingsActivity.*`, `src/activities/reader/EpubReaderActivity.cpp`, `src/CrossPointSettings.h`.

---

## 1.7.6 — July 2026

### Section builds no longer fail on a fragmented heap

Metadata rebuilds and `loadEpub()` now lend the display framebuffer to inflate as its dictionary window, so a chapter build that needs a ~32KB contiguous block can find one even when free heap is plentiful but fragmented.

### Wake from deep sleep on a short power press

The 400ms hold gate (an anti-pocket-wake measure tied to the legacy `shortPwrBtn` field) made waking feel unresponsive, and the field it keyed on is no longer what the Reader Controls UI writes. A short press now always wakes.

**Files changed**: `src/activities/reader/EpubReaderActivity.cpp`, `lib/Epub/`, `src/CrossPointSettings.h`

---

## 1.7.3 – 1.7.5 — June–July 2026

*(1.7.3 and 1.7.4 were mid-stream version bumps, not separate releases; everything below shipped in 1.7.5.)*

### Bluetooth page-turner remotes

NimBLE-Arduino is **vendored** in `lib/NimBLE-Arduino` with RAM patches (halved mbuf pools, 4KB host stack, trimmed controller config) — the framework's `sdkconfig.h` hard-defines `CONFIG_BT_NIMBLE_*`, so command-line flags alone don't work. Pair a cheap BLE HID clicker and any button turns the page forward; the press detector learns what "idle" looks like for that model instead of decoding keycodes. Bluetooth settings gained a live press test and a reworked UI, and all of its text is translated.

Heap is the binding constraint: image decoding is skipped while the BLE stack is up, and the stack is torn down whenever the RAM is needed elsewhere.

### TLS migrated from mbedTLS to wolfSSL

Outbound HTTPS (BookFusion, KOReader, OPDS, OTA, fonts) now runs through `SecureNet`/wolfSSL. The precompiled mbedTLS transport needed two ~16.7KB **contiguous** record buffers plus a P-256 bignum spike — the X3 sync OOM. wolfSSL pins the TLS 1.3 key_share to X25519 (fixed 32-byte field math, no bignum temporaries) and uses the RISC-V single-precision backend.

### Framebuffer leases

TLS sessions, JPEG decode, OPDS/URL transfers and OTA downloads borrow the display framebuffer as scratch instead of allocating. Downloads are "quiet": a frozen info card stays on screen rather than repainting mid-transfer, which also removes a class of ghosting.

### Library, sorting, clippings and stats

Library browsing and sorting improvements; clippings (highlights) ported from the CrossInk fork; reading-stats fixes plus sleep-screen stats; the recent-books activity removed in favour of the new browse/library flows; sleep screens full-refresh so they don't ghost on battery.

### SDK migrated to freeink-sdk

`open-x4-epaper/community-sdk` → `Free-Ink/freeink-sdk`, an MIT re-architecture. Include paths and class names are preserved by a compat shim, so firmware source was unchanged; the new required dependency is `BoardConfig` (device profiles carrying geometry, pins and waveforms).

**Files changed**: `platformio.ini`, `lib/NimBLE-Arduino/`, `lib/hal/BluetoothHIDManager.*`, `src/network/`, `freeink-sdk/`

---

## 1.7.2 — June 2026

Maintenance re-release of 1.7.1 to ensure the OTA update is delivered reliably (version bumped so devices reliably detect it as newer). No functional or code changes from 1.7.1.

**Files changed**: `platformio.ini` (version bump)

---

## 1.7.1 — June 2026

### Reliable BookFusion / OPDS downloads on low heap
Large downloads (notably image-heavy BookFusion EPUBs) were failing with `writeToStream error: -8` (`HTTPC_ERROR_TOO_LESS_RAM`). `HTTPClient::writeToStream` mallocs a contiguous 4 KB read buffer internally, which can't be satisfied when this activity runs at ~16 KB free with a fragmented heap. `HttpDownloader::downloadToFile` now streams the body itself through a single reused 1 KB buffer, decoding identity, chunked, and connection-close framings. A chunked transfer that ends without its terminating zero-length chunk is now rejected as truncated rather than written as a corrupt (partial-JPEG) file. Covers all callers: BookFusion, OPDS/Calibre, OTA, fonts.

**Files changed**: `HttpDownloader.cpp`

### Large-book download warning
Pressing download on a BookFusion EPUB of 10 MB or more now shows a confirm screen with the title, size, and a warning that image-heavy books may be slow or unstable — Confirm downloads, Back cancels. The size comes from the search API's `download_size`, so the prompt appears before any bandwidth is spent.

**Files changed**: `BookFusionSyncClient.{cpp,h}`, `BookFusionBrowserActivity.{cpp,h}`, `english.yaml` (`STR_BF_LARGE_BOOK_WARNING`)

### BookFusion reading position carries into the library on download
On download, the synced BookFusion position now stores the book-level percentage straight from the API (`remotePos.percentage`, the authoritative value) into `RecentBooksStore`, instead of recomputing from `chapterIndex` — which defaults to 0 when the API omits `chapter_index` and showed 0% for partway-read books. The library/home progress reads from `RecentBooksStore`, so the synced percentage now appears immediately without opening the book.

**Files changed**: `BookFusionBrowserActivity.cpp`

### BookFusion covers always come from the API image, never the EPUB
BookFusion-served EPUBs frequently carry broken or missing embedded covers, so cover handling for BookFusion books no longer falls back to EPUB extraction — the only source is the already-normalised API image cached at download (`thumb_<H>.bmp` + full `cover.bmp`). Two follow-on fixes: (1) the download thumbnail is now generated grayscale (`jpeg/pngFileToBmpStreamWithSize`) instead of 1-bit — the 1-bit converter failed on some cover JPEGs, leaving `thumb_<H>.bmp` missing while the grayscale `cover.bmp` succeeded; (2) `LibraryActivity` falls back to the full `cover.bmp` when the tile thumbnail is absent, and never runs `generateThumbBmp` for a BookFusion-linked book (`hasBookId`). Also fixed a render-loop wedge where a slot whose cover couldn't be generated was re-selected every frame (endless "Loading…" flashing, no covers), via a per-page `coverGenAttempted` guard.

**Files changed**: `BookFusionBrowserActivity.cpp`, `LibraryActivity.{cpp,h}`

### Library auto-refreshes after books are added/removed
The library index (`/.crosspoint/library_index.bin`) validates its cache by directory mtime, but adding a file to the FAT root doesn't bump the root's mtime — so newly downloaded/uploaded books didn't appear (the file browser, which scans live, did show them). `LibraryActivity::invalidateIndexCache()` is now called from every add/remove path: BookFusion download, OPDS download, web upload, and WebDAV PUT/DELETE. A **Recache Library** action (System tab, Developer Mode only) forces a rescan for any remaining edge case. Added a `const String&` overload for `FsHelpers::hasXtcExtension` to match the other extension helpers.

**Files changed**: `LibraryActivity.{cpp,h}`, `BookFusionBrowserActivity.cpp`, `OpdsBookBrowserActivity.cpp`, `CrossPointWebServer.cpp`, `WebDAVHandler.cpp`, `SettingsActivity.{cpp,h}`, `FsHelpers.h`, `english.yaml` (`STR_RECACHE_LIBRARY`, `STR_LIBRARY_RECACHED`)

### Sleep screen: power off the charge pump on the final refresh
The e-ink charge pump was left energized when entering deep sleep, showing as noise/ghosting on the sleep image. The terminating sleep refresh now passes `powerOffAfter=true` to `displayBuffer`, collapsing the panel rails (the greyscale bitmap path powers down on its own, so it's only set on the final paint).

**Files changed**: `SleepActivity.cpp`

### Settings & stats tidy-ups
- Reading-stats settings (daily reading goal, minimum session length) regrouped under the Stats category in `SettingsList`, so they sit together on the device and on the web settings page.
- Reading Stats button hints now show the next tab's name on Confirm (ribbon focus), matching `SettingsActivity`'s convention.

**Files changed**: `SettingsList.h`, `ReadingStatsActivity.cpp`

### Fixes
- Lyra power-button hint box now fills white first so list/book content no longer bleeds through it.

**Files changed**: `LyraTheme.cpp`

---

## 1.7.0 — June 2026

### Configurable Reader Controls + on-screen button hints
The reader's buttons are now assignable. **Settings → Reader Controls** binds a **short-press** and **long-press** action to each button, with a live preview and Confirm-to-cycle / Back-to-save flow. Available actions include Chapter Forward/Back, Menu, Files, Sync, Bookmark, Screenshot, Mark Finished, Auto Turn, Bionic, Button Hints, and Rotate. A new **Button Hints** option draws small labels next to each physical button while reading; hint placement modes are **Fixed**, **Front Only Short**, and **Front Only Long**. Bindings attach to logical button roles, so they follow any front-button remap.

**Files changed**: `ReaderControlsActivity.{cpp,h}`, `EpubReaderActivity.{cpp,h}`, `TxtReaderActivity.cpp`, `XtcReaderActivity.cpp`, `ReaderUtils.h`, `CrossPointSettings.h`, `SettingsList.h`, `english.yaml`

### Bionic Reading mode
New **Bionic Reading** toggle that bolds the leading portion of each word to guide the eye, available as a reader setting and an assignable button action. Re-lays out text, so cached sections regenerate on first open.

**Files changed**: `ParsedText.{cpp,h}`, `Section.cpp`, `GfxRenderer.{cpp,h}`, `EpubReaderActivity.cpp`, `CrossPointSettings.h`

### Book Info panel
A new **Book Info** screen surfaces full metadata for the open book: series & number, bookshelf, categories, lists, publisher, published date, tags, rating, language, and the full description (with a "No description available" fallback).

**Files changed**: `EpubReaderMenuActivity.{cpp,h}`, `english.yaml` (`STR_BOOK_INFO_*`, `STR_DESCRIPTION`, `STR_NO_DESCRIPTION`)

### More BookFusion metadata & sync
Sync now records and updates **reading time** alongside position, and pulls richer metadata (series, bookshelf, tags, rating, lists, description) that feeds the Book Info panel. New **BookFusion sort** modes — *BookFusion first / last* and *Tag A–Z / Z–A* — across the library and file lists.

**Files changed**: `BookFusionSyncActivity.{cpp,h}`, `BookFusionBrowserActivity.cpp`, `SortMode.{cpp,h}`, `english.yaml` (`STR_SORT_BOOKFUSION_*`, `STR_SORT_TAG_*`)

### Better X3 support
Button hints are X3-aware: the Power-button hint tracks the X3's physical top-right Power button, and side-button hint boxes sit against the correct physical edges with proper margin reservations across all reading orientations. Page text is padded so hint boxes never overlap content.

**Files changed**: `BaseTheme.{cpp,h}`, `LyraTheme.{cpp,h}`, `LyraLibraryTheme.cpp`

### Upstream fixes & cleanup
Rendering/layout fixes in `GfxRenderer`, `ParsedText`, `Section`, and footnote handling, plus a settings/i18n cleanup that removed a batch of dead string keys and shortened navigation labels for the hint UI.

---

## Prior releases (1.6.x and earlier)

The sections below document earlier work on top of the `master` branch.

---

## New Features

### Auto-Turn: Seconds Per Page Mode
Previously auto-turn was measured in pages per minute (1, 3, 6, 12 PPM). It now uses direct seconds-per-page durations, making the setting more intuitive.

- **Options**: Off → Auto → 60s → 30s → 10s → 5s
- **Auto mode**: Uses your calibrated reading speed (`readingSpeedSecondsPerPage`). If no speed has been measured yet, Auto falls back to Off.
- **Menu display**: When Auto is selected, the menu shows the estimated time in parentheses, e.g. `Auto (~45s)`.

**Files changed**: `EpubReaderActivity.cpp`, `EpubReaderActivity.h`, `EpubReaderMenuActivity.h`, `EpubReaderMenuActivity.cpp`

---

### Mark as Completed (In-Reader Menu)
A new "Mark as Completed" option appears in the reader's menu. Selecting it:

1. Sets your progress to 100% in Recent Books.
2. Increments Books Finished in Reading Stats (if not already counted for this session).
3. Returns you to the Home screen.

**Files changed**: `EpubReaderActivity.cpp`, `EpubReaderMenuActivity.h`, `EpubReaderMenuActivity.cpp`, `english.yaml`

---

### Book Options Popup (Home Screen)
Long-pressing the Confirm button on a recent book on the Home screen now shows an inline popup modal instead of navigating to a separate screen.

- **Mark as Read**: Sets progress to 100% for that book.
- **Shelve Book**: Removes the book from your recents list (previously "Remove from Recents").
- **Dismiss**: Press Back to cancel with no changes.

The modal renders as an overlay on the current Home screen, with the book title, a divider, and the two selectable options. Input is correctly blocked to the main menu while the popup is visible. A button-bleed guard (`awaitingBookOptionsRelease`) prevents the long-press from immediately triggering an action.

**Files changed**: `HomeActivity.cpp`, `HomeActivity.h`, `english.yaml`

---

### Reading Stats — Home Menu Entry
Reading Stats is now accessible directly from the Home screen menu (previously it was buried elsewhere). The icon is a Book icon, positioned between File Transfer and Settings.

**Files changed**: `HomeActivity.cpp`, `HomeActivity.h`

---

### Reading Stats — Full System Overhaul
Reading Stats was rebuilt from a small counter screen into a multi-page analytics system with a dedicated data model, per-book/day aggregation, and resilient date handling for X4 deep-sleep clock drift.

**UI overhaul (4 pages)**:
- **Overview**: streak, max streak, daily goal progress, total reading time, books finished, books started, and annual reading chart.
- **Started Books**: paginated list of in-progress books with title/author, reading time, and progress; short-press Confirm opens details; long-press Confirm removes the selected stats entry.
- **Weekly**: last 7 days vs 30 days totals, average day, days read, goal days, best day, plus daily bar chart.
- **Monthly**: month summary (month total, days read, best day, year total) plus calendar-style heatmap and legend.

**Store/data overhaul**:
- Added normalized `ReadingBookStats` + `ReadingDayStats` structures and summary caching for quick reads of today/7-day/30-day/streak metrics.
- Session lifecycle now tracks active reading with heartbeat/deferred-save behavior, per-session snapshots, and capped session logs.
- Added retention pruning and aggregation rebuild paths so stale day buckets are removed and totals stay consistent.

**Clock resilience for X4**:
- Date-sensitive stats use a reference timestamp fallback chain: authoritative/NTP-synced time, then last known valid app timestamp, then latest known book timestamp, then latest recorded day ordinal.
- Invalid clocks are ignored for day attribution, avoiding corrupted streak/day data when waking from deep sleep with an unset RTC.

**Files changed**: `ReadingStatsActivity.cpp`, `ReadingStatsStore.h`, `ReadingStatsStore.cpp`, `english.yaml`

---

### File Browser — Progress Column
The file browser list now shows a right-aligned progress indicator for books that have been opened:

- **`X`** — Book is finished (≥90% progress)
- **`21%`** — Book is in progress (shows actual percentage)
- *(blank)* — Book has never been opened, or is a directory

The percentage is read from the in-memory Recent Books store (`RECENT_BOOKS.getBooks()`), so it only reflects books that have been opened since the firmware started or since last boot.

**Files changed**: `FileBrowserActivity.cpp`

---

### Session Tracking Across All Reader Types
Reading sessions are now tracked for `.epub`, `.txt`, and `.xtc` files through the unified Reading Stats store.

- Reading time accrues continuously while the session is active.
- Session logs/session-count increments are recorded for substantial sessions (minimum duration threshold in the stats store).
- Completion/progress updates are persisted through the same shared path.

Previously only EPUB had end-to-end session tracking.

**Files changed**: `TxtReaderActivity.cpp`, `XtcReaderActivity.cpp`, `ReadingStatsStore.h`, `ReadingStatsStore.cpp`

---

### Extra Small Font Size
A new **X-Small** font size option is available under Reader settings, adding a smaller size below the existing Small option.

- **Bookerly**: 10pt
- **NotoSans**: 8pt (falls back to the existing small UI font)
- **OpenDyslexic**: 6pt (new dedicated variant)

**Files changed**: `CrossPointSettings.h`, `CrossPointSettings.cpp`, `main.cpp`, `fontIds.h`, `SettingsList.h`

---

### Monospace Reader Font (JetBrains Mono)
A new **Monospace** option in Reader → Font Family, backed by JetBrains Mono. Useful for code-heavy EPUBs (technical books, programming references) where a fixed-width font keeps indentation, ASCII art, and tabular text readable.

Bundled sizes: 6, 8, 10, 12pt in regular and bold. Generated with the existing `fontconvert.py` pipeline using `--2bit --compress --pnum` flags (anti-aliased, compressed, proportional numerals), matching the other reader fonts.

The source TTFs ship in `lib/EpdFont/builtinFonts/source/JetbrainsMono/` so the conversion is reproducible.

**Files added**: 8 × `mono_<size>_<style>.h`, JetBrains Mono TTFs

**Files changed**: `all.h` (includes), `convert-builtin-fonts.sh` (Mono conversion loop), `fontIds.h` (regenerated)

---

### Inline Footnotes ("On page" mode)
Footnote text can now be rendered at the bottom of the page that references it, beneath a short horizontal rule — no need to open a menu.

A new **Footnotes** setting under Reader controls the behaviour:
- **On page** — footnote text appears inline at the bottom of the page it's referenced on
- **In menu** — existing 1.2 behaviour, footnotes accessible via the reader menu

Footnote body text is collected during EPUB indexing via a multi-phase scan of the chapter HTML (including cross-file footnote targets). Space is reserved during layout so the footnote block never overlaps page text, and a reference line is always kept on the same page as its footnote. Long footnote text wraps across multiple lines.

**Files changed**: `Page.cpp`, `Page.h`, `Section.cpp`, `Section.h`, `ChapterHtmlSlimParser.cpp`, `ChapterHtmlSlimParser.h`, `EpubReaderActivity.cpp`, `CrossPointSettings.h`, `SettingsList.h`, `english.yaml`

---

### Library View (3xN Cover Grid)
A paginated grid view of every book on the SD card, accessible by switching to the new **Lyra Library** UI theme (Settings → Display → UI Theme). The grid lays out 3 covers per page in landscape and 6 (3×2) in portrait, with the cover size and styling matched to the Lyra3Covers home tile — cropped bitmap fill, rounded selection corners with light-gray dither sides, title (2 lines, wrapped) + author (truncated) + reading progress below each cover.

**Navigation**:
- Up/Down/Left/Right: step one cover, wraps at edges.
- Long-press a direction: jump to the next/previous page.
- Confirm: open the selected book.
- Long-press Confirm: open the book options menu (mark read, reset progress, shelve, delete, reindex, regenerate cover) — same six-option modal as the home recents tile.
- Back: return to home.

**Loading behaviour**: on first visit, books with no cached thumbnail show a placeholder + a centered "Loading…" popup. Covers fill in one per render pass (~3–5 s each on EPUBs that have never been opened); subsequent visits are instant since `thumb_226.bmp` is cached on the SD card. Once all covers on a page are processed the popup disappears — any remaining placeholders represent books without an extractable cover image. Generation is confined to the render task to avoid a `TaskPriorityDisinherit` mutex race when both tasks decode bitmaps simultaneously.

**Lyra Library theme**: based on Lyra3Covers, the third home tile is permanently a "Library" button (Library icon + label centered inside the cover frame) that launches the grid view. Selecting it from the Settings theme picker is how users opt in to the library.

**Other niceties**:
- Header bar styled to match Recent Books (Lyra header at the top).
- Page indicator (`X / Y`) centered at the bottom of the grid.
- Lyra-style scrollbar on the right edge when there's more than one page.
- BookFusion-synced books get a `& ` title prefix, matching the marker used by the home recents tile.
- Recursive SD enumeration via BFS deque, so books in any subdirectory are picked up.
- Newest-added sort comes for free from FAT enumeration order (reversed).

**Supporting refactor**: the long-press book-options modal was extracted from `HomeActivity` into a shared `BookContextMenu` helper so the same six-option behaviour drives both the home and library screens — fewer places to keep in sync.

**Files added**: `LibraryActivity.cpp`, `LibraryActivity.h`, `LyraLibraryTheme.cpp`, `LyraLibraryTheme.h`, `BookContextMenu.cpp`, `BookContextMenu.h`

**Files changed**: `ActivityManager.cpp`, `ActivityManager.h`, `HomeActivity.h`, `HomeActivity.cpp`, `UITheme.cpp`, `UITheme.h`, `BaseTheme.h`, `CrossPointSettings.h`, `SettingsList.h`, `english.yaml`

---

## Bug Fixes

### Shelving a Book Cleared All Recents
**Bug**: Removing a book from recents on the Home screen reset the entire list to empty.

**Cause**: After `recentBooks.clear()`, only `recentsLoaded = false` was set — `loadRecentBooks()` was never called. The next render triggered `loadRecentCovers()` on an empty list instead of reloading.

**Fix**: After removing a book, explicitly call `loadRecentBooks(metrics.homeRecentBooksCount)` before resetting state.

---

### Book Options Menu Appeared and Disappeared Immediately
**Bug**: The book options popup flashed on screen for ~1 frame and then vanished.

**Cause**: The Confirm button was held during the long-press (700ms), and the release event from that same press was consumed by the popup handler in the very next loop tick — immediately dismissing it.

**Fix**: `awaitingBookOptionsRelease` flag blocks the modal's input handling until the Confirm button is physically released after the long-press triggers.

---

### 99% Progress Not Counted as Finished
**Bug**: Closing a book at 99% didn't increment the Books Finished statistic.

**Cause**: The `onExit()` check used `>= 100` (or similar), which a book at 99% never reaches naturally.

**Fix**: The completion check in `EpubReaderActivity::onExit()` now uses `>= 90%` as the threshold for counting a book as finished, matching the "X" display logic used in the file browser. The `bookFinishedRecorded` guard prevents double-counting if the reader menu's "Mark as Completed" was already used in the same session.

---

### Dark Mode Missing from File Browser and Home Screen
**Bug**: The file browser and home screen did not apply the dark mode inversion before `displayBuffer()`.

**Fix**: Added `if (SETTINGS.darkMode) renderer.invertScreen();` before `renderer.displayBuffer()` in both `FileBrowserActivity::render()` and `HomeActivity::render()`.

---

## String / i18n Changes

| Key | Old value | New value |
|---|---|---|
| `STR_AUTO_TURN_PAGES_PER_MIN` | `"Auto Turn (Pages Per Minute)"` | `"Auto Turn (Seconds Per Page)"` |
| `STR_REMOVE_FROM_RECENTS` | `"Remove from Recents"` | `"Shelve Book"` |
| `STR_MARK_AS_READ` | *(new)* | `"Mark as Read"` |
| `STR_MARK_AS_COMPLETED` | *(new)* | `"Mark as Completed"` |
| `STR_BOOK_OPTIONS` | *(new)* | `"Book Options"` |
| `STR_READING_STATS` | *(new)* | `"Reading Stats"` |
| `STR_STATS_SESSIONS` | *(new)* | `"Sessions"` |
| `STR_STATS_AVG_SESSION` | *(new)* | `"Avg. Session"` |
| `STR_STATS_READING_SPEED` | *(new)* | `"Reading Speed"` |
| `STR_STATS_BOOKS_IN_PROGRESS` | *(new)* | `"In Progress"` |
| `STR_READING_SPEED` | *(new)* | `"Your Reading Speed"` |
| `STR_FOOTNOTE_ON_PAGE` | *(new)* | `"On page"` |
| `STR_FOOTNOTE_IN_MENU` | *(new)* | `"In menu"` |
| `STR_THEME_LYRA_LIBRARY` | *(new)* | `"Lyra Library"` |
| `STR_VIEW_LIBRARY` | *(new)* | `"View Library"` |
| `STR_LIBRARY` | *(new)* | `"Library"` |
| `STR_NO_BOOKS_IN_LIBRARY` | *(new)* | `"No books found"` |
| `STR_LONG_PRESS_ACTION` | *(new)* | `"Long-press Confirm Action"` |
| `STR_REFRESH_SCREEN` | *(new)* | `"Refresh Screen"` |
| `STR_SYNC_WITH_BOOKFUSION` | *(new)* | `"Sync with BookFusion"` |
| `STR_BF_*` (30+ keys) | *(new)* | BookFusion UI strings — see `english.yaml` |

---

### BookFusion Integration

CrossPoint Reader now syncs with [BookFusion](https://www.bookfusion.com), a cloud reading platform. Users can link their BookFusion account, browse and download their library directly to the device, and sync reading progress bidirectionally.

**Account linking**:
- OAuth 2.0 device code flow — device displays a verification URL plus a short user code, the user authorises on bookfusion.com
- QR code rendered alongside the URL on the auth screen for easy mobile linking
- Encrypted access token persisted at `/.crosspoint/bookfusion.json`
- Settings → BookFusion Sync → Link Account / Unlink Account

**Library browsing & download**:
- Browse by category: Currently Reading / Favorites / Plan to Read / Completed / All Books (5 tabs)
- Paginated list (8 books per page) with a "Load next page…" sentinel
- Selecting a book streams the EPUB to the SD card root as a sanitised `Title - Author.epub`
- A sidecar `/.crosspoint/bookfusion_<md5>.json` maps the local file → BookFusion book_id
- Cover thumbnail is pre-generated **during** the "Downloading…" screen (after the network transfer, before the "Download Complete" popup) so the home screen shows the cover with no first-render lag
- "Download Complete" popup shows the freshly-generated cover thumbnail above the title

**Reading progress sync**:
- Long-press Confirm inside a book triggers a bidirectional sync (fetch remote position, push current position) when the **Long-press Confirm Action** setting is set to BookFusion sync
- Default setting remains a full e-ink refresh; sync is opt-in
- After a long-press action, the release event no longer opens the reader menu (previously every long-press also fired the menu on release)
- Auto-link: uploading an EPUB via the web server attempts to match it to a BookFusion book by title+author across the first 5 pages of the user's library, and writes the sidecar automatically on a hit

**Visual indicators**:
- `& ` prefix in book lists (Recent Books on Home, File Browser, Library) for any book whose local file has a BookFusion sidecar — a visual cue that this book syncs with the cloud

**Image / cover work to support iPad-sized art**:
- BookFusion covers are typically 1200×1800 to 3000×4500 (iPad-class); the JPEG converter now uses JPEGDEC's native scaled-decode flags (`JPEG_SCALE_HALF/_QUARTER/_EIGHTH`) to cut decode time and MCU buffer size by up to 16×
- Memory-budget bound moved post-scale, so large covers that previously hit the 2048×3072 raw bound are scaled down first and accepted
- Sleep-screen Cover mode now renders the open book's cover for BookFusion EPUBs the same as any local EPUB; added diagnostic logs along the cover path for easier debugging when it falls back

**Files added**:
- `lib/BookFusionSync/` — `BookFusionSyncClient` (HTTP + OAuth + progress + search + download URL), `BookFusionTokenStore` (encrypted token), `BookFusionBookIdStore` (per-EPUB sidecars). Reuses `lib/KOReaderSync/ProgressMapper` for the BookFusion ↔ CrossPoint position conversion.
- `src/activities/settings/BookFusionAuthActivity.{h,cpp}` — device code flow UI
- `src/activities/settings/BookFusionBrowserActivity.{h,cpp}` — library browser + download
- `src/activities/settings/BookFusionSettingsActivity.{h,cpp}` — settings panel

**Files changed**:
- `CrossPointSettings.h`, `SettingsList.h`, `JsonSettingsIO.{h,cpp}` — `longPressAction` setting; token persistence
- `SettingsActivity.{h,cpp}` — BookFusion Sync entry in settings menu
- `EpubReaderActivity.{h,cpp}` — long-press sync; release-after-long-press no longer opens the menu
- `HomeActivity.cpp`, `FileBrowserActivity.cpp`, `Lyra3CoversTheme.cpp`, `LyraTheme.cpp` — `& ` prefix on BF-linked titles
- `SleepActivity.cpp` — diagnostic logs along the cover sleep fallback paths
- `JpegToBmpConverter.cpp` — native scaled-decode + post-scale memory bound
- `CrossPointWebServer.cpp`, `CrossPointWebServerActivity.cpp` — auto-link uploaded EPUBs to BookFusion library
- `HttpDownloader.cpp` — used for downloading BF EPUBs from presigned URLs
- `main.cpp` — load BookFusion token at boot
- `english.yaml` — 30+ new `STR_BF_*` keys + the long-press action strings

---

### Lyra Library Theme + Library View

A new **Lyra Library** UI theme adds a "View Library" tile to the home screen, and a full library grid activity showing all books on the SD card.

**Home screen (`Lyra Library` theme)**:
- Shows up to 2 recent books as cover tiles (same as Lyra Extended)
- The 3rd tile is always a "View Library" shortcut with a library icon
- Selecting it navigates to the Library activity
- Same cover rendering and selection highlight style as Lyra Extended

**Library activity**:
- Scans the SD card root for all EPUB and XTC files (up to 60 books)
- Displays 6 books per page in a 3×2 grid
- Cover thumbnails loaded from SD cache; books with no cached cover show a placeholder
- After first render, missing thumbnails for the current page are generated in the background (same popup mechanic as the home screen)
- Cover buffer (48 KB) is stored after rendering a page, so within-page navigation (no SD re-reads) is fast
- Page navigation via Up/Down side buttons; book selection via Left/Right front buttons; Confirm to open; Back to return home
- Page indicator shown when more than one page of books exists
- Cover height adapts to orientation: 180 px portrait, 100 px landscape

**Architecture changes**:
- `ThemeMetrics` gains a `hasLibraryTile` bool field (zero-initialised → `false` for all existing themes)
- `HomeActivity` respects `hasLibraryTile`: loads `homeRecentBooksCount` books (2 for Lyra Library), adds the library tile as a selectable item, and routes Confirm to `goToLibrary()` when that tile is active
- `CrossPointSettings::UI_THEME` gains `LYRA_LIBRARY = 3`
- `ActivityManager` gains `goToLibrary()`

**Files changed**: `BaseTheme.h`, `CrossPointSettings.h`, `UITheme.cpp`, `HomeActivity.cpp`, `HomeActivity.h`, `ActivityManager.h`, `ActivityManager.cpp`, `SettingsList.h`, `english.yaml`

**Files added**: `LyraLibraryTheme.h`, `LyraLibraryTheme.cpp`, `LibraryActivity.h`, `LibraryActivity.cpp`

---

## Performance Improvements

### Footnote Processing Optimization
Footnote processing performance has been significantly improved when the **Footnotes** setting is set to "In menu" mode:

- **Conditional Processing**: Cross-file footnote scanning now only runs when footnotes are set to "On page" mode
- **Skip Heavy Operations**: When footnotes are in menu mode, the expensive multi-phase scan of linked files is bypassed entirely
- **Faster Chapter Loading**: Books with extensive footnote cross-references load noticeably faster in menu mode
- **Better Link Detection**: Improved filtering to exclude chapter navigation links that were incorrectly detected as footnotes

This optimization particularly benefits books with many footnotes or complex cross-file footnote structures.

**Files changed**: `ChapterHtmlSlimParser.cpp`, `ChapterHtmlSlimParser.h`

---

### Font Memory Optimization
The built-in font library has been streamlined to reduce memory usage and binary size:

**Removed font variants**:
- **Bold-Italic styles**: All bold-italic combinations removed from Bookerly, NotoSans, and OpenDyslexic
- **Large sizes**: 18pt variants removed for Bookerly and NotoSans families
- **Style reduction**: Font styles limited to Regular, Italic, and Bold only

**Current font sizes**:
- **Bookerly**: 10pt (X-Small), 12pt (Small), 14pt (Medium), 16pt (Large)  
- **NotoSans**: 12pt (Small), 14pt (Medium), 16pt (Large)
- **OpenDyslexic**: 6pt (X-Small), 8pt, 10pt, 12pt (Small), 14pt (Medium+)

This optimization saves significant flash storage and reduces the risk of memory fragmentation during font loading.

**Files changed**: `convert-builtin-fonts.sh`, `all.h`, various `*_bolditalic.h` files (deleted), font size arrays in build scripts

---

## Sort Order & Navigation Improvements

### Sortable File & Book Lists
Library, Recent Books, and File Browser now support 10 sort orders, switchable on the fly via a Sort Menu popup. The current sort label is shown on the right side of each list's header (e.g. `Library    Name A-Z`).

**Sort modes**:
- Name A-Z / Name Z-A
- Author A-Z / Author Z-A
- Recently opened / Least recently opened
- Most read / Least read (by reading progress)
- Newest on device / Oldest on device (by SD card file modtime)

**Opening the menu**: short-press the Power button anywhere in a list activity. A modal pops up with all 10 options; the currently active sort is marked with a `•`. Confirm picks, Back or a second Power press cancels.

**Persistence**: the last-picked sort is saved to `settings.json` (`sortMode` field) and propagates to every list activity and across reboots. One global preference, not per-list. The setting entry is hidden from the Settings UI — it's edited only via the in-activity Sort Menu.

**Folder handling (File Browser)**: folders always pin to the bottom of the list in natural-sort order, regardless of the current sort mode. Only files are reordered by the selected mode. Non-book files (TXT, BMP) with no progress / author metadata sink to the end of the file group for sorts that don't apply to them.

**Lazy metadata loading (Library / File Browser)**: Author and Date-Added sorts require per-book metadata that isn't kept resident in those activities. The first time one of those modes is selected per activity session, a "Sorting…" popup appears while the cache is built (one `book.bin` parse + one SD stat per book). Subsequent re-sorts use the cache and are instant. Recents has all metadata already loaded so no extra pass is needed.

**Memory footprint** (per-activity, freed on exit):
- Resident: 1 byte for the mode + ~50 byte SortMenu state + 2 × N bytes for the sorted-index permutation.
- Worst case after both lazy caches populated: ~21 KB for a 500-book Library (4 × N for the date-added cache + 24 × N + heap overflow for the author cache).
- Transient peak during a sort call: 24 × N for the `SortEntry` vector, dropped immediately after.

**Files added**: `src/sorting/SortMode.{h,cpp}`, `src/components/SortMenu.{h,cpp}`

**Files changed**:
- `lib/hal/HalStorage.{h,cpp}` — new `HalFile::getModifyDateTime` / `getModifyDateTimePacked` passthroughs to SdFat's `FsFile`, used for the Date-Added sort modes.
- `src/activities/home/LibraryActivity.{h,cpp}` — removed the old `SortDirection` enum (subsumed by `SortMode`); added SortMenu wiring, lazy `authorCache` and `dateAddedCache`, and a deferred "Sorting…" popup before the metadata pass.
- `src/activities/home/RecentBooksActivity.{h,cpp}` — wired SortMenu, replaced the pre-existing "Apply sorting to the paths" TODO with `rebuildSortedIndices()`, indirected all `recentBooks[]` accesses through the sort permutation.
- `src/activities/home/FileBrowserActivity.{h,cpp}` — split the directory load into `fileEntries` + `folderEntries`, sort only files, materialise `files` as `[…sorted fileEntries, …folderEntries]` so folders pin to the bottom.
- `src/CrossPointSettings.h` — new `uint8_t sortMode = 0` (defaults to `SortMode::AlphabeticAsc`).
- `src/SettingsList.h` — persistence-only entry for `sortMode` (no category → hidden from UI but round-tripped through `settings.json`).
- `lib/I18n/translations/english.yaml` — `STR_SORT_BY`, `STR_SORTING`, 10 × `STR_SORT_<mode>` labels.

---

### Global Long-Press Back → Home
Holding the Back button for 1 second from any activity now returns to the Home screen. Fires once per hold cycle (resets on release) so a continued hold doesn't keep retriggering.

The File Browser's old "long-press Back goes to the SD root folder" gesture is removed — superseded by the global behaviour. The lock that ignores a held-Back-on-entry (`lockLongPressBack`) is preserved for the case where you enter the file browser with Back held from a previous activity.

Reader activities (`EpubReaderActivity`, `TxtReaderActivity`, `XtcReaderActivity`) still have their own long-press-Back-home handlers; those are now redundant (the global handler fires first) but left in place to keep reader code untouched.

**Files changed**: `src/main.cpp` (new global handler before `activityManager.loop()`), `src/activities/home/FileBrowserActivity.cpp` (removed the per-activity gesture).

---

### Short-Press Power → Sort Menu; Power Setting Scoped to Reader
The **Short Power Button Click** setting (`Settings → Controls`) used to apply globally. Its behaviour is now scoped to the reader only: Page Turn / Sleep / Force Refresh fire only while reading a book. Outside the reader (Library / Recents / File Browser), short-press Power opens the new Sort Menu instead.

Removed the **Ignore** option from this setting — it's no longer reachable in the settings UI. The enum was renumbered (`PAGE_TURN=0, SLEEP=1, FORCE_REFRESH=2`), and the default flipped from `IGNORE` to `PAGE_TURN`. Existing saved values that used the old `PAGE_TURN=2` will load as `FORCE_REFRESH` after upgrade — one-time re-pick required.

The Force Refresh dispatch was moved out of the global main loop into a new `ReaderUtils::detectAndApplyForceRefresh` helper, called from each of the three reader activities. PAGE_TURN was already reader-scoped via `ReaderUtils::detectPageTurn` / `XtcReaderActivity`.

**Files changed**: `src/main.cpp` (removed the global Force Refresh handler), `src/activities/reader/ReaderUtils.h` (new `detectAndApplyForceRefresh` helper), `src/activities/reader/EpubReaderActivity.cpp`, `src/activities/reader/TxtReaderActivity.cpp`, `src/activities/reader/XtcReaderActivity.cpp` (each calls the helper once per loop), `src/CrossPointSettings.h` (enum renumber + default flip), `src/SettingsList.h` (removed `STR_IGNORE` from the option list).

---

### LyraLibrary Tile Label
The third tile on the home screen under the Lyra Library theme used to be labelled **Library** (both inside the cover frame and as the title below). Both labels now read **Library** to make it clearer the tile is a shortcut to the full grid, not a settings entry.

**Files changed**: `src/components/themes/lyra/LyraLibraryTheme.cpp` (both `tr(STR_LIBRARY)` references → `tr(STR_VIEW_ALL_COVERS)`), `lib/I18n/translations/english.yaml` (new `STR_VIEW_ALL_COVERS` key).

---

### Reading Stats — Icon Updates

The Overview and Weekly stats pages now use more descriptive icons:

| Metric | Old icon | New icon |
|---|---|---|
| Max Goal Streak (Overview) | Streak flame | Confetti |
| Daily Goal (Overview) | Book | Checkbox |
| Daily Goal (Weekly) | Check mark | Checkbox |

Icons are 24×24 1bpp, generated from Tabler SVGs via `scripts/convert_icon.py`.

**Files added**: `src/components/icons/confetti24.h`, `src/components/icons/checkbox24.h`

**Files changed**: `src/activities/home/ReadingStatsActivity.cpp`

---

### Bug Fixes (this session)

#### Reading Stats — Pagination and Monthly Navigation
**Bug**: Directional navigation was inconsistent after the multi-page stats overhaul. Side buttons (Up/Down) did not reliably page on Overview/Weekly/Monthly, and Monthly short-press actions could page-switch instead of month-switch.

**Cause**: The `loop()` input handler had a single branch for all pages that mapped short-press directional inputs to `changePage()`, ignoring per-page navigation semantics. The Monthly page was never given its own short-press handler for `changeViewedMonth()`.

**Fix**: Rewrote the `loop()` input decision tree. Long-press on any direction always changes stats page. Short-press on Monthly now calls `changeViewedMonth(-1/+1)` (left/up = previous month, right/down = next month), while non-Monthly/non-Started-Books pages use short directional presses for page switching.

**Files changed**: `src/activities/home/ReadingStatsActivity.cpp`

---

#### "Back Twice to Exit" in Library / Recents / File Browser
**Bug**: After interacting with the Sort Menu in any list activity (even just opening and dismissing it), the next Back press was silently swallowed — users had to press Back twice to actually exit the activity.

**Cause**: `SortMenu::consumeCloseFlag()` set a one-shot flag whenever the menu closed via any release, and the activity's Back handler checked + cleared it. The flag persisted until *some future* Back press, which might be much later and unrelated to the menu interaction — at which point it would swallow an innocent exit gesture.

**Fix**: Removed the close-flag mechanism entirely. It was unnecessary because each activity already returns unconditionally inside its `if (sortMenu.isOpen()) { …; return; }` block, so the release that closes the menu can't fall through to the activity's normal handler in the same frame.

**Files changed**: `src/components/SortMenu.{h,cpp}`, `src/activities/home/LibraryActivity.cpp`, `src/activities/home/RecentBooksActivity.cpp`, `src/activities/home/FileBrowserActivity.cpp`.

---

### String / i18n Changes (this session)

| Key | Value |
|---|---|
| `STR_SORT_BY` | `"Sort by"` |
| `STR_SORT_ALPHA_ASC` | `"Name A-Z"` |
| `STR_SORT_ALPHA_DESC` | `"Name Z-A"` |
| `STR_SORT_AUTHOR_ASC` | `"Author A-Z"` |
| `STR_SORT_AUTHOR_DESC` | `"Author Z-A"` |
| `STR_SORT_LAST_OPENED_NEW` | `"Recently opened"` |
| `STR_SORT_LAST_OPENED_OLD` | `"Least recently opened"` |
| `STR_SORT_PROGRESS_MOST` | `"Most read"` |
| `STR_SORT_PROGRESS_LEAST` | `"Least read"` |
| `STR_SORT_DATE_ADDED_NEW` | `"Newest on device"` |
| `STR_SORT_DATE_ADDED_OLD` | `"Oldest on device"` |
| `STR_SORTING` | `"Sorting…"` |
| `STR_VIEW_ALL_COVERS` | `"Library"` |
| `STR_IGNORE` | *(removed from Short Power Button settings options; key kept in `english.yaml` for legacy)* |

The legacy `STR_SORT_ALPHABETICAL` / `STR_SORT_RECENT` / `STR_SORT_PROGRESS` keys (left over from an unfinished `SortingManager` sketch on `master`) were removed in favour of the new `STR_SORT_<mode>` set.
