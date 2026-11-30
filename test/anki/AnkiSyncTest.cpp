// CrossPoint KO Dual: merging progress studied separately on two units (journal exchange), end to end over two SD
// roots and a UnitLink cable. Usage: anki-sync <empty work dir> <converted deck fixtures>
#include "../../src/anki/AnkiStorage.h"
#include "../../src/anki/AnkiSync.h"
#include "UnitLinkSession.h"

#ifdef NDEBUG
#error "Anki host tests require assertions enabled"
#endif

#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <vector>

using namespace anki;

namespace {
class CableEnd : public unitlink::Port {
 public:
  std::deque<uint8_t> bytes;
  CableEnd* peer = nullptr;
  uint32_t lossEvery = 0;  // drop every n-th frame written (0 = none)
  uint32_t writes = 0;
  size_t write(const uint8_t* data, size_t size) override {
    if (lossEvery && ++writes % lossEvery == 0) return size;
    peer->bytes.insert(peer->bytes.end(), data, data + size);
    return size;
  }
  int read() override {
    if (bytes.empty()) return -1;
    const int value = bytes.front();
    bytes.pop_front();
    return value;
  }
};

struct Unit {
  std::filesystem::path root;
  AnkiStorage store;
  void use() { testSdRoot = root; }
};

std::vector<uint8_t> stateBytes(Unit& u, uint64_t id) {
  u.use();
  ReviewState s;
  assert(u.store.load(u.store.decks[0].id, false, id, s) == LoadResult::Valid);
  std::vector<uint8_t> b(STATE_BYTES);
  encodeState(s, b.data());
  return b;
}

ReviewState stateOf(Unit& u, uint64_t id) {
  u.use();
  ReviewState s;
  assert(u.store.load(u.store.decks[0].id, false, id, s) == LoadResult::Valid);
  return s;
}

// One evaluation studied on a unit by itself: saved and journaled as the study screen does.
void study(Unit& u, uint64_t id, int32_t day, Rating rating) {
  u.use();
  ReviewState before, after;
  assert(u.store.load(u.store.decks[0].id, false, id, before) != LoadResult::Error);
  assert(schedule(before, day, rating, after));
  assert(u.store.commit(u.store.decks[0].id, false, before, after));
  assert(u.store.appendJournal(0, false, day, rating, before, after));
}

struct Marks {
  uint32_t received, sent;
};
Marks marksOf(Unit& u, uint32_t peer) {
  u.use();
  Marks m{};
  assert(u.store.loadPeer(peer, m.received, m.sent));
  return m;
}

// Links `leader` (left) and `follower` (right), runs a JournalSync to completion and returns it.
JournalSync link(Unit& leader, Unit& follower, uint32_t loss = 0) {
  CableEnd l, r;
  l.peer = &r;
  r.peer = &l;
  l.lossEvery = r.lossEvery = loss;
  unitlink::Session left(l), right(r);
  unitlink::Config lc, rc;
  lc.role = unitlink::Role::Left;
  rc.role = unitlink::Role::Right;
  lc.bookId = rc.bookId = 0x5EED;
  rc.ankiStorageAck = true;
  lc.unitId = leader.store.deviceId();
  rc.unitId = follower.store.deviceId();
  uint32_t now = 1000;
  left.start(lc, now);
  right.start(rc, now);
  for (int i = 0; i < 300 && !(left.isLinked() && right.isLinked()); ++i) {
    now += 10;
    left.update(now);
    right.update(now);
  }
  assert(left.isLinked() && right.isLinked());
  assert(left.peerUnitId() == follower.store.deviceId() && right.peerUnitId() == leader.store.deviceId());
  JournalSync sync;
  leader.use();
  sync.begin(leader.store, left, now);
  for (int step = 0; step < 200000 && !sync.finished(); ++step) {
    now += 10;
    left.update(now);
    right.update(now);
    leader.use();
    sync.update(now);
    // The right unit, as its study screen does: answer requests, store and confirm commits.
    follower.use();
    assert(serveJournal(follower.store, right));
    unitlink::AnkiCommit commit;
    if (right.peekAnkiCommit(commit)) {
      const auto stored = storeCommit(follower.store, commit, right.peerUnitId());
      assert(stored != StoreResult::Failed);
      right.confirmAnkiCommit();
    }
  }
  assert(sync.phase() == JournalSync::Phase::Done);
  return sync;
}
}  // namespace

