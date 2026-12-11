#include "EpubImageViewerActivity.h"

#include <Epub/converters/ImageDecoderFactory.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>
#include <utility>

#include "components/UITheme.h"
#include "fontIds.h"

namespace {

constexpr int32_t kCenterScale = 10000;  // EpubImageViewerActivity::CENTER_SCALE

int32_t clampCenter(const int32_t center, const int drawn, const int screen) {
  // When the picture is no larger than the screen it is centred; otherwise the centre may move
  // only as far as keeps the picture covering the screen.
  if (drawn <= screen) return kCenterScale / 2;
  const int32_t half = static_cast<int32_t>(screen) * kCenterScale / (2 * drawn);
  return std::max(half, std::min(kCenterScale - half, center));
}

}  // namespace

EpubImageViewerActivity::EpubImageViewerActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                 std::vector<std::string> imagePaths, const int startIndex)
    : Activity("EpubImageViewer", renderer, mappedInput), imagePaths(std::move(imagePaths)) {
  index = std::max(0, std::min(startIndex, static_cast<int>(this->imagePaths.size()) - 1));
}

void EpubImageViewerActivity::onEnter() {
  Activity::onEnter();
  requestUpdate();
}

void EpubImageViewerActivity::showImage(const int newIndex) {
  if (newIndex < 0 || newIndex >= static_cast<int>(imagePaths.size()) || newIndex == index) return;
  index = newIndex;
  zoomStep = 0;
  centerX = centerY = CENTER_SCALE / 2;
  requestUpdate();
}

void EpubImageViewerActivity::stepZoom(const int tapX, const int tapY, const bool atTap) {
  if (atTap && drawnWidth > 0 && drawnHeight > 0) {
    // Make the tapped point of the picture the new centre, from where it is drawn now.
    const int screenW = renderer.getScreenWidth();
    const int screenH = renderer.getScreenHeight();
    const int32_t left = screenW / 2 - centerX * drawnWidth / CENTER_SCALE;
    const int32_t top = screenH / 2 - centerY * drawnHeight / CENTER_SCALE;
    centerX = std::max<int32_t>(0, std::min<int32_t>(CENTER_SCALE, (tapX - left) * CENTER_SCALE / drawnWidth));
    centerY = std::max<int32_t>(0, std::min<int32_t>(CENTER_SCALE, (tapY - top) * CENTER_SCALE / drawnHeight));
  }
  zoomStep = static_cast<uint8_t>((zoomStep + 1) % ZOOM_STEP_COUNT);
  if (zoomStep == 0) centerX = centerY = CENTER_SCALE / 2;
  requestUpdate();
}

void EpubImageViewerActivity::panByPixels(const int dx, const int dy) {
  if (drawnWidth <= 0 || drawnHeight <= 0) return;
  const int32_t newX = clampCenter(centerX + static_cast<int32_t>(dx) * CENTER_SCALE / drawnWidth, drawnWidth,
                                   renderer.getScreenWidth());
  const int32_t newY = clampCenter(centerY + static_cast<int32_t>(dy) * CENTER_SCALE / drawnHeight, drawnHeight,
                                   renderer.getScreenHeight());
  if (newX == centerX && newY == centerY) return;  // already at that edge: no slow redraw
  centerX = newX;
  centerY = newY;
  requestUpdate();
}

void EpubImageViewerActivity::panByScreenFraction(const int dxNum, const int dyNum, const int den) {
  panByPixels(renderer.getScreenWidth() * dxNum / den, renderer.getScreenHeight() * dyNum / den);
}

void EpubImageViewerActivity::loop() {
  Activity::loop();

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    stepZoom(0, 0, /*atTap=*/false);
    return;
  }

  const bool left = mappedInput.wasReleased(MappedInputManager::Button::Left);
  const bool right = mappedInput.wasReleased(MappedInputManager::Button::Right);
  bool up = mappedInput.wasReleased(MappedInputManager::Button::Up);
  bool down = mappedInput.wasReleased(MappedInputManager::Button::Down);

#if FREEINK_CAP_TOUCH
  // Full Touch records the vertical swipes instead of injecting them as the side keys.
  switch (mappedInput.wasSwipe()) {
    case MappedInputManager::Swipe::Up:
      down = true;  // finger moves up: the next picture, as a page turn would
      break;
    case MappedInputManager::Swipe::Down:
      up = true;
      break;
    default:
      break;
  }

  int tx, ty;
  if (zoomed()) {
    // Drag to pan: swipes are ours while zoomed (ownsSwipes), so the lift of a moving finger
    // arrives here as an ignored swipe end rather than a key press.
    if (mappedInput.wasTouchDownPoint(tx, ty)) {
      dragging = true;
      dragStartX = tx;
      dragStartY = ty;
    }
    if (dragging && mappedInput.wasIgnoredSwipeEnd(tx, ty)) {
      dragging = false;
      panByPixels(dragStartX - tx, dragStartY - ty);
      return;
    }
  }
  if (mappedInput.wasTapPoint(tx, ty)) {
    dragging = false;
    stepZoom(tx, ty, /*atTap=*/true);
    return;
  }
#endif

  if (zoomed()) {
    // A third of the screen per press: enough to move on, enough overlap to keep one's place.
    if (left) panByScreenFraction(-1, 0, 3);
    if (right) panByScreenFraction(1, 0, 3);
    if (up) panByScreenFraction(0, -1, 3);
    if (down) panByScreenFraction(0, 1, 3);
    return;
  }
  if (left || up) showImage(index - 1);
  if (right || down) showImage(index + 1);
}

