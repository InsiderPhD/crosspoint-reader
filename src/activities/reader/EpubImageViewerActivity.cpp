#include "EpubImageViewerActivity.h"

#include <Epub/converters/ImageDecoderFactory.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>
#include <cstdlib>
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

int EpubImageViewerActivity::drawnWidthAt(const int pct) const { return fitIndex == index ? fitWidth * pct / 100 : 0; }

int EpubImageViewerActivity::drawnHeightAt(const int pct) const {
  return fitIndex == index ? fitHeight * pct / 100 : 0;
}

void EpubImageViewerActivity::showImage(const int newIndex) {
  if (newIndex < 0 || newIndex >= static_cast<int>(imagePaths.size()) || newIndex == index) return;
  index = newIndex;
  zoomPct = MIN_ZOOM_PCT;
  centerX = centerY = CENTER_SCALE / 2;
  requestInteractiveUpdate();
}

void EpubImageViewerActivity::requestInteractiveUpdate() {
  renderGrayscale = false;
  grayPending = true;
  lastChangeMs = millis();
  requestUpdate();
}

void EpubImageViewerActivity::setView(int pct, int32_t cx, int32_t cy) {
  pct = std::max(MIN_ZOOM_PCT, std::min(MAX_ZOOM_PCT, pct));
  const int w = drawnWidthAt(pct);
  const int h = drawnHeightAt(pct);
  if (w > 0 && h > 0) {
    cx = clampCenter(cx, w, renderer.getScreenWidth());
    cy = clampCenter(cy, h, renderer.getScreenHeight());
  } else if (pct == MIN_ZOOM_PCT) {
    cx = cy = CENTER_SCALE / 2;
  }
  if (pct == zoomPct && cx == centerX && cy == centerY) return;  // nothing moves: no slow redraw
  zoomPct = pct;
  centerX = cx;
  centerY = cy;
  requestInteractiveUpdate();
}

void EpubImageViewerActivity::zoomAbout(int pct, const int sx, const int sy) {
  pct = std::max(MIN_ZOOM_PCT, std::min(MAX_ZOOM_PCT, pct));
  const int oldW = drawnWidthAt(zoomPct);
  const int oldH = drawnHeightAt(zoomPct);
  const int newW = drawnWidthAt(pct);
  const int newH = drawnHeightAt(pct);
  if (oldW <= 0 || oldH <= 0 || newW <= 0 || newH <= 0) {
    setView(pct, centerX, centerY);  // not measured yet: zoom about the current centre
    return;
  }
  // The picture point under (sx, sy) now, in picture units, stays under (sx, sy) after.
  const int32_t offX = sx - renderer.getScreenWidth() / 2;
  const int32_t offY = sy - renderer.getScreenHeight() / 2;
  const int32_t picX = centerX + offX * CENTER_SCALE / oldW;
  const int32_t picY = centerY + offY * CENTER_SCALE / oldH;
  setView(pct, picX - offX * CENTER_SCALE / newW, picY - offY * CENTER_SCALE / newH);
}

void EpubImageViewerActivity::panByPixels(const int dx, const int dy) {
  const int w = drawnWidthAt(zoomPct);
  const int h = drawnHeightAt(zoomPct);
  if (w <= 0 || h <= 0) return;
  setView(zoomPct, centerX + static_cast<int32_t>(dx) * CENTER_SCALE / w,
          centerY + static_cast<int32_t>(dy) * CENTER_SCALE / h);
}

void EpubImageViewerActivity::panDragTo(const int x, const int y) {
  const int w = drawnWidthAt(zoomPct);
  const int h = drawnHeightAt(zoomPct);
  if (w <= 0 || h <= 0) return;
  // The picture follows the finger: moving it right shows more of the left.
  setView(zoomPct, dragOriginCenterX + static_cast<int32_t>(dragStartX - x) * CENTER_SCALE / w,
          dragOriginCenterY + static_cast<int32_t>(dragStartY - y) * CENTER_SCALE / h);
}

void EpubImageViewerActivity::arrow(const int dirX, const int dirY) {
  if (zoomed()) {
    // A third of the screen per press: enough to move on, enough overlap to keep one's place.
    panByPixels(dirX * renderer.getScreenWidth() / 3, dirY * renderer.getScreenHeight() / 3);
    return;
  }
  showImage(dirX + dirY < 0 ? index - 1 : index + 1);
}

