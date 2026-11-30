#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace anki {
// Borrowed scan scratch, never authoritative progress. False positives trigger normal reads.
class ProgressFilter {
 public:
  static constexpr size_t BYTES = 4096;
  explicit ProgressFilter(uint8_t* storage) : bits(storage) { std::memset(bits, 0, BYTES); }

  void add(uint64_t id) { probe(id, true); }
  bool mayContain(uint64_t id) { return probe(id, false); }
  void disable() { std::memset(bits, 0xff, BYTES); }

  static bool fileId(const char* name, uint64_t& id) {
    const size_t length = std::strlen(name);
    if (length < 5 || length > 24 || name[length - 4] != '.' || (name[length - 3] != 'b' && name[length - 3] != 'B') ||
        (name[length - 2] != 'i' && name[length - 2] != 'I') || (name[length - 1] != 'n' && name[length - 1] != 'N'))
      return false;
    id = 0;
    for (size_t i = 0; i < length - 4; ++i) {
      if (name[i] < '0' || name[i] > '9') return false;
      const uint64_t digit = name[i] - '0';
      if (id > (UINT64_MAX - digit) / 10) return false;
      id = id * 10 + digit;
    }
    return id != 0;
  }

 private:
  uint8_t* bits;
  static uint32_t mix(uint32_t value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
  }
  bool probe(uint64_t id, bool insert) {
    uint32_t hash = mix(uint32_t(id));
    const uint32_t step = mix(uint32_t(id >> 32) ^ 0x9e3779b9u) | 1u;
    bool present = true;
    for (int i = 0; i < 4; ++i, hash += step) {
      const uint32_t bit = hash & (BYTES * 8 - 1);
      const uint8_t mask = uint8_t(1u << (bit & 7));
      if (insert)
        bits[bit >> 3] |= mask;
      else if (!(bits[bit >> 3] & mask))
        present = false;
    }
    return present;
  }
};
}  // namespace anki
