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
  uint32_t fingerprint = 0;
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
  uint32_t profileHash(int selectedDeck, bool combined, Language language) const;
  bool findCard(uint32_t fingerprint, uint64_t id, CardRef& ref);
  bool installRemote(uint32_t fingerprint, bool combined, const uint8_t* bytes);
  // CrossPoint KO Dual (left unit decides): the left unit holds no progress for this card; drop this unit's.
  bool removeRemote(uint32_t fingerprint, bool combined, uint64_t id);
  LoadResult calendar(ReviewState& state);
  bool confirmDate(int32_t day);
  // The right unit studies on the left unit's day, even one before its own last day (the left unit decides).
  bool followDate(int32_t day);

  // Daily new-card limit, per study profile (a single deck, or Combined study of one language), like Anki's
  // per-deck "new cards/day". Call beginDay() once the date is confirmed, before refill(). A card counts as new
  // when its first evaluation is committed; later repeats of it do not count again. The count is kept even while
  // unlimited, so a limit chosen later applies to the cards already introduced that day.
  static constexpr uint32_t NEW_CARDS_UNLIMITED = 0;
  uint32_t newCardsPerDay = NEW_CARDS_UNLIMITED;  // default: no limit, as in UI v7
  bool beginDay(int selectedDeck, bool combined, Language language, int32_t today);
  bool newCardAllowed() const { return newCardsPerDay == NEW_CARDS_UNLIMITED || newToday < newCardsPerDay; }
  uint32_t newCardsToday() const { return newToday; }
  // Records one more new card for `today` (durably, same two-slot format as the calendar).
  bool countNewCard(int32_t today);

  // --- CrossPoint KO Dual: review journal (see JournalEntry in AnkiCore.h) ---
  // Loads this SD card's unit id from /Anki/sync/device.bin, creating it with `freshId` (nonzero) the first time.
  bool syncIdentity(uint32_t freshId);
  uint32_t deviceId() const { return unitId; }
  // Entries in /Anki/sync/journal.bin. A torn last entry (power cut while appending) is not counted.
  bool journalCount(uint32_t& count);
  bool readJournal(uint32_t seq, JournalEntry& entry);  // seq is 1-based
  // Appends one of this unit's own evaluations; needs syncIdentity() first.
  bool appendJournal(int deck, bool combined, int32_t day, Rating rating, const ReviewState& before,
                     const ReviewState& after, uint32_t* seq = nullptr);
  // What has been exchanged with the unit `peerId`: `received` = its journal entries applied here,
  // `sent` = this unit's entries whose results it has stored. Both 0 when the units never synced.
  bool loadPeer(uint32_t peerId, uint32_t& received, uint32_t& sent);
  bool savePeer(uint32_t peerId, uint32_t received, uint32_t sent);
  // Applies another unit's journal entry to this unit's progress (mergeRemote) and stores the result. False only on an
  // SD failure (retry later). `result` says what happened: Rejected also covers a deck this SD card does not hold.
  // `stored` holds the card's state afterwards (Adopted/Merged/Skipped).
  bool applyRemote(const JournalEntry& entry, MergeResult& result, ReviewState& stored);

 private:
  std::unique_ptr<uint8_t[]> scratch;
  std::unique_ptr<CardRef[]> queue;
  size_t queued = 0;
  size_t cursor = 0;
  uint32_t seed = 0;
  char dailyPath[160]{};
  // lastDay = counted day, lapses = new cards that day, reviews = sequence = new cards counted in all (slot version)
  ReviewState daily{};
  uint32_t newToday = 0;
  uint32_t unitId = 0;
  bool journalEntryAt(HalFile& file, uint32_t index, JournalEntry& entry);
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
  // A deck that passed the full check (hashes and every record) is remembered by its hashes and file sizes.
  static bool deckVerified(const char* key);
  static void rememberVerified(const char* key);
  static void progressPath(char* out, size_t size, const char* deckId, bool combined, uint64_t id);
  static LoadResult loadPath(const char* path, uint64_t id, ReviewState& state, int* bestSlot = nullptr);
  bool commitPath(const char* path, const ReviewState& before, const ReviewState& after, bool remote = false);
  bool commitRemote(const char* deckId, bool combined, const ReviewState& after);
  uint64_t shuffleKey(const CardRef& ref) const;
  bool earlier(const CardRef& a, const CardRef& b) const;
};
}  // namespace anki
