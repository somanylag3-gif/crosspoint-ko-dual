#include "AnkiStudyActivity.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <HalMemory.h>
#include <I18n.h>
#include <Memory.h>
#include <Utf8.h>
#include <esp_random.h>
#ifdef UNITLINK_ESPNOW
#include <HalEspNowLink.h>
#include <UnitLinkSession.h>

#include "anki/AnkiSync.h"
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "anki/RemoteSaveRetry.h"
#include "components/UITheme.h"
#include "fontIds.h"

using Button = MappedInputManager::Button;
namespace {
constexpr Button STUDY_BUTTONS[] = {Button::Up,    Button::Down,    Button::Left,
                                    Button::Right, Button::Confirm, Button::Back};
constexpr int DATE_DIGITS[] = {2, 3, 5, 6, 8, 9};
constexpr int SHORT_DATE_DIGITS[] = {0, 1, 3, 4, 6, 7};
constexpr int DATE_DIGIT_COUNT = sizeof(DATE_DIGITS) / sizeof(DATE_DIGITS[0]);
// Indexed by anki::Language: 12pt answer face, then 36/30/24pt word faces.
constexpr const char* FONT_PATHS[anki::LANGUAGE_COUNT] = {"/Anki/fonts/Japanese_12.epdfont",
                                                          "/Anki/fonts/English_12.epdfont"};
constexpr const char* WORD_FONT_PATHS[anki::LANGUAGE_COUNT][3] = {
    {"/Anki/fonts/Japanese_36.epdfont", "/Anki/fonts/Japanese_30.epdfont", "/Anki/fonts/Japanese_24.epdfont"},
    {"/Anki/fonts/English_36.epdfont", "/Anki/fonts/English_30.epdfont", "/Anki/fonts/English_24.epdfont"}};
}  // namespace

struct AnkiStudyActivity::Link {
#ifdef UNITLINK_ESPNOW
  HalEspNowLink port;
  unitlink::Session session{port};
  bool ownsRadio = false;
  // Left unit: merging separately studied progress before the first card (see anki/AnkiSync.h).
  anki::JournalSync sync;
  bool syncStarted = false;
  ~Link() {
    if (ownsRadio) {
      session.stop();
      port.end();
      port.unlockPeer();
    }
  }
#endif
};

AnkiStudyActivity::~AnkiStudyActivity() = default;
bool AnkiStudyActivity::preventAutoSleep() {
  // Accepted study events briefly refresh the main loop's inactivity timer; heartbeats do not.
  return link && (awaitingPeerSave || remoteSavePending || millis() - lastRemoteActivity < 1000);
}

AnkiStudyActivity::AnkiStudyActivity(GfxRenderer& renderer, MappedInputManager& input, anki::AnkiStorage& storage,
                                     int selectedDeck, bool combined, anki::Language language, Mode mode)
    : Activity("AnkiStudy", renderer, input),
      mode(mode),
      storage(storage),
      selectedDeck(selectedDeck),
      combined(combined),
      language(language) {}

bool AnkiStudyActivity::loadFace(int id, const char* path, std::unique_ptr<SdFontData>& data,
                                 std::unique_ptr<SdFont>& face) {
  data = makeUniqueNoThrow<SdFontData>(path);
  if (data) face = makeUniqueNoThrow<SdFont>(data.get());
  if (!data || !face) {
    LOG_ERR("ANKI", "OOM: SD face %s (%u + %u bytes)", path, unsigned(sizeof(SdFontData)), unsigned(sizeof(SdFont)));
    return false;
  }
  if (!face->load()) return false;
  auto family = makeUniqueNoThrow<SdFontFamily>(face.get());
  if (!family) {
    LOG_ERR("ANKI", "OOM: SD family %s (%u bytes)", path, unsigned(sizeof(SdFontFamily)));
    return false;
  }
  renderer.insertSdFont(id, family.release());
  return true;
}

bool AnkiStudyActivity::loadFont() {
  const auto set = static_cast<size_t>(language);
  if (!loadFace(FONT_ID, FONT_PATHS[set], fontData, font)) return false;
  renderer.setGlyphFallback(FONT_ID, UI_FONT_ID);
  fontLoaded = true;
  for (int i = 0; i < WORD_FONT_COUNT; ++i) {
    if (!loadFace(FONT_ID - 1 - i, WORD_FONT_PATHS[set][i], wordFontData[i], wordFonts[i])) return false;
    ++loadedWordFonts;
  }
  return true;
}

