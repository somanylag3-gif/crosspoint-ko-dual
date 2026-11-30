#include "../../src/activities/home/HomeMenu.h"
#include "../../src/anki/AnkiCore.h"
#include "../../src/anki/ProgressFilter.h"
#include "../../src/anki/RemoteSaveRetry.h"
#include "../../src/anki/StudyRegions.h"

#ifdef NDEBUG
#error "Anki host tests require assertions enabled (-UNDEBUG)"
#endif

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

int main(int argc, char** argv) {
  using namespace anki;
  // A first or consecutive successful save never waits, including shortly after boot.
  assert(remoteSaveDue(false, 10, 0));
  assert(!remoteSaveDue(true, 10, 10));
  assert(!remoteSaveDue(true, 1009, 10));
  assert(remoteSaveDue(true, 1010, 10));
  // Success clears the failure flag; the next evaluation is immediately eligible.
  assert(remoteSaveDue(false, 1011, 10));
  assert(remoteSaveDue(false, 1012, 10));
  const uint32_t failedNearWrap = UINT32_MAX - 500;
  assert(!remoteSaveDue(true, failedNearWrap + 999, failedNearWrap));
  assert(remoteSaveDue(true, failedNearWrap + 1000, failedNearWrap));
  if (argc > 1 && !std::strcmp(argv[1], "vectors")) {
    ReviewState state;
    state.cardId = 1234;
    int day, rating;
    while (std::scanf("%d %d", &day, &rating) == 2) {
      ReviewState next;
      if (!schedule(state, day, static_cast<Rating>(rating), next)) return 2;
      state = next;
      std::printf("%.15g %.15g %d %u %u\n", state.stability, state.difficulty, state.dueDay, state.reviews,
                  state.lapses);
    }
    return 0;
  }
  int32_t day = -1;
  assert(parseDate("2000-01-01", day) && day == 0);
  assert(parseDate("2000-02-29", day) && day == 59);
  assert(!parseDate("2100-02-29", day));
  assert(!parseDate("2026-11-31", day));
  assert(!parseDate("2026-1a-01", day));
  assert(!parseDate("1999-12-31", day));
  char date[11];
  assert(validUtf8(reinterpret_cast<const uint8_t*>("日本語 한국어"), std::strlen("日本語 한국어")));
  assert(!validUtf8(reinterpret_cast<const uint8_t*>("\xc0\x80"), 2));
  assert(!validUtf8(reinterpret_cast<const uint8_t*>("\xed\xa0\x80"), 3));
  assert(!validUtf8(reinterpret_cast<const uint8_t*>("\xe3\x81"), 2));
  for (int d = 0; d <= 73048; ++d) {
    formatDate(d, date, sizeof(date));
    assert(parseDate(date, day) && day == d);
  }
  AnswerControl control;
  for (int variant = 0; variant < 2; ++variant) {
    const bool catalog = variant == 1;
    const int count = homeMenuActionCount(catalog);
    for (int i = 0; i < count; ++i) assert(homeMenuIndexOf(homeMenuItemAt(i, catalog), catalog) == i);
    assert(homeMenuIndexOf(HomeMenuItem::LIBRARY, catalog) < homeMenuIndexOf(HomeMenuItem::ANKI, catalog));
    assert(homeMenuIndexOf(HomeMenuItem::ANKI, catalog) + 1 == homeMenuIndexOf(HomeMenuItem::FILE_TRANSFER, catalog));
    assert(homeMenuItemAt(count, catalog) == HomeMenuItem::NONE);
    assert(homeMenuItemAt(-1, catalog) == HomeMenuItem::NONE);
  }
  assert(control.hintFor(Rating::Again) == RatingHint::Reveal);
  assert(control.hintFor(Rating::Good) == RatingHint::Reveal);
  assert(!control.choose(Rating::Again));
  control.reveal();
  assert(control.hintFor(Rating::Again) == RatingHint::Select);
  assert(control.hintFor(Rating::Good) == RatingHint::Select);
  assert(!control.choose(Rating::Again));
  assert(control.hintFor(Rating::Again) == RatingHint::Confirm);
  assert(control.hintFor(Rating::Good) == RatingHint::Select);
  assert(!control.choose(Rating::Good));
  assert(control.hintFor(Rating::Again) == RatingHint::Select);
  assert(control.hintFor(Rating::Good) == RatingHint::Confirm);
  assert(control.choose(Rating::Good));
  control.reset();
  assert(control.face == Face::Question && control.selected == Rating::None);
  ReviewState state, next;
  state.cardId = 5;
  assert(schedule(state, 100, Rating::Again, next));
  assert(next.dueDay == 101 && next.reviews == 1 && next.lapses == 1);
  assert(next.pendingAgain);
  assert(schedule(next, 100, Rating::Good, state));
  assert(!state.pendingAgain && state.reviews == 2 && state.dueDay > 100);
  assert(!schedule(next, 99, Rating::Good, state));
  assert(schedule(next, 101, Rating::Good, state));
  uint8_t bytes[STATE_BYTES];
  encodeState(state, bytes);
  assert(decodeState(bytes, 5, next));
  assert(next.sequence == 2 && next.reviews == 2 && next.stability == state.stability);
  assert(!decodeState(bytes, 6, next));
  for (size_t i = 0; i < STATE_BYTES; ++i) {
    bytes[i] ^= 1;
    assert(!decodeState(bytes, 5, next));
    bytes[i] ^= 1;
  }
  encodeState(state, bytes);
  std::memcpy(bytes, "X4PRG1\0", 8);
  bytes[52] = 0;
  write32(bytes + 60, crc32(bytes, 60));
  assert(decodeState(bytes, 5, next) && !next.pendingAgain && next.reviews == state.reviews);
  encodeState(state, bytes);
  bytes[52] = 2;
  write32(bytes + 60, crc32(bytes, 60));
  assert(!decodeState(bytes, 5, next));
  for (int height : {308, 628, 300, 600}) {
    bool fits = false;
    for (int wordHeight : {119, 101, 83}) {
      StudyRegions regions;
      if (!regions.fit(height, 1, wordHeight, 40, 77, true)) continue;
      fits = true;
      assert(regions.wordTop + wordHeight <= regions.readingTop);
      assert(regions.readingTop + 40 <= regions.meaningTop);
      assert(regions.meaningTop + regions.meaningRows * 77 <= regions.exampleTop - 12);
      assert(regions.exampleTop + regions.exampleRows * 40 <= height);
    }
    assert(fits);
  }
  StudyRegions impossible;
  assert(!impossible.fit(308, 5, 83, 40, 77, true));
  // Without a reading, the meaning takes the reading row and gains space.
  StudyRegions withReading, noReading;
  assert(withReading.fit(628, 1, 119, 40, 77, true) && noReading.fit(628, 1, 119, 40, 77, false));
  assert(noReading.meaningTop == noReading.readingTop && noReading.meaningTop < withReading.meaningTop);
  assert(noReading.meaningRows >= withReading.meaningRows && noReading.exampleTop == withReading.exampleTop);
  auto scratch = std::make_unique<uint8_t[]>(ProgressFilter::BYTES);
  ProgressFilter filter(scratch.get());
  for (uint64_t id = 1; id <= 10000; ++id) filter.add(id * 0x100000001ull);
  filter.add(UINT64_MAX);
  for (uint64_t id = 1; id <= 10000; ++id) assert(filter.mayContain(id * 0x100000001ull));
  assert(filter.mayContain(UINT64_MAX));
  uint64_t fileId;
  assert(ProgressFilter::fileId("18446744073709551615.BIN", fileId) && fileId == UINT64_MAX);
  assert(ProgressFilter::fileId("123.bin", fileId) && fileId == 123);
  assert(!ProgressFilter::fileId("18446744073709551616.bin", fileId));
  assert(!ProgressFilter::fileId("123.bin.new", fileId));
  assert(!ProgressFilter::fileId("1234xbin", fileId));
  assert(!ProgressFilter::fileId("0.bin", fileId));
  // --- Review journal and merging (CrossPoint KO Dual) ---
  {
    ReviewState fresh;
    fresh.cardId = 0xABCDEF;
    ReviewState s1, s2, s3;
    assert(schedule(fresh, 500, Rating::Good, s1) && s1.cardId == fresh.cardId);
    assert(schedule(s1, 502, Rating::Again, s2));
    assert(schedule(s2, 502, Rating::Good, s3));
    JournalEntry e;
    e.deviceId = 0x1234;
    e.seq = 7;
    e.fingerprint = 0xF00D;
    e.combined = true;
    e.day = 500;
    e.rating = Rating::Good;
    e.before = fresh;
    e.after = s1;
    uint8_t bytes[JOURNAL_ENTRY_BYTES];
    encodeJournal(e, bytes);
    JournalEntry back;
    assert(decodeJournal(bytes, back));
    assert(back.deviceId == 0x1234 && back.seq == 7 && back.fingerprint == 0xF00D && back.combined && back.day == 500 &&
           back.rating == Rating::Good && back.before.reviews == 0 && back.before.cardId == fresh.cardId &&
           back.after.sequence == 1 && back.after.dueDay == s1.dueDay);
    // Any damaged byte, an after that is not before plus one evaluation, or a stray flag is refused.
    for (size_t i = 0; i < JOURNAL_ENTRY_BYTES; i += 7) {
      uint8_t bad[JOURNAL_ENTRY_BYTES];
      std::memcpy(bad, bytes, sizeof(bad));
      bad[i] ^= 0x40;
      assert(!decodeJournal(bad, back));
    }
    JournalEntry skip = e;
    skip.after = s2;  // two evaluations past `before`
    encodeJournal(skip, bytes);
    assert(!decodeJournal(bytes, back));
    // A second entry whose before state is a real stored state round-trips too.
    JournalEntry e2 = e;
    e2.seq = 8;
    e2.day = 502;
    e2.rating = Rating::Again;
    e2.before = s1;
    e2.after = s2;
    encodeJournal(e2, bytes);
    assert(decodeJournal(bytes, back) && back.before.sequence == 1 && back.after.pendingAgain);

    ReviewState out;
    // Adopted: this unit still has the state the entry started from -> the other unit's result, bit for bit.
    assert(mergeRemote(fresh, e, out) == MergeResult::Adopted);
    uint8_t x[STATE_BYTES], y[STATE_BYTES];
    encodeState(out, x);
    encodeState(s1, y);
    assert(!std::memcmp(x, y, STATE_BYTES));
    // Skipped: this unit already holds the entry's result (a repeat after an interrupted sync).
    assert(mergeRemote(s1, e, out) == MergeResult::Skipped);
    // Merged: this unit studied the card on its own on a later day; the remote Again is applied on top, as a
    // same-day review of that later day, and counts once more.
    ReviewState localOwn;
    assert(schedule(s1, 503, Rating::Good, localOwn));
    assert(mergeRemote(localOwn, e2, out) == MergeResult::Merged);
    assert(out.reviews == localOwn.reviews + 1 && out.sequence == out.reviews && out.lapses == localOwn.lapses + 1 &&
           out.lastDay == 503 && out.pendingAgain);
    // Merged on the remote's own (later) day when that is newer than this unit's last review.
    JournalEntry later = e2;
    later.day = 510;
    assert(schedule(s1, 510, Rating::Again, later.after));
    assert(mergeRemote(localOwn, later, out) == MergeResult::Merged && out.lastDay == 510);
    // The merged sequence is always above this unit's, so the peer can install it over its own copy.
    assert(out.sequence > localOwn.sequence);
    // A different card is refused.
    ReviewState other = s1;
    other.cardId = 99;
    assert(mergeRemote(other, e, out) == MergeResult::Rejected);
  }
  std::puts("PASS: dates, answer transitions, scheduling, state corruption, v1/v2 decoding, region bounds, journal");
}
