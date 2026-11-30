#include "AnkiCore.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace anki {
namespace {
constexpr double W[] = {0.212,  1.2931, 2.3065, 8.2956, 6.4133, 0.8334, 3.0194, 0.001,  1.8722, 0.1666, 0.796,
                        1.4835, 0.0614, 0.2629, 1.6483, 0.6014, 1.8729, 0.5425, 0.0912, 0.0658, 0.1542};
constexpr int32_t MIN_YEAR = 2000;
constexpr int32_t MAX_YEAR = 2199;

bool leap(int year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }
int monthDays(int year, int month) {
  constexpr int DAYS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return DAYS[month - 1] + (month == 2 && leap(year) ? 1 : 0);
}
double initialDifficulty(int rating) { return W[4] - std::exp(W[5] * (rating - 1)) + 1; }
}  // namespace

void AnswerControl::reveal() {
  face = Face::Answer;
  selected = Rating::None;
}
bool AnswerControl::choose(Rating rating) {
  if (face != Face::Answer || rating == Rating::None) return false;
  if (selected == rating) return true;
  selected = rating;
  return false;
}
void AnswerControl::reset() {
  face = Face::Question;
  selected = Rating::None;
}
RatingHint AnswerControl::hintFor(Rating rating) const {
  if (face == Face::Question) return RatingHint::Reveal;
  return selected == rating && rating != Rating::None ? RatingHint::Confirm : RatingHint::Select;
}

bool parseDate(const char* text, int32_t& day) {
  if (!text || std::strlen(text) != 10 || text[4] != '-' || text[7] != '-') return false;
  int values[3] = {};
  int part = 0;
  for (int i = 0; i < 10; ++i) {
    if (i == 4 || i == 7) {
      ++part;
      continue;
    }
    if (text[i] < '0' || text[i] > '9') return false;
    values[part] = values[part] * 10 + text[i] - '0';
  }
  const int year = values[0], month = values[1], date = values[2];
  if (year < MIN_YEAR || year > MAX_YEAR || month < 1 || month > 12 || date < 1 || date > monthDays(year, month))
    return false;
  day = 0;
  for (int y = 2000; y < year; ++y) day += leap(y) ? 366 : 365;
  for (int m = 1; m < month; ++m) day += monthDays(year, m);
  day += date - 1;
  return true;
}

