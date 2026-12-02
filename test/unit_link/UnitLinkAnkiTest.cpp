// CrossPoint KO Dual: dual-screen Anki messages (AnkiCard, AnkiKey, AnkiCommit) over the UnitLink session.
// The cable rig below is the one in UnitLinkSessionTest.cpp.
#include <gtest/gtest.h>

#include <cstring>
#include <deque>
#include <vector>

#include "UnitLinkSession.h"

using namespace unitlink;

namespace {

struct Pipe {
  std::deque<uint8_t> bytes;
  uint32_t lossPercent = 0;
  uint32_t corruptPercent = 0;
  uint32_t rng = 777;

  uint32_t next() {
    rng = rng * 1664525u + 1013904223u;
    return rng >> 16;
  }
  void put(const uint8_t* d, size_t n) {
    if (next() % 100 < lossPercent) return;
    const bool corrupt = next() % 100 < corruptPercent;
    for (size_t i = 0; i < n; i++) bytes.push_back(corrupt && i == n / 2 ? static_cast<uint8_t>(d[i] ^ 0x5A) : d[i]);
  }
};

class End : public Port {
 public:
  End(Pipe& out, Pipe& in) : outPipe(out), inPipe(in) {}
  size_t write(const uint8_t* d, size_t n) override {
    outPipe.put(d, n);
    return n;
  }
  int read() override {
    if (inPipe.bytes.empty()) return -1;
    const int c = inPipe.bytes.front();
    inPipe.bytes.pop_front();
    return c;
  }

 private:
  Pipe& outPipe;
  Pipe& inPipe;
};

struct Rig {
  Pipe l2r, r2l;
  End leftEnd{l2r, r2l};
  End rightEnd{r2l, l2r};
  Session left{leftEnd};
  Session right{rightEnd};
  uint32_t now = 1000;

  // While studying, Hello's bookId carries the deck hash.
  Config cfg(Role role, uint32_t deck = 0xD0C1) {
    Config c;
    c.role = role;
    c.bookId = deck;
    return c;
  }
  void startBoth() {
    left.start(cfg(Role::Left), now);
    right.start(cfg(Role::Right), now);
  }
  void run(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10) {
      now += 10;
      left.update(now);
      right.update(now);
    }
  }
};

AnkiCard card(uint64_t id, AnkiFace face = AnkiFace::Question) {
  AnkiCard c;
  c.deckHash = 0xD0C1;
  c.cardId = id;
  c.day = 20421;
  c.face = face;
  return c;
}

AnkiCommit commit(uint32_t n) {
  AnkiCommit c;
  c.deckHash = 0xD0C1;
  for (size_t i = 0; i < ANKI_STATE_LEN; i++) c.state[i] = static_cast<uint8_t>(n * 7 + i);
  std::memcpy(c.state, &n, sizeof(n));  // the commit's number, to check order and uniqueness
  return c;
}

uint32_t number(const AnkiCommit& c) {
  uint32_t n;
  std::memcpy(&n, c.state, sizeof(n));
  return n;
}

}  // namespace

TEST(UnitLinkAnkiTest, FramesRoundTripAndRejectBadFields) {
  uint8_t buf[MAX_PAYLOAD + FRAME_OVERHEAD];
  Parser parser;
  AnkiCard in = card(0x0123456789ABCDEFull, AnkiFace::Answer);
  in.day = -5;
  in.flags = ANKI_COMBINED;
  const size_t n = encodeAnkiCard(0xFFFE, in, buf);
  bool got = false;
  for (size_t i = 0; i < n; i++) got = parser.push(buf[i]);
  ASSERT_TRUE(got);
  uint16_t seq;
  AnkiCard out;
  ASSERT_TRUE(decodeAnkiCard(parser.frame(), seq, out));
  EXPECT_EQ(seq, 0xFFFE);
  EXPECT_TRUE(out == in);

  AnkiCommit c = commit(42);
  c.flags = ANKI_COMBINED;
  const size_t m = encodeAnkiCommit(9, c, buf);
  EXPECT_EQ(m, ANKI_COMMIT_LEN + FRAME_OVERHEAD);
  for (size_t i = 0; i < m; i++) got = parser.push(buf[i]);
  ASSERT_TRUE(got);
  AnkiCommit back;
  ASSERT_TRUE(decodeAnkiCommit(parser.frame(), seq, back));
  EXPECT_EQ(seq, 9);
  EXPECT_EQ(back.deckHash, c.deckHash);
  EXPECT_EQ(back.flags, ANKI_COMBINED);
  EXPECT_EQ(std::memcmp(back.state, c.state, ANKI_STATE_LEN), 0);

  // An unknown face, flag or action is refused.
  Frame f;
  f.type = Type::AnkiCard;
  f.len = ANKI_CARD_LEN;
  f.payload[18] = 2;
  EXPECT_FALSE(decodeAnkiCard(f, seq, out));
  f.payload[18] = 0;
  f.payload[19] = 8;
  EXPECT_FALSE(decodeAnkiCard(f, seq, out));
  f.type = Type::AnkiKey;
  f.len = ANKI_KEY_LEN;
  f.payload[2] = 0;
  AnkiAction a;
  EXPECT_FALSE(decodeAnkiKey(f, seq, a));
  f.payload[2] = 6;
  EXPECT_FALSE(decodeAnkiKey(f, seq, a));
  EXPECT_FALSE(lengthAllowed(Type::AnkiCommit, ANKI_COMMIT_LEN - 1));
  EXPECT_TRUE(lengthAllowed(Type::AnkiCommitAck, 2));
}

