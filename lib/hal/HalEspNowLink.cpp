#if defined(UNITLINK_ESPNOW) && defined(ARDUINO_ARCH_ESP32)
#include "HalEspNowLink.h"

#include <Arduino.h>
#include <HalPowerManager.h>
#include <Logging.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>

#include <atomic>
#include <cstdlib>
#include <cstring>

namespace {
constexpr const char* TAG = "ESPNOW";
const uint8_t BROADCAST[ESP_NOW_ETH_ALEN] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// Shared with the Wi-Fi task (receive/send callbacks); guarded by rxLock.
portMUX_TYPE rxLock = portMUX_INITIALIZER_UNLOCKED;
uint8_t* rxRing = nullptr;
size_t rxSize = HalEspNowLink::RX_RING_BYTES;  // of the current ring
size_t rxHead = 0;
size_t rxTail = 0;
uint8_t peerMac[ESP_NOW_ETH_ALEN] = {};
bool peerIsLocked = false;
uint8_t senderMac[ESP_NOW_ETH_ALEN] = {};
bool haveSender = false;
uint8_t refusedMac[ESP_NOW_ETH_ALEN] = {};  // last sender refused because another peer is locked (diagnostics)
bool haveRefused = false;
int rssiNow = 0;
std::atomic<uint32_t> rssiAtMs{0};
std::atomic<uint32_t> rssiSeq{0};
std::atomic<int32_t> sendsInFlight{0};
std::atomic<bool> radioBroken{false};

std::atomic<bool> running{false};
std::atomic<uint32_t> sentBytes{0};
std::atomic<uint32_t> receivedBytes{0};
std::atomic<uint32_t> dropped{0};
std::atomic<uint32_t> sendFails{0};
const char* errorStep = "";
uint32_t refusedInARow = 0;  // esp_now_send() errors since the last accepted send (main task only)
esp_err_t lastRefusal = ESP_OK;
constexpr uint32_t REFUSED_BEFORE_RESTART = 10;

// Runs on the Wi-Fi task. A packet that does not fit whole is dropped (the session resends), never cut in two.
void onReceive(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  if (len <= 0 || info == nullptr || info->src_addr == nullptr) return;
  bool accepted = false;
  portENTER_CRITICAL(&rxLock);
  if (rxRing != nullptr && (!peerIsLocked || memcmp(info->src_addr, peerMac, ESP_NOW_ETH_ALEN) == 0)) {
    const size_t used = (rxHead + rxSize - rxTail) % rxSize;
    if (static_cast<size_t>(len) < rxSize - used) {
      for (int i = 0; i < len; i++) {
        rxRing[rxHead] = data[i];
        rxHead = (rxHead + 1) % rxSize;
      }
      if (!peerIsLocked) {
        memcpy(senderMac, info->src_addr, ESP_NOW_ETH_ALEN);
        haveSender = true;
      }
      if (info->rx_ctrl != nullptr) rssiNow = info->rx_ctrl->rssi;
      accepted = true;
      rssiAtMs = millis();
      rssiSeq++;
    }
  } else if (rxRing != nullptr) {
    memcpy(refusedMac, info->src_addr, ESP_NOW_ETH_ALEN);
    haveRefused = true;
  }
  portEXIT_CRITICAL(&rxLock);
  if (accepted) {
    receivedBytes += static_cast<uint32_t>(len);
  } else {
    dropped++;
  }
}

void onSent(const esp_now_send_info_t*, esp_now_send_status_t status) {
  if (sendsInFlight > 0) sendsInFlight--;
  // Broadcasts report success once on air; unicasts only after the peer's MAC-level acknowledgement.
  if (status != ESP_NOW_SEND_SUCCESS) sendFails++;
}

bool addPeer(const uint8_t* mac) {
  if (esp_now_is_peer_exist(mac)) return true;
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, mac, ESP_NOW_ETH_ALEN);
  peer.channel = 0;  // whatever channel the radio is on
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = false;
  return esp_now_add_peer(&peer) == ESP_OK;
}

void freeRing() {
  portENTER_CRITICAL(&rxLock);
  uint8_t* ring = rxRing;
  rxRing = nullptr;
  rxHead = rxTail = 0;
  portEXIT_CRITICAL(&rxLock);
  free(ring);
}

