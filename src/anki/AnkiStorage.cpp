#include "AnkiStorage.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <Logging.h>
#include <mbedtls/sha256.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "ProgressFilter.h"

namespace anki {
namespace {
bool safeId(const char* id) {
  const size_t length = std::strlen(id);
  if (!length || length > 64) return false;
  for (size_t i = 0; i < length; ++i) {
    const char c = id[i];
    if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_' && c != '-') return false;
  }
  return id[0] != '-' && id[0] != '_';
}

// English cards have no reading; their example translation is optional.
bool optionalField(Language language, int field) { return language == Language::English && (field == 1 || field == 4); }

}  // namespace

bool AnkiStorage::initialize() {
  if (decks && card && scratch && queue) return true;
  decks = makeUniqueNoThrow<Deck[]>(MAX_DECKS);
  card = makeUniqueNoThrow<CardText>();
  scratch = makeUniqueNoThrow<uint8_t[]>(MAX_RECORD_BYTES + 1);
  queue = makeUniqueNoThrow<CardRef[]>(QUEUE_WINDOW);
  if (!decks || !card || !scratch || !queue) {
    LOG_ERR("ANKI", "OOM: bounded deck/card/scan/queue buffers");
    return false;
  }
  return true;
}

bool AnkiStorage::hashMatches(const char* path, const char* expected) {
  if (std::strlen(expected) != 64) return false;
  auto file = Storage.open(path);
  if (!file || file.isDirectory()) return false;
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  bool ok = true;
  size_t remaining = file.size();
  while (remaining) {
    const size_t amount = std::min(remaining, size_t{1024});
    if (file.read(scratch.get(), amount) != static_cast<int>(amount) ||
        mbedtls_sha256_update(&ctx, scratch.get(), amount)) {
      ok = false;
      break;
    }
    remaining -= amount;
    delay(1);
  }
  uint8_t digest[32]{};
  if (mbedtls_sha256_finish(&ctx, digest)) ok = false;
  mbedtls_sha256_free(&ctx);
  constexpr char HEX_DIGITS[] = "0123456789abcdef";
  for (size_t i = 0; i < 32; ++i) {
    if (expected[i * 2] != HEX_DIGITS[digest[i] >> 4] || expected[i * 2 + 1] != HEX_DIGITS[digest[i] & 15]) ok = false;
  }
  return ok;
}

bool AnkiStorage::inspectDeck(Deck& deck) {
  char path[128];
  std::snprintf(path, sizeof(path), "/Anki/decks/%s/manifest.json", deck.folder);
  auto manifest = Storage.open(path);
  if (!manifest || !manifest.size() || manifest.size() > 2048) return false;
  const size_t length = manifest.size();
  if (manifest.read(scratch.get(), length) != static_cast<int>(length)) return false;
  scratch[length] = 0;
  JsonDocument doc;
  if (deserializeJson(doc, reinterpret_cast<const char*>(scratch.get()), length)) return false;
  const char* id = doc["deck_id"] | "";
  const char* title = doc["title"] | "";
  if (!safeId(id) || !*title || std::strlen(title) >= sizeof(deck.title) || doc["format_version"] != 1 ||
      doc["record_schema"] != 1 || std::strcmp(doc["encoding"] | "", "UTF-8"))
    return false;
  const uint32_t count = doc["card_count"] | 0u;
  if (!count || count > 1000000) return false;
  // Decks without a language field predate English support.
  const auto languageField = doc["language"];
  if (!languageField.isNull() && !languageField.is<const char*>()) return false;
  const char* language = languageField | "ja";
  if (!std::strcmp(language, "ja"))
    deck.language = Language::Japanese;
  else if (!std::strcmp(language, "en"))
    deck.language = Language::English;
  else
    return false;
  std::snprintf(deck.id, sizeof(deck.id), "%s", id);
  const char* contentHash = doc["content_sha256"] | "";
  const char* indexHash = doc["index_sha256"] | "";
  deck.fingerprint = crc32(reinterpret_cast<const uint8_t*>(id), std::strlen(id)) ^
                     crc32(reinterpret_cast<const uint8_t*>(contentHash), std::strlen(contentHash)) ^
                     crc32(reinterpret_cast<const uint8_t*>(indexHash), std::strlen(indexHash));
  std::snprintf(deck.title, sizeof(deck.title), "%s", title);
  deck.count = count;
  std::snprintf(path, sizeof(path), "/Anki/decks/%s/cards.idx", deck.folder);
  // CrossPoint KO Dual: checking both hashes and every record took seconds on each visit to Anki. A deck that passed
  // once with these hashes and file sizes is taken as it is (reading a card still checks the record it reads).
  char verifiedKey[200];
  {
    auto idxFile = Storage.open(path);
    char datPath[128];
    std::snprintf(datPath, sizeof(datPath), "/Anki/decks/%s/cards.dat", deck.folder);
    auto datFile = Storage.open(datPath);
    std::snprintf(verifiedKey, sizeof(verifiedKey), "%s %s %s %lu %lu\n", deck.folder, indexHash, contentHash,
                  static_cast<unsigned long>(idxFile ? idxFile.size() : 0),
                  static_cast<unsigned long>(datFile ? datFile.size() : 0));
    if (idxFile && datFile && idxFile.size() == 16 + size_t(count) * 16 && deckVerified(verifiedKey)) return true;
  }
  if (!hashMatches(path, doc["index_sha256"] | "")) return false;
  auto idx = Storage.open(path);
  if (!idx || idx.size() != 16 + size_t(count) * 16 || idx.read(scratch.get(), 16) != 16 ||
      std::memcmp(scratch.get(), "X4ANKI1\0", 8) || read32(scratch.get() + 8) != 1 ||
      read32(scratch.get() + 12) != count)
    return false;
  std::snprintf(path, sizeof(path), "/Anki/decks/%s/cards.dat", deck.folder);
  if (!hashMatches(path, doc["content_sha256"] | "")) return false;
  auto dat = Storage.open(path);
  if (!dat) return false;
  uint32_t end = 0;
  uint64_t previousId = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t entry[16];
    if (idx.read(entry, 16) != 16) return false;
    const uint64_t cid = read64(entry);
    const uint32_t offset = read32(entry + 8), bytes = read32(entry + 12);
    if (!cid || (i && cid <= previousId) || offset != end || bytes < 10 || bytes > MAX_RECORD_BYTES ||
        uint64_t(offset) + bytes > dat.size())
      return false;
    previousId = cid;
    if (!dat.seek(offset) || dat.read(scratch.get(), bytes) != static_cast<int>(bytes)) return false;
    uint32_t pos = 0;
    for (int field = 0; field < 5; ++field) {
      if (pos + 2 > bytes) return false;
      const uint16_t size = scratch[pos] | uint16_t(scratch[pos + 1]) << 8;
      pos += 2;
      if ((!size && !optionalField(deck.language, field)) || pos + size > bytes ||
          !validUtf8(scratch.get() + pos, size))
        return false;
      pos += size;
    }
    if (pos != bytes) return false;
    end += bytes;
    if (i % 32 == 0) delay(1);
  }
  if (dat.size() != end) return false;
  rememberVerified(verifiedKey);
  return true;
}

