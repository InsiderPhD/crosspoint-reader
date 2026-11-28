#pragma once

#include <functional>  // not used here; kept because includers have relied on it transitively
#include <initializer_list>
#include <vector>  // not used here; kept because includers have relied on it transitively

#include "FunctionRef.h"
#include "MappedInputManager.h"

class ButtonNavigator final {
  // Every list screen calls in here on every loop pass, pressed or not, so nothing on these
  // paths may touch the heap. Callbacks run before the call returns and are never kept, so
  // they are FunctionRefs: on the C3 a std::function keeps only 8 bytes inline, and a lambda
  // with three captures (XtcReaderChapterSelectionActivity, ClipSelectionActivity) went to the
  // heap on every pass.
  using Callback = FunctionRef<void()>;
  // A borrowed view over a constant array: consumed synchronously inside the
  // on*() call and never stored. This was std::vector, so every poll of every
  // list screen heap-allocated (and freed) a two-element vector per on*() call,
  // i.e. several small malloc/free pairs per loop pass for the whole time a
  // menu was open. A braced list of enum constants is backed by a static
  // read-only array, so call sites keep writing {Button::Left}.
  using Buttons = std::initializer_list<MappedInputManager::Button>;

  const uint16_t continuousStartMs;
  const uint16_t continuousIntervalMs;
  uint32_t lastPressTime = 0;
  uint32_t lastContinuousNavTime = 0;
  bool hasRepeated = false;
  static const MappedInputManager* mappedInput;

  [[nodiscard]] bool shouldNavigateContinuously(MappedInputManager::Button button) const;

 public:
  explicit ButtonNavigator(const uint16_t continuousIntervalMs = 500, const uint16_t continuousStartMs = 500)
      : continuousStartMs(continuousStartMs), continuousIntervalMs(continuousIntervalMs) {}

  static void setMappedInputManager(const MappedInputManager& mappedInputManager) { mappedInput = &mappedInputManager; }

  void onNext(Callback callback);
  void onPrevious(Callback callback);
  void onPressAndContinuous(const Buttons& buttons, Callback callback);

  void onNextPress(Callback callback);
  void onPreviousPress(Callback callback);
  void onPress(const Buttons& buttons, Callback callback);

  void onNextRelease(Callback callback);
  void onPreviousRelease(Callback callback);
  void onRelease(const Buttons& buttons, Callback callback);

  void onNextContinuous(Callback callback);
  void onPreviousContinuous(Callback callback);
  void onContinuous(const Buttons& buttons, Callback callback);

  [[nodiscard]] static int nextIndex(int currentIndex, int totalItems);
  [[nodiscard]] static int previousIndex(int currentIndex, int totalItems);

  [[nodiscard]] static int nextPageIndex(int currentIndex, int totalItems, int itemsPerPage);
  [[nodiscard]] static int previousPageIndex(int currentIndex, int totalItems, int itemsPerPage);

  // Static storage: returning a braced list directly would hand back a view of
  // an array that dies with the function's return statement.
  [[nodiscard]] static Buttons getNextButtons() {
    static constexpr Buttons buttons = {MappedInputManager::Button::Down, MappedInputManager::Button::Right};
    return buttons;
  }
  [[nodiscard]] static Buttons getPreviousButtons() {
    static constexpr Buttons buttons = {MappedInputManager::Button::Up, MappedInputManager::Button::Left};
    return buttons;
  }
};