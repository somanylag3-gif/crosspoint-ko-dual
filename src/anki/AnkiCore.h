#pragma once

#include <cstddef>
#include <cstdint>

namespace anki {

enum class Rating : uint8_t { None = 0, Again = 1, Good = 3 };
enum class Face : uint8_t { Question, Answer };
enum class RatingHint : uint8_t { Reveal, Select, Confirm };

struct ReviewState {
  uint64_t cardId = 0;
  double stability = 0;
  double difficulty = 0;
  int32_t lastDay = 0;
  int32_t dueDay = 0;
  uint32_t reviews = 0;
  uint32_t lapses = 0;
  uint32_t sequence = 0;
  bool pendingAgain = false;
};

class AnswerControl {
 public:
  Face face = Face::Question;
  Rating selected = Rating::None;
  void reveal();
  bool choose(Rating rating);
  RatingHint hintFor(Rating rating) const;
  void reset();
};

bool parseDate(const char* text, int32_t& day);
bool validUtf8(const uint8_t* bytes, size_t length);
void formatDate(int32_t day, char* out, size_t size);
bool schedule(const ReviewState& previous, int32_t today, Rating rating, ReviewState& next);
uint32_t crc32(const uint8_t* data, size_t length);

// Explicit LE encoding; no packed-struct ABI or unaligned floating-point reads.
constexpr size_t STATE_BYTES = 64;
void encodeState(const ReviewState& state, uint8_t* out);
bool decodeState(const uint8_t* bytes, uint64_t cardId, ReviewState& state);
uint32_t read32(const uint8_t* bytes);
uint64_t read64(const uint8_t* bytes);
void write32(uint8_t* bytes, uint32_t value);
void write64(uint8_t* bytes, uint64_t value);

}  // namespace anki
