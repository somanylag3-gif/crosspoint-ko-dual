#pragma once
// CrossPoint KO Dual: ESP-NOW transport for the two-unit link (lib/UnitLink), for the X4 (ESP32-C3) and the
// X4 Pro (ESP32-S3). Compiled only with -DUNITLINK_ESPNOW=1.
//
// The radio is brought up through plain ESP-IDF calls without esp_netif and without the default event loop:
// on the X4 that costs 33.6 KB of heap, against 53.9 KB through Arduino's WiFi.mode(WIFI_STA), and end() gives all
// but about 1 KB back (docs/ko-dual/heap-x4-2026-11-30.md). Consequences:
// - begin() refuses to start while Arduino Wi-Fi is on (WiFi.getMode() != WIFI_MODE_NULL), and every other Wi-Fi
//   feature must wait until end() has run: they would otherwise share a driver configured for neither.
// - The driver logs "failed to post WiFi event" because there is no event loop; ESP-NOW does not use those events.
//
// Each write() is one ESP-NOW packet (a UnitLink frame is at most 205 bytes; ESP-NOW v1 allows 250). Until a peer is
// locked, packets go out by broadcast and anything heard is accepted; after lockPeer() they go to that address only
// (unicast, with MAC-level acknowledgement and retries) and packets from other addresses are dropped.
// Structure follows crosspoint-diptyx lib/hal/HalLink.cpp (radio build, MIT, CrossPoint Reader organization).

#if defined(UNITLINK_ESPNOW)

#include <UnitLinkSession.h>

#include <cstddef>
#include <cstdint>

class HalEspNowLink : public unitlink::Port {
 public:
  static constexpr uint8_t DEFAULT_CHANNEL = 1;
  // Received bytes wait here until Session::update() reads them. Allocated by begin(), freed by end(). A window of
  // book-file chunks (FILE_WINDOW = 24 frames of up to 205 bytes) must fit while the reader is busy.
  static constexpr size_t RX_RING_BYTES = 6144;
  // Enough for a link that never carries a book (dual Anki: frames of at most 76 bytes, one in flight per kind).
  static constexpr size_t SMALL_RX_RING_BYTES = 2048;

  // Starts the radio on the given channel with a receive ring of `ringBytes`. False if Arduino Wi-Fi is on, the ring
  // cannot be allocated, or any ESP-IDF step fails (everything started so far is torn down again). lastError() names
  // the failed step.
  bool begin(uint8_t channel = DEFAULT_CHANNEL, size_t ringBytes = RX_RING_BYTES);
  void end();
  bool active() const;

  void lockPeer(const uint8_t* mac);
  void unlockPeer();
  bool peerLocked() const;
  // Address of the newest packet heard while no peer was locked.
  bool lastSender(uint8_t* out) const;
  // The last sender whose packet was refused because another peer is locked (for the diagnostics log).
  bool lastRefusedSender(uint8_t* out) const;
  // This unit's station MAC address.
  bool localMac(uint8_t* out) const;

  // Signal strength (dBm) of the newest accepted packet, 0 when none.
  int lastRssi() const;
  // Milliseconds since that packet arrived (UINT32_MAX when none has).
  uint32_t lastRssiAgeMs() const;
  // Counts the packets that set lastRssi(), so a caller can tell a new reading from one it already saw.
  uint32_t rssiSamples() const;
  // The radio was taken down under the link (ESP-NOW reports not initialised); end() + begin() brings it back.
  bool radioDown() const;
  // Waits up to `maxMs` until every packet handed to ESP-NOW has been sent (before deep sleep).
  void flush(uint32_t maxMs = 200);
  uint32_t bytesSent() const;
  uint32_t bytesReceived() const;
  uint32_t packetsDropped() const;  // ring full, wrong sender or oversize
  uint32_t sendFailures() const;    // esp_now_send() errors and failed send callbacks
  const char* lastError() const;

  size_t write(const uint8_t* data, size_t len) override;
  int read() override;
};

#endif  // UNITLINK_ESPNOW