namespace {
constexpr const char* VERIFIED_PATH = "/.crosspoint/anki-verified.txt";
constexpr size_t VERIFIED_MAX = 4096;
}  // namespace

bool AnkiStorage::deckVerified(const char* key) {
  auto file = Storage.open(VERIFIED_PATH);
  if (!file || file.isDirectory()) return false;
  const size_t size = std::min(file.size(), VERIFIED_MAX);
  std::string text(size, '\0');
  if (file.read(text.data(), size) != static_cast<int>(size)) return false;
  return text.find(key) != std::string::npos;
}

void AnkiStorage::rememberVerified(const char* key) {
  auto file = Storage.open(VERIFIED_PATH, O_RDWR | O_CREAT);
  if (!file) return;
  const size_t size = file.size();
  if (size + std::strlen(key) > VERIFIED_MAX) return;  // full: those decks are checked in full each time
  if (!file.seek(size)) return;
  file.write(key, std::strlen(key));
}

bool AnkiStorage::discover() {
  deckCount = rejected = 0;
  overflow = false;
  auto dir = Storage.open("/Anki/decks");
  if (!dir) return true;
  if (!dir.isDirectory()) return false;
  while (auto file = dir.openNextFile()) {
    if (!file.isDirectory()) continue;
    char folder[66]{};
    file.getName(folder, sizeof(folder));
    file.close();
    if (!safeId(folder)) {
      ++rejected;
      continue;
    }
    if (deckCount == MAX_DECKS) {
      overflow = true;
      continue;
    }
    Deck& entry = decks[deckCount];
    entry = {};
    std::snprintf(entry.folder, sizeof(entry.folder), "%s", folder);
    if (!inspectDeck(entry)) {
      LOG_ERR("ANKI", "Rejected deck: %s", folder);
      ++rejected;
      continue;
    }
    ++deckCount;
  }
  std::sort(decks.get(), decks.get() + deckCount,
            [](const Deck& a, const Deck& b) { return std::strcmp(a.id, b.id) < 0; });
  // Quarantine every copy of an ambiguous ID, including the first one.
  size_t write = 0;
  for (size_t i = 0; i < deckCount;) {
    size_t end = i + 1;
    while (end < deckCount && !std::strcmp(decks[i].id, decks[end].id)) ++end;
    if (end == i + 1)
      decks[write++] = decks[i];
    else
      rejected += end - i;
    i = end;
  }
  deckCount = write;
  return true;
}

