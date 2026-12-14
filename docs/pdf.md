# PDF support: streaming PDF → EPUB conversion

Status: the converter (`lib/Pdf`) is host-tested; the device side (`PdfConvertActivity`) is written but
not yet built or tried on hardware.

## Approach

A PDF is converted once, on the device, into an EPUB written next to it (`Book.pdf` → `Book.epub`).
The EPUB is then an ordinary book: layout, fonts, progress, bookmarks, clippings, stats, sync and the
library all work unchanged, and the conversion is never repeated.

Opening `Book.pdf` from the file browser converts it on first open, with a progress popup (Back
cancels), and opens `Book.epub`. Later opens go straight to the EPUB, and the browser hides a PDF once its
EPUB is beside it. Delete `Book.epub` to convert again.

The conversion **reflows text**. It does not reproduce the page: tables, multi-column layouts and
figures are flattened to running text. That is the readable choice for a 4.3" screen; a fixed-page view
could be added later on the same parser.

## Memory model (why it fits the ESP32-C3)

Nothing in the converter scales with the size of the PDF, and what scales with one page, one font or
one object has a limit:

| Piece | Where it lives | Size |
|---|---|---|
| Cross-reference table | scratch file on SD (`xref.bin`, 8 B per object) | ~0 RAM; one seek per lookup |
| Object streams (`/ObjStm`) | decoded once each to a scratch file | ~0 RAM |
| Page list | scratch file (`pages.bin`, 8 B per page) | ~0 RAM |
| Page tree walk, xref stream `/Index` | 256-entry windows onto the array | 1–2 KB while the file is opened |
| Read buffer | one per open reader | 64 or 256 B |
| Inflate window | **one** caller-provided 32 KB buffer | 32 KB |
| Parsed objects | trees (page, font dictionaries), freed after use | 2–8 KB; at most 32 KB each |
| Fonts | Unicode maps and CID widths as 8-byte ranges, kept across pages | about 1 KB a font; 12 KB kept from earlier pages |
| Text of the current page | up to 512 lines, 24 KB of text | a few KB; 27 KB of lines at the limit |
| Outline | 20 B per entry with a page, at most 2,000 | a few KB (40 KB at the limit), for the whole conversion |
| Chapter being written | scratch file, then copied into the zip | ~0 RAM |

A `std::vector` that cannot grow aborts (the firmware is built without exceptions), so the limits are
what keeps a strange file from taking the device down:

- **One parsed object** may take 32 KB, counted as it costs on the device (12 B a value, 44 B a name,
  string or container), and one array or dictionary 2,048 items; values past either are dropped and the
  rest of the object is still read. `/PieceInfo` (the private data Illustrator and InDesign leave on a
  page, hundreds to thousands of values) is skipped wherever it appears.
- **Arrays that are large in ordinary books are never built.** `/Kids` of a page tree (a flat tree lists
  every page in one array), `/W` of a composite font (one width per glyph), the `/Names` of a name tree
  leaf and `/Index` of an xref stream are handed to the code that wants them one element at a time as
  they are read.
- **Fonts**: a width list costs 2 B a glyph plus 8 B a run; `/ToUnicode` entries that continue each
  other are joined into ranges; a simple font points at its base encoding in flash and only gets a table
  of its own (512 B) when `/Differences` changes it. Fonts of earlier pages are evicted, least recently
  used first, over 12 KB or 32 fonts; the fonts of the page just read always stay.
- **Lines** of a page live in one vector that is kept between pages up to 192 lines and given back
  after a longer page.

