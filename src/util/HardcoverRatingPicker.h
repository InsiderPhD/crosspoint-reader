#pragma once

#include <I18n.h>

#include <cstdio>
#include <memory>
#include <string>

#include "activities/ActivityResult.h"
#include "activities/util/ListPickerActivity.h"

// The "Rate this book on Hardcover" picker, shared by the end-of-book prompt in
// the reader and the Rate row of the book's Hardcover screen: 5 stars down to 1,
// then Not now. ratingFromResult turns the picker's result into 1-5, or 0 for
// Not now / Back. ratingLabel names a stored rating for a subtitle.
namespace HardcoverRatingPicker {

constexpr int ROWS = 6;  // 5..1 stars, Not now

inline std::string starsLabel(const unsigned stars) {
  if (stars == 1) return tr(STR_RATING_ONE_STAR);
  char buf[32];
  snprintf(buf, sizeof(buf), tr(STR_RATING_STARS_FORMAT), stars);
  return buf;
}

inline std::string ratingLabel(const uint8_t rating) {
  return rating >= 1 && rating <= 5 ? starsLabel(rating) : std::string(tr(STR_HARDCOVER_NOT_RATED));
}

inline std::unique_ptr<ListPickerActivity> make(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                const uint8_t currentRating = 0) {
  const int initial = currentRating >= 1 && currentRating <= 5 ? 5 - currentRating : 0;
  return std::make_unique<ListPickerActivity>(
      renderer, mappedInput, tr(STR_RATE_ON_HARDCOVER), ROWS, initial,
      [](const int index) -> std::string {
        if (index == ROWS - 1) return tr(STR_NOT_NOW);
        return starsLabel(static_cast<unsigned>(5 - index));
      },
      nullptr, /*markInitial=*/currentRating != 0);
}

inline uint8_t ratingFromResult(const ActivityResult& result) {
  if (result.isCancelled) return 0;
  const auto* pick = std::get_if<ListPickResult>(&result.data);
  if (!pick || pick->index < 0 || pick->index >= ROWS - 1) return 0;
  return static_cast<uint8_t>(5 - pick->index);
}

}  // namespace HardcoverRatingPicker