bool AnkiStorage::readCard(const CardRef& ref) {
  if (ref.deck >= deckCount || ref.index >= decks[ref.deck].count) return false;
  char path[128];
  std::snprintf(path, sizeof(path), "/Anki/decks/%s/cards.idx", decks[ref.deck].folder);
  auto idx = Storage.open(path);
  uint8_t entry[16];
  if (!idx || !idx.seek(16 + size_t(ref.index) * 16) || idx.read(entry, 16) != 16 || read64(entry) != ref.id)
    return false;
  const uint32_t offset = read32(entry + 8), length = read32(entry + 12);
  std::snprintf(path, sizeof(path), "/Anki/decks/%s/cards.dat", decks[ref.deck].folder);
  auto dat = Storage.open(path);
  if (!dat || length < 10 || length > MAX_RECORD_BYTES || uint64_t(offset) + length > dat.size() || !dat.seek(offset) ||
      dat.read(scratch.get(), length) != static_cast<int>(length))
    return false;
  size_t source = 0, dest = 0;
  for (int field = 0; field < 5; ++field) {
    if (source + 2 > length) return false;
    const size_t size = scratch[source] | size_t(scratch[source + 1]) << 8;
    source += 2;
    if ((!size && !optionalField(decks[ref.deck].language, field)) || source + size > length ||
        dest + size + 1 > sizeof(card->bytes) || !validUtf8(scratch.get() + source, size))
      return false;
    card->fields[field] = card->bytes + dest;
    std::memcpy(card->bytes + dest, scratch.get() + source, size);
    card->bytes[dest + size] = 0;
    source += size;
    dest += size + 1;
  }
  return source == length;
}

void AnkiStorage::progressPath(char* out, size_t size, const char* deckId, bool combined, uint64_t id) {
  std::snprintf(out, size, "/Anki/progress/%s/%s/%llu.bin", combined ? "combined" : "individual", deckId,
                static_cast<unsigned long long>(id));
}
LoadResult AnkiStorage::loadPath(const char* path, uint64_t id, ReviewState& state, int* bestSlot) {
  state = {};
  state.cardId = id;
  if (!Storage.exists(path)) return LoadResult::Missing;
  auto file = Storage.open(path);
  if (!file || file.size() > STATE_BYTES * 2) return LoadResult::Error;
  uint8_t bytes[STATE_BYTES];
  ReviewState best;
  bool valid = false;
  for (int slot = 0; slot < 2; ++slot) {
    ReviewState candidate;
    if (file.seek(slot * STATE_BYTES) && file.read(bytes, STATE_BYTES) == STATE_BYTES &&
        decodeState(bytes, id, candidate)) {
      if (!valid || candidate.sequence > best.sequence) {
        best = candidate;
        if (bestSlot) *bestSlot = slot;
      }
      valid = true;
    }
  }
  if (!valid) {
    LOG_ERR("ANKI", "No valid progress slot: %s", path);
    return LoadResult::Error;
  }
  state = best;
  return LoadResult::Valid;
}
bool AnkiStorage::commitPath(const char* path, const ReviewState& before, const ReviewState& after, bool remote) {
  ReviewState current;
  int previousSlot = 1;
  const auto loaded = loadPath(path, before.cardId, current, &previousSlot);
  if (loaded == LoadResult::Error || (!remote && after.sequence != before.sequence + 1) ||
      (remote && after.sequence < before.sequence) || after.cardId != before.cardId)
    return false;
  if (!scratch) return false;
  uint8_t* expected = scratch.get();
  uint8_t* actual = scratch.get() + STATE_BYTES;
  encodeState(after, expected);
  if (loaded == LoadResult::Valid && current.sequence == after.sequence) {
    encodeState(current, actual);
    return !std::memcmp(expected, actual, STATE_BYTES);
  }
  if (current.sequence != before.sequence) return false;
  // Publish the first complete state from a staging file. A torn first write
  // must not leave an active progress file with no recoverable slot.
  char* staging = reinterpret_cast<char*>(scratch.get() + 2 * STATE_BYTES);
  std::snprintf(staging, 132, "%s.new", path);
  const char* target = loaded == LoadResult::Missing ? staging : path;
  auto file = Storage.open(target, O_RDWR | O_CREAT);
  if (!file) return false;
  const size_t slot = 1 - previousSlot;
  if (!file.seek(slot * STATE_BYTES) || file.write(expected, STATE_BYTES) != STATE_BYTES) return false;
  file.flush();
  if (!file.close()) return false;
  if (loaded == LoadResult::Missing) {
    if (loadPath(staging, after.cardId, current) != LoadResult::Valid) return false;
    encodeState(current, actual);
    if (std::memcmp(expected, actual, STATE_BYTES) || !Storage.rename(staging, path)) return false;
  }
  if (loadPath(path, after.cardId, current) != LoadResult::Valid) return false;
  encodeState(current, actual);
  return !std::memcmp(expected, actual, STATE_BYTES);
}
LoadResult AnkiStorage::load(const char* deckId, bool combined, uint64_t id, ReviewState& state) {
  char path[128];
  progressPath(path, sizeof(path), deckId, combined, id);
  return loadPath(path, id, state);
}
bool AnkiStorage::commit(const char* deckId, bool combined, const ReviewState& before, const ReviewState& after) {
  char path[128];
  std::snprintf(path, sizeof(path), "/Anki/progress/%s/%s", combined ? "combined" : "individual", deckId);
  if (!Storage.ensureDirectoryExists(path)) return false;
  progressPath(path, sizeof(path), deckId, combined, after.cardId);
  return commitPath(path, before, after);
}