// Undoes whatever begin() got through, in reverse order. Each call is harmless if its step never ran.
void teardown(bool nowUp, bool wifiStarted, bool wifiInited) {
  if (nowUp) esp_now_deinit();
  if (wifiStarted) esp_wifi_stop();
  if (wifiInited) esp_wifi_deinit();
  freeRing();
  powerManager.setRadioOn(false);
}
}  // namespace

bool HalEspNowLink::begin(uint8_t channel, size_t ringBytes) {
  if (running) return true;
  errorStep = "";
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    errorStep = "arduino wifi is on";
    LOG_ERR(TAG, "Not started: %s", errorStep);
    return false;
  }
  if (ringBytes < 256) ringBytes = 256;  // a frame of the largest kind must always fit
  uint8_t* ring = static_cast<uint8_t*>(malloc(ringBytes));
  if (ring == nullptr) {
    errorStep = "rx ring alloc";
    LOG_ERR(TAG, "Not started: %s (%u bytes)", errorStep, static_cast<unsigned>(ringBytes));
    return false;
  }
  portENTER_CRITICAL(&rxLock);
  rxRing = ring;
  rxSize = ringBytes;
  rxHead = rxTail = 0;
  haveSender = false;
  rssiNow = 0;
  portEXIT_CRITICAL(&rxLock);
  sentBytes = 0;
  receivedBytes = 0;
  dropped = 0;
  sendFails = 0;
  rssiSeq = 0;
  sendsInFlight = 0;
  radioBroken = false;
  refusedInARow = 0;
  lastRefusal = ESP_OK;

  // Before the driver comes up: at the X4's 10 MHz power-saving clock it does not work.
  powerManager.setRadioOn(true);
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  esp_err_t err = esp_wifi_init(&cfg);
  if (err != ESP_OK) {
    errorStep = "esp_wifi_init";
    LOG_ERR(TAG, "Not started: %s = %d", errorStep, static_cast<int>(err));
    teardown(false, false, false);
    return false;
  }
  esp_wifi_set_storage(WIFI_STORAGE_RAM);  // never write link state into the Wi-Fi NVS
  if ((err = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK || (err = esp_wifi_start()) != ESP_OK) {
    errorStep = "esp_wifi_set_mode/start";
    LOG_ERR(TAG, "Not started: %s = %d", errorStep, static_cast<int>(err));
    teardown(false, true, true);
    return false;
  }
  if ((err = esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE)) != ESP_OK) {
    errorStep = "esp_wifi_set_channel";
    LOG_ERR(TAG, "Not started: %s(%u) = %d", errorStep, channel, static_cast<int>(err));
    teardown(false, true, true);
    return false;
  }
  if ((err = esp_now_init()) != ESP_OK) {
    errorStep = "esp_now_init";
    LOG_ERR(TAG, "Not started: %s = %d", errorStep, static_cast<int>(err));
    teardown(false, true, true);
    return false;
  }
  esp_now_register_recv_cb(onReceive);
  esp_now_register_send_cb(onSent);
  if (!addPeer(BROADCAST) || (peerIsLocked && !addPeer(peerMac))) {
    errorStep = "esp_now_add_peer";
    LOG_ERR(TAG, "Not started: %s", errorStep);
    teardown(true, true, true);
    return false;
  }
  running = true;
  LOG_INF(TAG, "Started on channel %u, %s, free heap %u", channel, peerIsLocked ? "peer locked" : "broadcast",
          static_cast<unsigned>(ESP.getFreeHeap()));
  return true;
}

void HalEspNowLink::end() {
  if (!running) return;
  running = false;
  esp_now_unregister_recv_cb();
  esp_now_unregister_send_cb();
  teardown(true, true, true);
  LOG_INF(TAG, "Stopped, free heap %u", static_cast<unsigned>(ESP.getFreeHeap()));
}

bool HalEspNowLink::active() const { return running; }

void HalEspNowLink::lockPeer(const uint8_t* mac) {
  if (mac == nullptr) return;
  portENTER_CRITICAL(&rxLock);
  memcpy(peerMac, mac, ESP_NOW_ETH_ALEN);
  peerIsLocked = true;
  portEXIT_CRITICAL(&rxLock);
  if (running && !addPeer(mac)) LOG_ERR(TAG, "Could not add the locked peer; write() retries");
}

