#include "AnkiStudyActivity.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <HalMemory.h>
#include <I18n.h>
#include <Memory.h>
#include <Utf8.h>
#include <esp_random.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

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

AnkiStudyActivity::AnkiStudyActivity(GfxRenderer& renderer, MappedInputManager& input, anki::AnkiStorage& storage,
                                     int selectedDeck, bool combined, anki::Language language)
    : Activity("AnkiStudy", renderer, input),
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
  releasedAt = millis();
  requestUpdate();
}
void AnkiStudyActivity::onExit() {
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
void AnkiStudyActivity::loop() {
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
  if (action == Button::Back) {
    if (view == View::Study && control.face == anki::Face::Answer) {
      control.reset();
      if (!layout()) fail();
      requestUpdate();
    } else {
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
        }
      }
      requestUpdate();
      return;
    case View::Study:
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
            LOG_ERR("ANKI", "Daily new-card counter not saved (%u today)",
                    static_cast<unsigned>(storage.newCardsToday()));
          // Keep the current glass while preparing; publish only the next card.
          if (!advance()) fail();
        }
      }
      requestUpdate();
      return;
    case View::Done:
    case View::Error:
    case View::Loading:
      return;
  }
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
      break;
    }
    case View::Study: {
      const bool question = control.face == anki::Face::Question;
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
          if (saveFailed) hint = tr(STR_ANKI_SAVE_STATUS);
        }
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
  }
  drawControls();
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