TEST(UnitLinkAnkiTest, OnlyTheRightSideSendsEachMessage) {
  Rig r;
  r.startBoth();
  r.run(1000);
  ASSERT_TRUE(r.left.isLinked());
  EXPECT_FALSE(r.right.publishAnkiCard(card(1), r.now));
  EXPECT_FALSE(r.right.sendAnkiCommit(commit(1), r.now));
  EXPECT_FALSE(r.left.sendAnkiKey(AnkiAction::Reveal, r.now));
}

TEST(UnitLinkAnkiTest, CardIsDeliveredOnceAndANewerOneReplacesIt) {
  Rig r;
  r.startBoth();
  r.run(1000);
  ASSERT_TRUE(r.left.publishAnkiCard(card(11), r.now));
  r.run(300);
  AnkiCard got;
  ASSERT_TRUE(r.right.takeAnkiCard(got));
  EXPECT_EQ(got.cardId, 11u);
  EXPECT_FALSE(r.right.takeAnkiCard(got));
  EXPECT_TRUE(r.left.ankiCardAcked());
  // Reveal then a new card in quick succession: the right unit ends on the newest.
  r.left.publishAnkiCard(card(11, AnkiFace::Answer), r.now);
  r.left.publishAnkiCard(card(12), r.now);
  r.run(500);
  AnkiCard last;
  while (r.right.takeAnkiCard(got)) last = got;
  EXPECT_EQ(last.cardId, 12u);
  EXPECT_EQ(last.face, AnkiFace::Question);
}

TEST(UnitLinkAnkiTest, CardPublishedBeforeTheLinkArrivesWhenItComesUp) {
  Rig r;
  r.left.start(r.cfg(Role::Left), r.now);
  r.left.publishAnkiCard(card(5, AnkiFace::Answer), r.now);
  r.run(2000);  // the right unit is not on yet
  r.right.start(r.cfg(Role::Right), r.now);
  r.run(2000);
  AnkiCard got;
  ASSERT_TRUE(r.right.takeAnkiCard(got));
  EXPECT_EQ(got.cardId, 5u);
  EXPECT_EQ(got.face, AnkiFace::Answer);
}

TEST(UnitLinkAnkiTest, RestartedRightUnitGetsTheCurrentCardAgain) {
  Rig r;
  r.startBoth();
  r.run(1000);
  r.left.publishAnkiCard(card(21), r.now);
  r.run(500);
  AnkiCard got;
  ASSERT_TRUE(r.right.takeAnkiCard(got));
  r.right.start(r.cfg(Role::Right), r.now);  // rebooted, forgot the card
  r.run(2000);
  ASSERT_TRUE(r.right.takeAnkiCard(got));
  EXPECT_EQ(got.cardId, 21u);
}

TEST(UnitLinkAnkiTest, DifferentDecksDoNotPair) {
  Rig r;
  r.left.start(r.cfg(Role::Left, 0xAAAA), r.now);
  r.right.start(r.cfg(Role::Right, 0xBBBB), r.now);
  r.run(1500);
  EXPECT_EQ(r.left.status(), Status::Incompatible);
  EXPECT_TRUE(r.left.incompatibleReasons() & INCOMPATIBLE_BOOK);
}