void EpubImageViewerActivity::drawHints() const {
  const bool several = imagePaths.size() > 1;
  const bool hasPrevious = zoomed() || (several && index > 0);
  const bool hasNext = zoomed() || (several && index + 1 < static_cast<int>(imagePaths.size()));
  char zoomLabel[16];
  const int nextFactor = ZOOM_FACTORS[(zoomStep + 1) % ZOOM_STEP_COUNT];
  snprintf(zoomLabel, sizeof(zoomLabel), "%dx", nextFactor);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), zoomLabel, hasPrevious ? "<" : "", hasNext ? ">" : "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

bool EpubImageViewerActivity::drawPicture() {
  const std::string& path = imagePaths[index];
  ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(path);
  if (!decoder) {
    LOG_ERR("IMV", "No decoder for %s", path.c_str());
    return false;
  }
  ImageDimensions dims{};
  if (!decoder->getDimensions(path, dims) || dims.width <= 0 || dims.height <= 0) {
    LOG_ERR("IMV", "Could not read the size of %s", path.c_str());
    return false;
  }

  // Fit the whole picture on the screen (small pictures are enlarged too: that is the point of
  // the viewer), then apply the zoom.
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  int fitW, fitH;
  if (static_cast<int32_t>(dims.width) * screenH > static_cast<int32_t>(dims.height) * screenW) {
    fitW = screenW;
    fitH = std::max(1, static_cast<int>(static_cast<int32_t>(dims.height) * screenW / dims.width));
  } else {
    fitH = screenH;
    fitW = std::max(1, static_cast<int>(static_cast<int32_t>(dims.width) * screenH / dims.height));
  }
  drawnWidth = fitW * ZOOM_FACTORS[zoomStep];
  drawnHeight = fitH * ZOOM_FACTORS[zoomStep];
  centerX = clampCenter(centerX, drawnWidth, screenW);
  centerY = clampCenter(centerY, drawnHeight, screenH);

  RenderConfig config{static_cast<int>(screenW / 2 - centerX * drawnWidth / CENTER_SCALE),
                      static_cast<int>(screenH / 2 - centerY * drawnHeight / CENTER_SCALE), drawnWidth, drawnHeight};
  config.useExactDimensions = true;
  // No .pxc: this size is never the page's, and a clipped decode cannot be cached anyway.
  const auto draw = [&]() {
    if (!decoder->decodeToFramebuffer(path, renderer, config)) return false;
    drawHints();
    return true;
  };

  // As BmpViewerActivity: a B/W base, then the two grayscale planes, each a fresh decode
  // (re-reading the file costs time; keeping the pixels would cost a second frame of RAM).
  renderer.clearScreen();
  if (!draw()) return false;

  const bool absolute = !gpio.deviceIsX3() && display.getController() == HalDisplay::Controller::UC8279 &&
                        renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Absolute).supported();
  if (absolute) {
    if (!renderer.displayGrayscaleBase(HalDisplay::GrayscaleMode::Absolute)) {
      LOG_ERR("IMV", "Absolute grayscale base refused; showing B/W");
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      return true;
    }
  } else if (!gpio.deviceIsX3() ||
             !renderer.displayGrayscaleBase(HalDisplay::GrayscaleMode::Overlay, HalDisplay::FAST_REFRESH)) {
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }

  bool planesReady = true;
  for (const auto mode : {GfxRenderer::GRAYSCALE_LSB, GfxRenderer::GRAYSCALE_MSB}) {
    renderer.clearScreen(absolute ? 0xFF : 0x00);
    renderer.setRenderMode(mode);
    if (!draw()) {
      planesReady = false;
      break;
    }
    if (mode == GfxRenderer::GRAYSCALE_LSB) {
      renderer.copyGrayscaleLsbBuffers();
    } else {
      renderer.copyGrayscaleMsbBuffers();
    }
  }
  if (planesReady) renderer.displayGrayBuffer();
  renderer.setRenderMode(GfxRenderer::BW);

  // The framebuffer holds a plane now: redraw the B/W frame so the next partial update diffs
  // against what is really on the panel.
  renderer.clearScreen();
  const bool redrawn = draw();
  renderer.cleanupGrayscaleWithFrameBuffer();
  return planesReady && redrawn;
}

void EpubImageViewerActivity::showError() {
  renderer.clearScreen();
  renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2, tr(STR_FIRMWARE_FILE_OPEN_FAILED));
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(HalDisplay::HALF_REFRESH);
}

void EpubImageViewerActivity::render(RenderLock&&) {
  if (imagePaths.empty() || !Storage.exists(imagePaths[index].c_str())) {
    LOG_ERR("IMV", "Picture missing: %s", imagePaths.empty() ? "(none)" : imagePaths[index].c_str());
    showError();
    return;
  }
  const uint32_t t0 = millis();
  if (!drawPicture()) {
    LOG_ERR("IMV", "Could not show %s", imagePaths[index].c_str());
    showError();
    return;
  }
  LOG_DBG("IMV", "Shown %s at %dx (%dx%d) in %lu ms, free heap %u", imagePaths[index].c_str(), ZOOM_FACTORS[zoomStep],
          drawnWidth, drawnHeight, static_cast<unsigned long>(millis() - t0), ESP.getFreeHeap());
}
