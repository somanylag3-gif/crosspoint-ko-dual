#pragma once

enum class HomeMenuItem { NONE, FILE_BROWSER, LIBRARY, OPDS_BROWSER, FILE_TRANSFER, SETTINGS_MENU, ANKI, LINK };

// CrossPoint KO Dual: link builds pair two units from the home screen (right under Anki): one pairing for reading and
// Anki, started and ended here.
#ifdef UNITLINK_ESPNOW
constexpr bool HOME_HAS_LINK = true;
#else
constexpr bool HOME_HAS_LINK = false;
#endif

constexpr int homeMenuActionCount(bool hasCatalog) { return (hasCatalog ? 6 : 5) + (HOME_HAS_LINK ? 1 : 0); }

constexpr HomeMenuItem homeMenuItemAt(int index, bool hasCatalog) {
  if (index == 0) return HomeMenuItem::FILE_BROWSER;
  if (index == 1) return HomeMenuItem::LIBRARY;
  if (hasCatalog && index == 2) return HomeMenuItem::OPDS_BROWSER;
  if (hasCatalog) --index;
  if (index == 2) return HomeMenuItem::ANKI;
  if (HOME_HAS_LINK) {
    if (index == 3) return HomeMenuItem::LINK;
    --index;
  }
  if (index == 3) return HomeMenuItem::FILE_TRANSFER;
  if (index == 4) return HomeMenuItem::SETTINGS_MENU;
  return HomeMenuItem::NONE;
}

constexpr int homeMenuIndexOf(HomeMenuItem item, bool hasCatalog) {
  for (int i = 0; i < homeMenuActionCount(hasCatalog); ++i) {
    if (homeMenuItemAt(i, hasCatalog) == item) return i;
  }
  return 0;
}