TEST(UnitLinkAnkiTest, PressesReachTheLeftUnitInOrderAndOnlyOnceOverALossyCable) {
  Rig r;
  r.l2r.lossPercent = 25;
  r.r2l.lossPercent = 25;
  r.startBoth();
  r.run(10000);
  ASSERT_TRUE(r.right.isLinked());
  const AnkiAction script[] = {AnkiAction::Reveal, AnkiAction::Again, AnkiAction::Again, AnkiAction::NextPage,
                               AnkiAction::Good,   AnkiAction::Good,  AnkiAction::Back};
  std::vector<AnkiAction> sent, got;
  for (AnkiAction a : script) {
    if (r.right.sendAnkiKey(a, r.now)) sent.push_back(a);
    r.run(3000);
    AnkiAction in;
    while (r.left.takeAnkiKey(in)) got.push_back(in);
  }
  // Never twice and never reordered; one lost with a dropped link may be missing.
  ASSERT_FALSE(sent.empty());
  ASSERT_LE(got.size(), sent.size());
  EXPECT_GE(got.size() + 2, sent.size());
  size_t j = 0;
  for (AnkiAction a : got) {
    while (j < sent.size() && sent[j] != a) j++;
    ASSERT_LT(j, sent.size());
    j++;
  }
}

TEST(UnitLinkAnkiTest, PressesAreForgottenWhenTheLinkDrops) {
  Rig r;
  r.startBoth();
  r.run(1500);
  ASSERT_TRUE(r.right.sendAnkiKey(AnkiAction::Good, r.now));
  r.l2r.lossPercent = 100;
  r.r2l.lossPercent = 100;
  r.run(6000);
  AnkiAction a;
  while (r.left.takeAnkiKey(a)) {
  }
  r.l2r.lossPercent = 0;
  r.r2l.lossPercent = 0;
  r.run(3000);
  EXPECT_FALSE(r.left.takeAnkiKey(a));
}

TEST(UnitLinkAnkiTest, EveryCommitArrivesExactlyOnceInOrderOverALossyNoisyCable) {
  Rig r;
  r.l2r.lossPercent = 30;
  r.r2l.lossPercent = 30;
  r.l2r.corruptPercent = 10;
  r.r2l.corruptPercent = 10;
  r.startBoth();
  r.run(10000);
  ASSERT_TRUE(r.left.isLinked());
  const uint32_t total = 40;
  uint32_t queued = 0;
  std::vector<uint32_t> got;
  for (int round = 0; round < 2000 && got.size() < total; round++) {
    while (queued < total && r.left.sendAnkiCommit(commit(queued), r.now)) queued++;
    r.run(100);
    AnkiCommit c;
    while (r.right.takeAnkiCommit(c)) got.push_back(number(c));
  }
  ASSERT_EQ(got.size(), total);
  for (uint32_t i = 0; i < total; i++) EXPECT_EQ(got[i], i);
  r.run(5000);  // the last confirmation may still be on its way (or lost and asked for again)
  EXPECT_EQ(r.left.ankiCommitsPending(), 0u);
  AnkiCommit extra;
  EXPECT_FALSE(r.right.takeAnkiCommit(extra));  // the resends that followed were recognised as repeats
}

TEST(UnitLinkAnkiTest, CommitsWaitOutALostLinkAndAreNotLost) {
  Rig r;
  r.startBoth();
  r.run(1500);
  r.l2r.lossPercent = 100;
  r.r2l.lossPercent = 100;
  for (uint32_t i = 0; i < 5; i++) ASSERT_TRUE(r.left.sendAnkiCommit(commit(i), r.now));
  r.run(6000);
  EXPECT_EQ(r.left.status(), Status::Lost);
  EXPECT_EQ(r.left.ankiCommitsPending(), 5u);
  r.l2r.lossPercent = 0;
  r.r2l.lossPercent = 0;
  r.run(8000);
  std::vector<uint32_t> got;
  AnkiCommit c;
  while (r.right.takeAnkiCommit(c)) got.push_back(number(c));
  ASSERT_EQ(got.size(), 5u);
  for (uint32_t i = 0; i < 5; i++) EXPECT_EQ(got[i], i);
}

