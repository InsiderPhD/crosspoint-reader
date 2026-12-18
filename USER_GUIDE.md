# KatiePoint User Guide

Welcome to **KatiePoint** — a heavily-customised fork of CrossPoint firmware for the **Xteink X4**, **X3**, and (experimentally) **X4 Pro** e-paper readers. This guide covers the hardware controls, navigation, and reading features of the device.

> [!NOTE]
> KatiePoint has diverged substantially from upstream CrossPoint. If you have used CrossPoint before, the sections on the **[Home Screen](#3-home-screen)**, **[Getting Books onto the Device](#5-getting-books-onto-the-device)**, **[Sync](#10-sync-bookfusion--koreader)**, **[Statistics](#9-statistics)**, and the **[Settings Reference](#12-settings-reference)** are the ones most worth reading. For the full technical changelog, see [CHANGES.md](./CHANGES.md).

## Contents

- [1. Hardware Overview](#1-hardware-overview)
- [2. Power & Startup](#2-power--startup)
- [3. Home Screen](#3-home-screen)
- [4. Reading Mode](#4-reading-mode)
- [5. Getting Books onto the Device](#5-getting-books-onto-the-device)
- [6. Browsing Your Library](#6-browsing-your-library)
- [7. The Reader Menu](#7-the-reader-menu)
- [8. Bookmarks & Clippings](#8-bookmarks--clippings)
- [9. Statistics](#9-statistics)
- [10. Sync (BookFusion & KOReader)](#10-sync-bookfusion--koreader)
- [11. Bluetooth Page Turner](#11-bluetooth-page-turner)
- [12. Settings Reference](#12-settings-reference)
- [13. Sleep Screen](#13-sleep-screen)
- [14. Firmware Updates](#14-firmware-updates)
- [15. Supported Languages](#supported-languages)
- [16. Troubleshooting & Escaping Bootloop](#16-troubleshooting--escaping-bootloop)

---

## 1. Hardware Overview

KatiePoint runs on the **Xteink X4**, **X3**, and **X4 Pro**. Physical controls differ between models, but the *logical* functions are the same — throughout this guide, button names refer to their *logical* role, not a fixed physical position.

### Button Layout (X4)

| Location        | Buttons                                              |
| --------------- | ---------------------------------------------------- |
| **Bottom Edge** | **Back**, **Confirm**, **Left**, **Right** (front buttons — remappable) |
| **Right Side**  | **Up** / **Down** (page turn), **Power**, **Reset**  |

On the **X3**, the **Power** button is on the top-right; the **Up**/**Down** buttons sit on the right edge. On the **X4**, Power is on the right edge above Up/Down.

The four **front buttons** (Back / Confirm / Left / Right) can be reassigned to different physical positions in **Settings → System → Remap Front Buttons**.

### Controls on the X4 Pro *(experimental)*

The X4 Pro has **no front buttons**. It has two side keys, a capacitive **home pad**, and a **touchscreen**, so the four logical front-button roles come from swipes instead:

| Gesture / key   | Logical role                                    |
| --------------- | ----------------------------------------------- |
| **Swipe left**  | **Back**                                        |
| **Swipe right** | **Confirm**                                     |
| **Swipe up**    | **Up** (previous item)                          |
| **Swipe down**  | **Down** (next item)                            |
| **Left side key**  | **Left** in menus, **Page Back** while reading    |
| **Right side key** | **Right** in menus, **Page Forward** while reading |
| **Home pad tap**   | **Home** outside the reading page (including the reader's own menus); a configurable action while reading |
| **Home pad double tap** | A configurable action while reading (default: reader menu) |
| **Home pad hold**  | Opens the reader menu while reading              |
| **Screen tap**     | Selects / activates what you tap outside the readers; a tap-zone action while reading |

Because every other slot is remappable, the **home-pad hold is hard-wired to the reader menu** — that guarantees the menu (and its **Go Home** row) is always reachable, so a stray remap can never strand you inside a book.

**Remap Front Buttons** and **Front Button Follows Orientation** are hidden on this device (there are no front buttons to remap), and see **[Full Touch](#full-touch-x4-pro)** for tap-to-select navigation.

The X4 Pro is a **separate firmware binary** (`pio run -e x4pro`) — it is an ESP32-S3, not the ESP32-C3 the X4/X3 image is built for. The port is still in bring-up; expect rough edges.

### Taking a Screenshot

- Press **Power + Down** at the same time to save a screenshot to `screenshots/` on the SD card.
- Or, while reading, open the **[Reader Menu](#7-the-reader-menu)** and choose **Take Screenshot**.
- You can also bind **Screenshot** to any reader button (see **[Reader Controls](#reader-tab)**).

---

## 2. Power & Startup

### Power On / Off

- **Turn on/off:** press and hold **Power** for about half a second.
- You can configure what a **short** Power press does while reading (page turn, sleep, sync, bookmark, and more) in **[Reader Controls](#reader-tab)**. When a short press is repurposed, turning the device *off* requires a long press.
- **Waking from sleep:** a short Power press wakes the device — there's no hold-to-wake delay.
- **Reboot / recover:** press and release **Reset**, then quickly press and hold **Power** for a few seconds.

### First Launch

On first boot you land on the **[Home Screen](#3-home-screen)**. On later restarts, KatiePoint automatically reopens the last book you were reading.

---

## 3. Home Screen

The Home screen is the main hub. Its layout depends on the **UI Theme** (Settings → Display → UI Theme):

| Theme | Home layout |
|-------|-------------|
| **Classic** | Original KatiePoint look; one recent-book tile plus the menu. |
| **Lyra** | Rounded elements and menu icons; one recent-book tile. |
| **Lyra Extended** | Like Lyra, but shows the **3** most recent books instead of 1. |
| **Bookshelf** | Inspired by KOReader's Bookshelf plugin and Apple Books: a **Continue Reading** card (large cover, title, author, the start of the book's description, progress) above a shelf of **6** books: your most recent ones first, and when fewer than six remain (a fresh card, or after **Shelve Book**) the rest of the shelf is filled with books from your library — the same ones each visit, never one you have shelved, and each opening a book replaces it with a real recent. **Pin to Shelf** (in any book menu) keeps a book at the left end of the shelf whatever you read next, marked with a small ribbon; **Unpin from Shelf** lets it go, and shelving or deleting a pinned book unpins it. Some stand face-out, some spine-out (books without a cover, including library books never opened on the device, always stand spine-out). **Library** sits at the end of the shelf as a stack of books lying flat; the rest of the menu is a grid of large buttons (2×2, or one row in landscape). Moving along the shelf changes which book the card shows; **Up/Down** move between the shelf and the button rows, **Left/Right** step through items in order. |
| **Licorice** | A desk-calendar home. At the top, a large clock (it follows **Clock Format** and ticks over each minute) with the date. Below it, one long card — **This month** (one square per day from the 1st, filled on days you read, today ringed, days still to come dotted) beside **Today** (a ring that fills as you read towards your **Daily Goal**, Settings → Statistics, with your streak underneath); select or tap the card to open **Statistics**. Then a **folder** of square buttons (Library, Browse Files, File Transfer, Settings) beside a **random clipping** from your highlights (from `My Clippings.txt`), picked afresh each time you come back to Home. Along the bottom, the book you are reading: its cover, title, author, progress and reading time. **Up/Down/Left/Right** move around the screen as it is laid out; there is no button-hint bar on this screen. The clock and the month need the date, so on a device that has not synced the time yet they stay blank. |

### Recent-book tile

Shows your most recently opened book(s) with cover, title, author, and progress.

- **Confirm** on a tile → open that book.
- **Long-press Confirm** on a tile → open the **Book Options** popup (an inline modal): *Book Info, Mark as Read, Remove from Recents, Delete from Device* — plus *Reset Progress, Delete Book Cache* and *Regenerate Cover* when **Developer Mode** is on. This does not navigate away from Home.

<img src="docs/images/user-guide/home-book-options.png" alt="Home screen with the Book Options popup open on a recent-book tile" width="300">

### Library cover grid

Opened from **Library** in the home menu, on every theme. A 3-column paginated grid of every book on the card. Cover thumbnails are cached to the SD card. Selecting a book opens it; long-pressing **Confirm** opens the same Book Options popup as the recent tile.

<p>
<img src="docs/images/user-guide/library-grid.png" alt="Library cover grid showing book covers with titles, authors, and progress" width="300">
<img src="docs/images/user-guide/library-book-options.png" alt="Book Options popup opened from the Library cover grid" width="300">
</p>

### Home menu

The menu (shown at the bottom, or as icons in Lyra themes) contains:

- **Library** — the cover grid of every book on the card (see **[Library cover grid](#library-cover-grid)**).
- **Browse Files** — the file/folder browser (see **[Browsing Your Library](#6-browsing-your-library)**).
- **File Transfer** — get books onto the device (see **[Getting Books onto the Device](#5-getting-books-onto-the-device)**).
- **Statistics** — your reading statistics (see **[Statistics](#9-statistics)**).
- **Settings** — device configuration (see **[Settings Reference](#12-settings-reference)**).

**Navigate:** use **Left/Up** and **Right/Down** (or the side **Up/Down** buttons) to move the cursor; **Confirm** to select.

---

## 4. Reading Mode

Once a book is open, the buttons change to reading functions.

### Page Turning

| Action            | Buttons                          |
| ----------------- | -------------------------------- |
| **Previous Page** | **Left** *or* side **Up**        |
| **Next Page**     | **Right** *or* side **Down**     |

A short Power press syncs your reading position by default. Set **Short Power Button** to **Page Turn** in **Reader Controls** and it turns the page instead.

### Chapter Navigation

- **Next chapter:** press and *hold* **Right** (or side **Down**) briefly, then release.
- **Previous chapter:** press and *hold* **Left** (or side **Up**) briefly, then release.

This behaviour is configurable. By default long-press skips chapters; you can change long-press to *scroll a page* instead, and every reader button's short- and long-press action can be reassigned — see **[Reader Controls](#reader-tab)**.

### System Navigation

- **Return Home:** press **Back**.
- **Return to Browse Files:** press and *hold* **Back**.
- **Reader Menu:** press **Confirm** (see **[The Reader Menu](#7-the-reader-menu)**).

### Touch controls while reading *(X4 Pro)*

The screen is split into **left / middle / right thirds**. Each third has a **tap** action and a **hold** action, and the capacitive home pad has a **tap** and a **double tap** — all bindable in **Settings → Reader → Reader Controls**, from the same action list the physical buttons use.

Defaults:

| Gesture | Action |
| ------- | ------ |
| **Tap left** | Previous page |
| **Tap middle** | Open reader menu |
| **Tap right** | Next page |
| **Hold** | Look Up & Highlight — tap a word to look it up, drag across words to clip (see **Hold Action** below) |
| **Home pad, tap** | Add bookmark |
| **Home pad, double tap** | Open reader menu |
| **Home pad, hold** | Open reader menu *(fixed — see [Hardware Overview](#controls-on-the-x4-pro-experimental))* |

**Hold Action** (in **Reader Controls**, under **Tap zones**) chooses what a touch-and-hold on the page does:

| Hold Action | A hold does |
| ----------- | ----------- |
| **Shortcut** | The **hold** action bound to that third of the screen. The three hold rows are only listed in this mode. |
| **Dictionary** | Looks up the word under your finger when you lift it. Keep the finger down and slide to another word to look up the whole phrase instead. |
| **Highlight** | Starts a clipping at the word under your finger. Keep the finger down and slide to the last word, then lift, to save that passage; lift without sliding and the word stays marked, ready for a tap on the last word (see [Bookmarks & Clippings](#8-bookmarks--clippings)). |
| **Select Text** | Selects the word under your finger; keep the finger down and slide to select more. When you lift, the selection stays with a handle at each end and a small toolbar: **Look Up** (shown only when a dictionary is chosen) and **Clip**. Drag either handle to change the selection, tap **Clip** to save it as a clipping (no dictionary needed) or **Look Up** to look it up. Hold another word to start again there; tap anywhere off the selection, or **Back**, to cancel. The selection stays on the visible page. |
| **Look Up & Highlight** *(default)* | A **tap** on a word looks it up straight away. **Touch a word and drag** to the last word you want, then lift, to save a clipping; no hold needed (holding a word and dragging works too, as in **Highlight**). Because a drag across the page is a clipping, plain swipes are switched off in this mode: turn pages with a tap or the side keys. Swipes in from a screen edge (**Gestures**, Back among them) always work, even when they start on a word near the margin. Taps on blank space, a margin or a picture still do what that tap zone is set to, and so does every tap until a dictionary is chosen. The side keys turn pages as usual. |

In **Dictionary**, **Highlight**, **Select Text** and **Look Up & Highlight** a hold on a margin, a picture or the gap between paragraphs does nothing, and the per-zone hold actions are switched off (your choices are kept and come back when you return to **Shortcut**). Dictionary still needs a dictionary to be chosen first. XTC books have no selectable words, so a hold does nothing there in these modes.

While a double-tap action is bound, a single tap waits about a third of a second to rule out a second tap; bind the double tap to **None** to make the single tap instant. A **leftward swipe does nothing** on the reading page — it used to open the menu and was too easy to trigger by accident; use the action bar's **Confirm** button (bindable as the Confirm row) or the middle tap zone instead.

### On-screen button hints

KatiePoint can draw small labels next to each physical button while reading, so you always know what each press does. Enable via **Settings → Reader → Show Button Hints** or the **Button Hints** reader-menu action. Hint modes: **None**, **Short Press**, **Long Press**, **Front Only (Short)**, **Front Only (Long)**. Hints are X3/X4-aware and never overlap page text.

<img src="docs/images/user-guide/reading-button-hints.png" alt="Reading a book with on-screen button hints along the side and bottom edges" width="300">

### Auto-Turn

Automatically turns the page on a timer. Set via the reader menu (**Auto Page Turn**): **Off**, **Auto**, or a fixed interval (60s / 50s / 40s / 35s / 30s / 25s / 20s). **Auto** uses your calibrated reading speed and shows the estimate inline, e.g. `Auto (~45s)`; if no speed has been measured yet, Auto behaves as Off.

### Dictionary Lookup

Look up a word without leaving the page, using an offline **StarDict** dictionary on the SD card. Nothing ships with the firmware — you add the dictionary yourself; see **[docs/dictionary.md](docs/dictionary.md)** for where to get one and the exact folder layout.

Setup, once:

1. Copy a dictionary folder to `/dictionaries/` on the SD card, e.g. `/dictionaries/webster/webster.idx` plus `webster.dict.dz`. (`/.dictionaries/` works too, and stays out of the file browser.)
2. **Settings → Reader → Dictionary** and pick it. The row only appears once at least one usable dictionary exists.

To look a word up, open the reader menu and choose **Look Up**, or bind **Look Up** to any button, tap zone or hold in **Reader Controls**. One word on the page is highlighted:

| Action | Buttons |
| ------ | ------- |
| **Previous / next word** | **Left** / **Right** |
| **Previous / next line** | side **Up** / **Down** |
| **Look up the word** | **Confirm** |
| **Look up a phrase** | hold **Confirm** on its first word, move to its last word, **Confirm** |
| **Back to reading** | **Back** (with a phrase started: drops the phrase first) |

On the X4 Pro you can also tap a word to highlight it, tap it again to look it up, or hold on it to do both at once; for a phrase, tap its first word and then drag from that word to the last one. In the definition screen, **Left**/**Right** (or side **Up**/**Down**) page through a long entry. Press **Confirm** to select a word *inside* the definition and **Confirm** again to look that up too (on the X4 Pro, hold on the word); **Back** steps back through the definitions you came through, and holding **Confirm** for a second closes them all and returns to the page. Up to 16 nested lookups are remembered.

Two things that look like faults but are not:

- **The first lookup on a new dictionary shows "Indexing dictionary…"** for a few seconds while it builds small `.qidx`/`.sidx` sidecar files next to the dictionary. Once only. They are safe to delete at any time — they just get rebuilt.
- **On the X3 and X4, Bluetooth must be off.** A lookup needs a large contiguous block of RAM that the BLE stack is holding, so the reader refuses with *"Turn off Bluetooth to look up words"* rather than failing halfway. Toggle the remote off from the reader menu, look the word up, and turn it back on. The X4 Pro has no such restriction.

A phrase (up to eight words on the page) is looked up as written, so dictionary entries with spaces in them — idioms, phrasal verbs, compound terms — can be found. If the whole phrase is not an entry, its leading words are tried, longest first (`gave up the` → `gave up` → `gave`); the heading of the definition shows which form matched.

If a word is not found as written, the lookup automatically retries the dictionary's own synonyms (`oxen` → `ox`) and then common word endings (`dogs` → `dog`, `running` → `run`) before reporting a miss. French elisions are dropped too (`l'histoire` → `histoire`, `qu’après` → `après`), and so are brackets and guillemets around the word (`「読む」`, `«mot»`).

### Bionic Reading

An optional mode that bolds the leading portion of each word to guide the eye. Toggle it in **Settings → Reader → Bionic Reading**, or bind **Bionic** to a reader button. Changing it re-lays out the text, so cached pages regenerate the first time you open a book afterwards.

Off (left) vs. on (right):

<p>
<img src="docs/images/user-guide/bionic-reading-off.png" alt="A page of text with Bionic Reading off — uniform text weight" width="300">
<img src="docs/images/user-guide/bionic-reading-on.png" alt="The same page with Bionic Reading on — the leading portion of each word is bolded" width="300">
</p>

---

## 5. Getting Books onto the Device

KatiePoint reads **`.epub`**, **`.txt`**, and **`.xtc`** files. There are several ways to load them.

### SD card (offline)

Insert the SD card into a computer and copy files anywhere on it. KatiePoint scans the whole card. When you add files this way, the file browser sees them immediately; the Library cover grid may need a rescan (**Settings → Developer → Recache Library**, with Developer Mode on).

### File Transfer menu

**Home → File Transfer** offers these wireless options:

1. **Join Network** — connects to your WiFi and hosts a web upload server. Open the shown URL in a browser on the same network to drag-and-drop books (and manage files / fonts / settings). See the [webserver docs](./docs/webserver.md).

   <img src="docs/images/user-guide/web-file-manager.png" alt="The device's web File Manager page in a browser, showing folders and EPUBs with upload, new-folder, and delete actions" width="600">
2. **Calibre Wireless** — receive books sent from Calibre's *Send to device*. Install the [crosspoint_reader Calibre plugin](https://github.com/crosspoint-reader/calibre-plugins/releases) (Preferences → Plugins → Load plugin from file), then on the device choose *Calibre Wireless* and join a network. Your computer must be on the same WiFi.
3. **Create Hotspot** — the device becomes its own access point when no shared WiFi is available; join it from your computer, then use the web uploader.
4. **BookFusion Library** — browse and download from your linked [BookFusion](https://www.bookfusion.com/) cloud library (see **[Sync](#10-sync-bookfusion--koreader)** for account linking).
5. **OPDS Browser** — browse and download from your OPDS catalogues. *Only shown once an OPDS server is added* (see below).
6. **Plugins** *(X4 Pro / X4C)* — catalogs from plugins on the SD card. *Only shown once a plugin with an on-device screen is installed* (see below).
7. **Sync Books** — sync the reading position of every book on the card with your KOReader / CrossPoint Sync server in one pass. *Only shown once a KOReader Sync account is set up* (see **[Sync Books](#sync-books-and-sync-book)**).

### OPDS Browser

If you run an OPDS catalogue (e.g. Calibre Content Server), add it in **Settings → System → OPDS Browser → Add Server** (for Calibre Content Server, append `/opds` to the URL). Up to eight catalogues can be saved, each with its own name, login and up to two custom headers (`Name: Value`, e.g. a Cloudflare Access token); open one to edit it or delete it. Books land in the SD root unless you set a **Default Download Folder** on that screen (e.g. `Books/OPDS`, created on first download), and each catalogue can override it with its own **Download Folder** (`/` forces the SD root). Only HTTP **Basic** auth is supported — if using Calibre with auth, switch it from Digest to Basic. Once one is added, **OPDS Browser** appears in **Home → File Transfer**; with more than one, it first asks which to open.

The catalogues are kept in `/.crosspoint/opds.json` (passwords obfuscated with the device key), the same file upstream CrossPoint and CrossInk use, so they carry over when you swap firmware on the same device. A server set up on an older KatiePoint version moves there automatically. The web interface's **Settings** page can also add, edit and delete OPDS servers and saved WiFi networks (passwords are never shown, only replaced).

A catalogue's login and headers are only sent to that catalogue's own site: if it redirects elsewhere (another host, or from `http://` to `https://`), the credentials stay behind. Both Atom (OPDS 1) and OPDS 2 (JSON) catalogues work: OPDS 2 navigation, facets (with their book counts), groups (a few books plus a row for the full list) and publications that link to a detail document are all browsable. Only plain EPUB downloads are supported; DRM-protected (LCP) and buy-only titles are not listed. Selecting a book first shows its title, author and description (the first ~1.5 KB, scroll with Up/Down); **Download** fetches it, **Back** returns to the list. When a catalogue fails to load, the screen says why: *Check username and password*, *Server redirected. Try its https:// URL* (the redirect target asked for a login it was not given), *Server error, try again later*, or *Can't reach server*.

### Download from URL

**Settings → Developer → Download from URL** (Developer Mode) fetches a file (e.g. a `firmware.bin` or an EPUB) directly to the SD card by URL.

> [!TIP]
> Large, image-heavy EPUBs (10 MB+) can be slow to convert and use a lot of memory. When downloading such a book from BookFusion you'll get a size warning first. For faster covers/thumbnails, pre-optimise EPUBs with a converter such as [epub-to-xtc-converter](https://github.com/bigbag/epub-to-xtc-converter).

> If a BookFusion download fails, the screen says why (no connection, a rejected or expired link, a dropped transfer, a full SD card, …). A transfer that was cut off keeps what it got in a `.part` file next to where the book will go; selecting the same book again continues from there when the server allows it (BookFusion's own download endpoint does not, so those restart from the beginning).

---

### Plugins *(X4 Pro / X4C)*

Plugins are folders on the SD card (`/plugins/<name>/` or `/.crosspoint/plugins/<name>/`) that add a service without a firmware change: a JSON or OPDS-style catalog with its own sign-in, a plugin store, or browser-side tools that run on the device's web pages. They need the extra memory of the X4 Pro and X4C, so the X3/X4 do not offer them; the built-in OPDS, BookFusion and dictionary features work the same on every device.

- **Turning plugins on:** **Settings → System → Enable Plugins** is the master switch. It is off on a fresh install and turns itself on after an update when plugin folders are already on the card. Off hides every plugin (on the reader and in the browser) without deleting anything.
- **On the reader:** **Settings → System → Plugins** lists every installed plugin and opens the ones with a device screen (browse, sign in, download to SD). Opening a browser-only plugin shows its description and its `README.md` as scrollable usage instructions instead (Up/Down or swipe to scroll). Once one is installed, **Plugins** also appears in **Home → File Transfer**.
- **In the browser:** join a network, then open the **Plugins** tab of the device's web pages. Browser plugins (and the plugin store) run there. `http://<device>/plugins-run` is a headless version of that tab: it loads every plugin with its UI hidden so that jobs queued by an external app or script keep running while the page stays open.
- **Getting plugins:** the first row of **Settings → System → Plugins** is **Plugin Hub** until it is installed. Open it to download the Hub over Wi-Fi; after that the Hub is a plugin in the list, and its **Community Plugins** catalog installs and updates the others. The **Plugins** tab in the browser has an **Install Plugin Hub** button that does the same. If you don't want the Hub, hold Confirm on its row to hide it.
- **Details before download:** catalogs that describe their items (plugin stores do) show a Details screen when you pick one: author, version, whether it is installed or has an update, and a description. Confirm there downloads or installs it; Back returns to the list.
- **Plugins that react to reading:** a plugin can ask to be told when a book opens or closes, about your reading sessions, about downloads, and when the device sleeps (for example to sync progress or fetch a fresh sleep image). The plugin list says under each plugin what it receives. Delivery happens the next time WiFi connects, or briefly at sleep (only with at least 20% battery and a saved network).
- **Uninstall:** hold Confirm for a second on a plugin in the list (or long-press its row on the X4 Pro) and confirm. The plugin's folder, with its settings and sign-in, is deleted from the SD card.
- Plugins for services the firmware already has built in (BookFusion, dictionaries) are ignored, and the Plugin Hub does not offer them on the reader. Use the native features instead. Plugins for protected (DRM) books are not supported.
- Plugins and the manifest format are documented in [docs/sd-plugins.md](docs/sd-plugins.md).

## 6. Browsing Your Library

### Browse Files

A file/folder browser over the SD card.

- **Navigate:** **Left/Up** and **Right/Down** move the cursor; long-press to jump a full page.
- **Open:** **Confirm** opens a folder or reads a book.
- **Book Options:** hold **Confirm** on a *book* row to open its **Book Options** popup — *Book Info, Mark as Read, Reset Progress, Remove from Recents, Delete from Device*, plus *Delete Clippings* when that book has clippings and *Delete Book Cache* in Developer Mode.
- **Delete:** hold and release **Confirm** on a *folder* or non-book file to delete it (with a confirm/cancel prompt). Books are deleted from the Book Options popup instead.
- **Progress column:** each row shows a right-aligned marker — `X` (finished, ≥90%), a percentage like `21%` (in progress), or blank (unopened / directory).
- A **`& `** prefix marks books linked to your BookFusion account.
- *(X4 Pro)* A long **hold on a book row** opens the same Book Options popup; a hold on a folder starts the delete prompt.
- *(X4 Pro)* **Swipe a file row to the left** to reveal a **Delete** button; tap it, then confirm, to delete the file. A tap anywhere else, Back, or a page swipe hides the button again. Folders do not get one. The same swipe works on book rows in the Tags/Authors/Series lists and on bookmarks in the reader's Bookmarks list.

<img src="docs/images/user-guide/browse-files.png" alt="Browse Files list showing books with right-aligned progress percentages and the Sort tab" width="300">

### Folder views

**Settings → Display → Folder View** changes how Browse Files is organised:

| View | Behaviour |
|------|-----------|
| **Folders** (default) | Real SD-card directory structure. |
| **Tags** | Groups books by tag (from BookFusion / metadata). |
| **Authors** | Groups books by author. |
| **Series** | Groups books by series. |

Tags / Authors / Series present a list of groups; open a group to see its books.

### Sorting

Lists (Library, Recent Books, File Browser) are sortable. **Short-press Power** opens the **Sort Menu**; the chosen mode persists across reboots. Modes include: Name A–Z / Z–A, Author A–Z / Z–A, Recently / Least-recently opened, Most / Least read, Newest / Oldest on device, Date added, **BookFusion first / last**, and **Tag A–Z / Z–A**.

<img src="docs/images/user-guide/sort-menu.png" alt="Sort menu listing all sort modes with Most read selected" width="300">

---

## 7. The Reader Menu

Press **Confirm** while reading to open the reader menu.

<img src="docs/images/user-guide/reader-menu.png" alt="Reader menu showing chapter position, time-left estimate, and the list of actions" width="300">

At the top the menu shows the book title, the **current chapter title** under it, and a **two-line summary** of where you are:

- **Line 1** — your calibrated reading speed (e.g. `24s/pg`), chapter position and time left (`Ch 4/18 12m`), and book progress with time left (`Book 37% 5h20m`).
- **Line 2** — the clock and date (once the clock has been set), a warning if **Progress Autosync** is on but couldn't reach the network this boot, and today's reading time against your daily goal (e.g. `17m / 15m`).

Available actions:

| Action | What it does |
|--------|--------------|
| **Select Chapter** | Table of contents — jump to any chapter. |
| **Footnotes** | *(shown only when the page has footnotes)* Pick a footnote on the page and jump to it (see [Footnotes](#footnotes)). |
| **Orientation** | Cycles orientation in place (Portrait / Landscape CW / Inverted / Landscape CCW). |
| **Show Button Hints** | Cycles the on-screen button-hint mode in place. |
| **Dark Mode** | Toggles light-on-dark reading in place. |
| **Frontlight Brightness / Warmth** | *(frontlight devices only)* Adjusts the light in place, without leaving the page. |
| **Font & Layout Preview** | Live split-screen font/layout editor. |
| **Book Settings** | The same editor for this book only: any row you change (font, size, spacing, margins, alignment, indent, bionic, anti-aliasing, hyphenation, images, image grayscale) is saved with the book and marked `*`; everything else keeps following the global settings. **Use Global Settings** at the end of the list clears them. The row shows **Custom** while the book has its own settings. Dark Mode and Orientation stay device-wide. |
| **Reader Controls** | Rebind per-button, per-tap-zone and home-pad reader actions. |
| **Auto Page Turn** | Set the auto-turn interval (see **[Auto-Turn](#auto-turn)**). |
| **Go to %** | Jump to a position by percentage. |
| **Go to Page** | *(shown only when the book includes a page list)* Jump to a page number of the print edition, as numbered by the publisher. Lands on the screen where the paragraph containing that page break starts. |
| **Bookmarks** | *(hideable)* View and jump to saved bookmarks. |
| **Create Bookmark** | *(hideable)* Bookmark the current page. |
| **Save Clipping** | *(hideable)* Save a text clipping/highlight from the current page. |
| **View Clippings** | *(hideable)* Browse saved clippings for this book. |
| **Look Up** | *(shown when a dictionary is selected)* Look up a word on this page — see **[Dictionary Lookup](#dictionary-lookup)**. |
| **Take Screenshot** | *(Developer Mode only)* Save the current screen to `screenshots/`. |
| **Bluetooth Remote** | *(shown when a remote is paired)* Turn the BLE page turner on/off — see **[Bluetooth Page Turner](#11-bluetooth-page-turner)**. |
| **Show page as QR** | Show the current page as a QR code. |
| **Progress Autosync** | *(shown when this book has a sync backend)* Cycles Off / Every Chapter / Every 5% / On Exit. |
| **Sync: Push / Pull** | *(shown when this book has a sync backend)* Labelled for the backend that actually handles it — **Push to BookFusion**, **Pull from KOReader**, and so on. |
| **Delete Book Cache** | *(Developer Mode only)* Clear this book's cached layout (forces a re-parse). |
| **Go Home** | Close the book and return to the Home screen. |

Rows marked *in place* cycle their value without closing the menu. Rows marked *hideable* — along with **Bluetooth Remote** and the sync rows — can be turned off in **Settings → Reader** if you drive those functions from buttons instead.

> [!NOTE]
> **Reading Speed** and **Mark as Read** are no longer menu rows. Your reading speed is shown in the summary line above; marking a book finished is done with **Mark as Read** in the **Book Options** popup. **Book Info** has likewise moved out of the reader menu — open it from the book's entry in the file browser or Library.

### Book Info panel

**Book Info** shows the open book's full metadata: series & number, bookshelf, categories, lists, publisher, published date, tags, rating, language, and the full description (or "No description available"). Series/shelf/tags/rating/description are populated for books synced from BookFusion.

<img src="docs/images/user-guide/book-info.png" alt="Book Info panel with cover, author, lists, publisher, progress, and full description" width="300">

### Footnotes

**Settings → Reader → Footnotes** chooses how footnotes appear:

- **On page** — footnote text is rendered at the bottom of the referencing page, beneath a horizontal rule. Layout reserves space so it never overlaps the body text.
- **In menu** — footnotes are collected into the reader menu instead.

**Jumping to a footnote** works the same in both modes. Choose **Footnotes** in the reader menu, or bind the **Footnotes** action to a button in Reader Controls:

- If the page has one footnote, the reader goes straight to it.
- If it has several, the first reference marker on the page is highlighted. **Left/Right** (or the side buttons, or a page-turn remote) move the highlight from marker to marker, **Confirm** (or a short press of Power) opens the highlighted footnote, and **Back** puts the page back as it was. On the X4 Pro, tap a marker to open it; a tap anywhere else cancels.
- On a page where a marker could not be matched to its footnote (for example the tail of a long note carried over from the previous page), the footnote list opens instead.

While you are reading a footnote the bottom of the screen shows **Back to Page**: press **Back** to return to the page you came from. Following a link inside a footnote stacks up to three levels deep, and Back unwinds them one at a time.

---

## 8. Bookmarks & Clippings

- **Bookmarks** mark a page so you can jump back to it. Add one with the reader menu's **Add Bookmark** (or bind **Bookmark** to a button / long-press / short-Power). View and jump via **Bookmarks**.
- **Clippings** save passages of text from a book. Use **Save Clipping** while reading, then **View Clippings** to review them. Clippings are text-only.

When saving a clipping you pick the start and end lines directly on the page — the selected passage is shown highlighted:

<img src="docs/images/user-guide/save-clipping.png" alt="Save Clipping line-selection view with the chosen passage highlighted on the page" width="300">

### Clipping limit and exports

Each book can hold up to **64 clippings** on the device. Every clipping you save is *also* appended to **`My Clippings.txt`** in the root of the SD card (the same Kindle-style format), and the device never deletes or trims that file — it is your permanent export.

When a book shows **"Clipping limit reached."**, free up its slots and start again — your text is already safe in `My Clippings.txt`:

- **Delete one clipping**: in **View Clippings**, select it and **hold Confirm** for about a second.
- **Delete all of a book's clippings**: long-press the book in the file browser and choose **Delete Clippings** from the Book Options menu (the entry only appears for books that have clippings).

Neither action touches `My Clippings.txt`, so copy it off the SD card whenever you want a backup of everything you've highlighted.

---

## 9. Statistics

Open from **Home → Statistics**. Tracks sessions across `.epub`, `.txt`, and `.xtc`. Metrics include **Reading Time, Pages Read, Books Finished, Sessions, Average Session, Reading Speed,** and **In Progress**. Books at **≥90%** count as finished.

Statistics opens on a list of sections — **Overview** (streaks, daily goal, totals, and a reading profile), **Books**, **Week**, **Month** (a calendar heat-map of reading time per day), **Rhythm**, **Sessions**, **Year** and **Library**. Open one with **Confirm**; **Back** returns to the list.

**Month** and **Year** let you explore your history:

- **Month** has a cursor on one day; the header shows that day's date and reading time. **Left/Right** move a day, **Up/Down** a week, and holding a button keeps moving. Moving past the start or end of the month turns the calendar. **Confirm** lists the books you read that day.
- **Year** shows one year's months as bars, with your total, days read and best month. **Left/Right** move between months (on into the next or previous year), **Up/Down** change the year, and the selected month's time and reading days are shown above the chart. **Confirm** opens that month's calendar; **Back** from there returns to Year.
- The month or year is shown at the top between **‹ ›** arrows. On the X4 Pro, tap an arrow (or swipe up or down) for the next or previous month or year, and tap a day or a bar to select it, then again to open it.

The **Library** section shows how many books you finished this month and this year, and your five most-read authors and tags by reading time (with the number of books behind each). Authors and tags come from the Library, so open the Library once after adding books; a book you have read but since deleted from the card is not listed there.

The **Rhythm** section shows the last 13 weeks as a dot per day (larger and darker for 1, 15 and 30+ minutes, with today ringed), the same weeks as weekly reading-time bars against their average, and how many days you read in each of the last 12 months.


<p>
<img src="docs/images/user-guide/stats-overview.png" alt="Statistics Overview tab with streak, daily goal, totals, and reading profile scores" width="300">
<img src="docs/images/user-guide/stats-month.png" alt="Statistics Month tab showing a calendar heat-map of daily reading time" width="300">
</p>

### Configuring statistics (Settings → Statistics)

- **Daily Reading Goal** — 5 / 10 / 15 / 30 / 60 min.
- **Minimum Session Length** — the shortest activity (1 / 3 / 5 min) that counts as a session.
- **Set Date** / **Time Zone** / **Daylight Saving** — keep timestamps and streaks accurate. Pick a city for automatic daylight saving, or a fixed `UTC±HH:MM` offset; Daylight Saving can also be forced On or Off. The same zone drives the status-bar clock, dates, daily goals and frontlight schedules.
- **Export Statistics / Import Statistics / Export to StoryGraph** — back up or move your stats.
- **"If Found" contact** — a contact string (e.g. a phone number) that sleep themes can show (`device.contact`).

<img src="docs/images/user-guide/settings-stats.png" alt="Settings Statistics tab with daily goal, session length, sleep-screen stat slots, and export options" width="300">

### Reading stats on the sleep screen

**Settings → Statistics → Track Reading Stats** (on by default) is the master switch. Off, no reading session is recorded, nothing is pushed to Hardcover, and the Dashboard theme's stats and the reader menu's daily-goal line are hidden. Existing history is kept and still viewable under Statistics. Note that a book finished while tracking is off is not marked as finished.

To show stats while the device sleeps, pick a sleep theme that shows them (streak, year in books, reading rhythm, reader profile, stats overlay and more) — see **[Sleep Screen](#13-sleep-screen)**.

---

## 10. Sync (BookFusion & KOReader)

KatiePoint supports two independent progress-sync systems.

### BookFusion

Links your [BookFusion](https://www.bookfusion.com/) cloud account.

1. **Settings → System → BookFusion Sync** → link your account with the on-screen **device code** (OAuth).
2. Browse your cloud library from **Home → File Transfer → BookFusion Library**, filtered by category (Currently Reading / Favorites / Plan to Read / Completed / All Books) or by your own bookshelves, and **download** EPUBs and PDFs straight to the SD card. A tick marks books already on the device. A PDF is converted to an EPUB beside it the first time you open it (text only, see [PDF books](docs/pdf.md)); its reading position is not synced with BookFusion, since BookFusion keeps PDF positions as pages. Audio books are struck through and can't be downloaded.

   <p>
   <img src="docs/images/user-guide/bookfusion-shelves.png" alt="BookFusion library browser listing categories and bookshelves" width="300">
   <img src="docs/images/user-guide/bookfusion-plan-to-read.png" alt="Plan to Read shelf with downloaded books ticked and others available to download" width="300">
   </p>

   And here's what browsing and downloading from the BookFusion library looks like:

   <img src="docs/images/user-guide/bookfusion-demo.gif" alt="Animated demo of browsing the BookFusion library and downloading a book on the device" width="300">

3. **Sync progress & reading time** bidirectionally: **long-press Confirm** while reading (or the reader menu's **Sync** entries).

   <img src="docs/images/user-guide/bookfusion-push-progress.png" alt="BookFusion Push Local Progress confirmation showing position and reading time synced" width="300">

BookFusion also pulls rich metadata (series, bookshelf, tags, rating, lists, description) into the **[Book Info](#book-info-panel)** panel, adds **BookFusion first/last** and **Tag A–Z/Z–A** sort modes, and marks synced books with a **`& `** prefix in all list views. Book covers for BookFusion books always come from the API image (not the EPUB).

### KOReader Sync Quick Setup

KatiePoint syncs reading position with KOReader-compatible sync servers, and interoperates with KOReader apps/devices using the same server and credentials.

#### Option A: Free Public Server (`sync.koreader.rocks`)

1. Register a user once (only if you don't already have KOReader Sync credentials):

```bash
USERNAME="user"
PASSWORD="pass"
PASSWORD_MD5="$(printf '%s' "$PASSWORD" | openssl md5 | awk '{print $2}')"

curl -i "https://sync.koreader.rocks/users/create" \
  -H "Accept: application/vnd.koreader.v1+json" \
  -H "Content-Type: application/json" \
  --data "{\"username\":\"$USERNAME\",\"password\":\"$PASSWORD_MD5\"}"
```

An `HTTP 402` with `{"code":2002,"message":"Username is already registered."}` means the name is taken — pick another or use that account.

2. On each KatiePoint device: **Settings → System → KOReader Sync**.
   - Set **Username** and **Password** (enter the *plain* password; KatiePoint computes MD5 internally). Use the same values on every device.
   - Set **Sync Server URL** to `https://sync.koreader.rocks`, or leave it empty (same default).
   - Run **Authenticate**.

3. While reading, open the reader menu → **Sync**. Choose **Apply Remote** to jump to the remote position, or **Upload Local** to push your current progress.

#### Option B: Self-Hosted Server (Docker Compose)

1. Start a sync server:

```bash
mkdir -p kosync-quickstart && cd kosync-quickstart

cat > compose.yaml <<'YAML'
services:
  kosync:
    image: koreader/kosync:latest
    ports:
      - "7200:7200"
      - "17200:17200"
    volumes:
      - ./data/redis:/var/lib/redis
    environment:
      - ENABLE_USER_REGISTRATION=true
    restart: unless-stopped
YAML

docker compose up -d   # or: podman compose up -d
```

> [!NOTE]
> `ENABLE_USER_REGISTRATION=true` is convenient for first setup. Set it to `false` afterwards to avoid unexpected registrations.

2. Verify: `curl -H "Accept: application/vnd.koreader.v1+json" "http://<server-ip>:17200/healthcheck"` → `{"state":"OK"}`.

3. Register a user (KatiePoint authenticates with the MD5 of the password):

> [!WARNING]
> Sending a reusable MD5-derived password over plain HTTP is insecure. Create unique sync-only credentials — don't reuse your main password. Prefer the HTTPS listener (`https://<server-ip>:7200`) on untrusted networks; use `curl -k` only for self-signed-cert testing.

```bash
USERNAME="user"
PASSWORD="pass"
PASSWORD_MD5="$(printf '%s' "$PASSWORD" | openssl md5 | awk '{print $2}')"

curl -i "http://<server-ip>:17200/users/create" \
  -H "Accept: application/vnd.koreader.v1+json" \
  -H "Content-Type: application/json" \
  --data "{\"username\":\"$USERNAME\",\"password\":\"$PASSWORD_MD5\"}"
```

4. On each device: **Settings → System → KOReader Sync** → set Username/Password (plain password), **Sync Server URL** = `http://<server-ip>:17200` (or `https://<server-ip>:7200`), then **Authenticate**.

5. Sync from the reader menu as in Option A.

**Document Matching** (KOReader Sync settings) chooses how books are matched across devices: **Filename** or **Binary** (content hash).

**Send Book Details** (off by default) is the privacy switch for what a progress upload says about the book. Off, the server only ever sees the document hash and your position. On, the upload also carries the file name, title and author, which some self-hosted servers use to show a readable library. **Server Type** says what kind of server the URL points at:

- **CrossPoint** (default for new setups on the default server) for `sync.crosspointreader.com` or a self-hosted crosspoint-sync. Uploads also carry the exact reading position (chapter, page and paragraph), which the CrossPoint Sync app and other CrossPoint devices use.
- **Standard** for `sync.koreader.rocks`, `koreader/kosync` and anything else that speaks plain KOSync.
- **Extended** for a custom server that takes the exact position and also wants the ISBN, ASIN and the series name and number, which are then added when **Send Book Details** is on.

With **Send Book Details** on, a book downloaded from BookFusion (or by an SD plugin that leaves a `.meta.json` next to it) also sends its service id, so crosspoint-sync can pass your progress on to that service.

**Sync Behavior** decides what **Sync** does once it has fetched the server's position. **Smart Sync** (default for new setups) handles the simple cases itself: no remote position, upload yours; the same position, say *Already synced*; one side further into the book, move the other to it. It only asks when it cannot tell. **Ask Every Time** always shows both positions and lets you choose. Settings saved before this option existed keep **Ask Every Time**.

**Custom Header 1/2** add a header to every sync request, typed as `Name: Value` (for example a Cloudflare Access service token for a self-hosted server). Leave it empty to remove it.

Positions are matched by the text on the page, not the page number, so two devices with different fonts or margins land on the same sentence. **Sync Clippings** sends the same text position with each highlight, so a highlight made on another device opens at the right page here.

Sync only looks your book up under the **Document Matching** method you chose. A position another device saved under the other method stays on the server until you switch methods (or merge the books in the CrossPoint Sync app).

With a **CrossPoint** or **Extended** server, each reader has its own id on the server (a scrambled value derived from the device, never its hardware address), so the server can tell your readers apart.

### Sync Books and Sync Book

- **Sync Book** — in a book's menu (hold Confirm on it in **Home**, **Library**, **Tags/Authors** or **Browse Files**). It opens the book and runs **Sync** straight away, exactly as the reader menu's Sync does, then stays in the book. Shown for EPUBs once a KOReader Sync account is set up (or for a BookFusion book with a linked account).
- **Sync Books** — **Home → File Transfer → Sync Books**. Syncs every EPUB on the card that has a saved position, without opening any of them, then shows how many were uploaded, updated from the server, already in sync, differ or failed.
  - **Smart Sync** keeps the further position: a book read further elsewhere moves here, a book read further here is uploaded.
  - **Ask Every Time** never guesses: a book whose server position differs is left alone and listed under *Differs*; open it and use **Sync** to choose.
  - On a **CrossPoint** / **Extended** server the first run checks everything, later runs only fetch what changed on the server since the last run and only upload books you read since they were last synced (8 per request). A **Standard** (KOReader) server is checked one book at a time.
  - Unread books are skipped. Bluetooth is off while it runs (it only runs outside the reader).

**Sync Reading Stats** (KOReader Sync settings, off by default; CrossPoint / Extended servers only) also sends your reading stats with **Sync Books**: overall totals, time of day and day of week, which days you read, your longest streak and the last 20 days of reading time, plus each book's time and sessions and a journal of your reading sessions (start and end time). Each upload replaces this reader's previous one, so re-running never counts twice. A server without stats shows *Requires CrossPoint Sync* instead of an error. Afterwards **Statistics → Overview** also shows your streak across all your devices next to this reader's own, e.g. `3  (all devices 5)`; the two are never merged.

---

## 11. Bluetooth Page Turner

KatiePoint can pair with cheap BLE page-turner remotes and clickers (Bluetooth HID devices) so you can turn pages without touching the device.

> **Fair warning:** this feature is experimental. Cheap remotes all speak slightly different dialects, and Bluetooth is a serious RAM hog on this hardware — so KatiePoint is deliberately strict about when it runs.

<img src="docs/images/user-guide/bluetooth-page-turner.gif" alt="Animated demo: turning Bluetooth on from the reader, the remote reconnecting, and pages turning from the handheld clicker" width="300">

### Setting up

Go to **Settings → System → Bluetooth Page Turner**. First time through, it runs as a guided setup: **turn on → scan → pair → map buttons → test**.

1. **Put the remote into pairing mode first.** This is the step most people miss — the remote must be actively advertising or it will not appear in the scan. How you do it varies by model; commonly it is holding a button for a few seconds until an LED flashes. Check your remote's instructions.
2. Set **Bluetooth** to On, then choose **No remote - connect one** to scan.
3. Pick your remote from the list (unnamed devices that aren't input devices are hidden automatically). Once connected, it's remembered for reconnection.
4. The setup chains straight into the **button mapping** step (below). You can skip it.

When it connects, KatiePoint spends about a second watching the remote sit idle so it can learn what "no button pressed" looks like for that model. **Don't hold a button during those first couple of seconds after connecting.**

The main Bluetooth screen has a **live press test** box: press a button on the remote and it splits into a **Page Back** tile and a **Page Forward** tile, each with its own press count. The tile for the button you just pressed fills in, so you can see not only that the remote is talking to the device but which way each button is mapped.

### Mapping buttons (optional)

KatiePoint never decodes HID keycodes — it learns the *shape* of your remote's reports. That gives you two modes:

| Mode | Behaviour |
|------|-----------|
| **All forward** (default, no mapping) | *Any* button on the remote turns one page forward. Page back stays on the device's own buttons. |
| **2 buttons** (after mapping) | One remote button pages **back**, one pages **forward**, and any other button still pages forward. |

To map: choose **Map remote buttons**. You'll be asked to press the **page back** button — twice, so a one-button "toggle" remote that alternates codes gives itself away — then the **page forward** button, the same way. If the two buttons look identical to the detector, KatiePoint says so and stays in "every press pages forward" mode rather than guessing.

If the row ever reads **Re-map** with the hint *"Remote mapping no longer matches"*, the stored mapping was learned against a bad baseline and every press is paging forward. Run the wizard again.

> [!IMPORTANT]
> **Re-run the mapping wizard after a firmware update** if page-back stops working. The remote's random address also rotates between pairings, so a remote that's been re-paired elsewhere may need pairing again here.

### Day-to-day use

- If the remote stops responding, **press one of its buttons** — the device listens for it waking up and reconnects within a couple of seconds.
- Long-press gestures (such as chapter skip) work from the device's own buttons only. A remote press is always a single page turn.
- Remotes that only send data while a button is held (rather than on press) are not supported.
- **Images are hidden while the remote is connected.** Decoding a picture needs more memory than is free with Bluetooth running, so illustrations draw blank. The page layout is unchanged — text sits exactly where it otherwise would, and the images come back as soon as you turn Bluetooth off.
- Turn the status bar's **Bluetooth** indicator on (**Customise Status Bar → Bluetooth**) to see at a glance whether the stack is off, on, or connected.

### Why does Bluetooth keep turning itself off?

By design. Bluetooth needs a large slice of the device's very limited RAM, so KatiePoint shuts it down whenever that memory is needed elsewhere: during **syncing**, while **indexing chapters**, when you **leave the reader** (home screen, library, settings), and in **sleep**.

**It now brings itself back.** Once you're back on a page in the EPUB reader and things have settled — a chapter is loaded, a few seconds have passed since the last page turn, and the radio has had quiet time since any WiFi session — the reader frees the chapter layout, re-enables Bluetooth, and reloads the page. You should see the remote come back on its own within a few seconds. This includes after a **Progress Autosync** push, which no longer costs you the remote for the rest of the session.

The wait is not laziness on the device's part. Bringing Bluetooth up immediately after a WiFi session is unreliable on this chip — it has been observed to freeze the device outright — so the restore deliberately holds off until the radio has settled, and backs off and retries if memory is still too tight.

If a restore attempt can't find enough memory it simply retries later. You'll see this as the remote taking a while to come back rather than as an error.

### Give yourself a manual override

Even with auto-restore, it's worth having a quick manual toggle for when you want the memory back (or want Bluetooth up right now). Either:

- Keep the **Bluetooth Remote** row visible in the reader menu (**Settings → Reader → Bluetooth in Menu**), or
- Bind **Bluetooth Remote** to a button via **Settings → Reader → Reader Controls** — the faster option, and pressing it again turns Bluetooth off and frees the memory.

Occasionally the toggle will refuse with a memory message. Bluetooth needs one large *unbroken* run of free memory, and after heavy activity the free memory can be plentiful but fragmented into pieces too small to use. Turning a page or two, or leaving and re-entering the book, usually frees a large enough run; a restart always will.

---

## 12. Settings Reference

Settings opens on a list of sections: **Display**, **Sleep**, **Reader**, **Controls**, **Library**, **Network & Sync**, **Statistics**, **Date & Time**, **System**, and **Dev** (only when Developer Mode is on). Open a section to see its settings; Back returns to the list, and Back again leaves Settings. Most of these are also editable from the web settings page (File Transfer → Join Network).

### Display tab

- **Sleep Theme** — the sleep screen, chosen from the themes on the SD card or fetched from the theme store (see **[Sleep Screen](#13-sleep-screen)**).
- **Seamless Sleep Screen** — Never / After Timeout / Always.
- **Full Refresh Before Sleep** — off by default: the sleep screen replaces the page directly, with one full refresh. On: an "Entering sleep" message is shown with an extra full refresh first, which clears any faint marks left from reading before the sleep screen is drawn, at the cost of about a second per sleep.
- **Refresh Frequency** — full-refresh every 1 / 5 / 10 / 15 / 30 pages (reduces ghosting).
- **UI Theme** — Classic / Lyra / Lyra Extended / Lyra Carousel / Dashboard / Bookshelf / Licorice (see **[Home Screen](#3-home-screen)**).
- **Sunlight Fading Fix** — software fix for white X4 units fading in direct sunlight.
- **Reader Dark Mode** — invert reading to light-on-dark. Also cycled in place from the reader menu, and bindable as a reader action.
- **Folder View** — Folders / Tags / Authors / Series (see **[Folder views](#folder-views)**).
- **Frontlight Brightness** *(frontlight devices only — X4 Pro)* — 0–100% in 10% steps; 0 is off.
- **Frontlight Warmth** *(warm/cool devices only — X4 Pro)* — 0 = fully cool, 100 = fully warm. Splits the total light between the two LED strings; overall brightness stays constant across the mix.
- **Frontlight Schedule** *(frontlight devices only — X4 Pro)* — up to four daily windows, each with its own brightness and warmth, and optionally dark mode ("night shift"). **Confirm** on a schedule opens its editor: **Enabled** toggles in place; **Start time** and **End time** each open a list of the 24 hours (an end at or before the start runs past midnight, e.g. 21:00 → 07:00); **Frontlight Brightness** opens the same level picker as the reader menu and **Frontlight Warmth** a list of 10% steps, both previewed live on the panel; **Dark Mode** toggles in place and turns dark mode on for the window. **Back** saves the schedule. When a window begins the light switches to that schedule's level; when it ends the light (and, for a Dark Mode schedule, dark mode) returns to whatever it was before the window started. A schedule with Dark Mode off leaves dark mode alone. Changing the light or dark mode by hand inside a window sticks until the window ends. Schedules need a set clock — the device shows a note on this screen until the time has synced over WiFi.
- **Dark Mode Schedule** *(X3 / X4 — devices without a frontlight)* — the same four daily windows, listed under **Dark Mode**, but each only has **Enabled**, **Start time**, **End time** and **Dark Mode**. A schedule with Dark Mode on turns dark mode on for its window and puts it back how it was when the window ends.

### Reader tab

- **Font Family** — Bookerly / Inter / Open Dyslexic / Monospace. SD-card fonts can also be loaded, and on the X4 Pro and X4C a `.ttf`/`.otf` file can be used directly (see [sd-card-fonts](./docs/sd-card-fonts.md)). If the reader shows **Damaged font file**, a `.cpfont` file on the SD card is broken (for example, from an interrupted copy); the affected characters are drawn blank. Delete the font family's folder and install it again.
- **Font Size** — Small / Medium / Large / X-Large (plus an X-Small size).
- **Line Spacing** — space between lines as a percentage of the font size: 0%, +10%, +20% (default), +30%, +45%, +60% or +75%. Same steps as CrossPoint, so the setting carries over when you swap firmware; the old Tight / Normal / Wide become +10% / +20% / +30%.
- **Screen Margin** — 5–40 px in 5-px steps.
- **Paragraph Alignment** — Justify / Left / Center / Right / Book's Style.
- **Embedded Style** *(off by default)* — use the EPUB's own HTML/CSS formatting. Supported: element, class and `#id` selectors and descendant / child chains of them (`div.note p`, `section > p`); headings and CSS `font-size` in other sizes of the reader font (built-in fonts, and SD-card `.cpfont` families with several sizes installed; on the X3/X4 only when memory allows, so with Bluetooth on headings keep the body size); `font-variant: small-caps`; `orphans` / `widows` (a page break never leaves fewer than two lines of a paragraph behind or carries fewer than two over, unless the book asks otherwise); borders and shading; fieldsets as outlined boxes.
- **Hyphenation** — dictionary hyphenation at line breaks. Changing it re-lays out text, so cached pages regenerate.
- **Orientation** — Portrait / Landscape CW / Inverted / Landscape CCW.
- **Extra Paragraph Spacing** — space between paragraphs vs. first-line indent.
- **Text Anti-Aliasing** — smooth grey edges on text (slightly slower page turns).
- **Images** — Display / Placeholder / Suppress. JPG, PNG and GIF images (and covers) are shown; an animated GIF shows its first frame, and an interlaced GIF (or one the device has no memory for at that moment) shows the outlined image placeholder.
- **Image Grayscale** — On (default) draws book images in four gray levels, which costs an extra panel refresh on every image page. Off dithers them to plain black and white and turns the page as fast as a text page. Can also be set per book (reader menu → **Book Settings**).
- **Footnotes** — On page / In menu.
- **Bionic Reading** — bold word-starts (see **[Bionic Reading](#bionic-reading)**).
- **Show Button Hints** — None / Short Press / Long Press / Front Only Short / Front Only Long.
- **Clippings in Menu / Bookmarks in Menu / Bluetooth in Menu / Sync in Menu** — hide those groups from the reader menu if you drive them from buttons instead.
- **Progress Autosync** — silent background progress push: Off / Every Chapter / Every 5% / On Exit. Needs the boot-time network check to have succeeded; the reader menu says so when it hasn't. A Bluetooth remote is torn down for the sync session and restored afterwards.
- **Font & Layout Preview** *(action)* — live split-screen font/layout editor: the sample page at the top re-renders as you change each option below. On the X4 Pro the **Aa** tile in the Control Center opens it too, from a book or from Home, the file browser, the library and Settings.

  <img src="docs/images/user-guide/font-layout-preview.png" alt="Font and Layout preview with a live sample page above the list of font and spacing options" width="300">

- **Customise Status Bar** *(action)* — see below.
- **Dictionary** *(action)* — pick the offline StarDict dictionary used for word lookups, or **None** to disable them. Only listed once at least one usable dictionary folder exists under `/dictionaries/`. See **[Dictionary Lookup](#dictionary-lookup)**.
- **Reader Controls** *(action)* — bind a **short-press** and **long-press** action to every reader control. Choose from Next/Previous Page, Chapter Forward/Back, Menu, Home, Files, Sync, Bookmark, Force Refresh, Dark Mode, Screenshot, Footnotes, Auto Page Turn, Statistics, Bionic Reading, Button Hints, Rotate Screen, Rotate 180° *(turns the page upside down: Portrait ↔ Inverted, Landscape CW ↔ CCW)*, Create Clipping, Bluetooth Remote, Hide Status Bar, Look Up, Light *(boards with a frontlight: turns the light off, or back on at its last brightness)*, Select Chapter *(opens the chapter list straight from the page, in EPUB and XTC books)*, Disable Page-Turn Gestures *(X4 Pro: pauses, or resumes, the tap zones bound to Next/Previous Page and the up/down page-turn swipes; menus, holds, the Back swipe, the home pad and the side keys keep working, and the pause is remembered until you toggle it again)*, or None. (Sleep isn't in the list — a long press of **Power** always sleeps.) Bindings attach to *logical* button roles, so they survive front-button remaps. On the X4 Pro the same screen also binds the **tap** and **hold** zones (left / middle / right) and the **home pad** (tap, double tap and hold). **Confirm** on a row opens the list of actions, each with a one-line description; **Back** saves.

  <p>
  <img src="docs/images/user-guide/reader-controls.png" alt="Reader Controls screen listing short- and long-press bindings for every reader button" width="300">
  <img src="docs/images/user-guide/reader-controls-demo.gif" alt="Animated demo of rebinding reader buttons and using them" width="300">
  </p>

#### Customise Status Bar

There are three status bars, each customised on its own page: **Outside Reader** (the strip along the top of the Home, Library, Settings and other non-reader screens), **Reader Top** and **Reader Bottom** (along the top and bottom of the page while reading). On each page every element has its own **Hide → Left → Center → Right** picker for that bar, so the bars are laid out independently and the same element (the clock, say) can sit on more than one. A bar with nothing placed on it takes no space at all, so the top bar costs nothing until you use it. Each page previews its bar live: the bottom bar near the bottom edge, the top bar directly under the header.

| Element | Bottom bar default | Top bar default |
|---------|--------------------|-----------------|
| **Battery** | Left | Hide |
| **Bookmark** — a marker shown only on pages that carry a bookmark | Left | Hide |
| **Chapter Title** | Hide | Hide |
| **Book Title** | Hide | Hide |
| **Book Progress %** | Right | Hide |
| **Chapter Page Count** | Hide | Hide |
| **Chapter Progress %** — how far through the chapter you are | Hide | Hide |
| **Book Time Left** | Hide | Hide |
| **Chapter Time Left** | Hide | Hide |
| **Clock** | Hide | Hide |
| **Bluetooth** — Off / On (no remote) / Connected | Hide | Hide |
| **Date** — the device date, with a `?` while it is only the last known one | Hide | Hide |

Each bar's page also has its own **Progress Bar** (Book / Chapter / Hide) and **Progress Bar Thickness** (Thin / Medium / Thick): the bottom bar's fill bar runs along the bottom edge, the top bar's along the top edge above its text.

Each of the three bars also has a **Battery Style** (Icon + % / Icon Only / % Only) for its Battery element. These replace the old Display setting *Hide Battery %*, whose choice is carried over the first time this firmware starts.

The **Outside Reader** page places **Date**, **Clock** and **Battery** (default: date left, battery right, clock hidden). The page's own header is the live preview. Date and clock placed in the same cluster read as one `date  time`; the clock uses the device time on every board and hides while that time is not trustworthy. On the Classic theme the screen title is centred on the same line, so there the *Center* cluster is only drawn on screens without a title, and the title shortens to make room for wider side clusters.

The **Customise Status Bar** screen itself holds the settings both bars share:

- **Center Status Bar** *(on each reader bar's page)* — **Off** keeps the Left / Center / Right placement; **On •**, **On ·**, **On –** or **On |** draws every placed element as one centred row (Left elements first, then Center, then Right) joined by that separator.
- **Hide status bar** — master toggle for both bars. The layout still reserves their strips so your cached pages stay valid; the reader just skips drawing them and re-centres the page in the freed space. Also available as a bindable **Hide Status Bar** reader action.
- **Percentage Format** — show book progress as `10%`, `10.1%` or `10.12%`.
- **Text Size** — Small / Medium / Large text for both bars. A larger size reserves a slightly taller bar, so the book re-paginates the next time a chapter is opened.
- **Top Margin** — 0–20 px of extra space between the body text and each bar, in 4 px steps.
- **XTC Status Bar** — XTC pages are pre-rendered, so the bars are overlays: Hide / Bottom / Top / Both. *Top* paints the bottom bar's layout along the top edge (as it did before the top bar existed); *Both* paints each bar where it belongs.
- **Clock** extras — time zone, daylight saving and 12h/24h format.

Placing the first element on an empty bar (or clearing the last one) changes the text area, so the chapter is re-paginated the next time you open it (the cached layout is keyed on the viewport).

All of these are also editable from the web settings page.

The clock on the non-reader screens is the **Clock** row of the **Outside Reader** page (it replaces the old *Clock Outside Reader* toggle).

> [!NOTE]
> If you're upgrading, your old show/hide status-bar settings are migrated to the new per-element positions automatically on first boot.

### Statistics tab

See **[Statistics](#9-statistics)** — Daily Reading Goal, Minimum Session Length, Sleep Stat slots 1–3, "If Found" contact, Set Date, Time Zone, Daylight Saving, and Export/Import (incl. StoryGraph).

### System tab

- **Front Button Follows Orientation** *(not on X4 Pro)* — front-button roles rotate with the screen.
- **Remap Front Buttons** *(action, not on X4 Pro)* — reassign the four front buttons to different physical positions.
- **Tilt Page Turn** *(X3 only, when the IMU is present)* — Off / Normal / Inverted.
- **Tilt: Next Page Only** *(X3 only, when the IMU is present)* — either tilt direction turns to the next page, so you never page back by accident.
- **WiFi Networks** *(action)* — manage saved networks.
- **Bluetooth Page Turner** *(action)* — pair a BLE remote (see **[Bluetooth Page Turner](#11-bluetooth-page-turner)**).
- **KOReader Sync** *(action)* — see **[KOReader Sync](#koreader-sync-quick-setup)**.
- **BookFusion Sync** *(action)* — link/manage your BookFusion account.
- **OPDS Browser** *(action)* — server URL, username, password.
- **Enable Plugins** *(X4 Pro / X4C)* — master switch for SD-card plugins. Off on a fresh install; on after an update if plugins are already on the card.
- **OPDS Browser** *(action)* — your OPDS catalogues: add, edit or delete servers (name, URL, login, custom headers).
- **Plugins** *(action, X4 Pro / X4C)* — installed SD-card plugins and their on-device catalogs (see **[Plugins](#plugins-x4-pro--x4c)**).
- **Check for Updates** *(action)* — OTA firmware update over WiFi.
- **SD Firmware Update** *(action)* — flash a `firmware.bin` from the SD card.
- **Language** *(action)* — set the UI language.
- **Battery** *(action)* — the current level, plus a graph of battery level against time awake on battery since the last charge, with the awake time, days elapsed and reader pages turned in that period. The history is sampled each time the device goes to sleep, so it fills in over a few sleeps and costs no battery of its own; time spent plugged in is not counted.
- **Feature Guide** *(action)* — a short tour of what sets KatiePoint apart (BookFusion and Hardcover sync, reader button remapping, picture zoom and pan, statistics, sleep themes, the Bluetooth page turner) and how to use each. The same screen appears once by itself the first time you reach Home after installing, and again when an update changes the guide.
- **About** *(action)* — device information: firmware version, board, chip, display, battery, free memory (and the largest free block), SD card size and free space, MAC address, uptime and the reason for the last restart. Press **Confirm** (or tap the first row) to save `support-info.txt` to the SD card root for a bug report. The file holds hardware facts, memory/SD/battery readings, a short list of numeric display settings and three lifetime reading totals (books finished, total reading time, number of sessions); it never contains WiFi names or passwords, account details, tokens, the MAC address, file names or book titles.
- **Time to Sleep** — auto-sleep after 1 / 5 / 10 / 15 / 30 min of inactivity.
- **Show Hidden Files** — show dotfiles in the browser.
- **Developer Mode** — reveals the Developer tab.

#### Full Touch *(X4 Pro)*

The X4 Pro always runs Full Touch (it is not a setting). Every screen draws a tappable **Back / Confirm** action bar along the bottom, and taps hit-test the drawn UI directly:

- **Tap an unselected row** — moves the cursor there.
- **Tap the selected row** — activates it. (Two taps to act, so a mis-tap never fires something destructive.)
- **Swipe up / down** on a list that actually paginates — jumps a whole page, wrapping like the held side key.
- **Swipe right** on a tabbed screen (Statistics) — next tab.
- **Swipe left** — Back. On tabbed screens, Back steps to the *previous tab* first and only closes the screen once you're on the first tab, so "keep swiping left" still gets you out.
- **Taps on dead space** (headers, gaps, below the last row) do nothing, and gestures still work there.

Reading screens use your configured tap zones, hold zones and swipe actions instead (see **[Touch controls while reading](#touch-controls-while-reading-x4-pro)**).

### Developer tab *(Developer Mode only)*

<img src="docs/images/user-guide/settings-developer.png" alt="Settings Developer tab with cache, metadata, BookFusion refresh, download, and stats-reset actions" width="300">

- **Clear Reading Cache** — wipe the `.crosspoint/` cache (forces re-parse of all books).
- **Recache Library** — rebuild the Library cover-grid index.
- **Recache Metadata** — rebuild book metadata.
- **Refresh BookFusion Metadata** — re-pull metadata for linked books.
- **Download from URL** — fetch a file to the SD card by URL.
- **Reset Statistics** — clear all statistics.

---

## 13. Sleep Screen

The sleep screen is a **sleep theme**: a design made in HTML/CSS and compiled for your screen, filled in with your live values (time, battery, the open book, reading stats, recent books, a random image) every time the device sleeps. Pick one in **Settings → Display → Sleep Theme**. The default is **light**. **light**, **dark**, **stats**, **stats-dark** and **cover-crop** are built in and work without downloading anything: light and dark are the device's own logo screen, stats and stats-dark add a card under the logo with three reading stats (time read today, your reading streak, and the time left in the open book), and cover-crop is the open book's cover zoomed to fill the screen (the light logo screen when no book is open), until you fetch the store's copies. Any other theme not on the card falls back to the light logo screen.

In the Sleep Theme list, **Confirm** on a theme offers **Use as Sleep Screen** or **Delete**. Deleting the theme you are using switches you to light.

The store has a theme for each of the old sleep-screen modes, and updating sets yours automatically (fetch it from **Get More Themes**):

| Old mode | Theme |
|------|-----------|
| Dark (default) / Light | `dark` / `light` — the logo screen |
| Custom | `custom` — a random image from the SD card (below) |
| Cover (Fit or Crop) | `cover-crop` — the open book's cover filling the screen, in grey |
| Cover + Custom | `cover-or-custom` — the cover, or a custom image when no book is open |
| None | `blank` |
| Page Overlay | `page-overlay` — keeps the page you were on and paints over it |
| Sleep-screen stats | `stats-overlay`, or any of the stats themes |

**Custom images** (shown by themes that use `sleep.image`, such as `custom`):

- **Multiple (recommended):** create a `.sleep` directory at the SD-card root and drop in any number of `.bmp` files — one is chosen at random each sleep. (A `sleep` directory is also accepted.)
- **Single:** place `sleep.bmp` at the SD-card root; it takes priority over the directories.
- **Any folder:** in **Browse Files**, hold **Confirm** on a folder (long-tap on the X4 Pro) and choose **Set as Sleep Folder**. That folder is then used instead of the ones above and is marked *Sleep* in the list; **Use Default Sleep Folder** on the same menu undoes it. Choosing a single image with **Set Cover** in the image viewer also undoes it.
- Choosing a folder or an image switches the sleep screen to the `custom` theme, unless your theme already shows the custom image.

> [!TIP]
> Use uncompressed BMPs. Match your screen: **X4 = 480×800**, **X3 = 528×792**.

**Overlay themes** (such as `page-overlay` and `stats-overlay`) keep the screen you were on and paint only their own parts over it. In Dark Mode they are inverted along with the page. *Page as Sleep Screen* (seamless sleep) still takes priority when it applies.

**Making your own:** design one in the Sleep Theme Bench (linked from the theme store's page) and compile and install it on the web UI's **Sleep Themes** page. `docs/sleep-themes/README.md` describes what a theme can do.

### Theme store

Ready-made sleep themes live in the theme store ([InsiderPhD/katiepoint-sleep-themes](https://github.com/InsiderPhD/katiepoint-sleep-themes)), already compiled for each screen size. Two ways in:

- **On the device:** **Settings → Display → Sleep Theme → Get More Themes** connects to WiFi and lists the themes built for your screen, with their size. **Confirm** downloads one into `/sleep-themes/<name>/`; on a theme that is already installed, **Confirm** offers to delete it. A theme the store has changed since you installed it says **Update**, and **Confirm** fetches the new version; when any are out of date, an **Update All** row at the top updates them all. **Back** cancels a download in progress. A theme you install becomes your sleep screen when the one you had chosen isn't on the card (light and dark count as on the card).
- **In the web UI:** the **Sleep Themes** page shows the same store with previews; **Install** puts the theme on the card over WiFi (the computer needs internet access), and **Update** replaces one the store has changed.

A theme is only swapped in once all its files have arrived, so a cancelled or failed download never leaves a broken theme behind.

### Custom boot screen

To replace the logo shown while the device starts: in **Browse Files**, hold **Confirm** on a `.bmp` (long-tap on the X4 Pro) and choose **Set as Boot Screen**. The file is marked *Boot* in the list; **Use Default Boot Screen** on the same menu restores the logo. If the file is later moved, deleted or unreadable, the logo comes back by itself.

> [!TIP]
> The image is read from the SD card on every start, so a small file starts faster: a 1-bit (black-and-white) BMP is about 48KB where a 24-bit one is over 1MB. Restarts the device makes on its own (after WiFi use, sync) and wakes with *Page as Sleep Screen* show no boot screen at all, as before.

---

## 14. Firmware Updates

- **Over the air:** **Settings → System → Check for Updates** pulls the latest release. An SD card must be inserted while it stages the image.
- **From SD card:** put a release `firmware.bin` on the card and use **Settings → System → SD Firmware Update**.
- **From URL:** **Settings → Developer → Download from URL**.

Prebuilt firmware is on the [Releases page](https://github.com/InsiderPhD/crosspoint-reader/releases).

### Switching firmware (CrossPoint, CrossInk)

You can flash upstream CrossPoint or CrossInk and come back without losing your settings:

- KatiePoint keeps its settings in `.crosspoint/katiepoint-settings.json`, so other firmware never rewrites them. CrossInk does the same with its own file.
- The first time KatiePoint starts on a card that only has CrossPoint's `.crosspoint/settings.json`, it imports what both firmwares share: fonts and sizes, spacing, margins, orientation, sleep screen, sleep timeout, refresh, status bar, button actions, clock and time zone, dictionary and language. Settings CrossPoint has and KatiePoint doesn't stay at KatiePoint's defaults.
- KatiePoint also keeps `settings.json` up to date with those shared settings, so going back to CrossPoint carries them over. CrossPoint-only settings in that file (plugins, line height, and so on) are left as they are. If you never changed a setting in KatiePoint, CrossPoint keeps its own exact value, even one KatiePoint can't show (the Cover Grid theme, for example).
- Your language choice goes with you too.

Once `katiepoint-settings.json` exists, KatiePoint ignores changes CrossPoint makes to `settings.json`. To import from it again, delete `katiepoint-settings.json`.

---

## Supported Languages

KatiePoint renders text using these Unicode blocks:

- **Latin (Basic, Supplement, Extended-A):** English, German, French, Spanish, Portuguese, Italian, Dutch, Swedish, Norwegian, Danish, Finnish, Polish, Czech, Hungarian, Romanian, Slovak, Slovenian, Turkish, and others.
- **Cyrillic (Standard and Extended):** Russian, Ukrainian, Belarusian, Bulgarian, Serbian, Macedonian, Kazakh, Kyrgyz, Mongolian, and others.

**Not supported:** Chinese, Japanese, Korean, Vietnamese, Hebrew, Arabic, Greek, Farsi.

The **UI language** (menus and messages) is set in **Settings → System → Language**. Available UI languages include English, Spanish, French, German, Italian, Portuguese, Russian, Ukrainian, Polish, Swedish, and Norwegian.

---

## 16. Troubleshooting & Escaping Bootloop

If you hit a crash, please open an issue and attach serial-monitor logs. Connect the device by USB and run:

```
pio device monitor
```

(or use a browser tool like [Serial Monitor](https://www.serialmonitor.org/)).

**Stuck in a bootloop?** Press and release **Reset**, then hold **Back + Power** to boot to the Home screen (skipping auto-reopen of the last book).

**Corrupt cache or config?** Delete the `.crosspoint` directory on the SD card — or, more surgically, just `katiepoint-settings.json`, `state.json`, or an `epub_*` cache folder inside `.crosspoint/`. See also [docs/troubleshooting.md](./docs/troubleshooting.md).
