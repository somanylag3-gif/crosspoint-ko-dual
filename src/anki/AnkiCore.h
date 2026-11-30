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

// --- CrossPoint KO Dual: review journal for merging separately studied progress -----------------------------------
// Every evaluation this unit commits on its own (Single study, or as the Dual left unit) is appended to its journal
// with the card's state just before and just after. When two units link, the left unit applies the other unit's new
// entries (see docs/ko-dual/anki-dual-design.md). Card progress files and their format are unchanged.
struct JournalEntry {
  uint32_t deviceId = 0;     // the unit that made the evaluation (random, chosen once per SD card)
  uint32_t seq = 0;          // 1, 2, 3... per unit: the entry's position in that unit's journal
  uint32_t fingerprint = 0;  // of the deck (Deck::fingerprint)
  bool combined = false;     // the Combined-study profile rather than the single deck
  int32_t day = 0;
  Rating rating = Rating::None;
  ReviewState before;  // its cardId is the card's
  ReviewState after;
};
constexpr size_t JOURNAL_ENTRY_BYTES = 160;
void encodeJournal(const JournalEntry& entry, uint8_t* out);
bool decodeJournal(const uint8_t* bytes, JournalEntry& entry);

enum class MergeResult : uint8_t {
  Skipped,   // this unit already holds the entry's result
  Adopted,   // this unit was where the entry started: take the other unit's result bit for bit
  Merged,    // this unit studied the card too: the entry's rating is applied on top (an approximation)
  Rejected,  // invalid entry or state; nothing to write
};
// Decides how a remote journal entry changes this unit's state `local` of the same card (Missing loads as a fresh
// state with only the cardId set). On Adopted/Merged, `out` is the state to store; its sequence is always above
// local's, so the peer can install it over its own copy.
MergeResult mergeRemote(const ReviewState& local, const JournalEntry& entry, ReviewState& out);

}  // namespace anki