bool validUtf8(const uint8_t* bytes, size_t length) {
  for (size_t i = 0; i < length;) {
    const uint8_t first = bytes[i++];
    if (first < 0x80) {
      if (first < 0x20 || first == 0x7f) return false;
      continue;
    }
    int extra;
    uint32_t cp, minimum;
    if (first >= 0xc2 && first <= 0xdf) {
      extra = 1;
      cp = first & 31;
      minimum = 0x80;
    } else if (first >= 0xe0 && first <= 0xef) {
      extra = 2;
      cp = first & 15;
      minimum = 0x800;
    } else if (first >= 0xf0 && first <= 0xf4) {
      extra = 3;
      cp = first & 7;
      minimum = 0x10000;
    } else
      return false;
    if (i + extra > length) return false;
    for (int n = 0; n < extra; ++n) {
      if ((bytes[i] & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (bytes[i++] & 63);
    }
    if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
  }
  return true;
}

void formatDate(int32_t day, char* out, size_t size) {
  if (day < 0 || day > 73048) {
    if (size) out[0] = 0;
    return;
  }
  int year = 2000, month = 1;
  while (day >= (leap(year) ? 366 : 365)) day -= leap(year++) ? 366 : 365;
  while (day >= monthDays(year, month)) day -= monthDays(year, month++);
  std::snprintf(out, size, "%04d-%02d-%02d", year, month, static_cast<int>(day + 1));
}

bool schedule(const ReviewState& previous, int32_t today, Rating rating, ReviewState& next) {
  if ((rating != Rating::Again && rating != Rating::Good) || today < 0 || today > 73048 ||
      previous.reviews == UINT32_MAX || previous.sequence == UINT32_MAX ||
      (previous.reviews && (today < previous.lastDay || !std::isfinite(previous.stability) ||
                            previous.stability < 0.001 || previous.difficulty < 1 || previous.difficulty > 10)))
    return false;
  next = previous;
  const int grade = static_cast<int>(rating);
  if (!previous.reviews) {
    next.stability = W[grade - 1];
    next.difficulty = std::clamp(initialDifficulty(grade), 1.0, 10.0);
  } else {
    const double s = previous.stability, d = previous.difficulty;
    const double decay = -W[20];
    const double factor = std::pow(0.9, 1 / decay) - 1;
    const double r = std::pow(1 + factor * (today - previous.lastDay) / s, decay);
    next.difficulty =
        std::clamp(W[7] * initialDifficulty(4) + (1 - W[7]) * (d - W[6] * (grade - 3) * (10 - d) / 9), 1.0, 10.0);
    if (today == previous.lastDay) {
      double increase = std::exp(W[17] * (grade - 3 + W[18])) * std::pow(s, -W[19]);
      if (rating == Rating::Good) increase = std::max(1.0, increase);
      next.stability = s * increase;
    } else {
      switch (rating) {
        case Rating::Again:
          next.stability =
              std::min(W[11] * std::pow(d, -W[12]) * (std::pow(s + 1, W[13]) - 1) * std::exp((1 - r) * W[14]),
                       s / std::exp(W[17] * W[18]));
          break;
        case Rating::Good:
          next.stability = s * (1 + std::exp(W[8]) * (11 - d) * std::pow(s, -W[9]) * std::expm1((1 - r) * W[10]));
          break;
        case Rating::None:
          return false;
      }
    }
    next.stability = std::max(0.001, next.stability);
  }
  if (!std::isfinite(next.stability) || !std::isfinite(next.difficulty)) return false;
  // At 90% retention the FSRS-6 interval equals stability. Use ties-to-even,
  // matching py-fsrs 6.3.2 with fuzz and intraday learning disabled.
  const double base = std::floor(next.stability);
  const double fraction = next.stability - base;
  const double rounded = base + (fraction > 0.5 || (fraction == 0.5 && std::fmod(base, 2) != 0) ? 1 : 0);
  const int32_t interval = static_cast<int32_t>(std::clamp(rounded, 1.0, 36500.0));
  next.pendingAgain = rating == Rating::Again;
  next.lastDay = today;
  next.dueDay = today + interval;
  ++next.reviews;
  if (rating == Rating::Again) ++next.lapses;
  ++next.sequence;
  return true;
}

uint32_t read32(const uint8_t* p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint64_t read64(const uint8_t* p) { return read32(p) | uint64_t(read32(p + 4)) << 32; }
void write32(uint8_t* p, uint32_t value) {
  for (int i = 0; i < 4; ++i) p[i] = value >> (i * 8);
}
void write64(uint8_t* p, uint64_t value) {
  write32(p, value);
  write32(p + 4, value >> 32);
}
uint32_t crc32(const uint8_t* data, size_t length) {
  uint32_t crc = 0xffffffff;
  for (size_t i = 0; i < length; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
  }
  return ~crc;
}
void encodeState(const ReviewState& s, uint8_t* out) {
  std::memset(out, 0, STATE_BYTES);
  std::memcpy(out, "X4PRG2\0", 8);
  write64(out + 8, s.cardId);
  uint64_t bits;
  std::memcpy(&bits, &s.stability, 8);
  write64(out + 16, bits);
  std::memcpy(&bits, &s.difficulty, 8);
  write64(out + 24, bits);
  write32(out + 32, s.lastDay);
  write32(out + 36, s.dueDay);
  write32(out + 40, s.reviews);
  write32(out + 44, s.lapses);
  write32(out + 48, s.sequence);
  out[52] = s.pendingAgain ? 1 : 0;
  write32(out + 60, crc32(out, 60));
}
bool decodeState(const uint8_t* b, uint64_t cardId, ReviewState& s) {
  const bool legacy = std::memcmp(b, "X4PRG1\0", 8) == 0;
  if ((!legacy && std::memcmp(b, "X4PRG2\0", 8)) || read32(b + 60) != crc32(b, 60) || read64(b + 8) != cardId ||
      b[52] > (legacy ? 0 : 1))
    return false;
  for (int i = 53; i < 60; ++i)
    if (b[i]) return false;
  s.pendingAgain = b[52] != 0;
  s.cardId = cardId;
  uint64_t bits = read64(b + 16);
  std::memcpy(&s.stability, &bits, 8);
  bits = read64(b + 24);
  std::memcpy(&s.difficulty, &bits, 8);
  s.lastDay = read32(b + 32);
  s.dueDay = read32(b + 36);
  s.reviews = read32(b + 40);
  s.lapses = read32(b + 44);
  s.sequence = read32(b + 48);
  return std::isfinite(s.stability) && std::isfinite(s.difficulty) && s.stability >= 0.001 && s.difficulty >= 1 &&
         s.difficulty <= 10 && s.reviews > 0 && s.sequence == s.reviews && s.lapses <= s.reviews && s.lastDay >= 0 &&
         s.lastDay <= 73048 && s.dueDay > s.lastDay && s.dueDay - s.lastDay <= 36500;
}
}  // namespace anki
