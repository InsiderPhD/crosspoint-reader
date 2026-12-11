#pragma once

#include <PdfToEpub.h>

#include <string>

#include "../Activity.h"

// Converts a PDF into an EPUB beside it (Book.pdf -> Book.epub) with lib/Pdf, showing progress,
// then opens the EPUB. Back cancels. See docs/pdf.md.
//
// Memory: the conversion's one large buffer, its 32 KB inflate window, is the framebuffer (idle
// while it runs; the progress popup is redrawn into it between pages, when no stream is being
// inflated). Everything else is a few tens of KB, freed when the conversion returns.
class PdfConvertActivity final : public Activity, private pdf::ProgressSink {
 public:
  PdfConvertActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string pdfPath)
      : Activity("PdfConvert", renderer, mappedInput), pdfPath(std::move(pdfPath)) {}

  // "dir/Book.pdf" -> "dir/Book.epub"
  static std::string epubPathFor(const std::string& pdfPath);

  void onEnter() override;
  void loop() override;
  bool preventAutoSleep() override { return true; }

 private:
  bool onProgress(uint32_t donePages, uint32_t totalPages) override;
  void convert();
  void showProgress(int percent);
  void showMessage(const char* message);

  std::string pdfPath;
  bool started = false;
  bool showingError = false;
  unsigned long lastDrawMs = 0;
  int lastPercent = -1;
};