Rect EpubImageViewerActivity::controlRect(const Control control) const {
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  int cornerTop, cornerBottom;
  renderer.getOrientedCornerClearance(&cornerTop, &cornerBottom);
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  constexpr int pitch = CONTROL_SIZE + CONTROL_GAP;
  // The bottom row of both groups: the - button and the pad's down chevron.
  const int bottomRowY = screenH - bottom - CONTROL_MARGIN - CONTROL_SIZE;
  // Zoom buttons stacked in the bottom-right corner, + above -, as on a map.
  const int zoomX = screenW - right - std::max(CONTROL_MARGIN, cornerBottom) - CONTROL_SIZE;
  // Pan pad in the bottom-left corner, laid out as a + (three columns, three rows, no centre).
  const int padX = left + std::max(CONTROL_MARGIN, cornerBottom);
  switch (control) {
    case Control::Close:
      return Rect(left + std::max(CONTROL_MARGIN, cornerTop), top + CONTROL_MARGIN, CONTROL_SIZE, CONTROL_SIZE);
    case Control::ZoomIn:
      return Rect(zoomX, bottomRowY - pitch, CONTROL_SIZE, CONTROL_SIZE);
    case Control::ZoomOut:
      return Rect(zoomX, bottomRowY, CONTROL_SIZE, CONTROL_SIZE);
    case Control::PanUp:
      return Rect(padX + pitch, bottomRowY - 2 * pitch, CONTROL_SIZE, CONTROL_SIZE);
    case Control::PanDown:
      return Rect(padX + pitch, bottomRowY, CONTROL_SIZE, CONTROL_SIZE);
    case Control::PanLeft:
      return Rect(padX, bottomRowY - pitch, CONTROL_SIZE, CONTROL_SIZE);
    case Control::PanRight:
      return Rect(padX + 2 * pitch, bottomRowY - pitch, CONTROL_SIZE, CONTROL_SIZE);
    case Control::None:
      break;
  }
  return Rect();
}

EpubImageViewerActivity::Control EpubImageViewerActivity::hitControl(const int x, const int y) const {
  if (!useOverlayControls()) return Control::None;
  static constexpr Control CONTROLS[] = {Control::Close,   Control::ZoomIn,  Control::ZoomOut, Control::PanUp,
                                         Control::PanDown, Control::PanLeft, Control::PanRight};
  const bool padShown = panPadShown(zoomPct);
  // Exact hits first: the pad's buttons sit closer together than twice the slop.
  for (const int slop : {0, CONTROL_TOUCH_SLOP}) {
    for (const Control control : CONTROLS) {
      const bool onPad = control == Control::PanUp || control == Control::PanDown || control == Control::PanLeft ||
                         control == Control::PanRight;
      if (onPad && !padShown) continue;
      const Rect r = controlRect(control);
      if (x >= r.x - slop && x < r.x + r.width + slop && y >= r.y - slop && y < r.y + r.height + slop) {
        return control;
      }
    }
  }
  return Control::None;
}

