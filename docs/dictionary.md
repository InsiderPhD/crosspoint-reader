# Dictionary

Look up words and phrases while reading an EPUB using an offline StarDict dictionary stored on the SD card.

## Supported Format

The reader supports **StarDict** dictionaries. When searching for dictionaries online, look for "StarDict format" or files with `.dict`, `.idx`, and `.ifo` extensions.

A dictionary folder must contain:

- `.idx` — word index (required, **must be uncompressed** — a `.idx.gz` will not work; decompress it on your computer with `gzip -d` first)
- `.dict` or `.dict.dz` — definition data (`.dict.dz` is supported as-is; entries are decompressed on the fly during lookup)
- `.syn` — synonym index (optional; maps alternate spellings and irregular forms to their headword)
- `.ifo` — metadata (optional)

Not supported: dictionaries with 64-bit index offsets (`idxoffsetbits=64` in the `.ifo` — rare, and rejected with an error).

## Setting Up a Dictionary

1. Copy your dictionary folder(s) to `/dictionaries/` on the SD card — one dictionary per folder, e.g. `/dictionaries/webster/webster.idx` + `webster.dict.dz`. A hidden `/.dictionaries/` folder (dot-prefixed) works the same way, for keeping it out of the file browser.
2. Open **Settings → Reader → Dictionary** on the device.
3. Select a dictionary from the list, or **None** to disable lookups.

The Dictionary setting only appears when at least one usable dictionary folder exists. Folders containing more than one dictionary (multiple `.idx` stems) are skipped as ambiguous.

## Looking Up a Word or Phrase

Two ways to start a lookup while reading:

- Open the reader menu (**Confirm**) and choose **Look Up**. The row appears only once a dictionary is selected.
- Or bind **Look Up** to any reader button in **Settings → Reader → Reader Controls** — it is available for every short press, long press and tap zone.

On the X3 and X4 (ESP32-C3), **Bluetooth must be off**. A lookup needs a 32KB
contiguous inflate window plus the definition buffer and, for styled
dictionaries, a laid-out page set — all from the same heap the BLE stack is
holding around 50KB of. Rather than risk failing mid-lookup, the reader refuses
with *"Turn off Bluetooth to look up words"*. Toggle the page-turner off from the
reader menu, look the word up, and turn it back on. The X4 Pro has PSRAM and
radio coexistence, so it has no such restriction.

One word on the page becomes highlighted:

1. Use **Left/Right** to move between words in reading order, and the side **Up/Down** buttons to jump between lines.
2. Press **Confirm** to look up the highlighted word.
3. Press **Back** to return to the reader.

To look up a **phrase**, move to its first word and **hold Confirm** for half a second: the word stays marked. Move to the last word of the phrase (the words in between are highlighted as you go) and press **Confirm**. **Back** drops the mark without leaving the selector. A single word therefore still takes one press; a phrase takes one extra hold. Phrases are limited to the visible page and to eight words.

On touch devices, tapping a word moves the highlight to it and tapping it again looks it up; a tap-and-hold looks it up directly. For a phrase, tap its first word and then drag from that word to the last one; lifting the finger looks it up. This is the same word selector the clippings feature uses, in a lookup mode.

On the very first lookup with a dictionary (and again whenever the `.idx` or `.syn` source file changes), the reader shows *"Indexing dictionary…"* while it builds small sidecar files next to them — a `.qidx` for the word index, and a `.sidx` when a `.syn` synonym file is present. Each sidecar is rebuilt independently, only when its own source changes. This takes a few seconds for large dictionaries and makes all subsequent lookups fast. The sidecars can be deleted safely at any time — they will simply be rebuilt.

### How Lookup Works

1. **Direct match** — the word or phrase is found as-is (case-insensitive) in the dictionary index. Surrounding punctuation is ignored. A phrase matches entries that contain spaces (idioms, phrasal verbs, compound terms). An index may list the same headword more than once (one entry per part of speech, or `Polish` and `polish`); every such entry is shown, each labelled with its headword.
2. **Synonyms** — on a miss, if the dictionary ships a `.syn` file, alternate spellings and irregular forms recorded there are resolved to their headword (e.g. `oxen` → `ox`, `colour` → `color`). When a synonym points at several headwords (Japanese `よんで` → `読む` and `呼ぶ`), all of their definitions are shown one after another, each labelled with its headword in bold, under the word you looked up. This step is skipped if the `.sidx` sidecar could not be built (e.g. transient low memory during indexing); the dictionary otherwise stays usable, and the build is retried the next time it is opened.
3. **Stemming** — still no match: common English word forms are retried automatically: possessives and plurals (`dogs` → `dog`, `stories` → `story`) and verb endings (`walked` → `walk`, `running` → `run`, `making` → `make`). French elisions are stripped first (`l'histoire` → `histoire`, `qu’après` → `après`, also `c' d' j' m' n' s' t'`); a headword that itself contains the apostrophe, such as `d'accord`, still matches as written.
4. **Shorter phrase** — for a phrase with no entry of its own, steps 1–3 are repeated on its leading words, longest first (`gave up the` → `gave up` → `gave`), so a selection that runs a word too far still lands on the phrasal entry, and the worst case is the first word on its own. The definition screen's heading shows which form matched.
5. **Not found** — a short popup appears and you return to the page.

