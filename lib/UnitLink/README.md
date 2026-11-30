# UnitLink

Two-unit link protocol for CrossPoint KO Dual: framing, pairing, page-state sync, key forwarding,
bookmark/layout sync and book-file transfer between a left and a right unit. Pure C++ with no
firmware dependencies; the transport (`unitlink::Port`) is supplied by the caller.

## Origin

Copied unchanged (apart from clang-format include ordering in one test) from
[crosspoint-diptyx](https://github.com/casualducko/crosspoint-diptyx), branch `xteink-link`,
commit `a00b559b` (2026-11-05):

- `lib/UnitLink/{UnitLinkProtocol.h, UnitLinkSession.{h,cpp}, BookTransfer.{h,cpp}}`
- `test/unit_link/*` (host tests, 66 cases)

crosspoint-diptyx is distributed under the MIT License, Copyright (c) 2025 CrossPoint Reader
organization — the same license and copyright as this repository's `LICENSE`.

## Status

- Host tests pass on Windows (zig 0.14.1 clang, GoogleTest 1.17.0): 66/66.
- Not yet wired into the firmware. The Diptyx transport (`lib/hal/HalLink`) uses the X4 Pro pogo
  pads or Arduino `WiFi.mode()`; CrossPoint KO Dual will instead bring up ESP-NOW through plain
  ESP-IDF calls without `esp_netif`/the default event loop, which measured 33.6 KB instead of
  53.9 KB on the X4 (see `docs/ko-dual/heap-x4-2026-11-30.md`).