// The SD glyph bitmap cache (up to 32 KB) is shared by every SD font and lives as long as any SD font does; the
// reader's SD font keeps it alive for the whole uptime. Glyphs of this Activity's fonts would stay in it after
// they are removed (each font instance has its own cache key, never reused) and scatter small blocks across the
// heap. Emptying it on entry and exit keeps those large CJK bitmaps from outliving the Activity; the cache refills
// on demand.
static void releaseSharedGlyphCache(GfxRenderer& renderer) {
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseSdFontCaches();
}

void AnkiStudyActivity::onEnter() {
  Activity::onEnter();
  releaseSharedGlyphCache(renderer);
  lines = makeUniqueNoThrow<Line[]>(MAX_LINES);
  if (!lines || !loadFont()) {
    fail();
    return;
  }
  const auto result = storage.calendar(state);
  if (result == anki::LoadResult::Error) {
    fail();
    return;
  }
  if (result == anki::LoadResult::Valid) anki::formatDate(state.lastDay, date, sizeof(date));
  // This SD card's unit id for the review journal, created on first use. Without it nothing is journaled (logged);
  // study itself never depends on the journal.
  if (!storage.syncIdentity(esp_random() | 1u)) LOG_ERR("ANKI", "Review journal unavailable (unit id)");
  if (mode != Mode::Single) {
    if (!startLink()) {
      fail();
      return;
    }
    if (mode == Mode::Right) view = View::Waiting;
  }
  releasedAt = millis();
  requestUpdate();
}
void AnkiStudyActivity::onExit() {
  link.reset();
  for (int i = loadedWordFonts - 1; i >= 0; --i) {
    renderer.removeFont(FONT_ID - 1 - i);
    wordFonts[i].reset();
    wordFontData[i].reset();
  }
  if (fontLoaded) renderer.removeFont(FONT_ID);
  font.reset();
  fontData.reset();
  lines.reset();
  releaseSharedGlyphCache(renderer);
  Activity::onExit();
}
bool AnkiStudyActivity::allUp() const {
  for (Button b : STUDY_BUTTONS)
    if (mappedInput.isPressed(b)) return false;
  return true;
}
void AnkiStudyActivity::fail() {
  LOG_ERR("ANKI", "Study stopped: deck/font/date/progress I/O or validation error");
  link.reset();
  awaitingPeerSave = false;
  view = View::Error;
  requestUpdate();
}
bool AnkiStudyActivity::glyphsAvailable() const {
  const auto& map = renderer.getFontMap();
  const auto it = map.find(FONT_ID);
  if (it == map.end()) return false;
  for (int f = 0; f < 4; ++f) {
    auto* ptr = reinterpret_cast<const unsigned char*>(storage.card->fields[f]);
    while (*ptr) {
      const auto cp = utf8NextCodepoint(&ptr);
      if (cp == 0xfffd || (!fontData->getGlyph(cp) && !it->second->hasCodepoint(cp))) return false;
      if (f == 2 && !wordFontData[2]->getGlyph(cp)) return false;
      if (f == 0) {
        for (int i = 0; i < WORD_FONT_COUNT; ++i)
          if (!wordFontData[i]->getGlyph(cp)) return false;
      }
    }
  }
  return true;
}

Rect AnkiStudyActivity::bodyArea() const {
  auto area = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const auto& metrics = UITheme::getInstance().getMetrics();
  area.x += 16 + metrics.sideButtonHintsWidth;
  area.width -= 32 + 2 * metrics.sideButtonHintsWidth;
  area.y += metrics.headerHeight + 16;
  area.height -= metrics.headerHeight + 16 + 72;
  return area;
}

int AnkiStudyActivity::wordLineHeight() const { return renderer.getLineHeight(wordFontId) + 10; }
int AnkiStudyActivity::answerLineHeight() const {
  return std::max(renderer.getLineHeight(FONT_ID), renderer.getLineHeight(UI_FONT_ID)) + 4;
}

int AnkiStudyActivity::questionWidth(const char* text) const {
  return renderer.getTextAdvanceX(wordFontId, text, EpdFontFamily::REGULAR);
}

int AnkiStudyActivity::meaningLineHeight() const { return renderer.getLineHeight(meaningFontId) + 4; }