## The Definition Screen

When a word is found, the definition screen shows the matched headword at the top and the definition text below, with a page counter for long definitions.

HTML dictionaries (`sametypesequence=h`) and XDXF dictionaries (`sametypesequence=x`) use the EPUB text-layout engine for supported formatting such as headings, bold, italics, lists, and line breaks. Unrecognized tags (most XDXF markup) keep their text without special formatting. Images and CSS styling are ignored. Definitions that are too large or cannot be laid out within the available memory fall back to plain text.

A dictionary whose `.ifo` has no `sametypesequence` stores a type with every field of every entry. Those are decoded per entry: HTML (`h`), XDXF (`x`) and Pango (`g`) fields use the same formatting support, text fields are shown as text in the reading font, and binary fields (images, sounds) and resource lists are skipped. An entry with nothing displayable counts as not found. A missing or unreadable `.ifo` keeps the plain-text handling.

- **Left/Right** or side **Up/Down** — previous / next page
- **Confirm** — select a word in the definition (**Left/Right** by word, side **Up/Down** by line), then **Confirm** again to look it up; **Back** cancels the selection
- **Hold on a word** (X4 Pro) — look it up straight away; while selecting, a tap on a word looks it up
- **Back** — return to the previous definition, on the page you left it; from the first one, back to the book
- **Hold Confirm** (1 s) — close every definition and go straight back to the book (a long **Back** is the device-wide "go Home" gesture)

Nested lookups use the same dictionary and keep up to 16 previous definitions; at that limit (or when the remembered words fill their 512-byte store) another lookup shows *"Lookup history full"* and leaves the current definition open. Only one definition is ever held in memory: the current one is released before the next is read, and **Back** reads the previous one from the SD card again, so going back costs a lookup. A failed nested lookup ("Not found") puts the definition you were reading back on the same page; if even that cannot be re-read, the screen closes.

On the C3 boards the styled path declines more often than it does upstream, because the reader already holds more at that moment. The fallback is the same definition in plain text, not a failed lookup.



## Vocabulary

Words you look up can be kept in a vocabulary list, shown in the **Vocabulary** tab of **Clippings** (Home). **Settings → Reader → Save to Vocabulary** picks how a word gets there:

- **Manual** (default) — on the first page of a definition, **Left** reads **Save** (tap it on the X4 Pro); press it to add the word. **Up** still pages back.
- **Automatic** — every definition you open, including nested lookups, is added. A *"Saved to vocabulary"* popup marks a new word; a word already in the list is skipped silently.

The saved form is the dictionary's headword (so `running` may be saved as `run`), together with the title of the book you were reading. The list holds up to 500 words; at that limit a new word shows *"Vocabulary list is full"* until you delete some.

In the **Vocabulary** tab (**Left/Right** switch between Books and Vocabulary) the newest word is first. **Confirm** looks it up again in the current dictionary and opens its definition; **hold Confirm** (1 s), or long-tap on the X4 Pro, deletes it.

The list is a plain text file, `/.crosspoint/vocab.tsv` — one `word<TAB>book title` line per word, oldest first — so it can be copied off the card into a flashcard app.

## Where to find dictionaries

> credit to https://github.com/koreader/koreader/wiki/Dictionary-support for the list.

- The [reader.dict](https://www.reader-dict.com) (ex "BoboTiG/ebook-reader-dict") project provides StarDict version of daily dumps of [Wiktionary](https://www.wiktionary.org/) monolingual dictionaries for a variety of languages. It also provides [non-free multilingual](https://www.reader-dict.com) dictionaries.
- The [WikDict](https://www.wikdict.com) project provides free bilingual dictionaries based on [Wiktionary](https://www.wiktionary.org/) for a lot of language pairs. StarDict versions can be [downloaded from here](https://download.wikdict.com/dictionaries/stardict/).
- The [`Vuizur/Wiktionary-Dictionaries`](https://github.com/Vuizur/Wiktionary-Dictionaries) repository contains dictionaries based on [Wiktionary](https://www.wiktionary.org/) from many languages to English, including English-English.
- The [DictInfo](https://www.dictinfo.com/) website provides outdated monolingual dictionaries based on [Wiktionary](https://www.wiktionary.org/).
- The [Firedict site](https://tuxor1337.frama.io/firedict/dictionaries.html) contains a list of freely available dictionaries.
- [wiktionary_stardict](https://xxyzz.github.io/wiktionary_stardict/): update monthly.
- [Fictionaries](https://fictionary.gumroad.com/) provides dictionaries for various speculative fiction books and series.
- [World Factbooks Archive](https://github.com/MilkMp/CIA-World-Factbooks-Archive-1990-2025) provides 36 years of CIA's World Factbook dictionaries in StarDict format.
- [StarDict-Hebrew](https://github.com/Uri-Tauber/StarDict-Hebrew) Hebrew-English StarDict versions of Babylon dictionaries.
