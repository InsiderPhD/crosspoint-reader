#include "PdfConvertActivity.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_task_wdt.h>

#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "components/UITheme.h"
#include "pdf/PdfSdIo.h"

namespace {
constexpr unsigned long REDRAW_MS = 3000;  // e-ink refreshes are slow: at most one per 3 s
constexpr int REDRAW_STEP = 5;             // … and only when the bar moves 5%

// Feeds the task watchdog during long stretches of SD reads. Runs while the framebuffer may be the
// inflate window, so it must not draw.
void pdfIdle() {
  esp_task_wdt_reset();
  delay(1);
}

uint32_t fnv1a(const std::string& s) {
  uint32_t h = 2166136261u;
  for (const char c : s) {
    h ^= static_cast<uint8_t>(c);
    h *= 16777619u;
  }
  return h;
}
}  // namespace

std::string PdfConvertActivity::epubPathFor(const std::string& pdfPath) {
  const size_t dot = pdfPath.find_last_of('.');
  const size_t slash = pdfPath.find_last_of('/');
  const bool hasExt = dot != std::string::npos && (slash == std::string::npos || dot > slash);
  return (hasExt ? pdfPath.substr(0, dot) : pdfPath) + ".epub";
}

void PdfConvertActivity::onEnter() {
  Activity::onEnter();
  showProgress(0);
}

void PdfConvertActivity::loop() {
  if (!started) {
    started = true;
    convert();
    return;
  }
  if (showingError && (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
                       mappedInput.wasReleased(MappedInputManager::Button::Confirm))) {
    finish();
  }
}

void PdfConvertActivity::showProgress(int percent) {
  renderer.clearScreen();
  const Rect popup = GUI.drawPopup(renderer, tr(STR_CONVERTING_PDF));
  if (percent > 0) GUI.fillPopupProgress(renderer, popup, percent);
  lastDrawMs = millis();
  lastPercent = percent;
}

void PdfConvertActivity::showMessage(const char* message) {
  renderer.clearScreen();
  GUI.drawPopup(renderer, message);
}

bool PdfConvertActivity::onProgress(uint32_t donePages, uint32_t totalPages) {
  esp_task_wdt_reset();
  mappedInput.update();
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) return false;
  const int percent = totalPages ? static_cast<int>(donePages * 100 / totalPages) : 0;
  if (percent >= lastPercent + REDRAW_STEP && millis() - lastDrawMs >= REDRAW_MS) showProgress(percent);
  delay(1);
  return true;
}

void PdfConvertActivity::convert() {
  const std::string epubPath = epubPathFor(pdfPath);
  const std::string partPath = epubPath + ".part";
  char scratchDir[48];
  snprintf(scratchDir, sizeof(scratchDir), "/.crosspoint/pdf_%08lx", static_cast<unsigned long>(fnv1a(pdfPath)));
  LOG_INF("PDF", "Converting %s -> %s (free heap %u)", pdfPath.c_str(), epubPath.c_str(),
          static_cast<unsigned>(ESP.getFreeHeap()));
  const unsigned long startMs = millis();

  pdf::ConvertResult result;
  {
    Storage.mkdir("/.crosspoint");
    SdPdfScratchDir scratch(scratchDir);
    HalFile in;
    std::unique_ptr<SdPdfWriteFile> out;
    auto pdfFile = Storage.openFileForRead("PDF", pdfPath, in) ? makeUniqueNoThrow<SdPdfReadFile>(std::move(in))
                                                               : std::unique_ptr<SdPdfReadFile>();
    if (pdfFile && scratch.prepare()) out = openPdfOutput(partPath.c_str());
    if (!pdfFile || !out) {
      result.status = pdf::Status::Io;
    } else {
      // The framebuffer is the inflate window: nothing else draws while this runs, and the
      // progress popup is repainted into it between pages (see onProgress).
      pdf::InflateWindow window{renderer.getFrameBuffer(), renderer.getBufferSize(), false};
      std::string title = pdfPath.substr(pdfPath.find_last_of('/') + 1);
      title = title.substr(0, title.find_last_of('.'));
      pdf::ConvertOptions options;
      options.fallbackTitle = title.c_str();
      options.progress = this;
      pdf::setIdleHook(pdfIdle);
      result = pdf::convertPdfToEpub(*pdfFile, *out, scratch, window, options);
      pdf::setIdleHook(nullptr);
    }
    const bool closed = out && out->close();
    if (result.status == pdf::Status::Ok && !closed) result.status = pdf::Status::Io;
    out.reset();
    pdfFile.reset();
    scratch.clear();
  }
  LOG_INF("PDF", "%s: %s, %lu pages (%lu with text), %lu chapters, %lu ms", pdfPath.c_str(),
          pdf::statusName(result.status), static_cast<unsigned long>(result.pages),
          static_cast<unsigned long>(result.textPages), static_cast<unsigned long>(result.chapters),
          millis() - startMs);

  if (result.status == pdf::Status::Ok) {
    if (Storage.rename(partPath.c_str(), epubPath.c_str())) {
      // A PDF listed on Home before its first open (a BookFusion download) is the EPUB from now on;
      // its cover path already points into the EPUB's cache. No entry: nothing changes.
      RECENT_BOOKS.updatePath(pdfPath, epubPath, "", "");
      renderer.clearScreen();  // the framebuffer holds inflate history
      onSelectBook(epubPath);
      return;
    }
    LOG_ERR("PDF", "Rename %s failed", partPath.c_str());
    result.status = pdf::Status::Io;
  }
  Storage.remove(partPath.c_str());
  if (result.status == pdf::Status::Cancelled) {
    renderer.clearScreen();
    finish();
    return;
  }
  const char* message = tr(STR_PDF_CONVERT_FAILED);
  if (result.status == pdf::Status::Encrypted) message = tr(STR_PDF_ENCRYPTED);
  if (result.status == pdf::Status::NoText) message = tr(STR_PDF_NO_TEXT);
  showMessage(message);
  showingError = true;
}
