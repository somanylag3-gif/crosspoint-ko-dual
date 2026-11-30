#pragma once

#include <cstdint>

namespace anki {
constexpr uint32_t REMOTE_SAVE_RETRY_MS = 1000;

constexpr bool remoteSaveDue(bool failed, uint32_t nowMs, uint32_t failedAtMs) {
  return !failed || uint32_t(nowMs - failedAtMs) >= REMOTE_SAVE_RETRY_MS;
}
}  // namespace anki
