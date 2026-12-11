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

Nothing in the converter scales with the size of the PDF:

| Piece | Where it lives | Size |
|---|---|---|
| Cross-reference table | scratch file on SD (`xref.bin`, 8 B per object) | ~0 RAM; one seek per lookup |
| Object streams (`/ObjStm`) | decoded once each to a scratch file | ~0 RAM |
| Page list | scratch file (`pages.bin`, 4 B per page) | ~0 RAM |
| Read buffer | one per open reader | 256 B |
| Inflate window | **one** caller-provided 32 KB buffer | 32 KB |
| Parsed objects | small trees (page, font dictionaries), freed after use | a few KB |
| Fonts of the current page | Unicode maps as sorted ranges | a few KB |
| Text of the current page | lines | a few KB |
| Chapter being written | scratch file, then copied into the zip | ~0 RAM |

The inflate window is the only large block. Only one stream is ever inflated at a time: every object a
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
- Headers and footers: the top- and bottom-most lines, when set apart from the body, are dropped if they
  are page numbers (`12`, `Page 12`, `xiv`, `3 of 40`) or repeat (digits ignored) on the previous two pages
  or on pages sampled before conversion starts. Page numbers set close to the text (`— 12 —`, `[12]`,
  a bare number) are also dropped from the two top- and bottom-most lines when they are centred or at
  the right, or when they continue the numbering of an earlier page.
- Lines drawn twice at a small offset (fake bold) are kept once.
- `/Outlines` (with named destinations, `/Dests` and the `/Names` tree) → table of contents, with chapter
  files split at top-level entries. Each entry is anchored on the block it heads (`id="oN"` on the
  `<h1>`/`<h2>`/`<p>` itself, never an inline `<span>`, which the reader does not record): the first line
  at or below the destination's top whose text starts with the entry's title, else the first line below
  that top, else the page's first line. Without an outline, headings found in the text; failing that, one
  entry per chapter file. Chapter files are also split past ~60 KB of XHTML. `/Info` title and author and
  the catalog's `/Lang` → OPF metadata.
- A damaged cross-reference table is rebuilt by scanning the file for `N G obj`.

Not supported: encrypted PDFs (refused with a message), scanned PDFs without an OCR layer (refused: no
text), images, `LZWDecode`/`RunLengthDecode` content streams, Type 3 fonts' glyph-procedure text,
right-to-left reordering, vertical writing. Multi-column layouts come out in content-stream order, which
is usually but not always column by column.

## Measured

`test/run_pdf_to_epub_test.sh` counts every heap allocation during a conversion and measures the stack
high-water on a painted thread stack (64-bit host, so device figures are lower):

| | Peak heap (excluding the 32 KB window) | Stack |
|---|---|---|
| Fixtures (1–12 pages, Type1/TrueType/Type0 fonts, object streams) | 8–17 KB | 4.0–4.5 KB |
| 6-page LibreOffice export with long paragraphs and tables | 35 KB | 4.5 KB |

The test fails above 64 KB of heap or 6 KB of stack. The stack matters most: the C3's loop task has 8 KB.
Object loads recurse (an object's `/Length` can live in an object stream that must be loaded first), so the
readers on that path use 64-byte buffers and every large buffer is on the heap.

## Device integration

- `src/activities/reader/PdfConvertActivity` — runs the conversion from its first `loop()`, lends the
  framebuffer as the inflate window, redraws the progress popup at most every 3 s and 5% (between pages,
  when the window is free), checks Back, and feeds the task watchdog through `pdf::setIdleHook` while it
  reads. It writes `Book.epub.part` and renames it on success; scratch files live in
  `/.crosspoint/pdf_<hash>/` and are removed afterwards.
- `src/pdf/PdfSdIo` — the `PdfIo.h` interfaces over HalStorage.
- `ReaderActivity` sends a `.pdf` without an EPUB to the converter; `FileBrowserActivity` lists `.pdf`.

To verify on a device: open a PDF, watch the serial log for `PDF ... ok, N pages ... ms` and the free heap
logged before it, then check the EPUB reads correctly and that a second open skips conversion.

## Code

- `lib/Pdf/` — platform-neutral C++ (no Arduino, no SdFat): I/O through the small interfaces in
  `PdfIo.h`, so it builds and runs on the host.
- `test/pdf_to_epub/` + `test/run_pdf_to_epub_test.sh` — host tests (sanitized build, then a plain build
  that also measures the stack) against committed fixtures generated by
  `test/pdf_to_epub/make_fixtures.py` (reportlab and pikepdf): prose with outlines, headers and footers;
  page numbers set close to the text in several styles;
  the same with object streams; an embedded TrueType font with non-ASCII text; hand-made files for
  `/Differences` and ligatures, TJ spacing, hyphenation, a Type0/Identity-H font with a ToUnicode CMap,
  a form XObject, an incremental update, a broken `startxref`, an encrypted file and a text-less page.
  Each `X.pdf` has an `X.expect` listing text that must (`+`) or must not (`-`) appear, TOC labels
  (`toc:`) and the expected status.
- `scripts/gen_pdf_glyph_tables.py` — generates `lib/Pdf/PdfGlyphTables.h` (base encodings and glyph
  names) with fontTools.
