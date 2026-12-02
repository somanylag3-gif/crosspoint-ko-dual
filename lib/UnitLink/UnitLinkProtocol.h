#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// Framing and messages for the two-unit link (UART over the pogo data pads).
// Frame: [SOF][type][len][payload (len bytes)][crc16 lo][crc16 hi], CRC-16/CCITT-FALSE over type, len and payload.
// The parser resynchronises on the next SOF after any error, so line noise costs only the frames it overlaps.

namespace unitlink {

constexpr uint8_t SOF = 0xA5;
constexpr size_t MAX_PAYLOAD = 200;  // room for a book path
constexpr size_t FRAME_OVERHEAD = 5;
constexpr uint8_t PROTOCOL_VERSION = 16;  // 9: unit id in Hello, Anki journal exchange (24..26); 10/11: Korean layout
                                          // blob; 12: text anti-aliasing in the display state; 13: status bar
                                          // and orientation in the layout blob; 14: clock day in Hello;
                                          // 15: AnkiOpen; 16: the sender's board in Hello

enum class Type : uint8_t {
  Hello = 1,  // pairing and heartbeat: role, version, book id, layout hash, whether the sender considers itself linked
  State = 2,  // left -> right: chapter and page the pair shows
  Key = 3,    // right -> left: a button press the left unit carries out (see KeyAction)
  Sleep = 4,  // both units go to sleep
  Ack = 5,    // echoes the seq of a State
  Book = 6,   // left -> right: path of the open book, repeated while the right unit has another one open
  Marks = 7,  // left -> right: one chunk of the book's bookmark file (see MarksChunk)
  MarksAck = 8,    // right -> left: the crc of a bookmark file received whole
  KeyAck = 9,      // left -> right: echoes the seq of a Key
  Layout = 10,     // either way: the sender's text settings, for the other unit to adopt (see LAYOUT_BLOB_LEN)
  LayoutAck = 11,  // echoes the crc of a Layout
  Goto = 12,       // right -> left: jump to a place in the book (see JumpRequest)
  GotoAck = 13,    // echoes the seq of a Goto
  End = 15,        // either way: the sender ended the link; the peer ends it too
  Close = 14,      // either way: the sender left this book (its id); a peer reading it leaves too
  FileReq = 16,    // receiver -> sender: send the open book from this offset, so many chunks (see FileRequest)
  FileData = 17,   // sender -> receiver: one chunk of the open book (see FILE_HEADER_LEN)
  // CrossPoint KO Dual: dual-screen Anki study (left asks, right shows the answer). See
  // docs/ko-dual/anki-dual-design.md.
  AnkiCard = 18,       // left -> right: the card both units show, and which face (see AnkiCard)
  AnkiCardAck = 19,    // echoes the seq of an AnkiCard
  AnkiKey = 20,        // right -> left: a study press the left unit carries out (see AnkiAction)
  AnkiKeyAck = 21,     // echoes the seq of an AnkiKey
  AnkiCommit = 22,     // left -> right: a saved evaluation and the card's new 64-byte progress state
  AnkiCommitAck = 23,  // echoes the seq of an AnkiCommit
  // Merging progress studied separately (journal exchange, see docs/ko-dual/anki-dual-design.md).
  JournalReq = 24,   // left -> right: send your journal entries from this seq, so many of them
  JournalData = 25,  // right -> left: one journal entry (its seq and the 160-byte record)
  JournalEnd = 26,   // right -> left: how many entries the right unit's journal holds (ends each answer)
  // CrossPoint KO Dual: one pairing for reading and Anki. Sent on the reading link just before it steps aside.
  AnkiOpen = 27,  // either way: open Anki on this deck, on your own side (see AnkiOpen)
};

constexpr size_t HELLO_LEN = 29;
constexpr size_t PAGE_STATE_LEN = 6;
constexpr size_t LAYOUT_BLOB_LEN = 87;  // 15 one-byte text settings (Korean CrossPoint), the 64-byte reader font
                                        // path, 7 status bar settings and the reading orientation
constexpr size_t LAYOUT_LEN = 2 + LAYOUT_BLOB_LEN;
constexpr size_t KEY_LEN = 3;           // seq, action
constexpr size_t CLOSE_LEN = 4;         // book id
constexpr size_t GOTO_LEN = 11;         // seq, spine, page, flags, visible text offset
constexpr size_t MARKS_HEADER_LEN = 6;  // crc of the whole file, offset of this chunk, size of the whole file
constexpr size_t MARKS_CHUNK_DATA = MAX_PAYLOAD - MARKS_HEADER_LEN;
constexpr size_t MARKS_MAX_TOTAL = 16384;
constexpr size_t FILE_REQ_LEN = 9;     // book id, offset, chunk count
constexpr size_t FILE_HEADER_LEN = 8;  // total size of the file, offset of this chunk
constexpr size_t FILE_CHUNK_DATA = MAX_PAYLOAD - FILE_HEADER_LEN;
constexpr uint8_t FILE_WINDOW = 24;                      // chunks asked for at once; the receive side holds this many
constexpr size_t ANKI_CARD_LEN = 20;                     // seq, deck hash, card id, day, face, flags
constexpr size_t ANKI_KEY_LEN = 5;                       // seq, action, displayed card sequence
constexpr size_t ANKI_STATE_LEN = 64;                    // one anki progress slot (X4PRG2), carried opaque
constexpr size_t ANKI_COMMIT_LEN = 11 + ANKI_STATE_LEN;  // seq, deck hash, flags, journal seq, state
constexpr size_t JOURNAL_ENTRY_LEN = 160;                // anki::JOURNAL_ENTRY_BYTES, carried opaque
constexpr size_t JOURNAL_REQ_LEN = 5;                    // from seq, count
constexpr size_t JOURNAL_DATA_LEN = 4 + JOURNAL_ENTRY_LEN;  // seq, entry
constexpr size_t ANKI_OPEN_LEN = 7;  // seq, deck fingerprint, flags (bit 0 combined), language
constexpr uint8_t JOURNAL_WINDOW = 4;                       // entries asked for at once

// Every message has a fixed payload size except Book (a path). Checking the size as soon as it arrives lets the parser
// drop a stray SOF from line noise at once instead of waiting for a long payload that will never come.
inline bool lengthAllowed(Type type, size_t len) {
  switch (type) {
    case Type::Hello:
      return len == HELLO_LEN;
    case Type::State:
      return len == PAGE_STATE_LEN;
    case Type::Ack:
      return len == 2;
    case Type::Sleep:
      return len == 0;
    case Type::End:
      return len == 0 || len == 4;  // 4: the sender's session token (only that session's peer ends)
    case Type::Key:
      return len == KEY_LEN;
    case Type::KeyAck:
      return len == 2;
    case Type::Goto:
      return len == GOTO_LEN;
    case Type::GotoAck:
      return len == 2;
    case Type::Close:
      return len == CLOSE_LEN;
    case Type::Layout:
      return len == LAYOUT_LEN;
    case Type::LayoutAck:
      return len == 2;
    case Type::Book:
      return len >= 1 && len <= MAX_PAYLOAD;
    case Type::Marks:
      return len > MARKS_HEADER_LEN && len <= MAX_PAYLOAD;
    case Type::MarksAck:
      return len == 2;
    case Type::FileReq:
      return len == FILE_REQ_LEN;
    case Type::FileData:
      return len > FILE_HEADER_LEN && len <= MAX_PAYLOAD;
    case Type::AnkiCard:
      return len == ANKI_CARD_LEN;
    case Type::AnkiKey:
      return len == ANKI_KEY_LEN;
    case Type::AnkiCommit:
      return len == ANKI_COMMIT_LEN;
    case Type::JournalReq:
      return len == JOURNAL_REQ_LEN;
    case Type::JournalData:
      return len == JOURNAL_DATA_LEN;
    case Type::JournalEnd:
      return len == 4;
    case Type::AnkiOpen:
      return len == ANKI_OPEN_LEN;
    case Type::AnkiCardAck:
    case Type::AnkiKeyAck:
    case Type::AnkiCommitAck:
      return len == 2;
  }
  return false;
}

// Left shows page N, right shows page N + 1; the roles also fix which pogo pad each unit sends on.
enum class Role : uint8_t { Left = 0, Right = 1 };

struct Frame {
  Type type = Type::Hello;
  uint8_t len = 0;
  uint8_t payload[MAX_PAYLOAD] = {};
};

inline uint16_t crc16(const uint8_t* data, size_t n, uint16_t crc = 0xFFFF) {
  for (size_t i = 0; i < n; i++) {
    crc ^= static_cast<uint16_t>(data[i]) << 8;
    for (int b = 0; b < 8; b++) {
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
    }
  }
  return crc;
}

// Writes the frame to out (needs len + FRAME_OVERHEAD bytes); returns the byte count, 0 if the payload is too long.
inline size_t encode(Type type, const uint8_t* payload, size_t len, uint8_t* out) {
  if (len > MAX_PAYLOAD) return 0;
  out[0] = SOF;
  out[1] = static_cast<uint8_t>(type);
  out[2] = static_cast<uint8_t>(len);
  if (len) memcpy(out + 3, payload, len);
  const uint16_t crc = crc16(out + 1, len + 2);
  out[3 + len] = static_cast<uint8_t>(crc & 0xFF);
  out[4 + len] = static_cast<uint8_t>(crc >> 8);
  return len + FRAME_OVERHEAD;
}

// Byte-at-a-time parser; push() returns true when a CRC-valid frame is available from frame().
// A false start (a stray SOF byte in line noise) must not swallow the real frame behind it, so when a candidate frame
// fails, its bytes after the SOF are fed through the parser again.
class Parser {
 public:
  bool push(uint8_t c) {
    if (state == Step::Sof) {
      if (c == SOF) {
        raw[0] = c;
        rawLen = 1;
        state = Step::Type;
      }
      return false;
    }
    raw[rawLen++] = c;
    switch (state) {
      case Step::Sof:
        return false;
      case Step::Type:
        f.type = static_cast<Type>(c);
        crc = crc16(&c, 1);
        state = Step::Len;
        return false;
      case Step::Len:
        if (c > MAX_PAYLOAD || !lengthAllowed(f.type, c)) {
          errors++;
          return resync();
        }
        f.len = c;
        crc = crc16(&c, 1, crc);
        got = 0;
        state = c ? Step::Payload : Step::CrcLo;
        return false;
      case Step::Payload:
        f.payload[got++] = c;
        crc = crc16(&c, 1, crc);
        if (got == f.len) state = Step::CrcLo;
        return false;
      case Step::CrcLo:
        crcLo = c;
        state = Step::CrcHi;
        return false;
      case Step::CrcHi: {
        const uint16_t rx = static_cast<uint16_t>(crcLo | (static_cast<uint16_t>(c) << 8));
        if (rx == crc) {
          state = Step::Sof;
          return true;
        }
        errors++;
        return resync();
      }
    }
    return false;
  }
  const Frame& frame() const { return f; }
  uint32_t crcErrors() const { return errors; }
  void reset() {
    state = Step::Sof;
    rawLen = 0;
  }