void HalEspNowLink::unlockPeer() {
  portENTER_CRITICAL(&rxLock);
  peerIsLocked = false;
  haveSender = false;
  portEXIT_CRITICAL(&rxLock);
}

bool HalEspNowLink::peerLocked() const { return peerIsLocked; }

bool HalEspNowLink::lastSender(uint8_t* out) const {
  bool have = false;
  portENTER_CRITICAL(&rxLock);
  if (haveSender && out != nullptr) {
    memcpy(out, senderMac, ESP_NOW_ETH_ALEN);
    have = true;
  }
  portEXIT_CRITICAL(&rxLock);
  return have;
}

bool HalEspNowLink::lastRefusedSender(uint8_t* out) const {
  bool have = false;
  portENTER_CRITICAL(&rxLock);
  if (haveRefused && out != nullptr) {
    memcpy(out, refusedMac, ESP_NOW_ETH_ALEN);
    have = true;
  }
  portEXIT_CRITICAL(&rxLock);
  return have;
}

bool HalEspNowLink::localMac(uint8_t* out) const {
  return out != nullptr && esp_wifi_get_mac(WIFI_IF_STA, out) == ESP_OK;
}

int HalEspNowLink::lastRssi() const { return rssiNow; }
uint32_t HalEspNowLink::lastRssiAgeMs() const { return rssiNow == 0 ? UINT32_MAX : millis() - rssiAtMs.load(); }
uint32_t HalEspNowLink::rssiSamples() const { return rssiSeq; }
bool HalEspNowLink::radioDown() const { return radioBroken; }
void HalEspNowLink::flush(uint32_t maxMs) {
  const uint32_t start = millis();
  while (running && sendsInFlight > 0 && millis() - start < maxMs) delay(2);
}
uint32_t HalEspNowLink::bytesSent() const { return sentBytes; }
uint32_t HalEspNowLink::bytesReceived() const { return receivedBytes; }
uint32_t HalEspNowLink::packetsDropped() const { return dropped; }
uint32_t HalEspNowLink::sendFailures() const { return sendFails; }
const char* HalEspNowLink::lastError() const { return errorStep; }

size_t HalEspNowLink::write(const uint8_t* data, size_t len) {
  if (!running || data == nullptr || len == 0 || len > ESP_NOW_MAX_DATA_LEN) return 0;
  const uint8_t* to = peerIsLocked ? peerMac : BROADCAST;
  esp_err_t err = esp_now_send(to, data, len);
  if (err == ESP_ERR_ESPNOW_NOT_FOUND && peerIsLocked && addPeer(peerMac)) err = esp_now_send(to, data, len);
  if (err != ESP_OK) {
    sendFails++;
    if (err == ESP_ERR_ESPNOW_NOT_INIT || err == ESP_ERR_ESPNOW_IF) radioBroken = true;
    // CrossPoint KO Dual: seen on an X4 right after waking from sleep: every send refused at once (nothing sent,
    // nothing heard) while the radio still counted as up, so it was never restarted. Refused sends in a row mean the
    // radio is stuck; restart() then brings it down and up again.
    if (++refusedInARow >= REFUSED_BEFORE_RESTART) radioBroken = true;
    if (err != lastRefusal) {
      lastRefusal = err;
      LOG_ERR(TAG, "Send refused: %s (%d)", esp_err_to_name(err), static_cast<int>(err));
    }
    return 0;
  }
  refusedInARow = 0;
  lastRefusal = ESP_OK;
  sendsInFlight++;
  sentBytes += static_cast<uint32_t>(len);
  return len;
}

int HalEspNowLink::read() {
  int c = -1;
  portENTER_CRITICAL(&rxLock);
  if (rxRing != nullptr && rxTail != rxHead) {
    c = rxRing[rxTail];
    rxTail = (rxTail + 1) % rxSize;
  }
  portEXIT_CRITICAL(&rxLock);
  return c;
}

#endif  // UNITLINK_ESPNOW && ARDUINO_ARCH_ESP32