int main(int argc, char** argv) {
  assert(argc == 3);
  const auto base = std::filesystem::absolute(argv[1]);
  assert(!std::filesystem::exists(base));
  Unit a, b;
  a.root = base / "a";
  b.root = base / "b";
  for (Unit* u : {&a, &b}) {
    std::filesystem::create_directories(u->root / "Anki/decks");
    for (const auto& deck : std::filesystem::directory_iterator(argv[2]))
      std::filesystem::copy(deck.path(), u->root / "Anki/decks" / deck.path().filename(),
                            std::filesystem::copy_options::recursive);
    u->use();
    assert(u->store.initialize() && u->store.discover() && u->store.deckCount == 2);
  }
  a.use();
  assert(a.store.syncIdentity(0xA0A0A0A0));
  b.use();
  assert(b.store.syncIdentity(0xB0B0B0B0));
  // Five cards of the first deck, the same on both SD cards.
  a.use();
  a.store.resetSession(1);
  assert(a.store.refill(0, false, Language::Japanese, 200));
  std::vector<uint64_t> ids;
  CardRef ref;
  while (ids.size() < 5 && a.store.next(ref, 0)) ids.push_back(ref.id);
  assert(ids.size() == 5);
  const uint64_t A = ids[0], B = ids[1], C = ids[2], D = ids[3], E = ids[4];

  // Studied separately. B (right unit) studies A, B (Again then Good the same day) and C; A (left unit) studies C
  // (both units: a conflict) and D.
  study(b, A, 200, Rating::Good);
  study(b, B, 200, Rating::Again);
  study(b, B, 200, Rating::Good);
  study(b, C, 201, Rating::Good);
  study(a, C, 201, Rating::Again);
  study(a, D, 201, Rating::Good);
  const auto bA = stateBytes(b, A), bB = stateBytes(b, B), aD = stateBytes(a, D);

  // First link: A leads.
  auto first = link(a, b);
  assert(first.pulled() == 4 && first.pullTotal() == 4 && first.pushed() == 2 && first.merged() == 1);
  // Cards only one unit studied: identical on both, bit for bit the studying unit's result.
  assert(stateBytes(a, A) == bA && stateBytes(b, A) == bA);
  assert(stateBytes(a, B) == bB && stateBytes(b, B) == bB);
  assert(stateBytes(a, D) == aD && stateBytes(b, D) == aD);
  // The conflict: both evaluations count, and both units hold the same merged state.
  assert(stateOf(a, C).reviews == 2 && stateOf(a, C).lapses == 1);
  assert(stateBytes(a, C) == stateBytes(b, C));
  // Marks: each unit knows what the other holds.
  Marks ma = marksOf(a, b.store.deviceId()), mb = marksOf(b, a.store.deviceId());
  assert(ma.received == 4 && ma.sent == 2);
  assert(mb.received == 2 && mb.sent == 4);

  // Linking again at once changes nothing.
  const auto before = std::vector<std::vector<uint8_t>>{stateBytes(a, C), stateBytes(b, C)};
  auto second = link(a, b);
  assert(second.pulled() == 4 && second.pushed() == 2 && second.merged() == 0);
  assert(stateBytes(a, C) == before[0] && stateBytes(b, C) == before[1]);

  // Roles swapped: B leads now. Nothing B already holds is pulled back and applied again (no double counting).
  auto swapped = link(b, a);
  assert(swapped.merged() == 0);
  assert(stateOf(a, C).reviews == 2 && stateOf(b, C).reviews == 2);
  assert(stateOf(b, B).reviews == 2 && stateOf(a, B).reviews == 2);

  // More separate study, then a sync over a lossy cable.
  study(a, A, 205, Rating::Again);
  study(b, E, 205, Rating::Good);
  study(b, D, 206, Rating::Good);
  auto lossy = link(a, b, 5);  // every fifth frame each way is lost
  assert(stateBytes(a, A) == stateBytes(b, A) && stateBytes(a, D) == stateBytes(b, D) &&
         stateBytes(a, E) == stateBytes(b, E));
  assert(stateOf(a, A).reviews == 2 && stateOf(b, D).reviews == 2 && stateOf(a, E).reviews == 1);
  assert(lossy.merged() == 0);  // A was studied only by A since the last sync, D and E only by B

  // Dual study after the sync: each left commit names its journal entry, so the right unit's marks follow.
  {
    CableEnd l, r;
    l.peer = &r;
    r.peer = &l;
    unitlink::Session left(l), right(r);
    unitlink::Config lc, rc;
    lc.role = unitlink::Role::Left;
    rc.role = unitlink::Role::Right;
    lc.bookId = rc.bookId = 0x5EED;
    rc.ankiStorageAck = true;
    lc.unitId = a.store.deviceId();
    rc.unitId = b.store.deviceId();
    uint32_t now = 1000;
    left.start(lc, now);
    right.start(rc, now);
    auto run = [&](uint32_t ms) {
      for (uint32_t t = 0; t < ms; t += 10) {
        now += 10;
        left.update(now);
        right.update(now);
        b.use();
        unitlink::AnkiCommit commit;
        if (right.peekAnkiCommit(commit)) {
          assert(storeCommit(b.store, commit, right.peerUnitId()) == StoreResult::Stored);
          right.confirmAnkiCommit();
        }
      }
    };
    run(1000);
    for (Rating rating : {Rating::Again, Rating::Good}) {  // the same card twice in one session
      a.use();
      ReviewState prior, next;
      assert(a.store.load(a.store.decks[0].id, false, B, prior) == LoadResult::Valid);
      assert(schedule(prior, 207, rating, next) && a.store.commit(a.store.decks[0].id, false, prior, next));
      uint32_t seq = 0;
      assert(a.store.appendJournal(0, false, 207, rating, prior, next, &seq) && seq);
      unitlink::AnkiCommit commit;
      commit.deckHash = a.store.decks[0].fingerprint;
      commit.journalSeq = seq;
      encodeState(next, commit.state);
      assert(left.sendAnkiCommit(commit, now));
      run(500);
      assert(left.ankiCommitsPending() == 0);
      assert(marksOf(b, a.store.deviceId()).received == seq);
    }
  }
  assert(stateBytes(a, B) == stateBytes(b, B) && stateOf(b, B).reviews == 4);
  // B leads next: A's dual-study entries are already held, so they are not applied a second time.
  auto afterDual = link(b, a);
  assert(afterDual.merged() == 0 && stateOf(a, B).reviews == 4 && stateOf(b, B).reviews == 4);

  // A deck only one SD card holds: its entries are skipped, not fatal.
  study(b, A, 210, Rating::Good);
  std::filesystem::rename(a.root / "Anki/decks" / a.store.decks[0].folder, a.root / "deck-removed");
  a.use();
  assert(a.store.discover() && a.store.deckCount == 1);
  link(a, b);
  std::puts(
      "PASS: journal sync over two SD roots: separate study, exact adoption, conflict merge, marks, repeat, role swap, "
      "lossy cable, dual-study marks, missing deck");
}