uint32_t AnkiStorage::profileHash(int selectedDeck, bool combined, Language language) const {
  uint32_t hash = combined ? 0x434f4d42u : 0x53494e47u;
  for (size_t i = 0; i < deckCount; ++i) {
    if (decks[i].language != language || (!combined && static_cast<int>(i) != selectedDeck)) continue;
    hash = (hash << 5 | hash >> 27) ^ decks[i].fingerprint;
  }
  return hash ^ static_cast<uint32_t>(language);
}

bool AnkiStorage::findCard(uint32_t fingerprint, uint64_t id, CardRef& ref) {
  int deck = -1;
  for (size_t i = 0; i < deckCount; ++i) {
    if (decks[i].fingerprint != fingerprint) continue;
    if (deck >= 0) return false;
    deck = static_cast<int>(i);
  }
  if (deck < 0 || !id) return false;
  char path[128];
  std::snprintf(path, sizeof(path), "/Anki/decks/%s/cards.idx", decks[deck].folder);
  auto file = Storage.open(path);
  if (!file) return false;
  uint32_t low = 0, high = decks[deck].count;
  uint8_t entry[16];
  while (low < high) {
    const uint32_t mid = low + (high - low) / 2;
    if (!file.seek(16 + size_t(mid) * 16) || file.read(entry, 16) != 16) return false;
    const uint64_t candidate = read64(entry);
    if (candidate == id) {
      ref = {id, mid, 0, static_cast<uint16_t>(deck)};
      return true;
    }
    if (candidate < id)
      low = mid + 1;
    else
      high = mid;
  }
  return false;
}

bool AnkiStorage::installRemote(uint32_t fingerprint, bool combined, const uint8_t* bytes) {
  ReviewState after;
  CardRef ref;
  const uint64_t id = read64(bytes + 8);
  if (!decodeState(bytes, id, after) || !findCard(fingerprint, id, ref)) return false;
  // CrossPoint KO Dual: the left unit decides. A record of this unit's own (studied alone, so its sequence may be as
  // high or higher) gives way to the left unit's: the file is replaced, not stacked on (the higher slot would win).
  ReviewState current;
  const auto loaded = load(decks[ref.deck].id, combined, id, current);
  if (loaded == LoadResult::Error) return false;
  if (loaded == LoadResult::Valid && current.sequence >= after.sequence) {
    uint8_t mine[STATE_BYTES], theirs[STATE_BYTES];
    encodeState(current, mine);
    encodeState(after, theirs);
    if (!std::memcmp(mine, theirs, STATE_BYTES)) return true;  // already this record
    if (!removeRemote(fingerprint, combined, id)) return false;
  }
  return commitRemote(decks[ref.deck].id, combined, after);
}

bool AnkiStorage::commitRemote(const char* deck, bool combined, const ReviewState& after) {
  ReviewState before;
  if (load(deck, combined, after.cardId, before) == LoadResult::Error) return false;
  char path[128];
  std::snprintf(path, sizeof(path), "/Anki/progress/%s/%s", combined ? "combined" : "individual", deck);
  if (!Storage.ensureDirectoryExists(path)) return false;
  progressPath(path, sizeof(path), deck, combined, after.cardId);
  return commitPath(path, before, after, true);
}
bool AnkiStorage::removeRemote(uint32_t fingerprint, bool combined, uint64_t id) {
  CardRef ref;
  if (!findCard(fingerprint, id, ref)) return false;
  char path[128];
  progressPath(path, sizeof(path), decks[ref.deck].id, combined, id);
  return !Storage.exists(path) || Storage.remove(path);
}

bool AnkiStorage::followDate(int32_t day) {
  ReviewState before;
  const auto result = calendar(before);
  if (result == LoadResult::Error) return false;
  if (result == LoadResult::Valid && day == before.lastDay) return true;
  ReviewState after = before;
  after.stability = after.difficulty = 1;
  after.lastDay = day;
  after.dueDay = day + 1;
  ++after.sequence;
  ++after.reviews;
  return Storage.ensureDirectoryExists("/Anki/progress") && commitPath("/Anki/progress/calendar.bin", before, after);
}

