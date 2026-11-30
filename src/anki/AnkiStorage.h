#pragma once

#include <HalStorage.h>
#include <Memory.h>

#include <memory>

#include "AnkiCore.h"

namespace anki {
constexpr size_t MAX_DECKS = 32;
constexpr size_t MAX_RECORD_BYTES = 8192;
constexpr size_t QUEUE_WINDOW = 64;

// Each language has its own card fields and SD font set.
enum class Language : uint8_t { Japanese, English };
constexpr size_t LANGUAGE_COUNT = 2;

struct Deck {
  char folder[65]{};
  char id[65]{};
  char title[193]{};
  uint32_t count = 0;
  Language language = Language::Japanese;
};
struct CardRef {
  uint64_t id = 0;
  uint32_t index = 0;
  int32_t due = 0;
  uint16_t deck = 0;
};
struct CardText {
  char bytes[MAX_RECORD_BYTES + 5]{};
  const char* fields[5]{};
};
enum class LoadResult { Missing, Valid, Error };

// Activity-owned, bounded working set; no whole-deck text or state table.
class AnkiStorage {
 public:
  std::unique_ptr<Deck[]> decks;
  std::unique_ptr<CardText> card;
  size_t deckCount = 0;
  uint32_t rejected = 0;
  bool overflow = false;
  bool initialize();
  bool discover();
  bool readCard(const CardRef& ref);
  // Combined study covers every deck of `language`; otherwise only `selectedDeck`.
  bool refill(int selectedDeck, bool combined, Language language, int32_t today);
  // `nowMs` is a monotonic millisecond clock (millis() on the device). A card answered Again comes back once
  // AGAIN_DELAY_MS has passed; until then other cards are served.
  bool next(CardRef& ref, uint32_t nowMs);
  // The seed picks this session's card order among cards due the same day.
  void resetSession(uint32_t shuffleSeed);
  bool answered(const CardRef& ref, Rating rating, uint32_t nowMs);
  // Same-day relearning delay after a confirmed Again (Anki's first learning step).
  static constexpr uint32_t AGAIN_DELAY_MS = 60u * 1000u;
  LoadResult load(const char* deckId, bool combined, uint64_t id, ReviewState& state);
  bool commit(const char* deckId, bool combined, const ReviewState& before, const ReviewState& after);
  LoadResult calendar(ReviewState& state);
  bool confirmDate(int32_t day);

 private:
  std::unique_ptr<uint8_t[]> scratch;
  std::unique_ptr<CardRef[]> queue;
  size_t queued = 0;
  size_t cursor = 0;
  uint32_t seed = 0;
  // Cards answered Again and not yet due again, oldest first. A card pushed out when it is full keeps its durable
  // pendingAgain flag, so the next refill serves it again (earlier than the delay).
  static constexpr size_t MAX_DEFERRED = 16;
  struct DeferredCard {
    CardRef ref;
    uint32_t readyAtMs = 0;
    bool released = false;  // served without waiting: a complete scan found no other card
  };
  DeferredCard deferred[MAX_DEFERRED]{};
  size_t deferredCount = 0;
  bool isDeferred(const CardRef& ref) const;
  bool inspectDeck(Deck& deck);
  bool hashMatches(const char* path, const char* expected);
  static void progressPath(char* out, size_t size, const char* deckId, bool combined, uint64_t id);
  static LoadResult loadPath(const char* path, uint64_t id, ReviewState& state);
  bool commitPath(const char* path, const ReviewState& before, const ReviewState& after);
  uint64_t shuffleKey(const CardRef& ref) const;
  bool earlier(const CardRef& a, const CardRef& b) const;
};
}  // namespace anki
