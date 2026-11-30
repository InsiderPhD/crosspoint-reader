#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <cstdint>

class Print;
class ZipFile;

// Lends the converter a caller-owned buffer for its two large allocations: the
// ~20KB JPEGDEC decoder object and the MCU row buffer (16 x srcWidth bytes).
// Mirrors InflateScratchLease — on this device the heap's largest free block is
// often capped well below the decoder's needs (BLE fragmentation), while the
// 48KB e-ink framebuffer is contiguous by construction and idle during a
// conversion. With a lease active the pre-flight heap guard drops to what the
// small remaining allocations (row/scaling/dither buffers) actually need.
//
// CALLER CONTRACT: nothing may render for the lifetime of the lease. The lease
// destroys the buffer's contents, so the caller must clear/repaint after.
//
// On PSRAM boards the lease is compiled out (active() always false, buffer left
// untouched); the converter's allocations fit the normal heap there. See
// DevicePolicy.h.
class JpegScratchLease {
 public:
  JpegScratchLease(uint8_t* buffer, size_t length);
  ~JpegScratchLease();

  JpegScratchLease(const JpegScratchLease&) = delete;
  JpegScratchLease& operator=(const JpegScratchLease&) = delete;

  // False when the buffer was too small or another lease is already active;
  // the converter then falls back to malloc + the conservative heap guard.
  bool active() const { return registered; }

 private:
  bool registered = false;
};

class JpegToBmpConverter {
  // `secondSink` (optional) receives a second BMP of the same source at
  // `secondWidth` x `secondHeight`, fed from the same decode: the MCU rows are
  // scaled and dithered twice, the JPEG is entropy-decoded once.
  static bool jpegFileToBmpStreamInternal(FsFile& jpegFile, Print& bmpOut, int targetWidth, int targetHeight,
                                          bool oneBit, bool crop = true, bool eightBit = false,
                                          Print* secondSink = nullptr, int secondWidth = 0, int secondHeight = 0);

 public:
  static bool jpegFileToBmpStream(FsFile& jpegFile, Print& bmpOut, bool crop = true);
  // Same size as jpegFileToBmpStream, but 8-bit grayscale: every tone kept, no
  // dithering (the 16-level sleep cover on the Picco quantizes it to its levels).
  static bool jpegFileToGrayBmpStream(FsFile& jpegFile, Print& bmpOut, bool crop = true);
  // True for a progressive JPEG (SOF2). JPEGDEC decodes those at 1/8 only, so
  // an output larger than an eighth of the source is a blurry upscale: callers
  // that want full tones (the 8-bit sleep cover) can refuse such a source.
  // Walks the marker segments up to the first frame header; leaves the file
  // position undefined.
  static bool jpegFileIsProgressive(FsFile& jpegFile);
  // Convert with custom target size (for thumbnails)
  static bool jpegFileToBmpStreamWithSize(FsFile& jpegFile, Print& bmpOut, int targetMaxWidth, int targetMaxHeight);
  // Two thumbnail sizes from one decode (two home/library heights of the same
  // cover). Costs one extra row buffer, scaling accumulators and ditherer for
  // the second size; the decoder, MCU buffer and tone pre-pass are shared.
  // Both outputs succeed or the call fails; the caller removes both files then.
  static bool jpegFileToBmpStreamsWithSizes(FsFile& jpegFile, Print& first, int firstMaxWidth, int firstMaxHeight,
                                            Print& second, int secondMaxWidth, int secondMaxHeight);
  // Convert to 1-bit BMP (black and white only, no grays) for fast home screen rendering
  static bool jpegFileTo1BitBmpStreamWithSize(FsFile& jpegFile, Print& bmpOut, int targetMaxWidth, int targetMaxHeight);
};