LoadResult AnkiStorage::calendar(ReviewState& state) { return loadPath("/Anki/progress/calendar.bin", 0, state); }
bool AnkiStorage::confirmDate(int32_t day) {
  ReviewState before;
  const auto result = calendar(before);
  if (result == LoadResult::Error || (result == LoadResult::Valid && day < before.lastDay)) return false;
  if (result == LoadResult::Valid && day == before.lastDay) return true;
  ReviewState after = before;
  after.stability = after.difficulty = 1;
  after.lastDay = day;
  after.dueDay = day + 1;
  ++after.sequence;
  ++after.reviews;
  return Storage.ensureDirectoryExists("/Anki/progress") && commitPath("/Anki/progress/calendar.bin", before, after);
}

bool AnkiStorage::beginDay(int selectedDeck, bool combined, Language language, int32_t today) {
  newToday = 0;
  daily = {};
  if (combined) {
    std::snprintf(dailyPath, sizeof(dailyPath), "/Anki/progress/daily/combined/%s.bin",
                  language == Language::English ? "en" : "ja");
  } else {
    if (selectedDeck < 0 || static_cast<size_t>(selectedDeck) >= deckCount) return false;
    std::snprintf(dailyPath, sizeof(dailyPath), "/Anki/progress/daily/individual/%s.bin", decks[selectedDeck].id);
  }
  const auto loaded = loadPath(dailyPath, 0, daily);
  if (loaded == LoadResult::Error) {
    // Like card progress: an unrecognizable file is an error, never a silent reset to zero.
    LOG_ERR("ANKI", "Daily new-card counter unreadable: %s", dailyPath);
    return false;
  }
  if (loaded == LoadResult::Valid && daily.lastDay > today) return false;  // a later day was already counted
  if (loaded == LoadResult::Valid && daily.lastDay == today) newToday = daily.lapses;
  return true;
}

bool AnkiStorage::countNewCard(int32_t today) {
  if (!dailyPath[0]) return false;
  ReviewState after = daily;
  after.cardId = 0;
  after.stability = after.difficulty = 1;
  after.lastDay = today;
  after.dueDay = today + 1;
  // The progress-slot format requires sequence == reviews and lapses <= reviews: reviews counts every new card ever
  // recorded here (it only grows) and lapses holds the count for lastDay, which can never exceed it.
  after.lapses = (daily.sequence != 0 && daily.lastDay == today) ? daily.lapses + 1 : 1;
  ++after.sequence;
  after.reviews = after.sequence;
  char folder[160];
  std::snprintf(folder, sizeof(folder), "%s", dailyPath);
  if (char* slash = std::strrchr(folder, '/')) *slash = 0;
  if (!Storage.ensureDirectoryExists(folder) || !commitPath(dailyPath, daily, after)) return false;
  daily = after;
  newToday = after.lapses;
  return true;
}

// --- CrossPoint KO Dual: review journal ---------------------------------------------------------------------------
namespace {
constexpr const char* SYNC_DIR = "/Anki/sync";
constexpr const char* DEVICE_PATH = "/Anki/sync/device.bin";
constexpr const char* JOURNAL_PATH = "/Anki/sync/journal.bin";
constexpr size_t DEVICE_BYTES = 16;     // "X4DEV1\0\0" | id | crc32 of bytes 0..11
constexpr size_t PEER_SLOT_BYTES = 24;  // "X4PR" | version | received | sent | 0 | crc32 of bytes 0..19

bool decodeDevice(const uint8_t* b, uint32_t& id) {
  if (std::memcmp(b, "X4DEV1\0\0", 8) || read32(b + 12) != crc32(b, 12)) return false;
  id = read32(b + 8);
  return id != 0;
}

bool decodePeerSlot(const uint8_t* b, uint32_t& version, uint32_t& received, uint32_t& sent) {
  if (std::memcmp(b, "X4PR", 4) || read32(b + 16) || read32(b + 20) != crc32(b, 20)) return false;
  version = read32(b + 4);
  received = read32(b + 8);
  sent = read32(b + 12);
  return version != 0;
}

void peerPath(char* out, size_t size, uint32_t peerId) {
  std::snprintf(out, size, "/Anki/sync/peers/%08lx.bin", static_cast<unsigned long>(peerId));
}
}  // namespace