TEST(UnitLinkAnkiTest, AFullInboxHoldsCommitsBackInsteadOfDroppingThem) {
  Rig r;
  r.startBoth();
  r.run(1500);
  uint32_t queued = 0;
  // The right unit does not take anything for a while: its inbox fills, the rest wait on the left.
  for (int round = 0; round < 60; round++) {
    while (queued < 14 && r.left.sendAnkiCommit(commit(queued), r.now)) queued++;
    r.run(200);
  }
  EXPECT_EQ(queued, 14u);
  EXPECT_GT(r.left.ankiCommitsPending(), 0u);
  std::vector<uint32_t> got;
  for (int round = 0; round < 60 && got.size() < 14; round++) {
    AnkiCommit c;
    while (r.right.takeAnkiCommit(c)) got.push_back(number(c));
    r.run(500);
  }
  ASSERT_EQ(got.size(), 14u);
  for (uint32_t i = 0; i < 14; i++) EXPECT_EQ(got[i], i);
}

TEST(UnitLinkAnkiTest, CommitQueueRefusesWhenFull) {
  Rig r;
  r.left.start(r.cfg(Role::Left), r.now);  // no peer: nothing is confirmed
  for (size_t i = 0; i < Session::ANKI_COMMIT_QUEUE; i++) ASSERT_TRUE(r.left.sendAnkiCommit(commit(i), r.now));
  EXPECT_FALSE(r.left.sendAnkiCommit(commit(99), r.now));
}

TEST(UnitLinkAnkiTest, DelayedOldPressIsNotDeliveredAgain) {
  Rig r;
  r.startBoth();
  r.run(1000);
  ASSERT_TRUE(r.right.sendAnkiKey(AnkiAction::Reveal, r.now));
  const auto delayed = r.r2l.bytes;
  r.run(300);
  AnkiAction action;
  ASSERT_TRUE(r.left.takeAnkiKey(action));
  ASSERT_EQ(action, AnkiAction::Reveal);
  ASSERT_TRUE(r.right.sendAnkiKey(AnkiAction::Good, r.now));
  r.run(300);
  ASSERT_TRUE(r.left.takeAnkiKey(action));
  ASSERT_EQ(action, AnkiAction::Good);
  r.r2l.bytes.insert(r.r2l.bytes.end(), delayed.begin(), delayed.end());
  r.run(100);
  EXPECT_FALSE(r.left.takeAnkiKey(action));
}

TEST(UnitLinkAnkiTest, DelayedOldCommitIsNotDeliveredAgain) {
  Rig r;
  r.startBoth();
  r.run(1000);
  ASSERT_TRUE(r.left.sendAnkiCommit(commit(1), r.now));
  const auto delayed = r.l2r.bytes;
  r.run(300);
  AnkiCommit received;
  ASSERT_TRUE(r.right.takeAnkiCommit(received));
  ASSERT_EQ(number(received), 1u);
  ASSERT_TRUE(r.left.sendAnkiCommit(commit(2), r.now));
  r.run(300);
  ASSERT_TRUE(r.right.takeAnkiCommit(received));
  ASSERT_EQ(number(received), 2u);
  r.l2r.bytes.insert(r.l2r.bytes.end(), delayed.begin(), delayed.end());
  r.run(100);
  EXPECT_FALSE(r.right.takeAnkiCommit(received));
}

TEST(UnitLinkAnkiTest, ReceiptAckDoesNotGuaranteeSurvivalOfReceiverRestart) {
  Rig r;
  r.startBoth();
  r.run(1000);
  ASSERT_TRUE(r.left.sendAnkiCommit(commit(1), r.now));
  r.run(300);
  ASSERT_EQ(r.left.ankiCommitsPending(), 0u);
  // The application has not consumed or saved the queued commit before this restart.
  r.right.start(r.cfg(Role::Right), r.now);
  r.run(2000);
  AnkiCommit received;
  EXPECT_FALSE(r.right.takeAnkiCommit(received));
}