 private:
  enum class Step : uint8_t { Sof, Type, Len, Payload, CrcLo, CrcHi };

  // Drops the candidate's SOF and feeds the rest back in, which finds a frame that began inside it.
  bool resync() {
    uint8_t again[MAX_PAYLOAD + FRAME_OVERHEAD];
    const size_t n = rawLen - 1;
    memcpy(again, raw + 1, n);
    state = Step::Sof;
    rawLen = 0;
    for (size_t i = 0; i < n; i++) {
      if (push(again[i])) return true;
    }
    return false;
  }

  uint8_t raw[MAX_PAYLOAD + FRAME_OVERHEAD] = {};
  size_t rawLen = 0;
  Step state = Step::Sof;
  Frame f;
  uint16_t crc = 0;
  uint8_t crcLo = 0;
  uint8_t got = 0;
  uint32_t errors = 0;
};

// FNV-1a, used to fold the book and the layout settings into the 32-bit ids that Hello carries.
constexpr uint32_t FNV_OFFSET = 2166136261u;
inline uint32_t fnv1a(const void* data, size_t n, uint32_t h = FNV_OFFSET) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
  return h;
}

inline void put16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v & 0xFF);
  p[1] = static_cast<uint8_t>(v >> 8);
}
inline void put32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>((v >> (8 * i)) & 0xFF);
}
inline uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
inline uint32_t get32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

