#pragma once

// --- Device-class policy ------------------------------------------------------
//
// A handful of behaviours in this firmware exist purely because the ESP32-C3
// devices (X3/X4) run out of RAM and radio at the same time: ~380KB total, no
// PSRAM, one 48KB framebuffer, and a BT controller that must not come up near a
// WiFi session. They are workarounds with real costs, and on a board with room
// (X4 Pro: ESP32-S3, 512KB internal SRAM + 8MB PSRAM, hardware/SW radio coex)
// they cost without buying anything.
//
// This header names the device class once so those behaviours can be switched
// off in one place instead of sprinkling FREEINK_DEVICE_X4PRO through the
// firmware. Keyed on PSRAM presence rather than on the device macro so any
// future PSRAM-equipped board inherits the same treatment.
#ifndef CROSSPOINT_TIGHT_HEAP
#if defined(BOARD_HAS_PSRAM)
#define CROSSPOINT_TIGHT_HEAP 0
#else
#define CROSSPOINT_TIGHT_HEAP 1
#endif
#endif

// --- Framebuffer-scratch borrow ----------------------------------------------
//
// Three subsystems cannibalise the idle e-ink framebuffer as scratch RAM:
//   * InflateScratchLease   — 32KB deflate dictionary (lib/InflateReader)
//   * JpegScratchLease      — ~20KB JPEGDEC object + MCU rows (lib/JpegToBmpConverter)
//   * TlsFramebufferBorrow  — wolfSSL session + record buffers (src/activities/reader)
//
// They exist because free bytes are not the constraint on the C3 — contiguity
// is. Once the BLE stack has run, the largest free block is capped around 25KB
// for the rest of the session, so a 32KB request fails no matter how many bytes
// are free. The framebuffer is allocated once at boot, is permanently
// contiguous, and e-ink holds its image with no RAM, so it can be lent out and
// repainted afterwards.
//
// The cost is that the framebuffer ends up holding garbage and every caller must
// fully repaint. Any path that instead paints partially shows that garbage as
// on-screen artefacts — which is exactly what WiFi transfers looked like on the
// X4 Pro, where the borrow was never needed in the first place.
#ifndef CROSSPOINT_FB_SCRATCH_BORROW
#define CROSSPOINT_FB_SCRATCH_BORROW CROSSPOINT_TIGHT_HEAP
#endif

// --- BLE exclusivity ---------------------------------------------------------
//
// On the C3 the BLE stack (~56KB, needing a >=30KB contiguous block) cannot
// share the device with WiFi or with a memory-critical operation:
//   * enable() powers WiFi down first (mutual exclusion),
//   * BleMemoryPause tears the stack down for section builds / syncs / a
//     degraded-heap render, leaving the remote to reconnect afterwards,
//   * auto-restore waits out BLE_WIFI_SETTLE_MS because bringing the BT
//     controller up soon after esp_wifi_stop() hard-freezes that chip,
//   * book images are suppressed whenever Bluetooth is in use, because the JPEG
//     decoder's ~36KB fragments the heap into the zone where a later controller
//     init hangs.
//
// None of that applies to a PSRAM board with software coexistence compiled in
// (CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y in the S3 framework libs): BLE can stay
// up through WiFi sessions, chapter builds and image decodes, so the remote
// keeps working instead of dropping its link several times per book.
#ifndef CROSSPOINT_BLE_EXCLUSIVE
#define CROSSPOINT_BLE_EXCLUSIVE CROSSPOINT_TIGHT_HEAP
#endif

// --- Download write coalescing ----------------------------------------------
//
// Bytes to buffer before writing a download to SD, or 0 to write each transport
// chunk straight through. The TLS transport delivers the body in 2KB pieces (a
// stack buffer in SecureHttpClient, sized for an 8KB loop-task stack), and on
// the X4 Pro every SD write additionally bounces through a DMA-capable malloc +
// memcpy in the SDMMC block device, so writing at 2KB granularity pays that per
// 2KB. Coalescing into 32KB writes turns ~16 short SDMMC transactions into one
// multi-sector run.
//
// Not enabled on the C3: there the buffer would have to come out of the same
// heap the TLS session is already struggling to find a block in. On a PSRAM
// board the allocation is >=4KB, so CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096
// places it in PSRAM and it costs no internal DRAM at all.
#ifndef CROSSPOINT_DOWNLOAD_WRITE_BUFFER
#if CROSSPOINT_TIGHT_HEAP
#define CROSSPOINT_DOWNLOAD_WRITE_BUFFER 0
#else
#define CROSSPOINT_DOWNLOAD_WRITE_BUFFER (32 * 1024)
#endif
#endif

// The C3's version of the same thing: no heap, so the buffer is a block of the
// framebuffer arena a download already runs in (TlsFramebufferBorrow::
// acquireScratch), taken after the TLS handshake from whatever the session
// leaves free. This is the most it asks for; what it gets depends on the
// session (a 16KB-record peer leaves less than a 2KB-record one) and may be
// nothing, in which case chunks are written straight through as before. Only
// transfers that run inside a borrow get one. 0 disables it, e.g. to measure
// the difference: compare the "Transfer:" lines HttpDownloader logs.
#ifndef CROSSPOINT_DOWNLOAD_ARENA_WRITE_BUFFER
#if CROSSPOINT_FB_SCRATCH_BORROW
#define CROSSPOINT_DOWNLOAD_ARENA_WRITE_BUFFER (16 * 1024)
#else
#define CROSSPOINT_DOWNLOAD_ARENA_WRITE_BUFFER 0
#endif
#endif