bool AnkiStorage::syncIdentity(uint32_t freshId) {
  unitId = 0;
  uint8_t bytes[DEVICE_BYTES];
  if (Storage.exists(DEVICE_PATH)) {
    auto file = Storage.open(DEVICE_PATH);
    if (!file || file.size() != DEVICE_BYTES || file.read(bytes, DEVICE_BYTES) != DEVICE_BYTES ||
        !decodeDevice(bytes, unitId)) {
      LOG_ERR("ANKI", "Unit id unreadable: %s", DEVICE_PATH);
      unitId = 0;
      return false;
    }
    return true;
  }
  if (!freshId || !Storage.ensureDirectoryExists(SYNC_DIR)) return false;
  std::memcpy(bytes, "X4DEV1\0\0", 8);
  write32(bytes + 8, freshId);
  write32(bytes + 12, crc32(bytes, 12));
  // Published through a staging file, so a torn first write never leaves a damaged id behind.
  static constexpr const char* STAGING = "/Anki/sync/device.bin.new";
  {
    auto file = Storage.open(STAGING, O_RDWR | O_CREAT);
    if (!file || file.write(bytes, DEVICE_BYTES) != DEVICE_BYTES) return false;
    file.flush();
    if (!file.close()) return false;
  }
  uint8_t check[DEVICE_BYTES];
  uint32_t id = 0;
  {
    auto file = Storage.open(STAGING);
    if (!file || file.read(check, DEVICE_BYTES) != DEVICE_BYTES || !decodeDevice(check, id) || id != freshId)
      return false;
  }
  if (!Storage.rename(STAGING, DEVICE_PATH)) return false;
  unitId = freshId;
  return true;
}

bool AnkiStorage::journalEntryAt(HalFile& file, uint32_t index, JournalEntry& entry) {
  uint8_t bytes[JOURNAL_ENTRY_BYTES];
  return file.seek(size_t(index) * JOURNAL_ENTRY_BYTES) &&
         file.read(bytes, JOURNAL_ENTRY_BYTES) == static_cast<int>(JOURNAL_ENTRY_BYTES) &&
         decodeJournal(bytes, entry) && entry.seq == index + 1;
}

bool AnkiStorage::journalCount(uint32_t& count) {
  count = 0;
  if (!Storage.exists(JOURNAL_PATH)) return true;
  auto file = Storage.open(JOURNAL_PATH);
  if (!file) return false;
  uint32_t n = static_cast<uint32_t>(file.size() / JOURNAL_ENTRY_BYTES);
  JournalEntry last;
  // Only the newest entry can be torn by a power cut while appending; it is written again by the next append.
  if (n && !journalEntryAt(file, n - 1, last)) --n;
  count = n;
  return true;
}

bool AnkiStorage::readJournal(uint32_t seq, JournalEntry& entry) {
  if (!seq) return false;
  auto file = Storage.open(JOURNAL_PATH);
  return file && journalEntryAt(file, seq - 1, entry);
}

bool AnkiStorage::appendJournal(int deck, bool combined, int32_t day, Rating rating, const ReviewState& before,
                                const ReviewState& after, uint32_t* seq) {
  uint32_t count;
  if (!unitId || deck < 0 || static_cast<size_t>(deck) >= deckCount || !journalCount(count) ||
      !Storage.ensureDirectoryExists(SYNC_DIR))
    return false;
  JournalEntry entry;
  entry.deviceId = unitId;
  entry.seq = count + 1;
  entry.fingerprint = decks[deck].fingerprint;
  entry.combined = combined;
  entry.day = day;
  entry.rating = rating;
  entry.before = before;
  entry.after = after;
  uint8_t bytes[JOURNAL_ENTRY_BYTES];
  encodeJournal(entry, bytes);
  JournalEntry check;
  if (!decodeJournal(bytes, check)) return false;  // e.g. after is not before plus one evaluation
  {
    auto file = Storage.open(JOURNAL_PATH, O_RDWR | O_CREAT);
    if (!file || !file.seek(size_t(count) * JOURNAL_ENTRY_BYTES) ||
        file.write(bytes, JOURNAL_ENTRY_BYTES) != JOURNAL_ENTRY_BYTES)
      return false;
    file.flush();
    if (!file.close()) return false;
  }
  auto file = Storage.open(JOURNAL_PATH);
  if (!file || !journalEntryAt(file, count, check) || check.after.sequence != after.sequence) return false;
  if (seq) *seq = count + 1;
  return true;
}

bool AnkiStorage::loadPeer(uint32_t peerId, uint32_t& received, uint32_t& sent) {
  received = sent = 0;
  char path[64];
  peerPath(path, sizeof(path), peerId);
  if (!Storage.exists(path)) return true;
  auto file = Storage.open(path);
  if (!file || file.size() > 2 * PEER_SLOT_BYTES) return false;
  if (file.size() == 0) return true;  // created by a first save that wrote nothing: never synced
  uint32_t best = 0;
  for (int slot = 0; slot < 2; ++slot) {
    uint8_t b[PEER_SLOT_BYTES];
    uint32_t version, r, s;
    if (file.seek(slot * PEER_SLOT_BYTES) && file.read(b, PEER_SLOT_BYTES) == static_cast<int>(PEER_SLOT_BYTES) &&
        decodePeerSlot(b, version, r, s) && version > best) {
      best = version;
      received = r;
      sent = s;
    }
  }
  return best != 0;  // a file with no valid slot is an error, never "never synced"
}