// What the two screens share: night mode, text anti-aliasing and the frontlight. Carried on every Hello; the units
// follow each other's.
struct DisplayState {
  bool night = false;
  bool textAa = true;  // CrossPoint KO Dual: text anti-aliasing (does not change pagination, only how text looks)
  bool lightOn = false;
  uint8_t brightness = 0;  // 0..100
  uint8_t warmth = 0;      // 0..100
  bool locked = false;     // touch lock (see HalGPIO::setTouchLocked)
  bool operator==(const DisplayState& o) const {
    return night == o.night && textAa == o.textAa && lightOn == o.lightOn && brightness == o.brightness &&
           warmth == o.warmth && locked == o.locked;
  }
  bool operator!=(const DisplayState& o) const { return !(*this == o); }
};

// Which parts of a DisplayState differ. The units follow each other part by part, so a change of one part does not
// undo a different change made on this unit at the same moment.
enum DisplayPart : uint8_t { DISPLAY_NIGHT = 1, DISPLAY_LIGHT = 2, DISPLAY_LOCK = 4, DISPLAY_AA = 8 };

inline uint8_t displayDiff(const DisplayState& a, const DisplayState& b) {
  uint8_t m = 0;
  if (a.night != b.night) m |= DISPLAY_NIGHT;
  if (a.textAa != b.textAa) m |= DISPLAY_AA;
  if (a.lightOn != b.lightOn || a.brightness != b.brightness || a.warmth != b.warmth) m |= DISPLAY_LIGHT;
  if (a.locked != b.locked) m |= DISPLAY_LOCK;
  return m;
}

