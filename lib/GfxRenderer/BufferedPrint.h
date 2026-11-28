#pragma once

#include <Print.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>

// Batches small writes before they reach the underlying Print (ported from witchhunt-reader
// 92487975e; buffer cut to 2 KB for the C3's heap).
//
// Every BMP writer here emits one file write per output row, and a row is small: a 1-bit
// 340x540 cover thumbnail is 44 bytes a row, so it reached the card as 540 separate writes.
// That is expensive twice over on this stack -- a bare FsFile call costs ~1.5 ms whatever its
// size (in witchhunt this arithmetic cost a 1732-spine first-open index ~28 s), and a sub-sector write is worse still
// because the driver has to read the sector back before it can modify it. Measured on X4 through PixelCache, a 116-byte
// row write ran ~3.7 ms, which put a pair of cover thumbnails at ~3.4 s of pure call overhead.
//
// Wrapping the sink is the whole fix: the converters go on writing a row at a time and the rows
// coalesce here into 2 KB transfers. Nothing about the bytes changes, only how many calls carry
// them.
class BufferedPrint final : public Print {
 public:
  static constexpr size_t DEFAULT_BUFFER_BYTES = 2048;  // transient, only while a cover/thumb converts

  explicit BufferedPrint(Print& out, const size_t bufferBytes = DEFAULT_BUFFER_BYTES) : out_(out) {
    // nothrow: a failed allocation degrades to pass-through, which is exactly the old
    // behaviour, so a tight heap costs speed and never correctness.
    buf_.reset(new (std::nothrow) uint8_t[bufferBytes]);
    cap_ = buf_ ? bufferBytes : 0;
  }
  ~BufferedPrint() override { flushBuffer(); }
  BufferedPrint(const BufferedPrint&) = delete;
  BufferedPrint& operator=(const BufferedPrint&) = delete;

  size_t write(const uint8_t b) override { return write(&b, 1); }

  size_t write(const uint8_t* data, const size_t n) override {
    if (cap_ == 0) return forward(data, n);
    // A payload that cannot fit is not worth splitting: drain first so ordering holds, then
    // hand it straight to the sink -- it is already a large write, the kind this exists to make.
    if (n >= cap_) {
      if (!flushBuffer()) return 0;
      return forward(data, n);
    }
    if (fill_ + n > cap_) {
      // Full: send what ends on a sector boundary and keep the tail (see writeWholeSectors);
      // only when even that leaves no room does the whole buffer go.
      if (!writeWholeSectors()) return 0;
      if (fill_ + n > cap_ && !flushBuffer()) return 0;
    }
    memcpy(buf_.get() + fill_, data, n);
    fill_ += n;
    return n;
  }

  // Where in the sink's file the next buffered byte lands, so a full buffer can be sent in whole
  // 512 B card sectors (writeWholeSectors). SdFat takes a write that starts or ends inside a
  // sector through its one-sector cache and puts that sector on the card the moment it fills,
  // one card command a sector; whole sectors go out as one multi-sector command, which costs the
  // card about what one sector does (witchhunt-reader 579f65c32 measured 5 to 10 ms a command on
  // the X4 Pro's card). Call it while nothing is staged, with file.position(); unknown (the
  // default, and the cover converters' case) means a full buffer is flushed whole, as before.
  void setSinkPosition(const size_t position) {
    sinkPos_ = position;
    sinkPosKnown_ = true;
  }

  // Named flushBuffer(), not flush(): Print already declares a `virtual void flush()`, and
  // silently overriding it with a different return type is a compile error on device and a
  // trap everywhere else. Callers should call this explicitly and fold the result into their
  // own success, so a write that fails at the very end is not reported as a complete file;
  // the destructor call is a best-effort backstop for paths that bail out early.
  bool flushBuffer() {
    if (fill_ == 0) return true;
    const size_t n = fill_;
    fill_ = 0;  // cleared first: a failing sink must not make every later flush retry the same bytes
    return forward(buf_.get(), n) == n;
  }

  // Sticky: true once the sink has refused or shortened ANY write. A buffered write() reports
  // success as soon as the bytes are staged, so the failure only shows up at a later flush --
  // possibly inside a write() whose return value the caller ignores. Callers that reuse one
  // BufferedPrint across several units of work (a section's pages) check this after each
  // flushBuffer() so a short write can never be reported as a complete file.
  bool failed() const { return failed_; }
  // False when the allocation failed and every write is passed straight through.
  bool buffered() const { return cap_ != 0; }

 private:
  static constexpr size_t CARD_SECTOR_BYTES = 512;

  size_t forward(const uint8_t* data, const size_t n) {
    const size_t written = out_.write(data, n);
    sinkPos_ += written;
    if (written != n) failed_ = true;
    return written;
  }

  // A full buffer goes out up to the last sector boundary of the FILE; the bytes past it stay for
  // the next write, so every write but a flush reaches the card in whole sectors. The bytes on
  // the card are the same. Nothing goes when the sink position is unknown or no whole sector is
  // buffered (the tail of a 2 KB buffer that started mid-sector can be up to 511 B).
  bool writeWholeSectors() {
    if (!sinkPosKnown_) return true;
    const size_t pastBoundary = (sinkPos_ + fill_) % CARD_SECTOR_BYTES;
    if (fill_ <= pastBoundary) return true;
    const size_t whole = fill_ - pastBoundary;
    uint8_t* const base = buf_.get();
    if (forward(base, whole) != whole) {
      fill_ = 0;  // as flushBuffer(): what the sink refused is gone either way
      return false;
    }
    memmove(base, base + whole, pastBoundary);
    fill_ = pastBoundary;
    return true;
  }

  Print& out_;
  std::unique_ptr<uint8_t[]> buf_;
  size_t cap_ = 0;
  size_t fill_ = 0;
  size_t sinkPos_ = 0;
  bool sinkPosKnown_ = false;
  bool failed_ = false;
};
