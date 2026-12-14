<p align="center"><img src="./docs/images/readme/logo-small.png" alt="KatiePoint Reader logo"></p>

# KatiePoint Reader

A heavily-customised personal fork of [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader) — open-source firmware for **Xteink** e-paper devices (unaffiliated with Xteink). Built using **PlatformIO**.

| ![Home screen with a Start Reading hero card, a shelf of recent books and the main menu](./docs/images/readme/home-screen.png) | ![Reader Controls action picker binding a gesture to Refresh, Dark, Footnotes, Auto-turn, Stats, Bionic and more](./docs/images/readme/reader-customisation.png) | ![BookFusion All Books list with synced and downloadable titles](./docs/images/readme/bookfusion-sync.png) |
| :---: | :---: | :---: |
| **New home screens** — hero card, bookshelf of recent reads, library grid and more themes to pick from | **A customisable reading experience** — bind any button, tap zone or swipe to the reader action you want | **Native BookFusion sync** — browse your cloud library, download books and sync progress on-device |
| ![Bluetooth Page Turner settings with a connected remote and mapped Page Back / Page Forward buttons](./docs/images/readme/bluetooth.png) | ![Statistics month view with a reading-time calendar heat-map, month total, days read and best day](./docs/images/readme/reading-stats.png) | ![The Nightly Gazette sleep theme: tonight's reading as a newspaper front page with a headline written from your stats](./docs/images/readme/sleep-themes.png) |
| **Bluetooth page turners** — pair a cheap BLE clicker and map its buttons to page back / forward | **Detailed reading stats** — streaks, goals, a month heat-map and more, with syncing to [Hardcover](https://hardcover.app) ([setup guide](docs/user-guide/hardcover.md)) | **Custom sleep screens** — themes from an online store, filled in with your book and stats every time it sleeps, or design your own |
| ![Image viewer zoomed in on a map from a book, with pan arrows and zoom buttons](./docs/images/readme/image-viewer.png) | ![Chapter list of a PDF converted on the device, with its chapters and index sections](./docs/images/readme/pdf-support.png) | ![The first page of a chapter, open straight after waking the device](./docs/images/readme/resume-reading.png) |
| **Image viewer** — zoom and pan artwork, maps or images in your books | **PDF support** — native support for PDFs, converted on the device to reflowable text ([details](docs/pdf.md)) | **Straight back to your page** — waking the device opens your book where you left off, with no boot logo in the way |

This gives you an idea of what features are avaliable for which device, I frequently add features or port from crosspoint and crossink when I like a feature, but I also take requests. Feel free to make asks on GitHub issues, in the Bookfusion Discord and the Micro eReaders Community Discord, or on Twitter @insiderphd.

| Device | Chip | Status |
| ------ | --- | ------ |
| **Xteink X4** | ESP32-C3 | BookFusion, Hardcover (but limited autosync), (restricted) Bluetooth, stats, sleep themes, remappable controls, customisable reader, library view, sortable lists, inline footnotes, clippings, SD flashing (no brick club here)  |
| **Xteink X3** | ESP32-C3 | Same as X4, plus: tilt to turn page, accurate time, button hints are remapped |
| **Xteink X4C** | ESP32-S3 | Same as X3 plus: sd-plugins, autosync for hardcover/bookfusion/KOReader, Bluetooth unrestricted |
| **Xteink X4 Pro** | ESP32-S3 | Same as X4C, plus: touchscreen, keyboard for searches, light (with nightshift to customize settings based on time)  |
| **BOOX Picco** *(experimental)* | ESP32-S3 | Same as X4 Pro (touch UI, warm/cool light), plus: the slide switch can be bound to light, dark mode, Bluetooth or auto page turn. No front or home buttons, so Home is a swipe up from the bottom edge. OTA and SD updates once the device is on the two-slot partition table (one USB flash with `picco-relayout`). **Back up the stock firmware before you flash**; see [docs/picco.md](docs/picco.md) |
| **EEGO Reader A4** *(experimental)* | ESP32-S3 | The X4 Pro's touch UI on the A4's 768×552 panel; only Up, Down and Power are buttons. The warm/cool light is used on units that have one (probed at boot, one image for both). Hardware validation is incomplete; see [freeink-sdk/docs/eego-a4-support.md](freeink-sdk/docs/eego-a4-support.md). **Back up the stock firmware before you flash.** |

You won't see any progress bars on this firmware, this is intentional, when we need memory for things like downloading books I intentially use the memory that the screen usually takes up to get a few more KB out of the device. 

## What's different in this fork

Everything below has been added or significantly reworked on top of the upstream CrossPoint codebase. See [CHANGES.md](./CHANGES.md) for the full technical writeup, honestly though I am pretty far behind with actually documenting everything...

In general I will take features from Crosspoint, CrossInk and others and where possible I will try to copy their implementation so you can easily swap between firmware without losing any settings. But with a preference for preserving the native features of this firmware.

With that in mind, basically all non-english translations are non-existant, sorry.

- **Library cover grid** — paginated 3×N grid of every book on the SD card, opened from **Library** in the home menu on every theme. Cover thumbnails cached to SD; same Book Options menu (Book Info, Mark as Read, Remove from Recents, Delete from Device — plus Reset Progress / Delete Book Cache / Regenerate Cover in Developer Mode) as the home recents tile.
- **BookFusion sync** — OAuth device-code account linking, browse your cloud library by category (Currently Reading / Favorites / Plan to Read / Completed / All Books), download EPUBs directly to the SD card, and sync reading progress *and reading time* bidirectionally via long-press Confirm. Pulls rich metadata (series, bookshelf, tags, rating, lists, description) that feeds the Book Info panel, and adds *BookFusion first/last* and *Tag A–Z/Z–A* sort modes. A `& ` prefix marker shows synced books across all list views.
- **Bionic Reading** — optional mode that bolds the leading portion of each word to guide the eye. Toggle in reader settings or bind it to a button.
- **Book Info panel** — full metadata for the open book (series & number, bookshelf, categories, lists, publisher, published date, tags, rating, language) plus the full description.
- **Sortable lists** — 14 sort modes (Name A-Z/Z-A, Author A-Z/Z-A, Recently/Least recently opened, Most/Least read, Newest/Oldest on device, Date added, BookFusion first/last, Tag A–Z/Z–A) across Library, Recent Books, and File Browser. Short-press Power opens the Sort Menu; the chosen mode persists across reboots.
- **Folder views** — Browse Files can group the SD card by real **Folders** (default), or by **Tags**, **Authors**, or **Series** (Settings → Display → Folder View). Grouping pulls from BookFusion/EPUB metadata; open a group to see its books.
- **Reading Stats overhaul** — 7 metrics instead of 3 (Reading Time, Pages Read, Books Finished, Sessions, Avg. Session, Reading Speed, In Progress), now split across **Overview / Books / Week / Month / Sessions** tabs with reading streaks, a daily goal, a reading-profile score, and a Month calendar heat-map. Adds **Export / Import** and **Export to StoryGraph**, and sleep themes can show any of these stats while the device sleeps. Accessible from the Home menu; session tracking covers `.epub`, `.txt`, and `.xtc` instead of EPUB only.
- **Book Options popup** — long-press Confirm on a recent book opens an inline modal (Mark as Read, Shelve, Reset Progress, etc.) instead of navigating away. Same modal in the Library cover grid.
- **Mark as Completed** — in-reader menu option that bumps progress to 100%, increments Books Finished, and returns home. Books at ≥90% are now counted as finished (was 100%).
- **Inline footnotes** — new "On page" Footnotes mode renders footnote text at the bottom of the page that references it, beneath a horizontal rule. Space is reserved during layout so the footnote block never overlaps page text.
- **Bookmarks & Clippings** — bookmark any page and jump back to it, or save text **clippings** (highlights) from a page and review them per book. Both are in the reader menu, and Bookmark can be bound to a button or short-Power press.
- **OPDS Browser** — point KatiePoint at an OPDS catalogue (e.g. Calibre Content Server) and browse/download books over WiFi. Appears on the Home menu once a server URL is configured.
- **Customise Status Bar** — every element is positioned independently: battery, book title, chapter title, book %, chapter page count, book/chapter time-left, clock, a **bookmark indicator** (shown only on bookmarked pages) and a **Bluetooth indicator** each cycle **Hide → Left → Center → Right**. Plus a Book/Chapter progress bar (with thickness) and an adjustable **top margin** between body text and the bar. A **Hide Status Bar** reader action toggles the whole bar off and re-centres the page without reflowing it (the layout cache stays valid). Old show/hide settings migrate automatically on first boot. Also editable from the web settings page.
- **Auto-Turn in seconds-per-page** — replaces the older pages-per-minute setting. Options: Off / Auto / 60s / 50s / 40s / 35s / 30s / 25s / 20s. Auto uses your calibrated reading speed; the menu shows the estimate inline, e.g. `Auto (~45s)`.
- **Typography** — new X-Small font size across Bookerly / Inter / OpenDyslexic; new **Monospace** family (JetBrains Mono 6/8/10/12 pt) for code-heavy EPUBs. Bold-italic and 18 pt variants removed to reclaim flash.
- **Configurable Reader Controls + button hints** — bind a short-press and long-press action to each reader button (Settings → Reader Controls), choosing from chapter skip, menu, files, sync, bookmark, screenshot, auto-turn, bionic, rotate, and more. Optional **on-screen button hints** draw a small label next to each physical button while reading so you always know what each press does, with hint modes (Fixed / Front Only Short / Front Only Long). Bindings attach to *logical* button roles, so they follow any front-button remap.
- **Better X3 support** — button hints are X3-aware: the Power-button hint tracks the X3's physical top-right Power button and side-button hints sit against the correct physical edges, with page text padded so hint boxes never overlap content in any orientation.
- **Bluetooth page turner** — pair a cheap BLE remote/clicker and turn pages without touching the device. A guided setup walks you through enable → scan → pair → **map buttons** → live press test. Mapping is optional: leave it and *any* button pages forward (what makes the wildly inconsistent cheap clickers work at all), or teach it two buttons and get **page back** on the remote as well. The firmware detects when a learned mapping has gone stale and prompts you to re-map. Bluetooth still shuts itself down whenever the RAM is needed elsewhere (syncing, chapter indexing, outside the reader), but it now **restores itself automatically** once the reader is idle again — including after an autosync push, which no longer disables the remote for the session. An optional status-bar indicator shows Off / On / Connected. See the [User Guide](USER_GUIDE.md#11-bluetooth-page-turner).
- **Full Touch** *(X4 Pro)* — the X4 Pro's only UI mode: tap a row to select it, tap again to activate, and every screen draws a tappable Back/Confirm action bar. Vertical swipes page whole lists, a rightward swipe steps tabs, a leftward swipe is Back. Reader **tap zones** (left/middle/right thirds), **hold zones**, and the capacitive **home key** (tap/double tap/hold) are all bindable in Reader Controls.
- **Frontlight** *(X4 Pro)* — brightness 0–100% and, on the warm/cool pair, a warmth mix. Adjustable from **Settings → Display** or in-place from the reader menu, so you never leave the page to change the light.
- **Reader menu revamp** — a two-line summary at the top (reading speed, chapter position + time left, book % + time left / clock, date, today's reading vs your daily goal), in-place cycling rows for Dark Mode, Button Hints, Orientation and Frontlight, and per-provider sync rows (**Sync: Push to BookFusion**, **Pull from KOReader**, …) that only appear when that book actually has a sync backend. The Reading Speed and Mark-as-Read rows are gone — speed now lives in the summary line. Individual sections (Clippings / Bookmarks / Bluetooth / Sync) can be hidden from **Settings → Reader** if you drive them from buttons instead.
- **Progress Autosync** — silent background progress push (Off / Every Chapter / Every 5% / On Exit). Coexists with a Bluetooth remote: the BLE stack is torn down for the WiFi session and brought back afterwards.
- **Dictionary lookup** — offline **StarDict** word lookup while reading. Drop a dictionary folder in `/dictionaries/` on the SD card, pick it in **Settings → Reader → Dictionary**, then use the reader menu's **Look Up** row or bind Look Up to any button, tap zone or hold. Highlight a word, press Confirm, read the definition — HTML dictionaries render through the EPUB layout engine (headings, bold, italics, lists), with a plain-text fallback when memory is tight. Handles `.dict.dz` compression, `.syn` synonyms, and common word endings (`running` → `run`) on a miss. No dictionary ships with the firmware; see [docs/dictionary.md](docs/dictionary.md) for where to get one. On the X3/X4 a lookup requires Bluetooth to be off (RAM); the X4 Pro has no such limit.
- **Vocabulary list** — save looked-up words (one press, or automatically via **Settings → Reader → Save to Vocabulary**) and browse them in the **Vocabulary** tab of **Clippings**, with the book each came from; open a word to see its definition again. Stored as plain text in `/.crosspoint/vocab.tsv`.
- **Hyphenation toggle** — dictionary hyphenation is back as a Reader setting rather than a build-time constant.
- **File Browser progress column** — right-aligned `X` (finished, ≥90%), `21%` (in progress), or blank (unopened/directory) on every row.
- **Sleep themes** — the sleep screen is now a theme. See [Custom sleep screens](#custom-sleep-screens) below.
- **Build-while-you-read** — a chapter with no layout cache no longer sits behind the "Indexing" popup until the whole chapter is laid out. The layout runs in short slices on the main loop and the first page goes up as soon as it exists (under a second for a novel that is one 650 KB file); page turns during the build show each page as the build reaches it. Shape borrowed from witchhunt-reader's Background-C.
- **Split Long Chapters** — the web uploader's **Optimize EPUB** (Advanced Mode) now cuts any chapter over 8,000 words or 32 KB into several files at a heading or scene break, fixing every link, the OPF and the NCX, so the reader never has to lay out a whole book as one chapter. Books already on the card can be done in place: tick them in the File Manager and press **Optimize Selected**; the original is kept as `name.epub.bak`, and the reading position survives unless chapters were split. Ported from witchhunt-reader / CrossInk (Julia Nguyen).
- **Picture viewer** — tap a picture in a book (touch boards) or bind the **Images** reader action to a button to open the page's pictures full screen. On touch boards it works like a map: drag to pan, pinch or double-tap to zoom, the +/− buttons (bottom right) zoom about the centre, the arrow pad (bottom left) pans a third of a screen per tap when zoomed and steps between pictures at fit size, a swipe at fit size steps between pictures, and the ✕ (top left) closes it. With buttons, Confirm zooms 1× → 2× → 4×; when zoomed the direction keys pan, otherwise they step between the page's pictures. Each view re-decodes the original picture, so zooming shows real detail.
- **Book covers & metadata from the web** — the File Manager's 🖼️ sets a book's cover (saved as `Title.jpg` beside the book, which now wins over the book's own cover everywhere, sleep screen included; dropping one on the card over USB works too) and 🏷️ edits title, authors, series, tags, publisher, language and description inside the EPUB. `scripts/add_epub_thumbnail.py` embeds a small pre-sized thumbnail so first library visits skip decoding full-size covers.
- **Reading Guide Lines** — optional dotted rules under each line or in thirds across the page (Settings → Reader, under Bionic Reading).
- **PDF books** — open a `.pdf` from the file browser and it is converted once, on the device, into a reflowable EPUB beside it (text only; see [docs/pdf.md](./docs/pdf.md)).

## Custom sleep screens

![Six sleep themes: Departures split-flap board, Library card, Reading habit, Reader profile, Year in books and Bedside clock](./docs/images/readme/sleep-themes-strip.png)

The sleep screen is a theme: a small HTML/CSS page laid out for your screen. The device fills it in with your current book, progress and reading stats every time it goes to sleep. Available on every device.

- **Theme store** — open **Settings → Display → Sleep Theme → Get More Themes** on the device (or the **Sleep Themes** page of the web UI), preview a theme and download it. The store has 20-odd themes: a newspaper front page written from tonight's reading, a split-flap departures board, a library checkout card, your streak as moons, a year in books, a reader profile score, the book cover in greys or full screen, a random picture from your `/sleep` folder, the page you were on with a small moon, and more. **Update All** brings installed themes up to date.
- **Built in** — Light, Dark, Stats, Stats (dark) and Cover (full screen) work with no download. Light, Dark and the two Stats screens show your **"If Found"** contact at the bottom if you set one.
- **Make your own** — the [Sleep Theme Bench](https://insiderphd.github.io/katiepoint-sleep-themes/bench/) is a drag-and-drop editor in the browser. Start from any store theme, change it, then save the zip and install it from the web UI. Open a pull request on [katiepoint-sleep-themes](https://github.com/InsiderPhD/katiepoint-sleep-themes) to share it with everyone. [docs/sleep-themes](docs/sleep-themes/README.md) lists everything a theme can show.

If you used the old sleep screen modes, your choice moves to the matching theme the first time you boot.

## Original CrossPoint features (still here)

- EPUB 2 / EPUB 3 parsing and rendering with image support
- Saved reading position
- WiFi book upload, WiFi OTA updates
- KOReader Sync for cross-device reading progress
- Configurable font, layout, and display options
- Screen rotation (all 4 orientations)
- File explorer with nested folders
- Multi-language UI — English, Spanish, French, German, Italian, Portuguese, Russian, Ukrainian, Polish, Swedish, Norwegian, [and more](./USER_GUIDE.md#supported-languages)

See [the user guide](./USER_GUIDE.md) for operating instructions, including the [KOReader Sync quick setup](./USER_GUIDE.md#koreader-sync-quick-setup).

For project scope, see [SCOPE.md](SCOPE.md).

## Installing

Prebuilt firmware is published on the [Releases page](https://github.com/InsiderPhD/crosspoint-reader/releases). Already running KatiePoint? Update over the air via **Settings → Check for updates** (OTA pulls the latest release from this repo; an SD card must be inserted while it stages the image). You can also flash a release `firmware.bin` via Download-from-URL or SD-card recovery. To build from source instead, see [Development](#development) below.

If you want the official **upstream CrossPoint** firmware instead — flashable from a web page with no local toolchain — head to https://xteink.dve.al/. That site can also revert your device to the original Xteink firmware via the "Swap boot partition" controls at https://xteink.dve.al/debug.

## Development

### Prerequisites

* **PlatformIO Core** (`pio`) or **VS Code + PlatformIO IDE**
* Python 3.8+
* USB-C cable for flashing the device
* An Xteink X4, X3, or X4 Pro

### Checking out the code

```
git clone --recursive <your repo URL>

# Or, if you've already cloned without --recursive:
git submodule update --init --recursive
```

### Flashing your device

Connect your device to your computer via USB-C and run:

```sh
# X4 / X3 (ESP32-C3) — the default environment
pio run --target upload

# X4 Pro (ESP32-S3) — a separate binary, not an addition to the C3 image
pio run -e x4pro --target upload

# X4C (ESP32-S3, buttons only) — its own binary as well
pio run -e x4c --target upload
```

The default (`pio run`) build produces a version string like `Dev-KT-v1.2.0-dev+<branch>`, visible on the boot screen and in Settings.

> [!NOTE]
> **One binary per MCU family.** X3 and X4 ship in the same C3 image and the board
> profile is resolved at boot from an I²C fingerprint. The X4 Pro is an ESP32-S3 with
> PSRAM, a GT911 digitizer, a capacitive home pad, a PWM frontlight and native SDMMC —
> `freeink-sdk` hard-errors if devices from two MCU families are selected at once, so
> `[env:x4pro]` unsets the C3 device flags rather than adding to them. The X4 Pro port
> is still in bring-up; expect rough edges.

### Debugging

After flashing, capture serial logs:

```python
python3 -m pip install pyserial colorama matplotlib
```

```sh
# For Linux
python3 scripts/debugging_monitor.py

# For macOS
python3 scripts/debugging_monitor.py /dev/cu.usbmodem2101
```

## Internals

KatiePoint is pretty aggressive about caching data down to the SD card to minimise RAM usage. The ESP32-C3 only has ~380KB of usable RAM and no PSRAM, so we have to be careful — a lot of the firmware's design decisions are downstream of that constraint. (The X4 Pro's S3 has PSRAM, but the code is shared, so it inherits the same discipline.)

### Data caching

The first time chapters of a book are loaded, they're cached to the SD card. Subsequent loads come from the cache. The cache directory is `.crosspoint` on the SD card (the on-disk name is inherited from upstream CrossPoint and unchanged in this fork to preserve reading progress on existing installs). Structure:

```
.crosspoint/
├── epub_12471232/       # Each EPUB is cached to a subdirectory named `epub_<hash>`
│   ├── progress.bin     # Stores reading progress (chapter, page, etc.)
│   ├── cover.bmp        # Book cover image (once generated)
│   ├── book.bin         # Book metadata (title, author, spine, table of contents, etc.)
│   └── sections/        # All chapter data is stored in the sections subdirectory
│       ├── 0.bin        # Chapter data (screen count, all text layout info, etc.)
│       ├── 1.bin        #     files are named by their index in the spine
│       └── ...
│
└── epub_189013891/
```

Deleting `.crosspoint` clears the entire cache. Moving or renaming a book file changes its hash and resets its reading progress.

For more on the internal file structures, see [the file formats document](./docs/file-formats.md).

## Contributing

This is a personal fork — I'm not actively soliciting external contributions here. If you want to contribute to the broader project, the upstream [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader) is the better venue. For more on community principles (inherited from upstream), see [GOVERNANCE.md](GOVERNANCE.md).

---

KatiePoint Reader is **not affiliated with Xteink or any manufacturer of the X4 hardware**.

Built on top of [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader), which itself took a lot of inspiration from [**diy-esp32-epub-reader** by atomic14](https://github.com/atomic14/diy-esp32-epub-reader). Huge thanks to both.