// CrossPoint KO Dual: which device a unit is, so the other one can say whom it linked with.
enum BoardKind : uint8_t { BOARD_UNKNOWN = 0, BOARD_X4 = 1, BOARD_X4_PRO = 2 };

struct Hello {
  Role role = Role::Left;
  uint8_t version = PROTOCOL_VERSION;
  uint32_t bookId = 0;      // hash of the book: both SD cards must hold the same book
  uint32_t layoutHash = 0;  // hash of everything that changes pagination (fonts, size, margins, orientation, firmware)
  bool linked = false;      // the sender has heard a compatible Hello and considers the link up
  DisplayState display;
  uint32_t sessionToken = 0;
  uint32_t unitId = 0;  // the sender's SD-card unit id (Anki review journal); 0 when it has none
  int32_t clockDay = 0;  // today by the sender's clock (Anki day number); 0 when it has no clock
  uint8_t board = BOARD_UNKNOWN;  // the sender's device (BoardKind), for "linked with ..."
};

inline size_t encodeHello(const Hello& h, uint8_t* out) {
  uint8_t p[HELLO_LEN];
  p[0] = static_cast<uint8_t>(h.role);
  p[1] = h.version;
  put32(p + 2, h.bookId);
  put32(p + 6, h.layoutHash);
  p[10] = h.linked ? 1 : 0;
  p[11] = static_cast<uint8_t>((h.display.night ? 1 : 0) | (h.display.textAa ? 2 : 0));  // bit 0 night, bit 1 AA
  p[12] = h.display.lightOn ? 1 : 0;
  p[13] = h.display.brightness;
  p[14] = h.display.warmth;
  p[15] = h.display.locked ? 1 : 0;
  put32(p + 16, h.sessionToken);
  put32(p + 20, h.unitId);
  put32(p + 24, static_cast<uint32_t>(h.clockDay));
  p[28] = h.board;
  return encode(Type::Hello, p, sizeof(p), out);
}

inline bool decodeHello(const Frame& f, Hello& h) {
  if (f.type != Type::Hello || f.len != HELLO_LEN || f.payload[0] > 1 || f.payload[10] > 1 || f.payload[11] > 3 ||
      f.payload[12] > 1 || f.payload[13] > 100 || f.payload[14] > 100 || f.payload[15] > 1) {
    return false;
  }
  h.role = static_cast<Role>(f.payload[0]);
  h.version = f.payload[1];
  h.bookId = get32(f.payload + 2);
  h.layoutHash = get32(f.payload + 6);
  h.linked = f.payload[10] != 0;
  h.display.night = (f.payload[11] & 1) != 0;
  h.display.textAa = (f.payload[11] & 2) != 0;
  h.display.lightOn = f.payload[12] != 0;
  h.display.brightness = f.payload[13];
  h.display.warmth = f.payload[14];
  h.display.locked = f.payload[15] != 0;
  h.sessionToken = get32(f.payload + 16);
  h.unitId = get32(f.payload + 20);
  h.clockDay = static_cast<int32_t>(get32(f.payload + 24));
  h.board = f.payload[28];
  return true;
}

