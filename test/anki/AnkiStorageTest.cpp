#include "../../src/anki/AnkiStorage.h"

#ifdef NDEBUG
#error "Anki host tests require assertions enabled (-UNDEBUG)"
#endif

#include <algorithm>
#include <cassert>
#include <climits>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

int main(int argc, char** argv) {
  using namespace anki;
  // Stands in for millis(): the repeat delay is measured on this clock.
  uint32_t clockMs = 1000;
  assert(argc == 4);
  testSdRoot = std::filesystem::absolute(argv[1]);
  assert(!std::filesystem::exists(testSdRoot));
  std::filesystem::create_directories(testSdRoot);
  AnkiStorage storage;
  assert(storage.initialize());
  std::filesystem::create_directories(testSdRoot / "Anki/decks");
  for (const auto& entry : std::filesystem::directory_iterator(argv[2])) {
    std::filesystem::copy(entry.path(), testSdRoot / "Anki/decks" / entry.path().filename(),
                          std::filesystem::copy_options::recursive);
  }
  assert(storage.discover() && storage.deckCount == 2 && storage.rejected == 0);
  assert(storage.decks[0].count + storage.decks[1].count == 3539);
  testProgressExists = testIndexSeeks = testIndexReads = 0;
  assert(storage.refill(-1, true, Language::Japanese, 100));
  assert(testProgressExists == 0 && testIndexSeeks == 2 && testIndexReads == (641 + 7) / 8 + (2898 + 7) / 8);
  CardRef ref;
  int cards = 0;
  while (storage.next(ref, clockMs)) {
    assert(storage.readCard(ref));
    for (int i = 0; i < 5; ++i) assert(storage.card->fields[i] && *storage.card->fields[i]);
    ++cards;
  }
  assert(cards == QUEUE_WINDOW);
  // Session shuffle: whole-deck sample, both decks mixed, stable per seed, new per session.
  auto window = [&](uint32_t seed, CardRef* out) {
    storage.resetSession(seed);
    assert(storage.refill(-1, true, Language::Japanese, 100));
    size_t count = 0;
    while (storage.next(out[count], clockMs)) ++count;
    assert(count == QUEUE_WINDOW);
  };
  CardRef orderA[QUEUE_WINDOW], orderB[QUEUE_WINDOW], orderC[QUEUE_WINDOW];
  window(0x1234u, orderA);
  window(0x1234u, orderB);
  window(0x9876u, orderC);
  int fromDeck[2]{}, ascending = 0, sameAsOther = 0;
  uint32_t highestIndex = 0;
  for (size_t i = 0; i < QUEUE_WINDOW; ++i) {
    assert(orderA[i].id == orderB[i].id && orderA[i].deck == orderB[i].deck);
    if (orderA[i].id == orderC[i].id) ++sameAsOther;
    ++fromDeck[orderA[i].deck];
    highestIndex = std::max(highestIndex, orderA[i].index);
    if (i && orderA[i].deck == orderA[i - 1].deck && orderA[i].id > orderA[i - 1].id) ++ascending;
  }
  assert(fromDeck[0] > 0 && fromDeck[1] > 0);
  assert(highestIndex > 1000);
  assert(ascending < 48);
  assert(sameAsOther < 8);
  ReviewState state, first, second;
  assert(storage.load("a", false, 123, state) == LoadResult::Missing);
  assert(schedule(state, 100, Rating::Good, first));
  for (size_t prefix = 0; prefix < STATE_BYTES; ++prefix) {
    testWriteLimit = prefix;
    assert(!storage.commit("a", false, state, first));
    ReviewState check;
    assert(storage.load("a", false, 123, check) == LoadResult::Missing);
  }
  testWriteLimit = SIZE_MAX;
  assert(storage.commit("a", false, state, first));
  assert(storage.commit("a", false, state, first));  // retry is idempotent
  assert(storage.load("a", false, 123, state) == LoadResult::Valid && state.reviews == 1);
  assert(storage.load("a", true, 123, state) == LoadResult::Missing);
  assert(storage.load("b", false, 123, state) == LoadResult::Missing);
  assert(schedule(first, first.dueDay, Rating::Again, second));
  for (size_t prefix = 0; prefix < STATE_BYTES; ++prefix) {
    testWriteLimit = prefix;
    assert(!storage.commit("a", false, first, second));
    assert(storage.load("a", false, 123, state) == LoadResult::Valid && state.sequence == 1);
  }
  testWriteLimit = SIZE_MAX;
  assert(storage.commit("a", false, first, second));
  assert(storage.load("a", false, 123, state) == LoadResult::Valid && state.sequence == 2);
  assert(!storage.commit("a", false, first, first));  // invalid version
  const auto path = testSdRoot / "Anki/progress/individual/a/123.bin";
  // A torn latest slot recovers the preceding complete commit.
  std::filesystem::resize_file(path, 70);
  assert(storage.load("a", false, 123, state) == LoadResult::Valid && state.sequence == 1);
  // An unrecognizable existing file is an error, never a fresh card.
  std::filesystem::resize_file(path, 5);
  assert(storage.load("a", false, 123, state) == LoadResult::Error);
  // Lazy v1 -> v2 upgrade keeps counters and the preceding valid slot.
  const auto legacyPath = testSdRoot / "Anki/progress/individual/a/456.bin";
  uint8_t legacyBytes[STATE_BYTES];
  first.cardId = 456;
  first.pendingAgain = false;
  encodeState(first, legacyBytes);
  std::memcpy(legacyBytes, "X4PRG1\0", 8);
  write32(legacyBytes + 60, crc32(legacyBytes, 60));
  std::ofstream legacyFile(legacyPath, std::ios::binary);
  legacyFile.write(reinterpret_cast<const char*>(legacyBytes), STATE_BYTES);
  legacyFile.close();
  assert(storage.load("a", false, 456, state) == LoadResult::Valid && state.sequence == 1 && !state.pendingAgain);
  assert(schedule(state, state.dueDay, Rating::Again, second));
  assert(storage.commit("a", false, state, second));
  assert(storage.load("a", false, 456, state) == LoadResult::Valid && state.sequence == 2 && state.pendingAgain);
  std::filesystem::resize_file(legacyPath, 70);
  assert(storage.load("a", false, 456, state) == LoadResult::Valid && state.sequence == 1 && !state.pendingAgain);
  assert(storage.calendar(state) == LoadResult::Missing);
  assert(storage.confirmDate(200));
  assert(storage.confirmDate(200));
  assert(!storage.confirmDate(199));
  assert(storage.confirmDate(201));
  assert(storage.calendar(state) == LoadResult::Valid && state.lastDay == 201 && state.sequence == 2);
  // Real queue: an Again card waits AGAIN_DELAY_MS on the clock, however many other cards are answered meanwhile,
  // then comes back ahead of the next ordinary card.
  storage.resetSession(1u);
  assert(storage.refill(0, false, Language::Japanese, 300));
  CardRef repeated;
  assert(storage.next(repeated, clockMs));
  ReviewState prior, rated;
  assert(storage.load(storage.decks[repeated.deck].id, false, repeated.id, prior) == LoadResult::Missing);
  assert(schedule(prior, 300, Rating::Again, rated));
  assert(storage.commit(storage.decks[repeated.deck].id, false, prior, rated));
  const uint32_t againAt = clockMs;
  assert(storage.answered(repeated, Rating::Again, clockMs));
  for (int i = 0; i < 10; ++i) {
    clockMs += 5000;  // ten answers, 50 s in all: still inside the delay
    CardRef other;
    assert(storage.next(other, clockMs) && other.id != repeated.id);
    assert(storage.load(storage.decks[other.deck].id, false, other.id, prior) == LoadResult::Missing);
    assert(schedule(prior, 300, Rating::Good, rated));
    assert(storage.commit(storage.decks[other.deck].id, false, prior, rated));
    assert(storage.answered(other, Rating::Good, clockMs));
  }
  CardRef again;
  clockMs = againAt + AnkiStorage::AGAIN_DELAY_MS - 1;
  assert(storage.next(again, clockMs) && again.id != repeated.id);  // one millisecond early: an ordinary card
  assert(storage.load(storage.decks[again.deck].id, false, again.id, prior) == LoadResult::Missing);
  assert(schedule(prior, 300, Rating::Good, rated));
  assert(storage.commit(storage.decks[again.deck].id, false, prior, rated));
  assert(storage.answered(again, Rating::Good, clockMs));
  clockMs = againAt + AnkiStorage::AGAIN_DELAY_MS;
  assert(storage.next(again, clockMs) && again.id == repeated.id);
  assert(storage.load(storage.decks[again.deck].id, false, again.id, prior) == LoadResult::Valid && prior.pendingAgain);
  assert(schedule(prior, 300, Rating::Good, rated) && !rated.pendingAgain);
  assert(storage.commit(storage.decks[again.deck].id, false, prior, rated));
  assert(storage.answered(again, Rating::Good, clockMs));
  storage.resetSession(2u);
  assert(storage.refill(0, false, Language::Japanese, 300));
  while (storage.next(again, clockMs)) assert(again.id != repeated.id);
  // A restart reconstructs unfinished repeats from durable card state.
  assert(storage.refill(0, false, Language::Japanese, 301));
  assert(storage.next(again, clockMs));
  assert(storage.load(storage.decks[again.deck].id, false, again.id, prior) != LoadResult::Error);
  assert(schedule(prior, 301, Rating::Again, rated));
  assert(storage.commit(storage.decks[again.deck].id, false, prior, rated));
  const CardRef unfinished = again;
  storage.resetSession(3u);
  assert(storage.refill(0, false, Language::Japanese, 301));
  bool found = false;
  while (storage.next(again, clockMs))
    if (again.id == unfinished.id) found = true;
  assert(found);
  // Due day still leads: shuffling only reorders cards due the same day.
  for (uint32_t trial = 0; trial < 8; ++trial) {
    storage.resetSession(0xabc0u + trial);
    assert(storage.refill(0, false, Language::Japanese, 301));
    int32_t previousDue = INT32_MIN;
    while (storage.next(again, clockMs)) {
      assert(again.due >= previousDue);
      previousDue = again.due;
    }
    assert(storage.refill(0, false, Language::Japanese, 301) && storage.next(again, clockMs) &&
           again.id == unfinished.id);
  }
  assert(storage.load(storage.decks[unfinished.deck].id, true, unfinished.id, prior) == LoadResult::Missing);
  // Enumeration faults cannot classify saved due/future/pending cards as new.
  testFailNameRead = true;
  assert(!storage.refill(0, false, Language::Japanese, 301));
  testFailNameRead = false;
  testFailDirectoryRead = true;
  assert(!storage.refill(0, false, Language::Japanese, 301));
  testFailDirectoryRead = false;
  assert(storage.load(storage.decks[unfinished.deck].id, false, unfinished.id, prior) == LoadResult::Valid &&
         prior.pendingAgain);
  // A directory named like active progress must still fail, never look like a new card.
  const auto badProgress = testSdRoot / "Anki/progress/combined" / storage.decks[unfinished.deck].id /
                           (std::to_string(unfinished.id) + ".bin");
  std::filesystem::create_directories(badProgress);
  storage.resetSession(4u);
  assert(!storage.refill(0, true, Language::Japanese, 301));
  std::filesystem::remove(badProgress);
  // When no other cards remain, the bounded queue releases an unfinished repeat early.
  AnkiStorage exhausted;
  assert(exhausted.initialize());
  assert(exhausted.answered(unfinished, Rating::Again, clockMs));
  assert(!exhausted.next(again, clockMs));
  assert(exhausted.refill(-1, true, Language::Japanese, 301));
  assert(exhausted.next(again, clockMs) && again.id == unfinished.id);
  storage.resetSession(5u);
  assert(storage.refill(0, true, Language::Japanese, 302));
  // 150 Agains, one every 2 s: about 30 waits overlap, so the 16-entry wait list overflows (the oldest is dropped
  // and returns through its durable flag), and cards whose minute has passed come back.
  int repeatsServed = 0;
  for (int i = 0; i < 150; ++i) {
    clockMs += 2000;
    if (!storage.next(again, clockMs)) {
      assert(storage.refill(0, true, Language::Japanese, 302));
      assert(storage.next(again, clockMs));
    }
    assert(storage.load(storage.decks[again.deck].id, true, again.id, prior) != LoadResult::Error);
    if (prior.pendingAgain) ++repeatsServed;
    assert(schedule(prior, 302, Rating::Again, rated));
    assert(storage.commit(storage.decks[again.deck].id, true, prior, rated));
    assert(storage.answered(again, Rating::Again, clockMs));
  }
  assert(repeatsServed > 0);
  // The delay is measured with a signed difference, so it survives the 49-day millis() wrap.
  {
    AnkiStorage wrap;
    assert(wrap.initialize());
    CardRef card = unfinished;
    const uint32_t nearWrap = UINT32_MAX - 10000;
    assert(wrap.answered(card, Rating::Again, nearWrap));
    CardRef out;
    assert(!wrap.next(out, nearWrap + 20000));  // wrapped, 20 s later: not yet due, and no queued cards
    assert(wrap.next(out, nearWrap + AnkiStorage::AGAIN_DELAY_MS) && out.id == card.id);
  }
  // Daily new-card limit (here set to 20; the default is unlimited): first evaluations per profile and day,
  // durable, reset on the next day.
  {
    const int deck = 1;  // the 2,898-card deck: plenty of untouched cards on day 500
    assert(storage.newCardsPerDay == AnkiStorage::NEW_CARDS_UNLIMITED);
    storage.newCardsPerDay = 20;
    storage.resetSession(9u);
    assert(storage.beginDay(deck, false, Language::Japanese, 500) && storage.newCardsToday() == 0);
    assert(storage.refill(deck, false, Language::Japanese, 500));
    uint32_t introduced = 0, reviewed = 0;
    for (int i = 0; i < 200; ++i) {
      clockMs += 61000;  // past every repeat delay: Again cards may come back
      if (!storage.next(again, clockMs)) {
        assert(storage.refill(deck, false, Language::Japanese, 500));
        if (!storage.next(again, clockMs)) break;
      }
      const auto status = storage.load(storage.decks[again.deck].id, false, again.id, prior);
      assert(status != LoadResult::Error);
      const bool isNew = status == LoadResult::Missing;
      if (isNew) assert(storage.newCardAllowed());  // never served once the limit is reached
      const Rating rating = (i % 3 == 0) ? Rating::Again : Rating::Good;
      assert(schedule(prior, 500, rating, rated));
      assert(storage.commit(storage.decks[again.deck].id, false, prior, rated));
      assert(storage.answered(again, rating, clockMs));
      if (isNew) {
        assert(storage.countNewCard(500));
        ++introduced;
      } else {
        ++reviewed;
      }
    }
    assert(introduced == 20 && !storage.newCardAllowed());
    assert(reviewed > 0);  // the Again cards came back after their minute without counting again
    // The count survives a restart on the same day and resets on the next.
    AnkiStorage later;
    assert(later.initialize() && later.discover());
    assert(later.beginDay(deck, false, Language::Japanese, 500) && later.newCardsToday() == 20);
    assert(later.beginDay(deck, false, Language::Japanese, 501) && later.newCardsToday() == 0);
    // Each profile has its own count: another deck and Combined study start the day at zero.
    assert(later.beginDay(0, false, Language::Japanese, 500) && later.newCardsToday() == 0);
    assert(later.beginDay(-1, true, Language::Japanese, 500) && later.newCardsToday() == 0);
    // A count from a later day blocks an earlier date; an unreadable file is an error, not a reset.
    assert(!later.beginDay(deck, false, Language::Japanese, 499));
    const auto counter = testSdRoot / "Anki/progress/daily/individual" / (std::string(storage.decks[deck].id) + ".bin");
    assert(std::filesystem::exists(counter));
    std::filesystem::resize_file(counter, 5);
    assert(!later.beginDay(deck, false, Language::Japanese, 500));
    std::filesystem::remove(counter);
    // Unlimited (the default) still counts, so a limit chosen later knows the day's cards.
    assert(later.newCardsPerDay == AnkiStorage::NEW_CARDS_UNLIMITED);
    assert(later.beginDay(deck, false, Language::Japanese, 502));
    for (int i = 0; i < 25; ++i) assert(later.newCardAllowed() && later.countNewCard(502));
    assert(later.newCardsToday() == 25 && later.newCardAllowed());
    later.newCardsPerDay = 20;
    assert(!later.newCardAllowed());
    // Counting across several days: the stored slot must stay valid (sequence == reviews) after each day change.
    for (int32_t day = 503; day <= 506; ++day) {
      assert(later.beginDay(deck, false, Language::Japanese, day) && later.newCardsToday() == 0);
      for (int i = 0; i < 3; ++i) assert(later.countNewCard(day));
      assert(later.newCardsToday() == 3);
      AnkiStorage reopened;
      assert(reopened.initialize() && reopened.discover());
      assert(reopened.beginDay(deck, false, Language::Japanese, day) && reopened.newCardsToday() == 3);
    }
    std::filesystem::remove(counter);
    storage.newCardsPerDay = AnkiStorage::NEW_CARDS_UNLIMITED;
  }
  // Review journal and merging another unit's entries (CrossPoint KO Dual).
  {
    AnkiStorage unit;
    assert(unit.initialize() && unit.discover());
    // The unit id is created once and kept; a damaged id file is an error.
    assert(unit.syncIdentity(0xA11CE) && unit.deviceId() == 0xA11CE);
    AnkiStorage again;
    assert(again.initialize() && again.discover() && again.syncIdentity(0x0BB) && again.deviceId() == 0xA11CE);
    uint32_t count = 99;
    assert(unit.journalCount(count) && count == 0);
    // Append this unit's evaluations of a fresh card.
    const int deck = 0;
    CardRef card;
    assert(unit.findCard(unit.decks[deck].fingerprint, 0, card) == false);  // id 0 never exists
    unit.resetSession(11u);
    assert(unit.refill(deck, false, Language::Japanese, 600));
    // Cards this unit has never studied (earlier checks left progress on some cards of this deck).
    auto nextFresh = [&](CardRef& out) {
      ReviewState probe;
      while (unit.next(out, clockMs))
        if (unit.load(unit.decks[out.deck].id, false, out.id, probe) == LoadResult::Missing) return true;
      return false;
    };
    assert(nextFresh(card));
    ReviewState s0, s1, s2;
    assert(unit.load(unit.decks[deck].id, false, card.id, s0) == LoadResult::Missing);
    assert(schedule(s0, 600, Rating::Good, s1) && unit.commit(unit.decks[deck].id, false, s0, s1));
    assert(unit.appendJournal(deck, false, 600, Rating::Good, s0, s1));
    assert(schedule(s1, 603, Rating::Again, s2) && unit.commit(unit.decks[deck].id, false, s1, s2));
    assert(unit.appendJournal(deck, false, 603, Rating::Again, s1, s2));
    assert(!unit.appendJournal(deck, false, 603, Rating::Again, s0, s2));  // after is not before plus one
    assert(unit.journalCount(count) && count == 2);
    JournalEntry read;
    assert(unit.readJournal(2, read) && read.deviceId == 0xA11CE && read.seq == 2 && read.rating == Rating::Again &&
           read.after.cardId == card.id && read.fingerprint == unit.decks[deck].fingerprint);
    assert(!unit.readJournal(3, read) && !unit.readJournal(0, read));
    // A power cut while appending leaves a torn last entry: not counted, and the next append writes over it.
    const auto journal = testSdRoot / "Anki/sync/journal.bin";
    std::filesystem::resize_file(journal, 2 * JOURNAL_ENTRY_BYTES + 40);
    assert(unit.journalCount(count) && count == 2);
    {
      std::fstream f(journal, std::ios::in | std::ios::out | std::ios::binary);
      f.seekp(JOURNAL_ENTRY_BYTES + 30);
      f.put('\x55');  // damage the second entry in place: torn inside a full-size record
    }
    std::filesystem::resize_file(journal, 2 * JOURNAL_ENTRY_BYTES);
    assert(unit.journalCount(count) && count == 1);
    assert(unit.appendJournal(deck, false, 603, Rating::Again, s1, s2));
    assert(unit.journalCount(count) && count == 2 && unit.readJournal(2, read) && read.seq == 2);

    // Peer marks: none before the first sync, kept across reopen, torn write keeps the previous ones.
    uint32_t received = 1, sent = 1;
    assert(unit.loadPeer(0xB0B, received, sent) && received == 0 && sent == 0);
    assert(unit.savePeer(0xB0B, 5, 2) && unit.loadPeer(0xB0B, received, sent) && received == 5 && sent == 2);
    assert(unit.savePeer(0xB0B, 9, 2) && unit.loadPeer(0xB0B, received, sent) && received == 9 && sent == 2);
    const auto peer = testSdRoot / "Anki/sync/peers/00000b0b.bin";
    {
      std::fstream f(peer, std::ios::in | std::ios::out | std::ios::binary);
      f.seekp(8);  // slot 0 holds version 2 (received 9): damage its received field
      f.put('\x55');
    }
    assert(unit.loadPeer(0xB0B, received, sent) && received == 5 && sent == 2);

    // Applying another unit's entries. Adopted: this unit still has the state the remote started from.
    ReviewState fresh, r1, r2, mine;
    CardRef other;
    assert(nextFresh(other) && other.id != card.id);
    assert(unit.load(unit.decks[other.deck].id, false, other.id, fresh) == LoadResult::Missing);
    assert(schedule(fresh, 600, Rating::Good, r1));
    assert(schedule(r1, 604, Rating::Good, r2));
    JournalEntry remote;
    remote.deviceId = 0xB0B;
    remote.fingerprint = unit.decks[other.deck].fingerprint;
    remote.seq = 1;
    remote.day = 600;
    remote.rating = Rating::Good;
    remote.before = fresh;
    remote.after = r1;
    MergeResult result;
    ReviewState stored;
    assert(unit.applyRemote(remote, result, stored) && result == MergeResult::Adopted && stored.sequence == 1);
    assert(unit.applyRemote(remote, result, stored) && result == MergeResult::Skipped);  // a repeat changes nothing
    remote.seq = 2;
    remote.day = 604;
    remote.before = r1;
    remote.after = r2;
    assert(unit.applyRemote(remote, result, stored) && result == MergeResult::Adopted);
    ReviewState onDisk;
    assert(unit.load(unit.decks[other.deck].id, false, other.id, onDisk) == LoadResult::Valid);
    uint8_t x[STATE_BYTES], y[STATE_BYTES];
    encodeState(onDisk, x);
    encodeState(r2, y);
    assert(!std::memcmp(x, y, STATE_BYTES));  // bit for bit the other unit's result
    // Merged: this unit had studied `card` on its own (s2, day 603); the remote's Good from day 605 goes on top.
    ReviewState remoteAfter;
    assert(schedule(s1, 605, Rating::Good, remoteAfter));
    remote.seq = 3;
    remote.fingerprint = unit.decks[deck].fingerprint;
    remote.day = 605;
    remote.before = s1;
    remote.after = remoteAfter;
    assert(unit.applyRemote(remote, result, stored) && result == MergeResult::Merged);
    assert(unit.load(unit.decks[deck].id, false, card.id, mine) == LoadResult::Valid);
    assert(mine.reviews == 3 && mine.sequence == 3 && mine.lastDay == 605 && !mine.pendingAgain);
    // Different profile: the combined copy of the same card is independent of the single-deck one.
    remote.combined = true;
    remote.before = fresh;
    remote.before.cardId = card.id;
    assert(schedule(remote.before, 605, Rating::Again, remote.after));
    assert(unit.applyRemote(remote, result, stored) && result == MergeResult::Adopted);
    assert(unit.load(unit.decks[deck].id, true, card.id, mine) == LoadResult::Valid && mine.reviews == 1);
    // A card this unit does not have (unknown deck) cannot be applied.
    remote.fingerprint ^= 0x5A5A5A5A;
    assert(unit.applyRemote(remote, result, stored) && result == MergeResult::Rejected);
    // Leave no later-dated progress behind for the checks that follow (they study on earlier days).
    const auto progress = testSdRoot / "Anki/progress";
    std::filesystem::remove(progress / "individual" / unit.decks[deck].id / (std::to_string(card.id) + ".bin"));
    std::filesystem::remove(progress / "individual" / unit.decks[other.deck].id / (std::to_string(other.id) + ".bin"));
    std::filesystem::remove(progress / "combined" / unit.decks[deck].id / (std::to_string(card.id) + ".bin"));
    std::filesystem::remove_all(testSdRoot / "Anki/sync");
  }
  const auto firstDeck = testSdRoot / "Anki/decks" / storage.decks[0].folder;
  std::filesystem::copy(firstDeck, testSdRoot / "Anki/decks/extra", std::filesystem::copy_options::recursive);
  const auto extraManifest = testSdRoot / "Anki/decks/extra/manifest.json";
  std::ifstream input(extraManifest, std::ios::binary);
  std::string manifest((std::istreambuf_iterator<char>(input)), {});
  input.close();
  const auto position = manifest.find(storage.decks[0].id);
  assert(position != std::string::npos);
  manifest.replace(position, std::strlen(storage.decks[0].id), "third-deck");
  std::ofstream changed(extraManifest, std::ios::binary | std::ios::trunc);
  changed << manifest;
  changed.close();
  assert(storage.discover() && storage.deckCount == 3 && storage.rejected == 0);
  assert(storage.calendar(state) == LoadResult::Valid && state.lastDay == 201 && state.sequence == 2);
  std::filesystem::copy(firstDeck, testSdRoot / "Anki/decks/duplicate", std::filesystem::copy_options::recursive);
  assert(storage.discover() && storage.deckCount == 2 && storage.rejected == 2);
  // English deck: no reading, optional translation, own combined set.
  std::filesystem::remove_all(testSdRoot / "Anki/decks/extra");
  std::filesystem::remove_all(testSdRoot / "Anki/decks/duplicate");
  const auto englishDeck = testSdRoot / "Anki/decks/english";
  std::filesystem::copy(argv[3], englishDeck, std::filesystem::copy_options::recursive);
  assert(storage.discover() && storage.deckCount == 3 && storage.rejected == 0);
  int english = -1;
  for (size_t d = 0; d < storage.deckCount; ++d) {
    if (storage.decks[d].language == Language::English) {
      assert(english < 0);
      english = static_cast<int>(d);
    }
  }
  assert(english >= 0 && storage.decks[english].count == 3);
  storage.resetSession(6u);
  assert(storage.refill(english, false, Language::English, 400));
  int englishCards = 0, withoutTranslation = 0;
  while (storage.next(again, clockMs)) {
    assert(again.deck == english && storage.readCard(again));
    assert(*storage.card->fields[0] && !*storage.card->fields[1] && *storage.card->fields[2] &&
           *storage.card->fields[3]);
    if (!*storage.card->fields[4]) ++withoutTranslation;
    ++englishCards;
  }
  assert(englishCards == 3 && withoutTranslation == 1);
  // Combined study stays inside one language.
  storage.resetSession(7u);
  assert(storage.refill(-1, true, Language::English, 400));
  englishCards = 0;
  while (storage.next(again, clockMs)) {
    assert(again.deck == english);
    ++englishCards;
  }
  assert(englishCards == 3);
  storage.resetSession(8u);
  assert(storage.refill(-1, true, Language::Japanese, 400));
  while (storage.next(again, clockMs)) assert(again.deck != english);
  // A Japanese deck still requires every field; unknown or non-string languages are rejected.
  const auto englishManifest = englishDeck / "manifest.json";
  std::ifstream englishInput(englishManifest, std::ios::binary);
  const std::string englishText((std::istreambuf_iterator<char>(englishInput)), {});
  englishInput.close();
  for (const char* language : {"\"ja\"", "\"fr\"", "null", "7"}) {
    std::string mutated = englishText;
    const auto at = mutated.find("\"en\"");
    assert(at != std::string::npos);
    mutated.replace(at, 4, language);
    std::ofstream out(englishManifest, std::ios::binary | std::ios::trunc);
    out << mutated;
    out.close();
    assert(storage.discover() && storage.deckCount == 2 && storage.rejected == 1);
  }
  std::puts("Checking remote state install, sequence gaps, retries, conflicts and torn writes");
  {
    const auto& deck = storage.decks[0];
    storage.resetSession(123);
    assert(storage.refill(0, true, deck.language, 1000));
    CardRef remoteCard;
    assert(storage.next(remoteCard, clockMs));
    CardRef found;
    assert(storage.findCard(deck.fingerprint, remoteCard.id, found));
    assert(found.id == remoteCard.id && found.index == remoteCard.index && found.deck == 0);
    assert(!storage.findCard(deck.fingerprint, 0, found));
    ReviewState previous, remote;
    assert(storage.load(deck.id, true, remoteCard.id, previous) != LoadResult::Error);
    assert(schedule(previous, 1000, Rating::Good, remote));
    // A follower may have missed earlier sessions: a torn install keeps the previous state.
    remote.sequence += 4;
    remote.reviews += 4;
    uint8_t bytes[STATE_BYTES];
    encodeState(remote, bytes);
    for (size_t prefix = 0; prefix < STATE_BYTES; ++prefix) {
      testWriteLimit = prefix;
      assert(!storage.installRemote(deck.fingerprint, true, bytes));
      ReviewState check;
      assert(storage.load(deck.id, true, remoteCard.id, check) != LoadResult::Error);
      assert(check.sequence == previous.sequence);
    }
    testWriteLimit = SIZE_MAX;
    assert(storage.installRemote(deck.fingerprint, true, bytes));
    assert(storage.installRemote(deck.fingerprint, true, bytes));
    assert(storage.load(deck.id, true, remoteCard.id, previous) == LoadResult::Valid);
    assert(previous.sequence == remote.sequence);
    auto conflicting = remote;
    conflicting.stability += 1;
    encodeState(conflicting, bytes);
    // CrossPoint KO Dual: the left unit decides. Its record replaces this unit's, even at the same sequence.
    assert(storage.installRemote(deck.fingerprint, true, bytes));
    assert(storage.load(deck.id, true, remoteCard.id, previous) == LoadResult::Valid &&
           previous.stability == conflicting.stability);
    encodeState(remote, bytes);
    assert(storage.installRemote(deck.fingerprint, true, bytes));  // and back
    assert(schedule(remote, remote.dueDay, Rating::Good, conflicting));
    assert(storage.commit(deck.id, true, remote, conflicting));
    encodeState(remote, bytes);
    // Newer state of this unit's own (studied alone) gives way to the left unit's older record too.
    assert(storage.installRemote(deck.fingerprint, true, bytes));
    assert(storage.load(deck.id, true, remoteCard.id, previous) == LoadResult::Valid && previous.sequence == remote.sequence);
    bytes[60] ^= 1;
    assert(!storage.installRemote(deck.fingerprint, true, bytes));
    assert(storage.profileHash(0, false, deck.language) != storage.profileHash(-1, true, deck.language));
  }
  std::puts(
      "PASS: English deck (no reading, optional translation, per-language combined); real 3539-card decks, bounded "
      "queue, ID collision, independent profiles/decks, retries, 128 torn-write "
      "boundaries, corruption, calendar");
}