void EpubImageViewerActivity::handleTouch() {
#if FREEINK_CAP_TOUCH
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  int tx, ty;

  // Pinch / spread: reported on release, never also as a tap or a swipe.
  int scalePct;
  if (mappedInput.wasPinchPoint(scalePct, tx, ty)) {
    dragging = false;
    lastTapMs = 0;
    zoomAbout(zoomPct * scalePct / 100, tx, ty);
    return;
  }

  if (mappedInput.wasTouchDownPoint(tx, ty)) {
    // A press on a control is that control's tap, not the start of a pan.
    dragging = hitControl(tx, ty) == Control::None;
    dragStartX = dragLastX = tx;
    dragStartY = dragLastY = ty;
    dragOriginCenterX = centerX;
    dragOriginCenterY = centerY;
  }

  // Set when a held drag has already moved the view: its lift is then the end of that pan,
  // even when the finger travelled too little for the SDK to call it a swipe (it reports a tap).
  const bool dragPanned = dragging && (dragLastX != dragStartX || dragLastY != dragStartY);
  if (dragging) {
    int ex, ey;
    if (mappedInput.wasIgnoredSwipeEnd(ex, ey)) {
      dragging = false;
      lastTapMs = 0;
      if (zoomed()) {
        panDragTo(ex, ey);
      } else {
        // Fit size: the swipe steps between pictures. Finger moving left or up = next, as a page turn.
        const int dx = ex - dragStartX;
        const int dy = ey - dragStartY;
        const bool forward = std::abs(dx) >= std::abs(dy) ? dx < 0 : dy < 0;
        showImage(forward ? index + 1 : index - 1);
      }
      return;
    }
    int hx, hy;
    if (mappedInput.heldTouchPoint(hx, hy)) {
      if (zoomed() && (std::abs(hx - dragLastX) >= LIVE_PAN_MIN_PX || std::abs(hy - dragLastY) >= LIVE_PAN_MIN_PX)) {
        dragLastX = hx;
        dragLastY = hy;
        panDragTo(hx, hy);
      }
    } else {
      dragging = false;  // lifted (a tap, handled below), or a second finger made it a pinch
    }
  }

  if (!mappedInput.wasTapPoint(tx, ty)) return;
  if (dragPanned) {
    lastTapMs = 0;
    return;
  }
  switch (hitControl(tx, ty)) {
    case Control::Close:
      finish();
      return;
    case Control::ZoomIn:
      lastTapMs = 0;
      zoomAbout(zoomPct * 2, screenW / 2, screenH / 2);
      return;
    case Control::ZoomOut:
      lastTapMs = 0;
      zoomAbout(zoomPct / 2, screenW / 2, screenH / 2);
      return;
    case Control::PanUp:
      lastTapMs = 0;
      arrow(0, -1);
      return;
    case Control::PanDown:
      lastTapMs = 0;
      arrow(0, 1);
      return;
    case Control::PanLeft:
      lastTapMs = 0;
      arrow(-1, 0);
      return;
    case Control::PanRight:
      lastTapMs = 0;
      arrow(1, 0);
      return;
    case Control::None:
      break;
  }
  const uint32_t now = millis();
  if (lastTapMs != 0 && now - lastTapMs <= DOUBLE_TAP_MS && std::abs(tx - lastTapX) <= DOUBLE_TAP_SLOP_PX &&
      std::abs(ty - lastTapY) <= DOUBLE_TAP_SLOP_PX) {
    lastTapMs = 0;
    zoomAbout(zoomPct >= MAX_ZOOM_PCT ? MIN_ZOOM_PCT : zoomPct * 2, tx, ty);
    return;
  }
  // A single tap does nothing by itself: wait for a possible second one.
  lastTapMs = now != 0 ? now : 1;
  lastTapX = tx;
  lastTapY = ty;
#endif
}

void EpubImageViewerActivity::loop() {
  Activity::loop();

  if (grayPending && !dragging && millis() - lastChangeMs >= GRAY_SETTLE_MS) {
    grayPending = false;
    renderGrayscale = true;
    requestUpdate();
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    zoomAbout(zoomPct >= MAX_ZOOM_PCT ? MIN_ZOOM_PCT : zoomPct * 2, renderer.getScreenWidth() / 2,
              renderer.getScreenHeight() / 2);
    return;
  }

  handleTouch();

  if (mappedInput.wasReleased(MappedInputManager::Button::Left)) {
    arrow(-1, 0);
  } else if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
    arrow(1, 0);
  } else if (mappedInput.wasReleased(MappedInputManager::Button::Up)) {
    arrow(0, -1);
  } else if (mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    arrow(0, 1);
  }
}