struct PageState {
  uint16_t seq = 0;    // grows with every new position; the right unit acks it
  uint16_t spine = 0;  // chapter index
  uint16_t page = 0;   // page shown by the left unit; the right unit shows page + 1
};

inline size_t encodePageState(const PageState& s, uint8_t* out) {
  uint8_t p[PAGE_STATE_LEN];
  put16(p, s.seq);
  put16(p + 2, s.spine);
  put16(p + 4, s.page);
  return encode(Type::State, p, sizeof(p), out);
}

inline bool decodePageState(const Frame& f, PageState& s) {
  if (f.type != Type::State || f.len != PAGE_STATE_LEN) return false;
  s.seq = get16(f.payload);
  s.spine = get16(f.payload + 2);
  s.page = get16(f.payload + 4);
  return true;
}

// Ack (a State's seq) and MarksAck (a file's crc) share one shape: a 16-bit number.
inline size_t encodeAck(uint16_t seq, uint8_t* out, Type type = Type::Ack) {
  uint8_t p[2];
  put16(p, seq);
  return encode(type, p, sizeof(p), out);
}

inline bool decodeAck(const Frame& f, uint16_t& seq, Type type = Type::Ack) {
  if (f.type != type || f.len != 2) return false;
  seq = get16(f.payload);
  return true;
}

// A chunk of the file: [crc16 of the whole file][offset u16][total size u16][data]. The crc names the file, so the
// receiver can tell a repeat from news and check the file once it is whole.
inline size_t encodeMarksChunk(uint16_t fileCrc, uint16_t offset, uint16_t total, const uint8_t* data, size_t n,
                               uint8_t* out) {
  uint8_t p[MAX_PAYLOAD];
  if (n > MARKS_CHUNK_DATA) return 0;
  put16(p, fileCrc);
  put16(p + 2, offset);
  put16(p + 4, total);
  memcpy(p + MARKS_HEADER_LEN, data, n);
  return encode(Type::Marks, p, MARKS_HEADER_LEN + n, out);
}

// The receiver of a book asks for it a window at a time, from the first byte it does not have yet; a lost frame costs
// one repeated request, and the sender keeps no state between requests.
struct FileRequest {
  uint32_t bookId = 0;  // the sender's book id from its Hello, so a request for another book is ignored
  uint32_t offset = 0;
  uint8_t count = 0;  // 1..FILE_WINDOW
};

inline size_t encodeFileRequest(const FileRequest& r, uint8_t* out) {
  uint8_t p[FILE_REQ_LEN];
  put32(p, r.bookId);
  put32(p + 4, r.offset);
  p[8] = r.count;
  return encode(Type::FileReq, p, sizeof(p), out);
}

inline bool decodeFileRequest(const Frame& f, FileRequest& r) {
  if (f.type != Type::FileReq || f.len != FILE_REQ_LEN || f.payload[8] == 0 || f.payload[8] > FILE_WINDOW) return false;
  r.bookId = get32(f.payload);
  r.offset = get32(f.payload + 4);
  r.count = f.payload[8];
  return true;
}

struct FileChunk {
  uint32_t total = 0;
  uint32_t offset = 0;
  uint8_t len = 0;
  uint8_t data[FILE_CHUNK_DATA] = {};
};

inline size_t encodeFileChunk(uint32_t total, uint32_t offset, const uint8_t* data, size_t n, uint8_t* out) {
  uint8_t p[MAX_PAYLOAD];
  if (n == 0 || n > FILE_CHUNK_DATA) return 0;
  put32(p, total);
  put32(p + 4, offset);
  memcpy(p + FILE_HEADER_LEN, data, n);
  return encode(Type::FileData, p, FILE_HEADER_LEN + n, out);
}

inline bool decodeFileChunk(const Frame& f, FileChunk& c) {
  if (f.type != Type::FileData || f.len <= FILE_HEADER_LEN) return false;
  c.total = get32(f.payload);
  c.offset = get32(f.payload + 4);
  c.len = static_cast<uint8_t>(f.len - FILE_HEADER_LEN);
  if (c.total == 0 || c.offset >= c.total || c.len > c.total - c.offset) return false;
  memcpy(c.data, f.payload + FILE_HEADER_LEN, c.len);
  return true;
}