int AnkiStudyActivity::fieldFontId(int field) const {
  if (field == 0) return wordFontId;
  return field == 2 ? meaningFontId : FONT_ID;
}

bool AnkiStudyActivity::appendFieldLines(int field, int width) {
  const char* text = storage.card->fields[field];
  const size_t length = std::strlen(text);
  size_t start = 0;
  while (start < length) {
    while (text[start] == ' ') ++start;
    if (start == length) break;
    size_t end = start, wordBreak = start;
    uint32_t previous = 0;
    while (end < length) {
      const auto* ptr = reinterpret_cast<const unsigned char*>(text + end);
      const auto cp = utf8NextCodepoint(&ptr);
      const size_t next = reinterpret_cast<const char*>(ptr) - text;
      if (end > start && (text[end] == ' ' || (!utf8IsHangul(previous) && !utf8IsHangul(cp) &&
                                               (utf8IsCjkBreakable(previous) || utf8IsCjkBreakable(cp)))))
        wordBreak = end;
      if (next - start >= sizeof(lineText)) break;
      std::memcpy(lineText, text + start, next - start);
      lineText[next - start] = 0;
      const int measured = renderer.getTextAdvanceX(fieldFontId(field), lineText, EpdFontFamily::REGULAR);
      if (measured > width) break;
      end = next;
      previous = cp;
    }
    if (end == start) return false;
    if (end < length && wordBreak > start) end = wordBreak;
    if (lineCount >= MAX_LINES) return false;
    lines[lineCount++] = {static_cast<uint16_t>(start), static_cast<uint16_t>(end - start),
                          static_cast<uint8_t>(field)};
    start = end;
  }
  return true;
}

bool AnkiStudyActivity::layout() {
  const auto body = bodyArea();
  if (body.width < 64) return false;
  page = 0;
  const bool reading = *storage.card->fields[1];
  for (int face = 0; face < WORD_FONT_COUNT; ++face) {
    wordFontId = FONT_ID - 1 - face;
    meaningFontId = FONT_ID - 3;
    lineCount = 0;
    if (!appendFieldLines(0, body.width)) continue;
    wordLineCount = lineCount;
    // Compute both faces from the same regions so revealing never moves the word.
    if (!regions.fit(body.height, wordLineCount, wordLineHeight(), answerLineHeight(), meaningLineHeight(), reading))
      continue;
    pageCount = 1;
    for (int field = 1; field < 4; ++field) {
      fieldStart[field] = lineCount;
      bool appended = appendFieldLines(field, body.width);
      if (field == 2 && (!appended || lineCount - fieldStart[field] > regions.meaningRows)) {
        meaningFontId = FONT_ID;
        lineCount = fieldStart[field];
        if (!regions.fit(body.height, wordLineCount, wordLineHeight(), answerLineHeight(), meaningLineHeight(),
                         reading))
          return false;
        appended = appendFieldLines(field, body.width);
      }
      if (!appended) return false;
      fieldCount[field] = lineCount - fieldStart[field];
      const int rows = field == 1 ? 1 : (field == 2 ? regions.meaningRows : regions.exampleRows);
      pageCount = std::max(int(pageCount), (fieldCount[field] + rows - 1) / rows);
    }
    return true;
  }
  return false;
}

void AnkiStudyActivity::drawAnswerField(int field, int top, int rows, int lineHeight) {
  const auto body = bodyArea();
  const int fontId = fieldFontId(field);
  const int lastPage = std::max(0, (fieldCount[field] - 1) / rows);
  const int start = std::min(int(page), lastPage) * rows;
  const int end = std::min(int(fieldCount[field]), start + rows);
  for (int i = start; i < end; ++i) {
    const auto& line = lines[fieldStart[field] + i];
    std::memcpy(lineText, storage.card->fields[field] + line.start, line.length);
    lineText[line.length] = 0;
    const int width = renderer.getTextAdvanceX(fontId, lineText, EpdFontFamily::REGULAR);
    renderer.drawText(fontId, body.x + (body.width - width) / 2, body.y + top + (i - start) * lineHeight, lineText);
  }
}

