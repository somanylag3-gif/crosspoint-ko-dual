// Compiled only in link builds (and the host tests): the default firmware does not carry UnitLink.
#if defined(UNITLINK_ESPNOW) || defined(ANKI_SYNC_HOST_TEST)
#include "AnkiSync.h"

#include <Logging.h>

#include <cstring>

namespace anki {

namespace {
// ANKI_COMMIT_MARKS payload in AnkiCommit::state: "X4SM" | left unit | left entries the right unit holds |
// right entries the left unit applied (u32 LE), rest zero.
void encodeMarks(uint8_t* state, uint32_t leftUnit, uint32_t rightHolds, uint32_t leftApplied) {
  std::memset(state, 0, unitlink::ANKI_STATE_LEN);
  std::memcpy(state, "X4SM", 4);
  write32(state + 4, leftUnit);
  write32(state + 8, rightHolds);
  write32(state + 12, leftApplied);
}
}  // namespace

void JournalSync::begin(AnkiStorage& storage, unitlink::Session& session, uint32_t nowMs) {
  store = &storage;
  link = &session;
  peer = session.peerUnitId();
  mergedCount = 0;
  holdPending = false;
  marksSent = false;
  knowTotal = false;
  asked = false;
  lastAsk = nowMs;
  if (!peer || !storage.deviceId()) {
    LOG_INF("ANKI", "Journal sync skipped: no unit id (%08lx/%08lx)", static_cast<unsigned long>(storage.deviceId()),
            static_cast<unsigned long>(peer));
    currentPhase = Phase::Done;
    return;
  }
  uint32_t received = 0;
  if (!storage.loadPeer(peer, received, sentMark) || !storage.journalCount(pushTo)) {
    LOG_ERR("ANKI", "Journal sync: marks or journal unreadable");
    currentPhase = Phase::Failed;
    return;
  }
  nextPull = savedPull = received + 1;
  savedPull = received;
  nextPush = sentMark + 1;
  if (nextPush > pushTo + 1) nextPush = pushTo + 1;  // a journal shorter than the marks: nothing new to push
  currentPhase = Phase::Pulling;
  LOG_INF("ANKI", "Journal sync with %08lx: pull from %lu, push %lu..%lu", static_cast<unsigned long>(peer),
          static_cast<unsigned long>(nextPull), static_cast<unsigned long>(nextPush),
          static_cast<unsigned long>(pushTo));
}

bool JournalSync::push(const ReviewState& state, uint32_t fingerprint, bool combined, uint32_t nowMs) {
  // hold.journalSeq is set by the caller (0 for a merged result).
  hold.deckHash = fingerprint;
  hold.flags = combined ? unitlink::ANKI_COMBINED : 0;
  encodeState(state, hold.state);
  holdPending = !link->sendAnkiCommit(hold, nowMs);
  return !holdPending;
}

void JournalSync::update(uint32_t nowMs) {
  if (finished() || currentPhase == Phase::Idle) return;
  if (holdPending) {
    holdPending = !link->sendAnkiCommit(hold, nowMs);
    if (holdPending) return;  // the queue is still full: wait for confirmations
  }
  switch (currentPhase) {
    case Phase::Pulling:
      pullStep(nowMs);
      break;
    case Phase::Pushing:
      pushStep(nowMs);
      break;
    case Phase::Finishing:
      finishStep(nowMs);
      break;
    default:
      break;
  }
}

void JournalSync::pullStep(uint32_t nowMs) {
  uint32_t total;
  if (link->takeJournalEnd(total)) {
    peerTotal = total;
    knowTotal = true;
  }
  uint32_t seq;
  uint8_t bytes[unitlink::JOURNAL_ENTRY_LEN];
  bool progress = false;
  while (!holdPending && link->takeJournalEntry(seq, bytes)) {
    if (seq != nextPull) continue;  // a gap or a repeat: only the next entry in order is applied
    JournalEntry entry;
    if (!decodeJournal(bytes, entry) || entry.seq != seq || entry.deviceId != peer) {
      LOG_ERR("ANKI", "Journal sync: entry %lu from the peer is invalid; skipped", static_cast<unsigned long>(seq));
      nextPull++;
      progress = true;
      continue;
    }
    MergeResult result;
    ReviewState stored;
    if (!store->applyRemote(entry, result, stored)) {
      LOG_ERR("ANKI", "Journal sync: SD write failed at entry %lu; asking again", static_cast<unsigned long>(seq));
      break;  // the same entry is asked for again
    }
    if (result == MergeResult::Rejected)
      LOG_ERR("ANKI", "Journal sync: entry %lu does not apply here; skipped", static_cast<unsigned long>(seq));
    nextPull++;
    progress = true;
    // The right unit already holds its own results (Adopted, Skipped); a Merged one is new to it.
    if (result == MergeResult::Merged) {
      mergedCount++;
      hold.journalSeq = 0;
      push(stored, entry.fingerprint, entry.combined, nowMs);
    }
  }
  // Save the pull position every window, so a power cut repeats at most that many entries.
  if (nextPull - 1 >= savedPull + unitlink::JOURNAL_WINDOW || (knowTotal && nextPull > peerTotal)) {
    if (nextPull - 1 != savedPull && store->savePeer(peer, nextPull - 1, sentMark)) savedPull = nextPull - 1;
  }
  if (knowTotal && nextPull > peerTotal) {
    currentPhase = Phase::Pushing;
    return;
  }
  if (progress || !asked || nowMs - lastAsk >= ASK_AGAIN_MS) {
    if (link->requestJournal(nextPull, unitlink::JOURNAL_WINDOW, nowMs)) {
      asked = true;
      lastAsk = nowMs;
    }
  }
}

void JournalSync::pushStep(uint32_t nowMs) {
  while (!holdPending && nextPush <= pushTo) {
    JournalEntry entry;
    if (!store->readJournal(nextPush, entry)) {
      LOG_ERR("ANKI", "Journal sync: own entry %lu unreadable", static_cast<unsigned long>(nextPush));
      currentPhase = Phase::Failed;
      return;
    }
    nextPush++;
    CardRef ref;
    ReviewState state;
    if (!store->findCard(entry.fingerprint, entry.after.cardId, ref)) continue;  // deck since removed here
    const auto loaded = store->load(store->decks[ref.deck].id, entry.combined, entry.after.cardId, state);
    if (loaded != LoadResult::Valid) continue;
    // Its newest state: later entries of the same card send it again, which the right unit stores only once.
    hold.journalSeq = entry.seq;
    push(state, entry.fingerprint, entry.combined, nowMs);
  }
  if (!holdPending && nextPush > pushTo) currentPhase = Phase::Finishing;
}

void JournalSync::finishStep(uint32_t nowMs) {
  if (link->ankiCommitsPending()) return;  // wait until the right unit stored every state
  if (!marksSent) {
    unitlink::AnkiCommit marks;
    marks.flags = unitlink::ANKI_COMMIT_MARKS;
    marks.journalSeq = 0;
    encodeMarks(marks.state, store->deviceId(), pushTo, nextPull - 1);
    if (!link->sendAnkiCommit(marks, nowMs)) return;
    marksSent = true;
    return;
  }
  // The right unit stored its marks: now this unit's, so a later sync starts after everything exchanged here.
  if (!store->savePeer(peer, nextPull - 1, pushTo)) {
    LOG_ERR("ANKI", "Journal sync: marks not saved; the next sync repeats this one");
    currentPhase = Phase::Failed;
    return;
  }
  LOG_INF("ANKI", "Journal sync done: applied %lu (merged %lu), pushed %lu", static_cast<unsigned long>(nextPull - 1),
          static_cast<unsigned long>(mergedCount), static_cast<unsigned long>(pushTo));
  currentPhase = Phase::Done;
}

bool serveJournal(AnkiStorage& storage, unitlink::Session& session) {
  uint32_t from;
  uint8_t count;
  if (!session.takeJournalRequest(from, count)) return true;
  uint32_t total;
  if (!storage.journalCount(total)) return false;
  for (uint32_t seq = from; seq < from + count && seq <= total; seq++) {
    JournalEntry entry;
    if (!storage.readJournal(seq, entry)) return false;
    uint8_t bytes[JOURNAL_ENTRY_BYTES];
    encodeJournal(entry, bytes);
    session.sendJournalEntry(seq, bytes);
  }
  session.sendJournalEnd(total);
  return true;
}

StoreResult storeCommit(AnkiStorage& storage, const unitlink::AnkiCommit& commit, uint32_t peerUnit) {
  if (commit.flags & unitlink::ANKI_COMMIT_MARKS) {
    if (std::memcmp(commit.state, "X4SM", 4) || !peerUnit || read32(commit.state + 4) != peerUnit) {
      LOG_ERR("ANKI", "Journal marks from another unit; ignored");
      return StoreResult::Skipped;
    }
    // From this unit's side: it now holds the left unit's entries up to rightHolds, and the left unit applied this
    // unit's entries up to leftApplied.
    return storage.savePeer(peerUnit, read32(commit.state + 8), read32(commit.state + 12)) ? StoreResult::Stored
                                                                                           : StoreResult::Failed;
  }
  CardRef ref;
  StoreResult result = StoreResult::Stored;
  if (!storage.findCard(commit.deckHash, read64(commit.state + 8), ref)) {
    LOG_ERR("ANKI", "Remote progress for a deck this SD card does not hold; skipped");
    result = StoreResult::Skipped;
  } else if (!storage.installRemote(commit.deckHash, commit.flags & unitlink::ANKI_COMBINED, commit.state)) {
    return StoreResult::Failed;
  }
  // Commits arrive exactly once and in order, so this unit now holds the left unit's entries up to journalSeq.
  if (commit.journalSeq && peerUnit) {
    uint32_t received, sent;
    if (!storage.loadPeer(peerUnit, received, sent)) return StoreResult::Failed;
    if (commit.journalSeq > received && !storage.savePeer(peerUnit, commit.journalSeq, sent))
      return StoreResult::Failed;
  }
  return result;
}

}  // namespace anki
#endif  // UNITLINK_ESPNOW || ANKI_SYNC_HOST_TEST
