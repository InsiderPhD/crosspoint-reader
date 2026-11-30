#include "SleepCover.h"

#include <BitmapHelpers.h>
#include <BookFusionBookIdStore.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <InflateReader.h>
#include <Logging.h>
#include <Txt.h>
#include <Xtc.h>

#include <cstring>

#include "CrossPointState.h"

namespace SleepCover {

namespace {
// True when an 8-bit cover carries GRAY8_COVER_STAMP, i.e. its tones are the
// source's. Earlier ones (reserved 0) had the thumbnails' shadow lift baked in
// and drew washed out at 16 levels.
bool gray8CoverIsCurrent(const std::string& path) {
  FsFile file;
  if (!Storage.openFileForRead("SLP", path, file)) return false;
  // bfType at 0, bfReserved1 at 6. memcpy: RISC-V faults on unaligned loads.
  uint8_t header[8];
  const bool read = file.read(header, sizeof(header)) == static_cast<int>(sizeof(header));
  file.close();
  if (!read || header[0] != 'B' || header[1] != 'M') return false;
  uint16_t stamp = 0;
  memcpy(&stamp, header + 6, sizeof(stamp));
  return stamp == GRAY8_COVER_STAMP;
}
}  // namespace

bool resolveBmpPath(const GfxRenderer& renderer, const bool cropped, std::string& outPath) {
  LOG_DBG("SLP", "resolveBmpPath: openEpubPath='%s'", APP_STATE.openEpubPath.c_str());

  if (APP_STATE.openEpubPath.empty()) {
    LOG_DBG("SLP", "No cover: openEpubPath is empty");
    return false;
  }

  // Check if the current book is XTC, TXT, or EPUB
  if (FsHelpers::hasXtcExtension(APP_STATE.openEpubPath)) {
    // Handle XTC file
    Xtc lastXtc(APP_STATE.openEpubPath, "/.crosspoint");
    if (!lastXtc.load()) {
      LOG_ERR("SLP", "Failed to load last XTC");
      return false;
    }

    if (!lastXtc.generateCoverBmp()) {
      LOG_ERR("SLP", "Failed to generate XTC cover bmp");
      return false;
    }

    outPath = lastXtc.getCoverBmpPath();
    return true;
  }

  if (FsHelpers::hasTxtExtension(APP_STATE.openEpubPath)) {
    // Handle TXT file - looks for cover image in the same folder
    Txt lastTxt(APP_STATE.openEpubPath, "/.crosspoint");
    if (!lastTxt.load()) {
      LOG_ERR("SLP", "Failed to load last TXT");
      return false;
    }

    if (!lastTxt.generateCoverBmp()) {
      LOG_ERR("SLP", "No cover image found for TXT file");
      return false;
    }

    outPath = lastTxt.getCoverBmpPath();
    return true;
  }

  if (FsHelpers::hasEpubExtension(APP_STATE.openEpubPath)) {
    // Handle EPUB file
    LOG_DBG("SLP", "EPUB path; loading metadata + ensuring cover bmp (cropped=%d)", cropped);
    Epub lastEpub(APP_STATE.openEpubPath, "/.crosspoint");
    // Skip loading css since we only need metadata here. The framebuffer is lent to
    // the load's inflate as its 32KB dictionary (heap may have no contiguous block
    // left this deep into a session); released before any drawing below.
    bool lastEpubLoaded;
    {
      InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());
      lastEpubLoaded = lastEpub.load(true, true);
    }
    if (!lastEpubLoaded) {
      LOG_ERR("SLP", "Failed to load last epub");
      return false;
    }

    if (!lastEpub.generateCoverBmp(cropped)) {
      LOG_ERR("SLP", "Failed to generate cover bmp");
      return false;
    }

    outPath = lastEpub.getCoverBmpPath(cropped);
    LOG_DBG("SLP", "Cover bmp ready at: %s", outPath.c_str());
    return true;
  }

  LOG_DBG("SLP", "No cover: unsupported file extension for %s", APP_STATE.openEpubPath.c_str());
  return false;
}

bool grayVersionOf(const GfxRenderer& renderer, const std::string& coverPath, std::string& grayPath) {
  if (APP_STATE.openEpubPath.empty() || !FsHelpers::hasEpubExtension(APP_STATE.openEpubPath)) return false;
  Epub epub(APP_STATE.openEpubPath, "/.crosspoint");
  bool cropped;
  if (coverPath == epub.getCoverBmpPath(false))
    cropped = false;
  else if (coverPath == epub.getCoverBmpPath(true))
    cropped = true;
  else
    return false;
  const std::string path = epub.getCoverBmpPath(cropped, /*gray=*/true);
  const bool exists = Storage.exists(path.c_str());
  const bool stale = exists && !gray8CoverIsCurrent(path);
  if (!exists || stale) {
    // A BookFusion book's 2-bit covers come from the image BookFusion serves,
    // and its cover refresh (BookFusionCoverCache) writes the gray ones from
    // that image too. A book fetched before this panel had 16 levels (or on a
    // board without them) has none, and a pre-stamp one is lifted. The EPUB's
    // own cover fills in when it decodes at full size. A progressive JPEG
    // decodes at 1/8 (a few dozen pixels wide) and would swap BookFusion's art
    // for a blur, so that one is refused: the stale cover is kept (more tones
    // than the 2-bit one), and with no gray cover at all the 2-bit cover goes
    // to the 16-level draw, where its four tones posterise.
    if (BookFusionBookIdStore::hasBookId(APP_STATE.openEpubPath.c_str())) {
      const std::string held = path + ".held";
      if (stale) {
        Storage.remove(held.c_str());
        Storage.rename(path.c_str(), held.c_str());
      }
      bool built;
      {
        InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());
        built = epub.load(true, true);
      }
      built = built && epub.generateCoverBmp(cropped, /*gray=*/true, /*rejectProgressiveJpeg=*/true);
      if (built) {
        Storage.remove(held.c_str());
        LOG_DBG("SLP", "Gray cover for a BookFusion book built from the EPUB's cover: %s", path.c_str());
        grayPath = path;
        return true;
      }
      if (stale && Storage.rename(held.c_str(), path.c_str())) {
        LOG_DBG("SLP", "BookFusion book with a pre-stamp gray cover; keeping it until the next cover refresh");
        grayPath = path;
        return true;
      }
      LOG_DBG("SLP", "BookFusion book without a gray cover: the 2-bit cover goes to the 16-level draw");
      return false;
    }
    if (stale) {
      LOG_DBG("SLP", "Rebuilding the gray cover with the source tones: %s", path.c_str());
      Storage.remove(path.c_str());
    }
    bool loaded;
    {
      InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());
      loaded = epub.load(true, true);
    }
    if (!loaded || !epub.generateCoverBmp(cropped, /*gray=*/true)) {
      LOG_DBG("SLP", "No 8-bit cover for %s", APP_STATE.openEpubPath.c_str());
      return false;
    }
  }
  grayPath = path;
  return true;
}

}  // namespace SleepCover