bool AnkiStudyActivity::advance() {
  saveFailed = false;
  control.reset();
  if (!storage.next(current, millis())) {
    if (!storage.refill(selectedDeck, combined, language, today)) return false;
    if (!storage.next(current, millis())) {
      view = View::Done;
      return true;
    }
  }
  if (!storage.readCard(current) || !glyphsAvailable() ||
      storage.load(storage.decks[current.deck].id, combined, current.id, state) == anki::LoadResult::Error ||
      (state.reviews && state.dueDay > today && !state.pendingAgain))
    return false;
  view = View::Study;
  return layout();
}

bool AnkiStudyActivity::startLink() {
#ifdef UNITLINK_ESPNOW
  link = makeUniqueNoThrow<Link>();
  if (!link) {
    LOG_ERR("ANKI", "OOM: link session (%u bytes)", unsigned(sizeof(Link)));
    return false;
  }
  // Anki never transfers a book over the link: the small ring is enough and leaves the X4 about 4 KB more heap.
  if (link->port.active() || !link->port.begin(HalEspNowLink::DEFAULT_CHANNEL, HalEspNowLink::SMALL_RX_RING_BYTES)) {
    LOG_ERR("ANKI", "Radio unavailable: %s", link->port.lastError());
    link.reset();
    return false;
  }
  link->ownsRadio = true;
  unitlink::Config config;
  config.role = mode == Mode::Left ? unitlink::Role::Left : unitlink::Role::Right;
  config.bookId = storage.profileHash(selectedDeck, combined, language);
  config.ankiStorageAck = true;
  config.sessionToken = esp_random() | 1u;
  config.unitId = storage.deviceId();
  link->session.start(config, millis());
  lastRemoteActivity = millis();
  return true;
#else
  return false;
#endif
}

void AnkiStudyActivity::publishCard() {
#ifdef UNITLINK_ESPNOW
  if (!link || mode != Mode::Left) return;
  unitlink::AnkiCard card;
  card.day = today;
  card.flags = combined ? unitlink::ANKI_COMBINED : 0;
  if (view == View::Study) {
    card.deckHash = storage.decks[current.deck].fingerprint;
    card.cardId = current.id;
    card.face = control.face == anki::Face::Answer ? unitlink::AnkiFace::Answer : unitlink::AnkiFace::Question;
    if (control.selected == anki::Rating::Again) card.flags |= unitlink::ANKI_AGAIN_SELECTED;
    if (control.selected == anki::Rating::Good) card.flags |= unitlink::ANKI_GOOD_SELECTED;
  }
  link->session.publishAnkiCard(card, millis());
#endif
}

bool AnkiStudyActivity::journalSyncDone() const {
#ifdef UNITLINK_ESPNOW
  if (mode != Mode::Left) return true;
  return link && link->syncStarted && link->sync.phase() == anki::JournalSync::Phase::Done;
#else
  return true;
#endif
}