inline size_t encodeLayout(uint16_t crc, const uint8_t* blob, uint8_t* out) {
  uint8_t p[LAYOUT_LEN];
  put16(p, crc);
  memcpy(p + 2, blob, LAYOUT_BLOB_LEN);
  return encode(Type::Layout, p, sizeof(p), out);
}

inline size_t encodeClose(uint32_t bookId, uint8_t* out) {
  uint8_t p[CLOSE_LEN];
  put32(p, bookId);
  return encode(Type::Close, p, sizeof(p), out);
}

inline bool decodeClose(const Frame& f, uint32_t& bookId) {
  if (f.type != Type::Close || f.len != CLOSE_LEN) return false;
  bookId = get32(f.payload);
  return true;
}

// A place in the book the right unit wants to see (a bookmark or chapter picked there). The left unit owns the position
// and moves to it: the chapter, and the page holding the text offset when there is one, else the page number.
enum class JumpKind : uint8_t {
  Page = 0,      // the chapter's page number
  Offset = 1,    // the page holding this visible text offset
  Fraction = 2,  // this part of the chapter, in millionths (go to percent)
};

struct JumpRequest {
  uint16_t spine = 0;
  uint16_t page = 0;
  JumpKind kind = JumpKind::Page;
  uint32_t value = 0;  // the text offset or the fraction, by kind
};

inline size_t encodeGoto(uint16_t seq, const JumpRequest& j, uint8_t* out) {
  uint8_t p[GOTO_LEN];
  put16(p, seq);
  put16(p + 2, j.spine);
  put16(p + 4, j.page);
  p[6] = static_cast<uint8_t>(j.kind);
  put32(p + 7, j.value);
  return encode(Type::Goto, p, sizeof(p), out);
}

inline bool decodeGoto(const Frame& f, uint16_t& seq, JumpRequest& j) {
  if (f.type != Type::Goto || f.len != GOTO_LEN || f.payload[6] > static_cast<uint8_t>(JumpKind::Fraction))
    return false;
  seq = get16(f.payload);
  j.spine = get16(f.payload + 2);
  j.page = get16(f.payload + 4);
  j.kind = static_cast<JumpKind>(f.payload[6]);
  j.value = get32(f.payload + 7);
  return true;
}

// What the right unit asks the left unit to do. The left unit owns the position, so the right unit's page buttons are
// requests, not page turns.
// ToggleBookmark: toggle the bookmark of the page after the left unit's, the one the right unit shows.
enum class KeyAction : uint8_t { NextPage = 1, PrevPage = 2, ToggleBookmark = 3 };

inline size_t encodeKey(uint16_t seq, KeyAction action, uint8_t* out) {
  uint8_t p[KEY_LEN];
  put16(p, seq);
  p[2] = static_cast<uint8_t>(action);
  return encode(Type::Key, p, sizeof(p), out);
}

inline bool decodeKey(const Frame& f, uint16_t& seq, KeyAction& action) {
  if (f.type != Type::Key || f.len != KEY_LEN) return false;
  if (f.payload[2] != static_cast<uint8_t>(KeyAction::NextPage) &&
      f.payload[2] != static_cast<uint8_t>(KeyAction::PrevPage) &&
      f.payload[2] != static_cast<uint8_t>(KeyAction::ToggleBookmark)) {
    return false;
  }
  seq = get16(f.payload);
  action = static_cast<KeyAction>(f.payload[2]);
  return true;
}

// Why two units cannot pair; a bit mask so the screen can name every cause.
enum IncompatibleReason : uint8_t {
  INCOMPATIBLE_VERSION = 1,
  INCOMPATIBLE_BOOK = 2,
  INCOMPATIBLE_LAYOUT = 4,
  INCOMPATIBLE_ROLE = 8,  // both units chose the same side
};

inline uint8_t incompatibleReasons(const Hello& a, const Hello& b) {
  uint8_t r = 0;
  if (a.version != b.version) r |= INCOMPATIBLE_VERSION;
  if (a.bookId != b.bookId) r |= INCOMPATIBLE_BOOK;
  if (a.layoutHash != b.layoutHash) r |= INCOMPATIBLE_LAYOUT;
  if (a.role == b.role) r |= INCOMPATIBLE_ROLE;
  return r;
}

