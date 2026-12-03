#include "HalLink.h"

#if defined(UNITLINK_ESPNOW) && defined(ARDUINO_ARCH_ESP32)
#include "HalEspNowLink.h"

namespace {
HalEspNowLink radio;
}

bool HalLink::isSupported() { return true; }
bool HalLink::begin(unitlink::Role) { return !radio.active() && radio.begin(); }
void HalLink::end() {
  radio.flush();
  radio.end();
}
bool HalLink::active() const { return radio.active(); }
void HalLink::restart(const bool evenIfUp) {
  if (!radio.active() || (!radio.radioDown() && !evenIfUp)) return;
  radio.end();
  radio.begin();
}
void HalLink::flush() { radio.flush(); }
uint32_t HalLink::bytesSent() const { return radio.bytesSent(); }
uint32_t HalLink::bytesReceived() const { return radio.bytesReceived(); }
void HalLink::lockPeer(const uint8_t* mac) { radio.lockPeer(mac); }
void HalLink::unlockPeer() { radio.unlockPeer(); }
bool HalLink::peerLocked() const { return radio.peerLocked(); }
bool HalLink::lastSender(uint8_t* out) const { return radio.lastSender(out); }
bool HalLink::lastRefusedSender(uint8_t* out) const { return radio.lastRefusedSender(out); }
bool HalLink::localMac(uint8_t* out) const { return radio.localMac(out); }
bool HalLink::radioDown() const { return radio.radioDown(); }
int HalLink::lastRssi() const { return radio.lastRssi(); }
uint32_t HalLink::lastRssiAgeMs() const { return radio.lastRssiAgeMs(); }
uint32_t HalLink::rssiSamples() const { return radio.rssiSamples(); }
uint32_t HalLink::packetsDropped() const { return radio.packetsDropped(); }
uint32_t HalLink::sendFailures() const { return radio.sendFailures(); }
size_t HalLink::write(const uint8_t* data, size_t len) { return radio.write(data, len); }
int HalLink::read() { return radio.read(); }

#else

bool HalLink::isSupported() { return false; }
bool HalLink::begin(unitlink::Role) { return false; }
void HalLink::end() {}
bool HalLink::active() const { return false; }
void HalLink::restart(bool) {}
void HalLink::flush() {}
uint32_t HalLink::bytesSent() const { return 0; }
uint32_t HalLink::bytesReceived() const { return 0; }
void HalLink::lockPeer(const uint8_t*) {}
void HalLink::unlockPeer() {}
bool HalLink::peerLocked() const { return false; }
bool HalLink::lastSender(uint8_t*) const { return false; }
bool HalLink::lastRefusedSender(uint8_t*) const { return false; }
bool HalLink::localMac(uint8_t*) const { return false; }
bool HalLink::radioDown() const { return false; }
int HalLink::lastRssi() const { return 0; }
uint32_t HalLink::lastRssiAgeMs() const { return UINT32_MAX; }
uint32_t HalLink::rssiSamples() const { return 0; }
uint32_t HalLink::packetsDropped() const { return 0; }
uint32_t HalLink::sendFailures() const { return 0; }
size_t HalLink::write(const uint8_t*, size_t) { return 0; }
int HalLink::read() { return -1; }

#endif