bool AnkiStudyActivity::pollLink() {
#ifdef UNITLINK_ESPNOW
  if (!link) return false;
  auto& session = link->session;
  session.update(millis());
  const bool up = session.isLinked();
  if (mode == Mode::Left && up && !link->syncStarted) {
    link->sync.begin(storage, session, millis());
    link->syncStarted = true;
    requestUpdate();
  }
  if (mode == Mode::Left && link->syncStarted && !link->sync.finished()) {
    const auto before = link->sync.phase();
    const uint32_t pulled = link->sync.pulled(), pushed = link->sync.pushed();
    link->sync.update(millis());
    if (link->sync.phase() != before || link->sync.pulled() / 16 != pulled / 16 ||
        link->sync.pushed() / 16 != pushed / 16)
      requestUpdate();  // the date screen shows the progress (redrawn every 16 entries)
    lastRemoteActivity = millis();
  }
  if (up && !link->port.peerLocked()) {
    uint8_t peer[6];
    if (link->port.lastSender(peer)) link->port.lockPeer(peer);
  }
  RenderLock lock;
  if (session.status() == unitlink::Status::Incompatible) {
    fail();
    return true;
  }
  if (up && mode == Mode::Right) {
    if (peerSessionToken && peerSessionToken != session.peerSessionToken()) {
      LOG_ERR("ANKI", "Leader restarted; re-enter study to start a fresh receiver session");
      fail();
      return true;
    }
    peerSessionToken = session.peerSessionToken();
  }
  if (up != linkWasUp) {
    linkWasUp = up;
    requestUpdate();
  }
  if (session.takeEndRequest()) {
    link.reset();
    view = View::Done;
    requestUpdate();
    return true;
  }
  if (mode == Mode::Right) {
    unitlink::AnkiCommit commit;
    remoteSavePending = session.peekAnkiCommit(commit);
    if (remoteSavePending && anki::remoteSaveDue(saveFailed, millis(), lastSaveFailure)) {
      if (anki::storeCommit(storage, commit, session.peerUnitId()) == anki::StoreResult::Failed) {
        saveFailed = true;
        lastSaveFailure = millis();
        LOG_ERR("ANKI", "Remote progress write failed; sender retains evaluation");
      } else {
        saveFailed = false;
        session.confirmAnkiCommit();
        remoteSavePending = false;
        lastRemoteActivity = millis();
      }
      requestUpdate();
    }
    if (!anki::serveJournal(storage, session)) LOG_ERR("ANKI", "Journal request not answered (SD read failed)");
    unitlink::AnkiCard card;
    if (session.takeAnkiCard(card)) {
      lastRemoteActivity = millis();
      if (bool(card.flags & unitlink::ANKI_COMBINED) != combined || card.day < 0 || card.day > 73048) {
        fail();
        return true;
      }
      if (!card.cardId) {
        view = View::Done;
      } else {
        const bool same = current.id == card.cardId && current.deck < storage.deckCount &&
                          storage.decks[current.deck].fingerprint == card.deckHash;
        if (!same && (!storage.findCard(card.deckHash, card.cardId, current) || !storage.readCard(current) ||
                      !glyphsAvailable())) {
          fail();
          return true;
        }
        if ((!combined && current.deck != selectedDeck) || storage.decks[current.deck].language != language) {
          fail();
          return true;
        }
        today = card.day;
        if (!storage.confirmDate(today)) {
          fail();
          return true;
        }
        control.reset();
        control.face = card.face == unitlink::AnkiFace::Answer ? anki::Face::Answer : anki::Face::Question;
        if (card.flags & unitlink::ANKI_AGAIN_SELECTED) control.selected = anki::Rating::Again;
        if (card.flags & unitlink::ANKI_GOOD_SELECTED) control.selected = anki::Rating::Good;
        if (!same && !layout()) {
          fail();
          return true;
        }
        view = View::Study;
      }
      requestUpdate();
    }
  } else if (awaitingPeerSave && !session.ankiCommitsPending()) {
    awaitingPeerSave = false;
    lastRemoteActivity = millis();
    if (!advance()) fail();
    publishCard();
    requestUpdate();
    return true;
  } else if (up && view == View::Study && !awaitingPeerSave) {
    unitlink::AnkiAction action;
    if (session.takeAnkiKey(action)) {
      lastRemoteActivity = millis();
      switch (action) {
        case unitlink::AnkiAction::Reveal:
          if (control.face == anki::Face::Question) studyAction(Button::Confirm);
          break;
        case unitlink::AnkiAction::Again:
          studyAction(Button::Up);
          break;
        case unitlink::AnkiAction::Good:
          studyAction(Button::Down);
          break;
        case unitlink::AnkiAction::NextPage:
          break;  // pages belong to each display's geometry
        case unitlink::AnkiAction::Back:
          control.reset();
          publishCard();
          requestUpdate();
          break;
      }
      return true;
    }
  }
#endif
  return false;
}