// --- CrossPoint KO Dual: dual-screen Anki ---------------------------------------------------------------------
// The left unit runs the study session and owns the decision; the right unit shows the answer face of the same
// card from its own copy of the deck (only ids cross the link) and forwards presses. Both units must have the same
// deck: Hello's bookId carries the deck hash while studying, so a different deck shows as INCOMPATIBLE_BOOK.

enum class AnkiFace : uint8_t { Question = 0, Answer = 1 };
enum AnkiCardFlags : uint8_t { ANKI_COMBINED = 1, ANKI_AGAIN_SELECTED = 2, ANKI_GOOD_SELECTED = 4 };

struct AnkiCard {
  uint32_t deckHash = 0;  // verified deck content/index/id fingerprint
  uint64_t cardId = 0;
  int32_t day = 0;  // the study date (days), so both units schedule against the same day
  AnkiFace face = AnkiFace::Question;
  uint8_t flags = 0;
  bool operator==(const AnkiCard& o) const {
    return deckHash == o.deckHash && cardId == o.cardId && day == o.day && face == o.face && flags == o.flags;
  }
};

inline void put64(uint8_t* p, uint64_t v) {
  put32(p, static_cast<uint32_t>(v));
  put32(p + 4, static_cast<uint32_t>(v >> 32));
}
inline uint64_t get64(const uint8_t* p) {
  return static_cast<uint64_t>(get32(p)) | static_cast<uint64_t>(get32(p + 4)) << 32;
}

inline size_t encodeAnkiCard(uint16_t seq, const AnkiCard& c, uint8_t* out) {
  uint8_t p[ANKI_CARD_LEN];
  put16(p, seq);
  put32(p + 2, c.deckHash);
  put64(p + 6, c.cardId);
  put32(p + 14, static_cast<uint32_t>(c.day));
  p[18] = static_cast<uint8_t>(c.face);
  p[19] = c.flags;
  return encode(Type::AnkiCard, p, sizeof(p), out);
}

inline bool decodeAnkiCard(const Frame& f, uint16_t& seq, AnkiCard& c) {
  if (f.type != Type::AnkiCard || f.len != ANKI_CARD_LEN || f.payload[18] > 1 || (f.payload[19] & ~7) ||
      (f.payload[19] & 6) == 6)
    return false;
  seq = get16(f.payload);
  c.deckHash = get32(f.payload + 2);
  c.cardId = get64(f.payload + 6);
  c.day = static_cast<int32_t>(get32(f.payload + 14));
  c.face = static_cast<AnkiFace>(f.payload[18]);
  c.flags = f.payload[19];
  return true;
}

// Presses on the right unit. Again/Good follow the left unit's select-then-confirm rule, so a right press is the
// same as the left one.
enum class AnkiAction : uint8_t { Reveal = 1, Again = 2, Good = 3, NextPage = 4, Back = 5 };

inline size_t encodeAnkiKey(uint16_t seq, AnkiAction action, uint8_t* out, uint16_t cardSeq = 0) {
  uint8_t p[ANKI_KEY_LEN];
  put16(p, seq);
  p[2] = static_cast<uint8_t>(action);
  put16(p + 3, cardSeq);
  return encode(Type::AnkiKey, p, sizeof(p), out);
}

inline bool decodeAnkiKey(const Frame& f, uint16_t& seq, AnkiAction& action, uint16_t* cardSeq = nullptr) {
  if (f.type != Type::AnkiKey || f.len != ANKI_KEY_LEN || f.payload[2] < 1 || f.payload[2] > 5) return false;
  seq = get16(f.payload);
  action = static_cast<AnkiAction>(f.payload[2]);
  if (cardSeq) *cardSeq = get16(f.payload + 3);
  return true;
}

struct AnkiCommit {
  uint32_t deckHash = 0;
  uint8_t flags = 0;  // ANKI_COMBINED, ANKI_COMMIT_RESET, or ANKI_COMMIT_MARKS
  // The left unit's journal entry this state belongs to (0 = none, e.g. a merged result). The right unit then holds
  // the left unit's entries up to it and records that, so a later sync never sends them back to be applied again.
  uint32_t journalSeq = 0;
  uint8_t state[ANKI_STATE_LEN] = {};  // the card's new progress slot, exactly as the left unit wrote it
};
// A commit that carries the end of a journal exchange instead of a card: state[0..3] "X4SM", then the left unit's
// id, the left journal entries the right unit now holds and the right journal entries the left unit applied (u32 LE).
// The right unit stores them as its marks for the left unit before confirming.
constexpr uint8_t ANKI_COMMIT_MARKS = 0x80;
// CrossPoint KO Dual: the left unit has no progress for this card (state bytes 8..15: the card id): the right unit
// drops its own, so it holds what the left unit holds.
constexpr uint8_t ANKI_COMMIT_RESET = 0x40;

