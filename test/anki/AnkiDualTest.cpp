#include "../../src/anki/AnkiStorage.h"
#include "../../src/anki/RemoteSaveRetry.h"
#include "UnitLinkSession.h"

#ifdef NDEBUG
#error "Anki host tests require assertions enabled"
#endif

#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>

namespace {
class CableEnd : public unitlink::Port {
 public:
  std::deque<uint8_t> bytes;
  CableEnd* peer = nullptr;
  size_t write(const uint8_t* data, size_t size) override {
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
}  // namespace

int main(int argc, char** argv) {
  assert(argc == 3);
  const auto root = std::filesystem::absolute(argv[1]);
  assert(!std::filesystem::exists(root));
  anki::AnkiStorage leftStore, rightStore;
  for (const char* side : {"left", "right"}) {
    testSdRoot = root / side;
    std::filesystem::create_directories(testSdRoot / "Anki/decks");
    for (const auto& deck : std::filesystem::directory_iterator(argv[2]))
      std::filesystem::copy(deck.path(), testSdRoot / "Anki/decks" / deck.path().filename(),
                            std::filesystem::copy_options::recursive);
    auto& store = side[0] == 'l' ? leftStore : rightStore;
    assert(store.initialize() && store.discover() && store.deckCount == 2);
  }
  const uint32_t identity = leftStore.profileHash(0, false, anki::Language::Japanese);
  assert(identity == rightStore.profileHash(0, false, anki::Language::Japanese));
  CableEnd l, r;
  l.peer = &r;
  r.peer = &l;
  unitlink::Session left(l), right(r);
  unitlink::Config lc, rc;
  lc.bookId = rc.bookId = identity;
  lc.role = unitlink::Role::Left;
  rc.role = unitlink::Role::Right;
  rc.ankiStorageAck = true;
  uint32_t now = 1000;
  left.start(lc, now);
  right.start(rc, now);
  auto run = [&](uint32_t duration) {
    for (uint32_t i = 0; i < duration; i += 10) {
      now += 10;
      left.update(now);
      right.update(now);
    }
  };
  run(1000);
  assert(left.isLinked() && right.isLinked());
  testSdRoot = root / "left";
  assert(leftStore.beginDay(0, false, anki::Language::Japanese, 100));
  assert(leftStore.refill(0, false, anki::Language::Japanese, 100));
  anki::CardRef ref;
  assert(leftStore.next(ref, now));
  unitlink::AnkiCard card;
  card.deckHash = leftStore.decks[ref.deck].fingerprint;
  card.cardId = ref.id;
  card.day = 100;
  assert(left.publishAnkiCard(card, now));
  run(500);
  unitlink::AnkiCard shown;
  assert(right.takeAnkiCard(shown) && shown.face == unitlink::AnkiFace::Question);
  testSdRoot = root / "right";
  anki::CardRef remote;
  assert(rightStore.findCard(shown.deckHash, shown.cardId, remote) && rightStore.readCard(remote));
  assert(right.sendAnkiKey(unitlink::AnkiAction::Reveal, now));
  run(500);
  unitlink::AnkiAction action;
  assert(left.takeAnkiKey(action) && action == unitlink::AnkiAction::Reveal);
  card.face = unitlink::AnkiFace::Answer;
  left.publishAnkiCard(card, now);
  run(500);
  assert(right.takeAnkiCard(shown) && shown.face == unitlink::AnkiFace::Answer);
  anki::AnswerControl control;
  control.reveal();
  for (int press = 0; press < 2; ++press) {
    assert(right.sendAnkiKey(unitlink::AnkiAction::Good, now));
    run(500);
    assert(left.takeAnkiKey(action) && action == unitlink::AnkiAction::Good);
    assert(control.choose(anki::Rating::Good) == (press == 1));
    if (!press) {
      card.flags = unitlink::ANKI_GOOD_SELECTED;
      left.publishAnkiCard(card, now);
      run(500);
      assert(right.takeAnkiCard(shown) && (shown.flags & unitlink::ANKI_GOOD_SELECTED));
    }
  }
  testSdRoot = root / "left";
  anki::ReviewState before, after;
  assert(leftStore.load(leftStore.decks[0].id, false, ref.id, before) == anki::LoadResult::Missing);
  assert(anki::schedule(before, 100, anki::Rating::Good, after));
  assert(leftStore.commit(leftStore.decks[0].id, false, before, after));
  unitlink::AnkiCommit commit;
  commit.deckHash = card.deckHash;
  anki::encodeState(after, commit.state);
  assert(left.sendAnkiCommit(commit, now));
  run(500);
  assert(right.peekAnkiCommit(commit));
  testSdRoot = root / "right";
  testStorageOffline = true;
  assert(!rightStore.installRemote(commit.deckHash, false, commit.state));
  run(2000);
  assert(left.ankiCommitsPending() == 1);
  testStorageOffline = false;
  // Reboot before saving: the leader must still have the retryable evaluation.
  right.start(rc, now);
  run(2000);
  assert(right.peekAnkiCommit(commit));
  assert(rightStore.installRemote(commit.deckHash, false, commit.state));
  assert(rightStore.installRemote(commit.deckHash, false, commit.state));
  // Lost storage ACK: retry must not add a second review.
  assert(right.confirmAnkiCommit());
  l.bytes.clear();
  run(2000);
  assert(left.ankiCommitsPending() == 0);
  anki::ReviewState saved;
  assert(rightStore.load(rightStore.decks[0].id, false, ref.id, saved) == anki::LoadResult::Valid);
  uint8_t encoded[anki::STATE_BYTES];
  anki::encodeState(saved, encoded);
  assert(std::memcmp(encoded, commit.state, sizeof(encoded)) == 0 && saved.reviews == 1);
  const uint32_t justSavedAt = now;
  testSdRoot = root / "left";
  anki::ReviewState next;
  assert(anki::schedule(after, 100, anki::Rating::Good, next));
  assert(leftStore.commit(leftStore.decks[0].id, false, after, next));
  anki::encodeState(next, commit.state);
  assert(left.sendAnkiCommit(commit, now));
  run(10);
  assert(right.peekAnkiCommit(commit));
  assert(now - justSavedAt < anki::REMOTE_SAVE_RETRY_MS);
  assert(anki::remoteSaveDue(false, now, justSavedAt));
  testSdRoot = root / "right";
  assert(rightStore.installRemote(commit.deckHash, false, commit.state));
  assert(right.confirmAnkiCommit());
  run(10);
  assert(left.ankiCommitsPending() == 0);
  assert(rightStore.load(rightStore.decks[0].id, false, ref.id, saved) == anki::LoadResult::Valid);
  assert(saved.reviews == 2);
  std::puts("PASS: consecutive evaluations saved within one retry interval");
  std::puts(
      "PASS: two SD roots; question/reveal/two-press evaluation; SD failure, receiver restart, lost ACK, exact saved "
      "state");
}
