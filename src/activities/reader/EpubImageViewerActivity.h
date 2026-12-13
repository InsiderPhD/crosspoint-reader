#pragma once

#include <string>
#include <vector>

#include "../Activity.h"
#include "MappedInputManager.h"

struct Rect;

// Full-screen viewer for the pictures on the reader's current page, with zoom and pan.
//
// Opened by tapping a picture (touch boards) or by the View Images reader action / menu row
// (every board). Each view re-decodes the picture's extracted source file from the book cache
// at the size the zoom asks for: the decoders scale up as well as down and clip whatever falls
// off the screen, so zooming shows real detail rather than enlarged screen pixels, and no frame
// of pixels is held between views (the decoder's own buffer is the only allocation, freed after
// each pass). Progressive JPEGs only decode at 1/8, so they stay soft when zoomed.
//
// A grayscale view costs four decodes and the slow grayscale waveform, so while the user is
// zooming, panning or stepping, each view is one B/W decode and a fast refresh; the grayscale
// pass follows once the input has been quiet for GRAY_SETTLE_MS.
//
// Touch (map-style; no button-hint bar):
//   X, top left            back to the page
//   +/-, bottom right      zoom in / out about the screen centre
//   chevron pad (a +),     as the direction buttons: zoomed, pan a third of the screen that
//     bottom left          way; at fit size, previous (left / up) or next (right / down) picture.
//                          Hidden when it has nothing to do (fit size, one picture).
//   drag                   zoomed: pan (the view follows the finger as fast as the panel
//                          redraws); at fit size: a horizontal swipe steps between pictures
//   pinch / spread         zoom about the fingers' midpoint
//   double tap             zoom in 2x about the tapped point (back to fit size at maximum)
// Buttons:
//   Confirm                zoom in 2x (back to fit size at maximum)
//   Left/Right, Up/Down    at fit size: previous / next picture; zoomed: pan
//   Back                   back to the page
class EpubImageViewerActivity final : public Activity {
 public:
  EpubImageViewerActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::vector<std::string> imagePaths,
                          int startIndex);

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

  // A sub-screen of the reader: keeps the book's settings and the Bluetooth remote.
  bool isReaderActivity() const override { return true; }
  bool consumesTouchInput() const override { return true; }
  // Every drag is ours (pan, or a swipe between pictures); the X button is Back.
  bool ownsSwipes() const override { return true; }

 private:
  // Zoom in percent of the fit-to-screen size.
  static constexpr int MIN_ZOOM_PCT = 100;
  static constexpr int MAX_ZOOM_PCT = 400;
  // The view centre in picture coordinates, in 1/CENTER_SCALE of the width / height.
  static constexpr int32_t CENTER_SCALE = 10000;
  // Quiet time after the last zoom / pan / step before the grayscale pass is drawn.
  static constexpr uint32_t GRAY_SETTLE_MS = 1200;
  // Second tap of a double tap: within this long of the first, and this close to it.
  static constexpr uint32_t DOUBLE_TAP_MS = 400;
  static constexpr int DOUBLE_TAP_SLOP_PX = 48;
  // A held drag re-pans once the finger has moved this far since the last view was requested.
  // Requests made while a view is still being drawn coalesce into one more, so this only
  // filters jitter; the panel's redraw time sets the real rate.
  static constexpr int LIVE_PAN_MIN_PX = 16;
  // Overlay controls: drawn size, gap to the screen edge, gap between grouped buttons, and extra
  // touch slop around each (an exact hit on a neighbour wins over a slop hit).
  static constexpr int CONTROL_SIZE = 52;
  static constexpr int CONTROL_MARGIN = 14;
  static constexpr int CONTROL_GAP = CONTROL_MARGIN / 2;
  static constexpr int CONTROL_TOUCH_SLOP = 10;

  enum class Control : uint8_t { None, Close, ZoomIn, ZoomOut, PanUp, PanDown, PanLeft, PanRight };

  bool zoomed() const { return zoomPct > MIN_ZOOM_PCT; }
  // Picture size at zoom `pct`; 0 until the current picture has been measured by a render.
  int drawnWidthAt(int pct) const;
  int drawnHeightAt(int pct) const;
  void showImage(int newIndex);
  // Move to zoom `pct` keeping the picture point under screen point (sx, sy) where it is.
  void zoomAbout(int pct, int sx, int sy);
  // Show the view at zoom `pct` centred on (cx, cy), clamped so the picture covers the screen.
  void setView(int pct, int32_t cx, int32_t cy);
  void panByPixels(int dx, int dy);
  // A direction press (button or on-screen pad), dirX / dirY each -1, 0 or 1: zoomed, pan a
  // third of the screen that way; at fit size, step to the previous / next picture.
  void arrow(int dirX, int dirY);
  // Pan so the drag that started at dragStart now sits under (x, y).
  void panDragTo(int x, int y);
  // Ask for a quick B/W view now and a grayscale one once input settles.
  void requestInteractiveUpdate();
  void handleTouch();
  bool useOverlayControls() const { return mappedInput.hasTouch(); }
  // The pan pad is shown (and hit-tested) only while arrow() can do something at zoom `pct`.
  bool panPadShown(int pct) const { return pct > MIN_ZOOM_PCT || imagePaths.size() > 1; }
  Rect controlRect(Control control) const;
  Control hitControl(int x, int y) const;
  // Controls for the view being drawn: picture `viewIndex` at zoom `viewPct`.
  void drawControls(int viewIndex, int viewPct) const;
  // Draws picture `viewIndex` at the current zoom and centre (snapshotted at the start).
  bool drawPicture(int viewIndex, bool grayscale);
  void showError();

  std::vector<std::string> imagePaths;
  // View state. Written by loop() (main task) and snapshotted by render() (render task) at
  // its start; each field is a single aligned word, and a view drawn from a half-updated set
  // is immediately superseded by the update request that accompanies every change, so no lock.
  int index = 0;
  int zoomPct = MIN_ZOOM_PCT;
  int32_t centerX = CENTER_SCALE / 2;
  int32_t centerY = CENTER_SCALE / 2;
  // Fit-to-screen size of picture `fitIndex`, measured by render() so loop() can convert
  // finger movement into picture coordinates without opening the file itself.
  int fitIndex = -1;
  int fitWidth = 0;
  int fitHeight = 0;
  // Grayscale pass state. renderGrayscale is read by render() and written by loop(); a stale
  // read only costs one extra B/W or grayscale view.
  volatile bool renderGrayscale = true;  // the first view is drawn in grayscale directly
  bool grayPending = false;
  uint32_t lastChangeMs = 0;
  // Touch drag: where the finger came down, the centre then, and where the last pan landed.
  bool dragging = false;
  int dragStartX = 0;
  int dragStartY = 0;
  int32_t dragOriginCenterX = 0;
  int32_t dragOriginCenterY = 0;
  int dragLastX = 0;
  int dragLastY = 0;
  // First tap of a possible double tap (0 = none pending).
  uint32_t lastTapMs = 0;
  int lastTapX = 0;
  int lastTapY = 0;
};
