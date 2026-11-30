#pragma once
// CrossPoint KO Dual: merging Anki progress that two units studied separately, over a UnitLink session.
// See docs/ko-dual/anki-dual-design.md ("journal exchange").
//
// When the units link for dual study, the left unit runs a JournalSync before the first card:
//   1. Pull: it asks the right unit for its journal entries it has not applied yet (peer marks), a window at a time,
//      and applies each with AnkiStorage::applyRemote(). Merged results go to the right unit as AnkiCommits.
//   2. Push: it sends the right unit the current state of every card in its own journal since the right unit last
//      stored them.
//   3. Finish: once the right unit has stored all of them (storage-confirmed commits), it sends the new marks
//      (ANKI_COMMIT_MARKS) and, once those are stored too, saves its own.
// The right unit answers journal requests with serveJournal() and stores commits with storeCommit().
//
// Interrupted syncs resume from the saved marks. The pull position is saved every JOURNAL_WINDOW entries, so after a
// power cut at most that many entries are applied again: harmless for Adopted ones (Skipped the second time); a Merged
// one would count its rating twice (documented limit).

#include <UnitLinkSession.h>

#include <cstdint>

#include "AnkiStorage.h"

namespace anki {

class JournalSync {
 public:
  enum class Phase : uint8_t { Idle, Pulling, Pushing, Finishing, Done, Failed };
  static constexpr uint32_t ASK_AGAIN_MS = 400;

  // Starts against the linked right unit. Done at once when either unit has no unit id (nothing journaled).
  void begin(AnkiStorage& storage, unitlink::Session& session, uint32_t nowMs);
  // Call every loop pass while the phase is Pulling, Pushing or Finishing.
  void update(uint32_t nowMs);
  Phase phase() const { return currentPhase; }
  bool finished() const { return currentPhase == Phase::Done || currentPhase == Phase::Failed; }
  // Progress for the screen: entries pulled and applied / the right unit's journal size (0 until known), and
  // own entries pushed / to push.
  uint32_t pulled() const { return nextPull - 1; }
  uint32_t pullTotal() const { return knowTotal ? peerTotal : 0; }
  uint32_t pushed() const { return nextPush - 1; }
  uint32_t pushTotal() const { return pushTo; }
  uint32_t merged() const { return mergedCount; }

 private:
  bool push(const ReviewState& state, uint32_t fingerprint, bool combined, uint32_t nowMs);
  void pullStep(uint32_t nowMs);
  void pushStep(uint32_t nowMs);
  void finishStep(uint32_t nowMs);

  AnkiStorage* store = nullptr;
  unitlink::Session* link = nullptr;
  Phase currentPhase = Phase::Idle;
  uint32_t peer = 0;
  uint32_t nextPull = 1;   // the right unit's next entry to apply
  uint32_t savedPull = 0;  // pull position last written to the peer marks
  uint32_t peerTotal = 0;
  bool knowTotal = false;
  uint32_t lastAsk = 0;
  bool asked = false;
  uint32_t sentMark = 0;  // own entries the right unit held before this sync
  uint32_t nextPush = 1;  // own journal position being pushed
  uint32_t pushTo = 0;    // own journal size when the sync started
  bool marksSent = false;
  uint32_t mergedCount = 0;
  // A Merged result that did not fit in the commit queue yet.
  bool holdPending = false;
  unitlink::AnkiCommit hold;
};

// Right unit: answers the left unit's journal requests from this SD card's journal. False on an SD failure.
bool serveJournal(AnkiStorage& storage, unitlink::Session& session);

enum class StoreResult : uint8_t { Stored, Skipped, Failed };
// Right unit: stores one commit from the left unit — a card state (in the commit's own profile) or, for
// ANKI_COMMIT_MARKS, the journal marks for `peerUnit`. Skipped: a deck this SD card does not hold (confirm it anyway,
// or the left unit would resend it forever). Failed: retry later.
StoreResult storeCommit(AnkiStorage& storage, const unitlink::AnkiCommit& commit, uint32_t peerUnit);

}  // namespace anki
