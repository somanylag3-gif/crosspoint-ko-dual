#pragma once

#include <array>

#include "AnkiStudyActivity.h"
#include "activities/UiListActivity.h"
#include "anki/AnkiStorage.h"

class AnkiLibraryActivity final : public UiListActivity {
 public:
  AnkiLibraryActivity(GfxRenderer& renderer, MappedInputManager& input);
  void onEnter() override;

 protected:
  int listCount() const override;
  const char* headerTitle() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void drawChrome() override;
  void drawFooter() override;
  void onBackButton() override { onGoHome(HomeMenuItem::ANKI); }

 private:
  anki::AnkiStorage storage;
  static constexpr size_t MAX_ROWS = anki::MAX_DECKS + anki::LANGUAGE_COUNT + 1;
  AnkiStudyActivity::Mode mode = AnkiStudyActivity::Mode::Single;
  std::array<freeink::ui::ListItem, MAX_ROWS> rows{};
  std::array<std::array<char, 16>, MAX_ROWS> counts{};
  // One combined row per language that has decks, after the deck rows.
  std::array<anki::Language, anki::LANGUAGE_COUNT> combinedLanguages{};
  std::array<std::array<char, 64>, anki::LANGUAGE_COUNT> combinedLabels{};
  size_t combinedCount = 0;
  bool ready = false;
};