inline size_t encodeAnkiCommit(uint16_t seq, const AnkiCommit& c, uint8_t* out) {
  uint8_t p[ANKI_COMMIT_LEN];
  put16(p, seq);
  put32(p + 2, c.deckHash);
  p[6] = c.flags;
  put32(p + 7, c.journalSeq);
  memcpy(p + 11, c.state, ANKI_STATE_LEN);
  return encode(Type::AnkiCommit, p, sizeof(p), out);
}

inline bool decodeAnkiCommit(const Frame& f, uint16_t& seq, AnkiCommit& c) {
  if (f.type != Type::AnkiCommit || f.len != ANKI_COMMIT_LEN || (f.payload[6] & ~(ANKI_COMBINED | ANKI_COMMIT_MARKS | ANKI_COMMIT_RESET)))
    return false;
  seq = get16(f.payload);
  c.deckHash = get32(f.payload + 2);
  c.flags = f.payload[6];
  c.journalSeq = get32(f.payload + 7);
  memcpy(c.state, f.payload + 11, ANKI_STATE_LEN);
  return true;
}

// --- Journal exchange ---
inline size_t encodeJournalReq(uint32_t from, uint8_t count, uint8_t* out) {
  uint8_t p[JOURNAL_REQ_LEN];
  put32(p, from);
  p[4] = count;
  return encode(Type::JournalReq, p, sizeof(p), out);
}

inline bool decodeJournalReq(const Frame& f, uint32_t& from, uint8_t& count) {
  if (f.type != Type::JournalReq || f.len != JOURNAL_REQ_LEN || !f.payload[4] || f.payload[4] > JOURNAL_WINDOW)
    return false;
  from = get32(f.payload);
  count = f.payload[4];
  return from != 0;
}

inline size_t encodeJournalData(uint32_t seq, const uint8_t* entry, uint8_t* out) {
  uint8_t p[JOURNAL_DATA_LEN];
  put32(p, seq);
  memcpy(p + 4, entry, JOURNAL_ENTRY_LEN);
  return encode(Type::JournalData, p, sizeof(p), out);
}

inline bool decodeJournalData(const Frame& f, uint32_t& seq, uint8_t* entry) {
  if (f.type != Type::JournalData || f.len != JOURNAL_DATA_LEN) return false;
  seq = get32(f.payload);
  memcpy(entry, f.payload + 4, JOURNAL_ENTRY_LEN);
  return seq != 0;
}

inline size_t encodeJournalEnd(uint32_t total, uint8_t* out) {
  uint8_t p[4];
  put32(p, total);
  return encode(Type::JournalEnd, p, sizeof(p), out);
}

inline bool decodeJournalEnd(const Frame& f, uint32_t& total) {
  if (f.type != Type::JournalEnd || f.len != 4) return false;
  total = get32(f.payload);
  return true;
}

// The deck the left unit opened in Anki: the right unit opens the same one (a combined deck is a language, no deck).
struct AnkiOpen {
  uint8_t seq = 0;
  uint32_t deckHash = 0;  // the deck's fingerprint (0 for a combined deck)
  bool combined = false;
  uint8_t language = 0;
};

inline size_t encodeAnkiOpen(const AnkiOpen& o, uint8_t* out) {
  uint8_t p[ANKI_OPEN_LEN];
  p[0] = o.seq;
  put32(p + 1, o.deckHash);
  p[5] = o.combined ? 1 : 0;
  p[6] = o.language;
  return encode(Type::AnkiOpen, p, sizeof(p), out);
}

inline bool decodeAnkiOpen(const Frame& f, AnkiOpen& o) {
  if (f.type != Type::AnkiOpen || f.len != ANKI_OPEN_LEN || f.payload[5] > 1) return false;
  o.seq = f.payload[0];
  o.deckHash = get32(f.payload + 1);
  o.combined = f.payload[5] != 0;
  o.language = f.payload[6];
  return true;
}

}  // namespace unitlink