In an ordinary book the inflate window is the only large block. Only one stream is ever inflated at a time: every object a
stream needs (its `/Length`, the page's fonts and their `/ToUnicode` maps) is resolved *before* its
decode starts, and form XObjects drawn with `Do` are decoded after the page's own content rather than
nested inside it. So the device can lend the framebuffer as the window (as `InflateScratchLease` does
for section builds) and repaint the progress screen between pages.

## What is supported

- Classic xref tables and xref streams (with PNG predictors), incremental updates (`/Prev` chains),
  object streams.
- `FlateDecode` (with predictors), `ASCIIHexDecode`, `ASCII85Decode`. Streams with other filters are
  skipped.
- Text from `Tj`, `TJ`, `'` and `"`, positioned through `Tm`/`Td`/`TD`/`T*`/`TL` and `cm`/`q`/`Q`.
- Fonts: `/ToUnicode` CMaps (`bfchar`, `bfrange`, 1- and 2-byte codes), simple fonts with
  `WinAnsiEncoding` / `MacRomanEncoding` / `StandardEncoding` plus `/Differences` (common glyph names),
  `/Widths` and CID `/W` for word-gap detection, bold/italic from the font name.
- Text in form XObjects (`Do`), decoded after the page's own content. Invisible text (`Tr 3`, the OCR
  layer of scanned PDFs) is kept.
- Reflow, per page: the dominant font size, margins and line spacing are measured; lines join into
  paragraphs unless there is a larger gap, a first-line indent, a bullet, a size change, or the previous
  line stopped short although the next line's first word would have fitted after it. Paragraphs carry
  across pages. End-of-line hyphens after a letter are removed before a lowercase continuation.
  Ligatures (U+FB00–FB06) are spelled out. Text 1.2× / 1.6× the body size becomes `h2` / `h1`.
