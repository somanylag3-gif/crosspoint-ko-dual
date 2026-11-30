#pragma once

#include <SdFontFamily.h>

#include <memory>

#include "activities/Activity.h"
#include "anki/AnkiStorage.h"
#include "anki/StudyRegions.h"

struct Rect;

class AnkiStudyActivity final : public Activity {
 public:
  enum class Mode { Single, Left, Right };
  AnkiStudyActivity(GfxRenderer& renderer, MappedInputManager& input, anki::AnkiStorage& storage, int selectedDeck,
                    bool combined, anki::Language language, Mode mode = Mode::Single);
  ~AnkiStudyActivity() override;
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override;

 private:
  enum class View { Date, Study, Done, Error, Loading, Waiting };
  struct Link;
  std::unique_ptr<Link> link;
  const Mode mode;
  bool awaitingPeerSave = false;
  bool linkWasUp = false;
  uint32_t lastSaveFailure = 0;
  uint32_t peerSessionToken = 0;
  uint32_t lastRemoteActivity = 0;
  bool remoteSavePending = false;
  bool startLink();
  bool pollLink();
  bool journalSyncDone() const;
  void publishCard();
  void studyAction(MappedInputManager::Button action);
  struct Line {
    uint16_t start = 0;
    uint16_t length = 0;
    uint8_t field = 0;
  };
  static constexpr int FONT_ID = -666666;
  static constexpr size_t MAX_LINES = 512;
  static constexpr int WORD_FONT_COUNT = 3;
  anki::AnkiStorage& storage;
  const int selectedDeck;
  const bool combined;
  const anki::Language language;
  View view = View::Date;
  anki::AnswerControl control;
  anki::CardRef current;
  anki::ReviewState state;
  std::unique_ptr<SdFontData> fontData;
  std::unique_ptr<SdFont> font;
  std::unique_ptr<SdFontData> wordFontData[WORD_FONT_COUNT];
  std::unique_ptr<SdFont> wordFonts[WORD_FONT_COUNT];
  std::unique_ptr<Line[]> lines;
  char lineText[193]{};
  char date[11] = "2026-11-08";
  int wordFontId = FONT_ID - 1;
  int meaningFontId = FONT_ID - 3;
  int loadedWordFonts = 0;
  int digit = 0;
  int32_t today = 0;
  uint16_t lineCount = 0;
  uint16_t wordLineCount = 0;
  uint16_t page = 0;
  uint16_t pageCount = 1;
  uint16_t fieldStart[4]{};
  uint16_t fieldCount[4]{};
  anki::StudyRegions regions;
  bool armed = false;
  unsigned long releasedAt = 0;
  bool fontLoaded = false;
  bool saveFailed = false;
  bool invalidDate = false;
  bool allUp() const;
  bool loadFont();
  bool loadFace(int id, const char* path, std::unique_ptr<SdFontData>& data, std::unique_ptr<SdFont>& face);
  bool glyphsAvailable() const;
  bool layout();
  bool advance();
  void fail();
  Rect bodyArea() const;
  int wordLineHeight() const;
  int answerLineHeight() const;
  int meaningLineHeight() const;
  int fieldFontId(int field) const;
  void drawAnswerField(int field, int top, int rows, int lineHeight);
  bool appendFieldLines(int field, int width);
  int questionWidth(const char* text) const;
  void drawControls();
  const char* ratingLabel(anki::Rating rating) const;
};