TEST(UnitLinkAnkiTest, PressSequenceWrapAcceptsNewAndAcknowledgesOldPackets) {
  Rig r;
  r.startBoth();
  r.run(1000);
  uint8_t buf[MAX_PAYLOAD + FRAME_OVERHEAD];
  const uint16_t sequences[] = {65534, 65535, 0, 1, 65535, 0, 1, 2};
  for (size_t i = 0; i < sizeof(sequences) / sizeof(sequences[0]); i++) {
    const uint16_t seq = sequences[i];
    const size_t n = encodeAnkiKey(seq, AnkiAction::Good, buf);
    r.r2l.put(buf, n);
    r.left.update(r.now);
    AnkiAction action;
    EXPECT_EQ(r.left.takeAnkiKey(action), i < 4 || i == 7);
    Parser parser;
    bool acked = false;
    while (!r.l2r.bytes.empty()) {
      const uint8_t byte = r.l2r.bytes.front();
      r.l2r.bytes.pop_front();
      if (parser.push(byte)) {
        uint16_t ack;
        if (decodeAck(parser.frame(), ack, Type::AnkiKeyAck) && ack == seq) acked = true;
      }
    }
    EXPECT_TRUE(acked);
  }
}

TEST(UnitLinkAnkiTest, CommitSequenceWrapAcceptsNewAndAcknowledgesOldPackets) {
  Rig r;
  r.startBoth();
  r.run(1000);
  uint8_t buf[MAX_PAYLOAD + FRAME_OVERHEAD];
  const uint16_t sequences[] = {65534, 65535, 0, 1, 65535, 0, 1, 2};
  for (size_t i = 0; i < sizeof(sequences) / sizeof(sequences[0]); i++) {
    const uint16_t seq = sequences[i];
    const size_t n = encodeAnkiCommit(seq, commit(seq), buf);
    r.l2r.put(buf, n);
    r.right.update(r.now);
    AnkiCommit received;
    EXPECT_EQ(r.right.takeAnkiCommit(received), i < 4 || i == 7);
    Parser parser;
    bool acked = false;
    while (!r.r2l.bytes.empty()) {
      const uint8_t byte = r.r2l.bytes.front();
      r.r2l.bytes.pop_front();
      if (parser.push(byte)) {
        uint16_t ack;
        if (decodeAck(parser.frame(), ack, Type::AnkiCommitAck) && ack == seq) acked = true;
      }
    }
    EXPECT_TRUE(acked);
  }
}

TEST(UnitLinkAnkiTest, StorageAckWaitsForExplicitSaveAndRetriesAfterRestart) {
  Rig r;
  r.left.start(r.cfg(Role::Left), r.now);
  auto rightConfig = r.cfg(Role::Right);
  rightConfig.ankiStorageAck = true;
  r.right.start(rightConfig, r.now);
  r.run(1000);
  ASSERT_TRUE(r.left.sendAnkiCommit(commit(1), r.now));
  r.run(2000);
  EXPECT_EQ(r.left.ankiCommitsPending(), 1u);
  AnkiCommit received;
  ASSERT_TRUE(r.right.peekAnkiCommit(received));
  EXPECT_FALSE(r.right.takeAnkiCommit(received));
  r.right.start(rightConfig, r.now);
  r.run(2000);
  ASSERT_TRUE(r.right.peekAnkiCommit(received));
  EXPECT_EQ(number(received), 1u);
  EXPECT_EQ(r.left.ankiCommitsPending(), 1u);
  ASSERT_TRUE(r.right.confirmAnkiCommit());
  r.run(1000);
  EXPECT_EQ(r.left.ankiCommitsPending(), 0u);
  EXPECT_FALSE(r.right.peekAnkiCommit(received));
}

TEST(UnitLinkAnkiTest, PressFromOldDisplayedCardCannotActOnNewCard) {
  Rig r;
  r.startBoth();
  r.run(1000);
  r.left.publishAnkiCard(card(1, AnkiFace::Answer), r.now);
  r.run(500);
  ASSERT_TRUE(r.right.sendAnkiKey(AnkiAction::Good, r.now));
  const auto delayed = r.r2l.bytes;
  r.r2l.bytes.clear();
  r.left.publishAnkiCard(card(2), r.now);
  r.run(100);
  AnkiAction action;
  EXPECT_FALSE(r.left.takeAnkiKey(action));
  r.r2l.bytes.insert(r.r2l.bytes.end(), delayed.begin(), delayed.end());
  r.run(500);
  EXPECT_FALSE(r.left.takeAnkiKey(action));
  ASSERT_TRUE(r.right.sendAnkiKey(AnkiAction::Reveal, r.now));
  r.run(500);
  ASSERT_TRUE(r.left.takeAnkiKey(action));
  EXPECT_EQ(action, AnkiAction::Reveal);
}