- Headers and footers: the top- and bottom-most lines are candidates when they stand apart from the body.
  More than 1.6 line spacings away, a page number (`12`, `Page 12`, `xiv`, `3 of 40`) is dropped. More
  than 1.15 away, a line is dropped when its text (digits and a page number at either end ignored, so
  `6 BOOK TITLE` and `8 BOOK TITLE` match) was seen on pages sampled before conversion starts, or on the
  previous two pages if it is also 1.6 away or set small; or when it carries the page number next to its
  text (`Chapter Title 7`, `xii PREFACE`), that number continues the numbering of an earlier page, and
  the line is set small or spread across the page. A match never drops a line set larger than the one
  it matches: the title page and a chapter's heading keep the words the running header repeats.
  The sample is four pairs of neighbouring pages; a small line above the text at the same height on
  three of them marks where the book's headers sit, and a small top line there is dropped whatever it
  says (a chapter's first header). Two runs of numbering are followed, so a chapter number shown in
  place of a page number does not break the run. Page numbers set close to the text (`— 12 —`, `[12]`,
  a bare number) are also dropped from the two top- and bottom-most lines when they are centred or at
  the right, or when they continue the numbering of an earlier page. Footnotes are text and stay.
- A space set underneath a ligature (the pen goes back into the `fi`, draws a space for each further
  letter the glyph stands for and comes out where the word carries on, as some producers do) does not
  split the word: a space that starts more than 0.15 em inside a ligature glyph is held back, and
  dropped unless the next letter starts more than 0.1 em past that glyph.
- Lines drawn twice at a small offset (fake bold) are kept once.
- `/Outlines` (with named destinations: the `/Dests` dictionary, read for the one key wanted, and the
  `/Names` tree, searched by its `/Limits` and falling back to every leaf for a tree written out of
  order) → table of contents, with chapter
  files split at top-level entries. Each entry is anchored on the block it heads (`id="oN"` on the
  `<h1>`/`<h2>`/`<p>` itself, never an inline `<span>`, which the reader does not record): the first line
  at or below the destination's top whose text starts with the entry's title, else the first line below
  that top, else the page's first line. Without an outline, headings found in the text; failing that, one
  entry per chapter file. Chapter files are also split past ~60 KB of XHTML. `/Info` title and author and
  the catalog's `/Lang` → OPF metadata.
- A damaged cross-reference table is rebuilt by scanning the file for `N G obj`. An object whose offset
  lands in a blank stretch of the file (a part-downloaded book is zero-filled there) is given up after
  4 KB of whitespace, and its page skipped, instead of being read through to the next object.
- Page trees of any shape: nested `/Pages` nodes, one flat `/Kids` array for the whole book, `/Kids`
  given as a reference to an array object.

Not supported: encrypted PDFs (refused with a message), scanned PDFs without an OCR layer (refused: no
text), images, `LZWDecode`/`RunLengthDecode` content streams, Type 3 fonts' glyph-procedure text,
right-to-left reordering, vertical writing. Multi-column layouts come out in content-stream order, which
is usually but not always column by column.

## Measured

`test/run_pdf_to_epub_test.sh` counts every heap allocation during a conversion and measures the stack
high-water on a painted thread stack (64-bit host, so device figures are lower):

| | Peak heap (excluding the 32 KB window) | Stack |
|---|---|---|
| Fixtures (1–270 pages, Type1/TrueType/Type0 fonts, object and xref streams) | 3–21 KB | 4.3–4.6 KB |
| Fixture with a 6,000-item array (cut off at 2,048 items) | 52 KB | 4.3 KB |
| 30 books of 20–800 pages (novels, technical books, magazine-style layouts) | 17–66 KB, median 47 KB | 4.4–5.0 KB |

The test fails above 64 KB of heap or 6 KB of stack. The stack matters most: the C3's loop task has 8 KB.
Object loads recurse (an object's `/Length` can live in an object stream that must be loaded first), so the
readers on that path use 64-byte buffers and every large buffer is on the heap.

Of the 30 books one is above 64 KB: a novel with pages of several hundred scattered words, each its own
line (66 KB on the page with 447 of them). Before the limits above the same books took 22–790 KB, median
84 KB, and 21 of them more than 64 KB. A `.expect` file can also cap the bytes read from the PDF
(`maxread:`), which is what catches a loader that reads a damaged file over and over.

## Device integration

- `src/activities/reader/PdfConvertActivity` — runs the conversion from its first `loop()`, lends the
  framebuffer as the inflate window, redraws the progress popup at most every 3 s and 5% (between pages,
  when the window is free), checks Back, and feeds the task watchdog through `pdf::setIdleHook` while it
  reads. It writes `Book.epub.part` and renames it on success; scratch files live in
  `/.crosspoint/pdf_<hash>/` and are removed afterwards.
- `src/pdf/PdfSdIo` — the `PdfIo.h` interfaces over HalStorage.
- `ReaderActivity` sends a `.pdf` without an EPUB to the converter; `FileBrowserActivity` lists `.pdf`.
- BookFusion (`BookFusionDownload`, on the device and from the web page) downloads a PDF book as `Book.pdf`
  and leaves the conversion to its first open. The API cover and BookFusion's metadata go into the cache of
  the `Book.epub` it will become, and Home lists the PDF until then (the converter moves that entry to the
  EPUB). The converted EPUB is not linked to the BookFusion book: BookFusion stores a PDF's position as a
  page, which no chapter of the EPUB corresponds to, so reading positions are not synced.

To verify on a device: open a PDF, watch the serial log for `PDF ... ok, N pages ... ms` and the free heap
logged before it, then check the EPUB reads correctly and that a second open skips conversion.

## Code

- `lib/Pdf/` — platform-neutral C++ (no Arduino, no SdFat): I/O through the small interfaces in
  `PdfIo.h`, so it builds and runs on the host.
- `test/pdf_to_epub/` + `test/run_pdf_to_epub_test.sh` — host tests (sanitized build, then a plain build
  that also measures the stack) against committed fixtures generated by
  `test/pdf_to_epub/make_fixtures.py` (reportlab and pikepdf): prose with outlines, headers and footers;
  page numbers set close to the text in several styles; running headers that carry the page number
  close to the text; ligatures with a filler space underneath;
  the same with object streams; an embedded TrueType font with non-ASCII text; hand-made files for
  `/Differences` and ligatures, TJ spacing, hyphenation, a Type0/Identity-H font with a ToUnicode CMap,
  a form XObject, an incremental update, a broken `startxref`, an encrypted file and a text-less page;
  a 270-page flat page tree with `/Kids` in an object of its own; an xref stream with a subsection per
  object; composite fonts with 3,000-entry `/W` arrays; pages whose offsets point into 64 KB of zeros and an oversized array; named destinations in
  every form. Each `X.pdf` has an `X.expect` listing text that must (`+`) or must not (`-`) appear, TOC
  labels (`toc:`), the expected status and a cap on bytes read (`maxread:`).
- `scripts/gen_pdf_glyph_tables.py` — generates `lib/Pdf/PdfGlyphTables.h` (base encodings and glyph
  names) with fontTools.