bool AnkiStorage::savePeer(uint32_t peerId, uint32_t received, uint32_t sent) {
  char path[64];
  peerPath(path, sizeof(path), peerId);
  uint32_t version = 0;
  if (Storage.exists(path)) {
    auto file = Storage.open(path);
    if (!file) return false;
    for (int slot = 0; slot < 2; ++slot) {
      uint8_t b[PEER_SLOT_BYTES];
      uint32_t v, r, s;
      if (file.seek(slot * PEER_SLOT_BYTES) && file.read(b, PEER_SLOT_BYTES) == static_cast<int>(PEER_SLOT_BYTES) &&
          decodePeerSlot(b, v, r, s) && v > version)
        version = v;
    }
  }
  ++version;
  uint8_t b[PEER_SLOT_BYTES]{};
  std::memcpy(b, "X4PR", 4);
  write32(b + 4, version);
  write32(b + 8, received);
  write32(b + 12, sent);
  write32(b + 20, crc32(b, 20));
  if (!Storage.ensureDirectoryExists("/Anki/sync/peers")) return false;
  {
    // The slot not holding the newest version is overwritten, so a torn write keeps the previous marks.
    auto file = Storage.open(path, O_RDWR | O_CREAT);
    if (!file) return false;
    // Both slots exist before one is written: on the SD card a seek past the end of a new file fails (the first save
    // used to leave an empty file).
    const uint8_t zero[PEER_SLOT_BYTES]{};
    while (file.size() < 2 * PEER_SLOT_BYTES) {
      if (!file.seek(file.size()) || file.write(zero, PEER_SLOT_BYTES) != PEER_SLOT_BYTES) return false;
    }
    if (!file.seek((version % 2) * PEER_SLOT_BYTES) || file.write(b, PEER_SLOT_BYTES) != PEER_SLOT_BYTES) return false;
    file.flush();
    if (!file.close()) return false;
  }
  uint32_t r, s;
  return loadPeer(peerId, r, s) && r == received && s == sent;
}

bool AnkiStorage::applyRemote(const JournalEntry& entry, MergeResult& result, ReviewState& stored) {
  result = MergeResult::Rejected;
  CardRef ref;
  // A deck this SD card does not hold: nothing to apply. Not an error, or a sync would stop at this entry forever.
  if (!findCard(entry.fingerprint, entry.after.cardId, ref)) return true;
  const char* deck = decks[ref.deck].id;
  ReviewState local;
  if (load(deck, entry.combined, entry.after.cardId, local) == LoadResult::Error) return false;
  ReviewState merged;
  result = mergeRemote(local, entry, merged);
  if (result == MergeResult::Rejected) return true;  // an entry that cannot apply here (logged by the caller)
  if (result == MergeResult::Skipped) {
    stored = local;
    return true;
  }
  if (!commitRemote(deck, entry.combined, merged)) return false;
  stored = merged;
  return true;
}