// The right unit presses twice quickly on the same card: the second press still carries the view it had before the
// left unit's update arrived, and it counts. A press made on an earlier card does not.
TEST(UnitLinkAnkiTest, QuickSecondPressOnTheSameCardCountsButNotOnTheNextCard) {
  Rig r;
  r.startBoth();
  r.run(300);
  AnkiCard card;
  card.deckHash = 7;
  card.cardId = 100;
  card.day = 20000;
  card.face = AnkiFace::Answer;
  ASSERT_TRUE(r.left.publishAnkiCard(card, r.now));
  r.run(300);
  AnkiCard seen;
  ASSERT_TRUE(r.right.takeAnkiCard(seen));
  // The left unit shows a new view of the same card (a rating picked), which has not reached the right unit yet.
  r.l2r.lossPercent = 100;
  card.flags = ANKI_AGAIN_SELECTED;
  ASSERT_TRUE(r.left.publishAnkiCard(card, r.now));
  ASSERT_TRUE(r.right.sendAnkiKey(AnkiAction::Again, r.now));  // pressed on the older view
  r.run(100);
  AnkiAction action;
  ASSERT_TRUE(r.left.takeAnkiKey(action));
  EXPECT_EQ(action, AnkiAction::Again);
  // The next card, again not yet on the right unit: a press made on the previous card is dropped.
  AnkiCard next = card;
  next.cardId = 101;
  next.flags = 0;
  next.face = AnkiFace::Question;
  ASSERT_TRUE(r.left.publishAnkiCard(next, r.now));
  r.run(100);  // lets the earlier key's resends settle
  while (r.left.takeAnkiKey(action)) {
  }
  ASSERT_TRUE(r.right.sendAnkiKey(AnkiAction::Good, r.now));
  r.run(100);
  EXPECT_FALSE(r.left.takeAnkiKey(action));
}

TEST(UnitLinkAnkiTest, SessionTokenAndRatingFeedbackReachThePeer) {
  Rig r;
  auto leftConfig = r.cfg(Role::Left);
  leftConfig.sessionToken = 0x12345678;
  r.left.start(leftConfig, r.now);
  r.right.start(r.cfg(Role::Right), r.now);
  r.run(1000);
  EXPECT_EQ(r.right.peerSessionToken(), leftConfig.sessionToken);
  auto feedback = card(1, AnkiFace::Answer);
  feedback.flags = ANKI_COMBINED | ANKI_AGAIN_SELECTED;
  ASSERT_TRUE(r.left.publishAnkiCard(feedback, r.now));
  r.run(500);
  AnkiCard received;
  ASSERT_TRUE(r.right.takeAnkiCard(received));
  EXPECT_TRUE(received == feedback);
}

// --- Journal exchange (merging progress studied separately) ---

namespace {
void fillEntry(uint8_t* e, uint32_t seq) {
  for (size_t i = 0; i < JOURNAL_ENTRY_LEN; i++) e[i] = static_cast<uint8_t>(seq * 31 + i);
}

// A right unit that answers every request from a journal of `total` entries, as the Anki study screen does.
void serve(Session& right, uint32_t total) {
  uint32_t from;
  uint8_t count;
  while (right.takeJournalRequest(from, count)) {
    for (uint32_t seq = from; seq < from + count && seq <= total; seq++) {
      uint8_t e[JOURNAL_ENTRY_LEN];
      fillEntry(e, seq);
      right.sendJournalEntry(seq, e);
    }
    right.sendJournalEnd(total);
  }
}
}  // namespace

TEST(UnitLinkJournalTest, UnitIdsTravelInHello) {
  Rig r;
  Config lc = r.cfg(Role::Left), rc = r.cfg(Role::Right);
  lc.unitId = 0xA11CE;
  rc.unitId = 0x0B0B;
  r.left.start(lc, r.now);
  r.right.start(rc, r.now);
  EXPECT_EQ(r.left.peerUnitId(), 0u);
  r.run(1000);
  ASSERT_TRUE(r.left.isLinked());
  EXPECT_EQ(r.left.peerUnitId(), 0x0B0Bu);
  EXPECT_EQ(r.right.peerUnitId(), 0xA11CEu);
}

