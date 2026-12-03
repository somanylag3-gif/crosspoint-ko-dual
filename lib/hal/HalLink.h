#pragma once
// CrossPoint KO Dual: the reader link's view of the radio, with the interface of crosspoint-diptyx lib/hal/HalLink.h
// (MIT, CrossPoint Reader organization) so its UnitLinkService ports unchanged. Here the link is always ESP-NOW
// (HalEspNowLink), on the X4 and the X4 Pro alike, and only in builds with -DUNITLINK_ESPNOW=1; elsewhere every call
// is a no-op and isSupported() is false. The radio leaves USB alone, so a link can end without a restart.
#include <UnitLinkSession.h>

#include <cstddef>
#include <cstdint>

class HalLink : public unitlink::Port {
 public:
  static bool isSupported();

  // Starts the radio (receive ring of HalEspNowLink::RX_RING_BYTES). False if unsupported, already active or the radio
  // does not start.
  bool begin(unitlink::Role role);
  void end();
  bool active() const;
  // Brings the radio back after it was taken down under the link. evenIfUp: also when it still counts as up (it has
  // gone deaf: after a wake from sleep the radio was seen to stop receiving while every send still went out).
  void restart(bool evenIfUp = false);
  // Waits until everything written has been sent (before the unit goes to sleep).
  void flush();

  uint32_t bytesSent() const;
  uint32_t bytesReceived() const;

  void lockPeer(const uint8_t* mac);
  void unlockPeer();
  bool peerLocked() const;
  bool lastSender(uint8_t* out) const;
  bool lastRefusedSender(uint8_t* out) const;  // refused for not being the locked peer (diagnostics)
  bool localMac(uint8_t* out) const;
  bool radioDown() const;
  int lastRssi() const;
  uint32_t lastRssiAgeMs() const;
  uint32_t rssiSamples() const;
  // Packets refused (another sender while a peer is locked, or no room) and sends that failed: for the diagnostics log.
  uint32_t packetsDropped() const;
  uint32_t sendFailures() const;

  size_t write(const uint8_t* data, size_t len) override;
  int read() override;
};