void EpubImageViewerActivity::drawControls(const int viewIndex, const int viewPct) const {
  const bool viewZoomed = viewPct > MIN_ZOOM_PCT;
  if (useOverlayControls()) {
    GUI.drawOverlayButton(renderer, controlRect(Control::Close), OverlayGlyph::Close);
    GUI.drawOverlayButton(renderer, controlRect(Control::ZoomIn), OverlayGlyph::Plus);
    GUI.drawOverlayButton(renderer, controlRect(Control::ZoomOut), OverlayGlyph::Minus);
    if (panPadShown(viewPct)) {
      GUI.drawOverlayButton(renderer, controlRect(Control::PanUp), OverlayGlyph::ChevronUp);
      GUI.drawOverlayButton(renderer, controlRect(Control::PanDown), OverlayGlyph::ChevronDown);
      GUI.drawOverlayButton(renderer, controlRect(Control::PanLeft), OverlayGlyph::ChevronLeft);
      GUI.drawOverlayButton(renderer, controlRect(Control::PanRight), OverlayGlyph::ChevronRight);
    }
    return;
  }
  const bool several = imagePaths.size() > 1;
  const bool hasPrevious = viewZoomed || (several && viewIndex > 0);
  const bool hasNext = viewZoomed || (several && viewIndex + 1 < static_cast<int>(imagePaths.size()));
  char zoomLabel[16];
  const int nextPct = viewPct >= MAX_ZOOM_PCT ? MIN_ZOOM_PCT : std::min(MAX_ZOOM_PCT, viewPct * 2);
  snprintf(zoomLabel, sizeof(zoomLabel), "%dx", nextPct / 100);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), zoomLabel, hasPrevious ? "<" : "", hasNext ? ">" : "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

bool EpubImageViewerActivity::drawPicture(const int viewIndex, const bool grayscale) {
  // One consistent view for every pass of this render, whatever loop() changes meanwhile.
  const int viewPct = zoomPct;
  int32_t viewCenterX = centerX;
  int32_t viewCenterY = centerY;
  const std::string& path = imagePaths[viewIndex];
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
  // Publish the fit size for loop()'s pan / zoom maths; the index last, so a reader that sees
  // it match also sees this picture's size.
  fitWidth = fitW;
  fitHeight = fitH;
  fitIndex = viewIndex;
  const int drawnWidth = fitW * viewPct / 100;
  const int drawnHeight = fitH * viewPct / 100;
  viewCenterX = clampCenter(viewCenterX, drawnWidth, screenW);
  viewCenterY = clampCenter(viewCenterY, drawnHeight, screenH);

  RenderConfig config{static_cast<int>(screenW / 2 - viewCenterX * drawnWidth / CENTER_SCALE),
                      static_cast<int>(screenH / 2 - viewCenterY * drawnHeight / CENTER_SCALE), drawnWidth,
                      drawnHeight};
  config.useExactDimensions = true;
  // No .pxc: this size is never the page's, and a clipped decode cannot be cached anyway.
  const auto draw = [&]() {
    if (!decoder->decodeToFramebuffer(path, renderer, config)) return false;
    drawControls(viewIndex, viewPct);
    return true;
  };

  // As BmpViewerActivity: a B/W base, then the two grayscale planes, each a fresh decode
  // (re-reading the file costs time; keeping the pixels would cost a second frame of RAM).
  renderer.clearScreen();
  if (!draw()) return false;

  if (!grayscale) {
    // Interactive view: one decode, fast refresh. The grayscale pass comes once input settles.
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    return true;
  }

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
  if (useOverlayControls()) {
    // The X is the only way back on a board without front buttons (the viewer owns swipes).
    GUI.drawOverlayButton(renderer, controlRect(Control::Close), OverlayGlyph::Close);
  } else {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
  renderer.displayBuffer(HalDisplay::HALF_REFRESH);
}

void EpubImageViewerActivity::render(RenderLock&&) {
  const int viewIndex = index;
  if (imagePaths.empty() || !Storage.exists(imagePaths[viewIndex].c_str())) {
    LOG_ERR("IMV", "Picture missing: %s", imagePaths.empty() ? "(none)" : imagePaths[viewIndex].c_str());
    showError();
    return;
  }
  const uint32_t t0 = millis();
  const bool grayscale = renderGrayscale;
  if (!drawPicture(viewIndex, grayscale)) {
    LOG_ERR("IMV", "Could not show %s", imagePaths[viewIndex].c_str());
    showError();
    return;
  }
  LOG_DBG("IMV", "Shown %s at %d%% (%s) in %lu ms, free heap %u", imagePaths[viewIndex].c_str(), zoomPct,
          grayscale ? "gray" : "B/W", static_cast<unsigned long>(millis() - t0), ESP.getFreeHeap());
}
