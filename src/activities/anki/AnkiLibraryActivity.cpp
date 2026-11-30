#include "AnkiLibraryActivity.h"

#include <I18n.h>
#include <Memory.h>

#include <cstdio>

#include "AnkiStudyActivity.h"
#include "CrossPointSettings.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace fui = freeink::ui;

AnkiLibraryActivity::AnkiLibraryActivity(GfxRenderer& renderer, MappedInputManager& input)
    : UiListActivity("AnkiLibrary", renderer, input) {}

void AnkiLibraryActivity::onEnter() {
  ready = storage.initialize() && storage.discover();
  storage.newCardsPerDay = SETTINGS.ankiNewCardLimit();
  uint32_t totals[anki::LANGUAGE_COUNT]{};
  for (size_t i = 0; i < storage.deckCount; ++i) {
    rows[i].label = storage.decks[i].title;
    std::snprintf(counts[i].data(), counts[i].size(), "%lu", static_cast<unsigned long>(storage.decks[i].count));
    rows[i].value = counts[i].data();
    rows[i].actionValue = i;
    totals[static_cast<size_t>(storage.decks[i].language)] += storage.decks[i].count;
  }
  combinedCount = 0;
  for (size_t language = 0; language < anki::LANGUAGE_COUNT; ++language)
    if (totals[language]) combinedLanguages[combinedCount++] = static_cast<anki::Language>(language);
  for (size_t c = 0; c < combinedCount; ++c) {
    const size_t row = storage.deckCount + c;
    const bool japanese = combinedLanguages[c] == anki::Language::Japanese;
    // A single-language library keeps the original combined label.
    if (combinedCount == 1) {
      rows[row].label = tr(STR_ANKI_COMBINED);
    } else {
      std::snprintf(combinedLabels[c].data(), combinedLabels[c].size(), "%s · %s", tr(STR_ANKI_COMBINED),
                    japanese ? tr(STR_ANKI_JAPANESE) : tr(STR_ANKI_ENGLISH));
      rows[row].label = combinedLabels[c].data();
    }
    std::snprintf(counts[row].data(), counts[row].size(), "%lu",
                  static_cast<unsigned long>(totals[static_cast<size_t>(combinedLanguages[c])]));
    rows[row].value = counts[row].data();
    rows[row].actionValue = row;
  }
#ifdef UNITLINK_ESPNOW
  const size_t modeRow = storage.deckCount + combinedCount;
  rows[modeRow].label = tr(STR_ANKI_LINK_MODE);
  switch (mode) {
    case AnkiStudyActivity::Mode::Single:
      rows[modeRow].value = tr(STR_ANKI_LINK_SINGLE);
      break;
    case AnkiStudyActivity::Mode::Left:
      rows[modeRow].value = tr(STR_ANKI_LINK_LEFT);
      break;
    case AnkiStudyActivity::Mode::Right:
      rows[modeRow].value = tr(STR_ANKI_LINK_RIGHT);
      break;
  }
  rows[modeRow].actionValue = modeRow;
#endif
  UiListActivity::onEnter();
}

int AnkiLibraryActivity::listCount() const {
  if (!ready || !storage.deckCount) return 0;
  return storage.deckCount + combinedCount
#ifdef UNITLINK_ESPNOW
         + 1
#endif
      ;
}
const char* AnkiLibraryActivity::headerTitle() const { return tr(STR_ANKI); }

void AnkiLibraryActivity::drawChrome() {
  UiListActivity::drawChrome();
  const auto area = UITheme::getContentArea(renderer);
  const int top = area.y + UITheme::getInstance().getMetrics().headerHeight + 8;
  const char* message = nullptr;
  if (!ready)
    message = tr(STR_ANKI_ERROR);
  else if (storage.overflow)
    message = tr(STR_ANKI_LIMIT);
  else if (storage.rejected)
    message = tr(STR_ANKI_REJECTED);
  else if (!storage.deckCount)
    message = tr(STR_ANKI_EMPTY);
  if (message) renderer.drawText(UI_FONT_ID, area.x + 16, top, message);
}

void AnkiLibraryActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight),
                                                static_cast<int16_t>(metrics.sideButtonHintsWidth + 8),
                                                static_cast<int16_t>(metrics.buttonHintsHeight),
                                                static_cast<int16_t>(metrics.sideButtonHintsWidth + 8)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing + (storage.rejected || storage.overflow ? 40 : 0)));
  fui::ListProps props;
  props.items = rows.data();
  props.count = listCount();
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}

void AnkiLibraryActivity::drawFooter() {
  UiListActivity::drawFooter();
  GUI.drawSideButtonHints(renderer, tr(STR_DIR_UP), tr(STR_DIR_DOWN));
}

void AnkiLibraryActivity::activateIndex(int index) {
  if (index < 0 || index >= listCount()) return;
#ifdef UNITLINK_ESPNOW
  if (index == static_cast<int>(storage.deckCount + combinedCount)) {
    RenderLock lock;
    switch (mode) {
      case AnkiStudyActivity::Mode::Single:
        mode = AnkiStudyActivity::Mode::Left;
        rows[index].value = tr(STR_ANKI_LINK_LEFT);
        break;
      case AnkiStudyActivity::Mode::Left:
        mode = AnkiStudyActivity::Mode::Right;
        rows[index].value = tr(STR_ANKI_LINK_RIGHT);
        break;
      case AnkiStudyActivity::Mode::Right:
        mode = AnkiStudyActivity::Mode::Single;
        rows[index].value = tr(STR_ANKI_LINK_SINGLE);
        break;
    }
    requestUpdate();
    return;
  }
#endif
  app.clearTapFlash();
  const bool combined = index >= static_cast<int>(storage.deckCount);
  const auto language = combined ? combinedLanguages[index - storage.deckCount] : storage.decks[index].language;
  if (auto activity =
          makeUniqueNoThrow<AnkiStudyActivity>(renderer, mappedInput, storage, index, combined, language, mode)) {
    startActivityForResult(std::move(activity), [this](const ActivityResult&) {
      RenderLock lock;
      onEnter();
    });
  } else {
    LOG_ERR("ANKI", "OOM: AnkiStudyActivity");
  }
}
