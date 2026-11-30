#pragma once

enum class HomeMenuItem { NONE, FILE_BROWSER, LIBRARY, OPDS_BROWSER, FILE_TRANSFER, SETTINGS_MENU, ANKI };

constexpr int homeMenuActionCount(bool hasCatalog) { return hasCatalog ? 6 : 5; }

constexpr HomeMenuItem homeMenuItemAt(int index, bool hasCatalog) {
  if (index == 0) return HomeMenuItem::FILE_BROWSER;
  if (index == 1) return HomeMenuItem::LIBRARY;
  if (hasCatalog && index == 2) return HomeMenuItem::OPDS_BROWSER;
  if (hasCatalog) --index;
  if (index == 2) return HomeMenuItem::ANKI;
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