void AnkiStudyActivity::loop() {
  if (pollLink()) return;
  // Rearm only after a quiet all-released interval. Cross-key chords and the
  // gesture that entered this Activity cannot select or confirm an answer.
  if (!armed) {
    if (!allUp()) {
      releasedAt = millis();
      return;
    }
    if (millis() - releasedAt >= 60) armed = true;
    return;
  }
  int pressed = 0;
  Button action = Button::Confirm;
  for (Button b : STUDY_BUTTONS)
    if (mappedInput.wasPressed(b)) {
      ++pressed;
      action = b;
    }
  if (!pressed) return;
  armed = false;
  releasedAt = millis();
  if (pressed != 1) return;
  RenderLock lock;
  if (awaitingPeerSave) {
#ifdef UNITLINK_ESPNOW
    if (action == Button::Back && link) {
      link->session.sendEnd();
      finish();
    }
#endif
    return;
  }
#ifdef UNITLINK_ESPNOW
  if (link && mode == Mode::Right) {
    if (action == Button::Back && (saveFailed || view != View::Study || control.face == anki::Face::Question)) {
      link->session.sendEnd();
      finish();
    } else if (view == View::Study && linkWasUp) {
      if (action == Button::Confirm && control.face == anki::Face::Answer) {
        page = (page + 1) % pageCount;
        requestUpdate();
      } else {
        const auto remote = action == Button::Back                             ? unitlink::AnkiAction::Back
                            : control.face == anki::Face::Question             ? unitlink::AnkiAction::Reveal
                            : (action == Button::Up || action == Button::Left) ? unitlink::AnkiAction::Again
                                                                               : unitlink::AnkiAction::Good;
        link->session.sendAnkiKey(remote, millis());
      }
    }
    return;
  }
#endif
  if (action == Button::Back) {
    if (view == View::Study && control.face == anki::Face::Answer) {
      control.reset();
      if (!layout()) fail();
      publishCard();
      requestUpdate();
    } else {
#ifdef UNITLINK_ESPNOW
      if (link) link->session.sendEnd();
#endif
      finish();
    }
    return;
  }
  switch (view) {
    case View::Date:
      if (action == Button::Left) digit = (digit + DATE_DIGIT_COUNT - 1) % DATE_DIGIT_COUNT;
      if (action == Button::Right) digit = (digit + 1) % DATE_DIGIT_COUNT;
      if (action == Button::Up || action == Button::Down) {
        invalidDate = false;
        char& value = date[DATE_DIGITS[digit]];
        value = '0' + (value - '0' + (action == Button::Up ? 1 : 9)) % 10;
      }
      if (action == Button::Confirm) {
        if (!journalSyncDone()) {  // the left unit starts only after merging the right unit's progress
          requestUpdate();
          return;
        }
        anki::ReviewState last;
        if (storage.calendar(last) == anki::LoadResult::Error) {
          fail();
          return;
        }
        if (!anki::parseDate(date, today) || (last.reviews && today < last.lastDay)) {
          invalidDate = true;
          requestUpdate();
          return;
        }
        view = View::Loading;
        lock.unlock();
        requestUpdateAndWait();
        RenderLock loadingLock;
        if (!storage.confirmDate(today)) {
          fail();
        } else {
          storage.resetSession(esp_random());
          if (!storage.beginDay(selectedDeck, combined, language, today) ||
              !storage.refill(selectedDeck, combined, language, today) || !advance())
            fail();
          publishCard();
        }
      }
      requestUpdate();
      return;
    case View::Study:
      studyAction(action);
      return;
    case View::Done:
    case View::Error:
    case View::Loading:
    case View::Waiting:
      return;
  }
}

void AnkiStudyActivity::studyAction(Button action) {
  if (mode != Mode::Single && !linkWasUp) return;
  if (control.face == anki::Face::Question) {
    control.reveal();
    if (!layout()) fail();
  } else if (action == Button::Confirm) {
    page = (page + 1) % pageCount;
  } else {
    const auto rating = action == Button::Up || action == Button::Left ? anki::Rating::Again : anki::Rating::Good;
    if (control.choose(rating)) {
      // Commit failure keeps the selected answer and card available for retry.
      anki::ReviewState next;
      if (!anki::schedule(state, today, rating, next) ||
          !storage.commit(storage.decks[current.deck].id, combined, state, next)) {
        LOG_ERR("ANKI", "Progress commit failed; same answer retained");
        saveFailed = true;
        requestUpdate();
        return;
      }
      if (!storage.answered(current, rating, millis())) {
        fail();
        requestUpdate();
        return;
      }
      // First evaluation of a new card: count it against today's limit. The answer itself is already saved,
      // so a failed counter write only lets this day go past the limit; it does not block study.
      if (state.reviews == 0 && !storage.countNewCard(today))
        LOG_ERR("ANKI", "Daily new-card counter not saved (%u today)", static_cast<unsigned>(storage.newCardsToday()));
      // This unit's own evaluation (Single study or the Dual left unit) goes into its review journal, so another
      // unit can merge it later. Best effort like the counter: the answer is already saved.
      uint32_t journalSeq = 0;
      if (storage.deviceId() && !storage.appendJournal(current.deck, combined, today, rating, state, next, &journalSeq))
        LOG_ERR("ANKI", "Review journal entry not saved");
#ifdef UNITLINK_ESPNOW
      if (link) {
        unitlink::AnkiCommit commit;
        commit.deckHash = storage.decks[current.deck].fingerprint;
        commit.flags = combined ? unitlink::ANKI_COMBINED : 0;
        commit.journalSeq = journalSeq;
        anki::encodeState(next, commit.state);
        if (!link->session.sendAnkiCommit(commit, millis())) {
          fail();
          return;
        }
        awaitingPeerSave = true;
        requestUpdate();
        return;
      }
#endif
      // Keep the current glass while preparing; publish only the next card.
      if (!advance()) fail();
    }
  }
  publishCard();
  requestUpdate();
}