// SplitMix64 finalizer: a stable per-session permutation of card IDs, so every
// streaming refill agrees on the order without storing a shuffled list.
uint64_t AnkiStorage::shuffleKey(const CardRef& ref) const {
  uint64_t x = ref.id ^ (uint64_t(seed) << 32 | ref.deck);
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}
bool AnkiStorage::earlier(const CardRef& a, const CardRef& b) const {
  if (a.due != b.due) return a.due < b.due;
  const uint64_t keyA = shuffleKey(a), keyB = shuffleKey(b);
  if (keyA != keyB) return keyA < keyB;
  if (a.deck != b.deck) return a.deck < b.deck;
  return a.id < b.id;
}
bool AnkiStorage::refill(int selectedDeck, bool combined, Language language, int32_t today) {
  queued = cursor = 0;
  char path[128];
  for (size_t d = 0; d < deckCount; ++d) {
    if (combined ? decks[d].language != language : selectedDeck != static_cast<int>(d)) continue;
    // A directory pass avoids thousands of negative per-card FAT path searches.
    ProgressFilter filter(scratch.get());
    std::snprintf(path, sizeof(path), "/Anki/progress/%s/%s", combined ? "combined" : "individual", decks[d].id);
    if (Storage.exists(path)) {
      auto progress = Storage.open(path);
      if (!progress || !progress.isDirectory()) return false;
      uint32_t visited = 0;
      while (auto file = progress.openNextFile()) {
        char name[32]{};
        const size_t length = file.getName(name, sizeof(name));
        name[sizeof(name) - 1] = 0;
        if (!length) {
          LOG_ERR("ANKI", "Cannot read progress filename");
          return false;
        }
        if (length >= sizeof(name) - 1) filter.disable();
        uint64_t id;
        if (ProgressFilter::fileId(name, id)) filter.add(id);
        if (++visited % 16 == 0) delay(1);
      }
      if (progress.hasError()) {
        LOG_ERR("ANKI", "Progress directory scan failed");
        return false;
      }
    }
    std::snprintf(path, sizeof(path), "/Anki/decks/%s/cards.idx", decks[d].folder);
    auto idx = Storage.open(path);
    if (!idx || idx.size() != 16 + size_t(decks[d].count) * 16 || !idx.seek(16)) return false;
    uint8_t* entries = scratch.get() + ProgressFilter::BYTES;
    constexpr uint32_t ENTRIES_PER_READ = 8;
    static_assert(ProgressFilter::BYTES + ENTRIES_PER_READ * 16 <= MAX_RECORD_BYTES + 1);
    for (uint32_t i = 0; i < decks[d].count; ++i) {
      if (i % 16 == 0) delay(1);
      CardRef ref;
      if (i % ENTRIES_PER_READ == 0) {
        const size_t bytes = std::min(ENTRIES_PER_READ, decks[d].count - i) * 16;
        if (idx.read(entries, bytes) != static_cast<int>(bytes)) return false;
      }
      ref.id = read64(entries + (i % ENTRIES_PER_READ) * 16);
      ref.index = i;
      ref.deck = d;
      ReviewState state;
      const auto status = filter.mayContain(ref.id) ? load(decks[d].id, combined, ref.id, state) : LoadResult::Missing;
      if (status == LoadResult::Error || (status == LoadResult::Valid && state.lastDay > today)) return false;
      if (isDeferred(ref) || (status == LoadResult::Valid && state.dueDay > today && !state.pendingAgain)) continue;
      if (status == LoadResult::Missing && !newCardAllowed()) continue;  // today's new cards are used up
      ref.due = status == LoadResult::Missing ? INT32_MAX : state.dueDay;
      // Most cards miss a full window; one comparison rejects them.
      if (queued == QUEUE_WINDOW && !earlier(ref, queue[QUEUE_WINDOW - 1])) continue;
      size_t position = 0;
      while (position < queued && !earlier(ref, queue[position])) ++position;
      if (position < QUEUE_WINDOW) {
        if (queued < QUEUE_WINDOW) ++queued;
        for (size_t move = queued - 1; move > position; --move) queue[move] = queue[move - 1];
        queue[position] = ref;
      }
    }
  }
  // A complete scan found no other cards: let unfinished repeats run early rather than make the reader wait.
  if (!queued)
    for (size_t i = 0; i < deferredCount; ++i) deferred[i].released = true;
  return true;
}
void AnkiStorage::resetSession(uint32_t shuffleSeed) {
  queued = cursor = deferredCount = 0;
  seed = shuffleSeed;
  // A new session has no daily limit until beginDay() names its profile and date.
  dailyPath[0] = 0;
  daily = {};
  newToday = 0;
}
bool AnkiStorage::isDeferred(const CardRef& ref) const {
  for (size_t i = 0; i < deferredCount; ++i)
    if (deferred[i].ref.id == ref.id && deferred[i].ref.deck == ref.deck) return true;
  return false;
}
bool AnkiStorage::answered(const CardRef& ref, Rating rating, uint32_t nowMs) {
  if (rating != Rating::Again && rating != Rating::Good) return false;
  if (rating == Rating::Again) {
    if (isDeferred(ref)) {  // a waiting card is never served, so it cannot be answered
      LOG_ERR("ANKI", "Repeat queue invariant failed");
      return false;
    }
    if (deferredCount == MAX_DEFERRED) {
      // Full: drop the oldest wait. Its durable pendingAgain flag brings it back on the next refill.
      for (size_t j = 1; j < deferredCount; ++j) deferred[j - 1] = deferred[j];
      --deferredCount;
    }
    deferred[deferredCount++] = {ref, nowMs + AGAIN_DELAY_MS, false};
  }
  return true;
}
bool AnkiStorage::next(CardRef& ref, uint32_t nowMs) {
  for (size_t i = 0; i < deferredCount; ++i) {
    // Signed difference: correct across the 49-day millis() wrap.
    if (!deferred[i].released && static_cast<int32_t>(nowMs - deferred[i].readyAtMs) < 0) continue;
    ref = deferred[i].ref;
    for (size_t j = i + 1; j < deferredCount; ++j) deferred[j - 1] = deferred[j];
    --deferredCount;
    return true;
  }
  while (cursor < queued) {
    ref = queue[cursor++];
    // A new card queued before the limit was reached is skipped once it is (new cards have due == INT32_MAX).
    if (ref.due == INT32_MAX && !newCardAllowed()) continue;
    if (!isDeferred(ref)) return true;
  }
  return false;
}
}  // namespace anki
