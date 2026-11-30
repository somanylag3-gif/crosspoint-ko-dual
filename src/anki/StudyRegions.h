#pragma once

#include <algorithm>

namespace anki {
struct StudyRegions {
  int wordTop = 0;
  int readingTop = 0;
  int meaningTop = 0;
  int exampleTop = 0;
  int meaningRows = 0;
  int exampleRows = 0;

  // Cards without a reading (English) give its row to the meaning.
  bool fit(int height, int wordRows, int wordHeight, int smallHeight, int meaningHeight, bool reading) {
    const bool compact = height < 420;
    wordTop = compact ? 8 : 24;
    readingTop = wordTop + wordRows * wordHeight + 8;
    meaningTop = reading ? readingTop + smallHeight + 8 : readingTop;
    const int exampleHeight = compact ? smallHeight : std::max(2 * smallHeight, height / 4);
    exampleTop = height - exampleHeight;
    meaningRows = (exampleTop - 12 - meaningTop) / meaningHeight;
    exampleRows = exampleHeight / smallHeight;
    return exampleTop - 12 >= meaningTop + meaningHeight && meaningRows >= 1 && exampleRows >= 1;
  }
};
}  // namespace anki