const char* AnkiStudyActivity::ratingLabel(anki::Rating rating) const {
  switch (control.hintFor(rating)) {
    case anki::RatingHint::Reveal:
      return tr(STR_ANKI_SHOW);
    case anki::RatingHint::Select:
      return rating == anki::Rating::Again ? tr(STR_ANKI_AGAIN) : tr(STR_ANKI_GOOD);
    case anki::RatingHint::Confirm:
      return rating == anki::Rating::Again ? tr(STR_ANKI_CONFIRM_AGAIN) : tr(STR_ANKI_CONFIRM_GOOD);
  }
  return "";
}

void AnkiStudyActivity::drawControls() {
  const char* back = tr(STR_BACK);
  const char* ok = "";
  const char* left = "";
  const char* right = "";
  const char* up = "";
  const char* down = "";
  switch (view) {
    case View::Date:
      ok = tr(STR_ANKI_START);
      left = tr(STR_ANKI_PREV_DIGIT);
      right = tr(STR_ANKI_NEXT_DIGIT);
      up = tr(STR_ANKI_INCREASE);
      down = tr(STR_ANKI_DECREASE);
      break;
    case View::Study:
      if (control.face == anki::Face::Question) {
        ok = left = right = up = down = tr(STR_ANKI_SHOW);
      } else {
        back = tr(STR_ANKI_QUESTION);
        ok = pageCount > 1 ? tr(STR_ANKI_NEXT_PAGE) : "";
        up = left = ratingLabel(anki::Rating::Again);
        down = right = ratingLabel(anki::Rating::Good);
      }
      break;
    case View::Done:
    case View::Error:
      break;
    case View::Loading:
      back = "";
      break;
    case View::Waiting:
      break;
  }
  const auto labels = mappedInput.mapLabels(back, ok, left, right);
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, up, down);
}

void AnkiStudyActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto body = bodyArea();
  const char* caption = view == View::Study
                            ? (control.face == anki::Face::Question ? tr(STR_ANKI_QUESTION) : tr(STR_ANKI_ANSWER))
                            : nullptr;
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, true, true), tr(STR_ANKI), caption);
  if (mode != Mode::Single && view != View::Date && view != View::Error && !linkWasUp) {
    renderer.drawText(UI_FONT_ID, body.x, body.y, tr(STR_ANKI_LINK_WAIT));
    drawControls();
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    return;
  }
  switch (view) {
    case View::Date: {
      const int dateFont = FONT_ID - 3;
      char shortDate[9];
      std::snprintf(shortDate, sizeof(shortDate), "%.2s/%.2s/%.2s", date + 2, date + 5, date + 8);
      const int dateWidth = renderer.getTextAdvanceX(dateFont, shortDate, EpdFontFamily::REGULAR);
      const int x = body.x + (body.width - dateWidth) / 2;
      const int y = body.y + 48;
      const int labelWidth = renderer.getTextAdvanceX(UI_FONT_ID, tr(STR_ANKI_DATE), EpdFontFamily::REGULAR);
      renderer.drawText(UI_FONT_ID, body.x + (body.width - labelWidth) / 2, body.y, tr(STR_ANKI_DATE));
      renderer.drawText(dateFont, x, y, shortDate);
      char prefix[9]{};
      std::memcpy(prefix, shortDate, SHORT_DATE_DIGITS[digit]);
      const int digitX = x + renderer.getTextAdvanceX(dateFont, prefix, EpdFontFamily::REGULAR);
      prefix[0] = shortDate[SHORT_DATE_DIGITS[digit]];
      prefix[1] = 0;
      const int digitWidth = renderer.getTextAdvanceX(dateFont, prefix, EpdFontFamily::REGULAR);
      const int underlineY = y + renderer.getLineHeight(dateFont) + 6;
      renderer.drawLine(digitX, underlineY, digitX + digitWidth - 1, underlineY, 2, true);
      if (invalidDate) renderer.drawText(UI_FONT_ID, body.x, underlineY + 24, tr(STR_ANKI_DATE_RANGE));
#ifdef UNITLINK_ESPNOW
      if (mode == Mode::Left && link && link->syncStarted && !journalSyncDone()) {
        char status[96];
        const auto& sync = link->sync;
        if (sync.phase() == anki::JournalSync::Phase::Failed) {
          std::snprintf(status, sizeof(status), "%s", tr(STR_ANKI_SYNC_FAILED));
        } else {
          std::snprintf(status, sizeof(status), "%s %lu/%lu, %lu/%lu", tr(STR_ANKI_SYNCING),
                        static_cast<unsigned long>(sync.pulled()), static_cast<unsigned long>(sync.pullTotal()),
                        static_cast<unsigned long>(sync.pushed()), static_cast<unsigned long>(sync.pushTotal()));
        }
        renderer.drawText(UI_FONT_ID, body.x, underlineY + 56, status);
      }
#endif
      break;
    }
    case View::Study: {
      if (mode == Mode::Right && control.face == anki::Face::Question) {
        renderer.drawText(UI_FONT_ID, body.x, body.y, tr(STR_ANKI_LINK_HIDDEN));
        break;
      }
      const bool question = control.face == anki::Face::Question || mode == Mode::Left;
      const int wordTop = body.y + regions.wordTop;
      auto scope = renderer.getFontCacheManager()->createPrewarmScope();
      for (int pass = 0; pass < 2; ++pass) {
        if (pass == 1) scope.endScanAndPrewarm();
        for (size_t i = 0; i < wordLineCount; ++i) {
          const auto& line = lines[i];
          std::memcpy(lineText, storage.card->fields[0] + line.start, line.length);
          lineText[line.length] = 0;
          const int x = body.x + (body.width - questionWidth(lineText)) / 2;
          renderer.drawText(wordFontId, x, wordTop + i * wordLineHeight(), lineText);
        }
        if (!question) {
          drawAnswerField(1, regions.readingTop, 1, answerLineHeight());
          drawAnswerField(2, regions.meaningTop, regions.meaningRows, meaningLineHeight());
          renderer.drawLine(body.x, body.y + regions.exampleTop - 6, body.x + body.width - 1,
                            body.y + regions.exampleTop - 6);
          drawAnswerField(3, regions.exampleTop, regions.exampleRows, answerLineHeight());
        }
        const int statusY = body.y + body.height + 12;
        const char* hint = question ? tr(STR_ANKI_REVEAL_SHORT) : tr(STR_ANKI_RATE_SHORT);
        if (!question) {
          if (control.selected == anki::Rating::Again)
            hint = tr(STR_ANKI_AGAIN_STATUS);
          else if (control.selected == anki::Rating::Good)
            hint = tr(STR_ANKI_GOOD_STATUS);
          if (saveFailed) hint = mode == Mode::Right ? tr(STR_ANKI_LINK_RETRY) : tr(STR_ANKI_SAVE_STATUS);
        }
        if (mode == Mode::Left && control.face == anki::Face::Answer) hint = tr(STR_ANKI_RATE_SHORT);
        if (awaitingPeerSave) hint = tr(STR_ANKI_LINK_SAVING);
        renderer.drawText(UI_FONT_ID, body.x, statusY, hint);
        if (!question && pageCount > 1) {
          char status[24];
          std::snprintf(status, sizeof(status), "%u / %u", unsigned(page + 1), unsigned(pageCount));
          renderer.drawText(UI_FONT_ID, body.x, statusY + 25, status);
        }
      }
      break;
    }
    case View::Done:
      renderer.drawText(UI_FONT_ID, body.x, body.y, tr(STR_ANKI_DONE));
      break;
    case View::Error:
      renderer.drawText(UI_FONT_ID, body.x, body.y, tr(STR_ANKI_ERROR));
      break;
    case View::Loading:
      renderer.drawText(UI_FONT_ID, body.x, body.y, tr(STR_ANKI_LOADING));
      break;
    case View::Waiting:
      renderer.drawText(UI_FONT_ID, body.x, body.y, tr(STR_ANKI_LINK_WAIT));
      break;
  }
  drawControls();
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
