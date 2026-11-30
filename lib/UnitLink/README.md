# UnitLink

Two-unit link protocol for CrossPoint KO Dual: framing, pairing, page-state sync, key forwarding,
bookmark/layout sync and book-file transfer between a left and a right unit. Pure C++ with no
firmware dependencies; the transport (`unitlink::Port`) is supplied by the caller.

## Origin

Originally copied from
[crosspoint-diptyx](https://github.com/casualducko/crosspoint-diptyx), branch `xteink-link`,
commit `a00b559b` (2026-11-05):

- `lib/UnitLink/{UnitLinkProtocol.h, UnitLinkSession.{h,cpp}, BookTransfer.{h,cpp}}`
- `test/unit_link/*` (host tests, 66 cases)

crosspoint-diptyx is distributed under the MIT License, Copyright (c) 2025 CrossPoint Reader
organization — the same license and copyright as this repository's `LICENSE`.

## Status

- Protocol 8 adds displayed-card context to Anki presses and selected-rating feedback.
  Both devices must run this version; versions 6 and 7 are incompatible.
- `x4-link` and `x4pro-link` use `HalEspNowLink` over ESP-NOW. Anki study owns the
  session/radio while in dual mode. Serial `CMD:LINK_*` remains available outside study.
- Dual Anki sets `Config::ankiStorageAck`: the receiver uses `peekAnkiCommit()` and
  calls `confirmAnkiCommit()` only after validated SD storage. RAM receipt is not durable.
  Other callers retain the default receipt-ACK behavior.
- Host tests cover loss, corruption, stale frames, sequence wrap, input context and delayed
  storage confirmation. `test/anki/run_host_tests.py` also runs two-SD-root integration tests.
- Actual two-device radio/UI operation and peak memory during study require hardware tests.
