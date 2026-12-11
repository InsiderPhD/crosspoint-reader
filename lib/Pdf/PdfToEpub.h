#pragma once

// PDF -> EPUB conversion with reflowed text. See docs/pdf.md.

#include <cstdint>

#include "PdfDocument.h"
#include "PdfIo.h"
#include "PdfStream.h"

namespace pdf {

class ProgressSink {
 public:
  virtual ~ProgressSink() = default;
  // Called before each page, never while a stream is being decoded (the inflate window is free,
  // so a framebuffer lent as the window may be redrawn). Return false to cancel.
  virtual bool onProgress(uint32_t donePages, uint32_t totalPages) = 0;
};

struct ConvertOptions {
  const char* fallbackTitle = nullptr;  // used when the PDF has no /Title (e.g. the file name)
  ProgressSink* progress = nullptr;
};

struct ConvertResult {
  Status status = Status::Ok;
  uint32_t pages = 0;
  uint32_t textPages = 0;
  uint32_t chapters = 0;
};

// Converts `pdf` into an EPUB written to `epub` (which the caller closes, and deletes on failure).
// `scratch` holds the converter's temporary files; the caller removes it afterwards. `window` is
// the one 32 KB inflate window (INFLATE_WINDOW_BYTES).
ConvertResult convertPdfToEpub(RandomAccessFile& pdf, WritableFile& epub, ScratchDir& scratch, InflateWindow& window,
                               const ConvertOptions& options);

}  // namespace pdf
