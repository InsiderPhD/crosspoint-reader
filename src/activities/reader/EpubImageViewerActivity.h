#pragma once

#include <string>
#include <vector>

#include "../Activity.h"
#include "MappedInputManager.h"

// Full-screen viewer for the pictures on the reader's current page, with zoom and pan.
//
// Opened by tapping a picture (touch boards) or by the View Images reader action / menu row
// (every board). Each view re-decodes the picture's extracted source file from the book cache
// at the size the zoom asks for: the decoders scale up as well as down and clip whatever falls
// off the screen, so zooming shows real detail rather than enlarged screen pixels, and no frame
// of pixels is held between views (the decoder's own buffer is the only allocation, freed after
// each pass). Progressive JPEGs only decode at 1/8, so they stay soft when zoomed.
//
// Controls:
//   Confirm / tap          zoom in (1x -> 2x -> 4x -> 1x); a tap centres on the tapped point
//   Left/Right, Up/Down    at 1x: previous / next picture on the page; zoomed: pan
//   drag (touch, zoomed)   pan
//   Back                   return to the page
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
  // Zoomed, a drag pans the picture; at 1x the swipes keep their usual meaning (left = Back).
  bool ownsSwipes() const override { return zoomStep > 0; }

 private:
  static constexpr uint8_t ZOOM_FACTORS[] = {1, 2, 4};
  static constexpr uint8_t ZOOM_STEP_COUNT = sizeof(ZOOM_FACTORS);
  // The view centre in picture coordinates, in 1/CENTER_SCALE of the width / height.
  static constexpr int32_t CENTER_SCALE = 10000;

  bool zoomed() const { return zoomStep > 0; }
  void showImage(int newIndex);
  void stepZoom(int tapX, int tapY, bool atTap);
  // Pan by a fraction of the screen (sign gives the direction), clamped to the picture.
  void panByScreenFraction(int dxNum, int dyNum, int den);
  void panByPixels(int dx, int dy);
  void drawHints() const;
  bool drawPicture();
  void showError();

  std::vector<std::string> imagePaths;
  int index = 0;
  uint8_t zoomStep = 0;
  int32_t centerX = CENTER_SCALE / 2;
  int32_t centerY = CENTER_SCALE / 2;
  // Size the picture is drawn at for the current zoom, kept from the last render so
  // pans can be expressed in screen pixels.
  int drawnWidth = 0;
  int drawnHeight = 0;
  // Touch drag (zoomed): where the finger came down and the centre at that moment.
  bool dragging = false;
  int dragStartX = 0;
  int dragStartY = 0;
};