TEST(UnitLinkJournalTest, RequestAndEntriesTravelTheRightWayOnly) {
  Rig r;
  r.startBoth();
  r.run(1000);
  uint8_t e[JOURNAL_ENTRY_LEN];
  fillEntry(e, 1);
  EXPECT_FALSE(r.right.requestJournal(1, 4, r.now));
  EXPECT_FALSE(r.left.sendJournalEntry(1, e));
  EXPECT_FALSE(r.left.sendJournalEnd(0));
  EXPECT_FALSE(r.left.requestJournal(0, 4, r.now));                   // seqs start at 1
  EXPECT_FALSE(r.left.requestJournal(1, JOURNAL_WINDOW + 1, r.now));  // at most one window
  ASSERT_TRUE(r.left.requestJournal(3, 2, r.now));
  r.run(100);
  uint32_t from;
  uint8_t count;
  ASSERT_TRUE(r.right.takeJournalRequest(from, count));
  EXPECT_EQ(from, 3u);
  EXPECT_EQ(count, 2);
  EXPECT_FALSE(r.right.takeJournalRequest(from, count));
}

TEST(UnitLinkJournalTest, EntriesArriveInOrderFollowedByTheTotal) {
  Rig r;
  r.startBoth();
  r.run(1000);
  ASSERT_TRUE(r.left.requestJournal(5, 4, r.now));
  r.run(50);
  serve(r.right, 7);  // only 5, 6, 7 exist
  r.run(100);
  std::vector<uint32_t> seqs;
  uint32_t seq;
  uint8_t e[JOURNAL_ENTRY_LEN], expected[JOURNAL_ENTRY_LEN];
  while (r.left.takeJournalEntry(seq, e)) {
    fillEntry(expected, seq);
    EXPECT_EQ(std::memcmp(e, expected, JOURNAL_ENTRY_LEN), 0);
    seqs.push_back(seq);
  }
  EXPECT_EQ(seqs, (std::vector<uint32_t>{5, 6, 7}));
  uint32_t total;
  ASSERT_TRUE(r.left.takeJournalEnd(total));
  EXPECT_EQ(total, 7u);
  EXPECT_FALSE(r.left.takeJournalEnd(total));
}

TEST(UnitLinkJournalTest, TheWholeJournalArrivesOverALossyCableWhenTheLeftUnitAsksAgain) {
  Rig r;
  r.l2r.lossPercent = 30;
  r.r2l.lossPercent = 30;
  r.startBoth();
  r.run(10000);
  ASSERT_TRUE(r.left.isLinked());
  const uint32_t total = 37;
  uint32_t next = 1;  // the left unit's position: everything before it has arrived
  bool knowTotal = false;
  uint32_t lastAsk = 0;
  for (int round = 0; round < 3000 && !(knowTotal && next > total); round++) {
    if (r.now - lastAsk >= 300) {  // nothing new for a while: ask again from where it stands
      r.left.requestJournal(next, JOURNAL_WINDOW, r.now);
      lastAsk = r.now;
    }
    r.run(20);
    serve(r.right, total);
    r.run(20);
    uint32_t seq;
    uint8_t e[JOURNAL_ENTRY_LEN], expected[JOURNAL_ENTRY_LEN];
    while (r.left.takeJournalEntry(seq, e)) {
      if (seq != next) continue;  // a gap or a repeat: only the next one in order is taken
      fillEntry(expected, seq);
      ASSERT_EQ(std::memcmp(e, expected, JOURNAL_ENTRY_LEN), 0);
      next++;
      lastAsk = 0;  // progress: ask for the next window at once
    }
    uint32_t t;
    if (r.left.takeJournalEnd(t)) {
      EXPECT_EQ(t, total);
      knowTotal = true;
    }
  }
  EXPECT_TRUE(knowTotal);
  EXPECT_EQ(next, total + 1);
}

TEST(UnitLinkJournalTest, MarksCommitFlagIsAccepted) {
  uint8_t buf[MAX_PAYLOAD + FRAME_OVERHEAD];
  AnkiCommit c;
  c.flags = ANKI_COMMIT_MARKS;
  std::memcpy(c.state, "X4SM", 4);
  Parser parser;
  const size_t n = encodeAnkiCommit(3, c, buf);
  bool got = false;
  for (size_t i = 0; i < n; i++) got = parser.push(buf[i]);
  ASSERT_TRUE(got);
  uint16_t seq;
  AnkiCommit back;
  ASSERT_TRUE(decodeAnkiCommit(parser.frame(), seq, back));
  EXPECT_EQ(back.flags, ANKI_COMMIT_MARKS);
}