// --- Hardcover automatic sync ------------------------------------------------
//
// When a reading session is written to the stats store, push that book's
// progress to Hardcover from a background task. Every device can push manually
// from Settings > Stats.
//
// Off on the C3: a background task would need WiFi (~40KB) plus a TLS session
// next to a loaded book, which is the shortfall ProgressAutoSync.h measured,
// and a push there can only fit by borrowing the framebuffer — which a task
// running behind the UI cannot do.
#ifndef CROSSPOINT_HARDCOVER_AUTO_SYNC
#define CROSSPOINT_HARDCOVER_AUTO_SYNC (!CROSSPOINT_TIGHT_HEAP)
#endif

// --- Stack for tasks that run a TLS session -----------------------------------
//
// Every task that can run a wolfSSL handshake: the Arduino loop task (all
// foreground network flows: font/dictionary/OPDS/BookFusion downloads, sync,
// OTA, plugins) and the background Hardcover / boot-NTP workers. The C3 build
// uses the WOLFSSL_SP_RISCV32 assembly backend and has run TLS on the default
// 8KB loop task for its whole life. The S3 build unsets it (generic C SP math),
// adds 4096-bit RSA (CROSSPOINT_WOLFSSL_SP_4096), and the Xtensa windowed ABI
// spends more stack per frame — so the same call chain runs deeper on the X4
// Pro. 16KB comes out of internal SRAM (task stacks are not placed in PSRAM),
// which the S3's 512KB affords; the C3 keeps the stock 8KB loop task, where an
// extra 8KB of permanent DRAM is not free.
#ifndef CROSSPOINT_TLS_TASK_STACK_BYTES
#if CROSSPOINT_TIGHT_HEAP
#define CROSSPOINT_TLS_TASK_STACK_BYTES (12 * 1024)
#else
#define CROSSPOINT_TLS_TASK_STACK_BYTES (16 * 1024)
#endif
#endif

// --- SD-card plugins ---------------------------------------------------------
//
// The plugin surfaces (src/activities/plugins, src/util/Plugin*, the web
// server's /plugins host, relay, fetch and plugin-fs routes) are built from
// exactly the allocations the C3 cannot make next to WiFi: a 32KB relay body,
// 48KB API response caps, ArduinoJson pools and a kept-alive wolfSSL session.
// The August 2026 attempt exhausted the X3/X4 heap at runtime. On a PSRAM
// board every allocation of 4KB or more is served from PSRAM
// (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096 in the S3 core), so none of that
// touches internal DRAM there. The native features (OPDS, BookFusion,
// dictionary downloads) stay on every board; plugins are an optional extra.
#ifndef CROSSPOINT_SD_PLUGINS
#define CROSSPOINT_SD_PLUGINS (!CROSSPOINT_TIGHT_HEAP)
#endif

// --- TrueType / OpenType reader fonts ----------------------------------------
//
// Runtime .ttf/.otf rendering (lib/EpdFont/TtfEpdFont over the vendored
// stb_truetype rasteriser) keeps each font file resident and caches the glyphs
// it rasterises: megabytes, every byte of it placed in PSRAM. No version of
// that fits beside an open book on the C3, so the feature does not exist there:
// the rasteriser is not compiled, .ttf/.otf files are invisible to the font
// registry, and the web UI refuses them. Pre-rasterised .cpfont SD fonts stay
// the sideloaded-font route on those boards.
#ifndef CROSSPOINT_VECTOR_FONTS
#define CROSSPOINT_VECTOR_FONTS (!CROSSPOINT_TIGHT_HEAP)
#endif

// --- EPUB heading and block font sizes ----------------------------------------
//
// Lets a book's headings, and blocks its CSS sizes with font-size, be laid out in another
// of the reader font's sizes (built-in, or the extra .cpfont sizes SdCardFontManager loads).
// A page then draws from two or three fonts instead of one, each with its own glyph cache
// and prewarm work. Compiled on every board since 2.0 parity (4 bytes per stored CSS rule
// for font-size). On the C3 boards whether a section uses it is decided at layout time from
// the heap (CrossPointSettings::readerTextLayout, BLOCK_FONT_MIN_FREE_HEAP): with Bluetooth
// up or the heap fragmented, headings keep the body size, and the section cache records which
// way it was laid out, so it rebuilds once there is room again.
#ifndef CROSSPOINT_EPUB_BLOCK_FONT_SIZES
#define CROSSPOINT_EPUB_BLOCK_FONT_SIZES 1
#endif

// --- Built-in reader font in sixteen levels ------------------------------------
//
// The built-in Bookerly is a 2-bit font: four tones a pixel, which is all the
// B/W and 4-tone text paths can show. On a 16-level text page it still has only
// those four, so a diagonal stroke steps where a TrueType or 4-bit SD font is
// smooth. A board with this on links the same fonts with 4-bit glyphs instead
// (lib/EpdFont/builtinFonts/4bit/, fontconvert.py --4bit): the 16-level planes
// draw all sixteen values, and every other path takes the top two bits, which
// are exactly the 2-bit font (EpdFontData::toneInTopBits).
//
// It costs about 150 KB of flash (341 KB of glyph data against 191 KB) and
// doubles the glyph bytes a page keeps decompressed, so it is on only where a
// 16-level text path exists and RAM is not the constraint: the Picco. The X3
// draws 16-level text too, but on the C3's heap; it keeps the 2-bit fonts, and
// 4-bit SD fonts remain its route to sixteen levels.
#ifndef CROSSPOINT_BUILTIN_FONTS_4BIT
#if defined(FREEINK_DEVICE_PICCO) && FREEINK_DEVICE_PICCO
#define CROSSPOINT_BUILTIN_FONTS_4BIT 1
#else
#define CROSSPOINT_BUILTIN_FONTS_4BIT 0
#endif
#endif
