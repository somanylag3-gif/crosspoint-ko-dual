#include "UnitLinkService.h"

#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <esp_attr.h>
#include <esp_random.h>
#include <esp_rtc_time.h>
#include <strings.h>

#include <algorithm>
#include <cstring>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "FontManager.h"
#include "SilentRestart.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "components/UITheme.h"
#include "util/BookmarkUtil.h"
#include "util/TouchLock.h"

UnitLinkService& UnitLinkService::get() {
  static UnitLinkService instance;
  return instance;
}

// The same book on both SD cards has the same file name and size; the path may differ.
uint32_t UnitLinkService::bookIdFor(const std::string& epubPath) {
  if (epubPath.empty()) return 0;
  const size_t slash = epubPath.find_last_of('/');
  const char* name = epubPath.c_str() + (slash == std::string::npos ? 0 : slash + 1);
  uint32_t id = unitlink::fnv1a(name, strlen(name));
  HalFile file;
  if (Storage.openFileForRead("LINK", epubPath, file)) {
    const uint32_t size = static_cast<uint32_t>(file.size());
    id = unitlink::fnv1a(&size, sizeof(size), id);
  }
  return id;
}

// Everything that changes where a page break falls, taken from the same spec the reader builds its section cache from.
// The text area is the panel less its bezel insets, the margin and the status bar's reserved height, in the reading
// orientation: all of that is known from the settings and the board, so two units compare it before a book is open
// too (a viewport measured by the reader would be missing on one unit and stale on the other).
uint32_t UnitLinkService::layoutHashFor(const GfxRenderer& renderer) {
  const ReaderRenderSpec spec = SETTINGS.readerRenderSpec(0, 0);
  uint32_t h = unitlink::FNV_OFFSET;
  const auto mix = [&h](const auto& value) { h = unitlink::fnv1a(&value, sizeof(value), h); };
  mix(spec.fontId);
  mix(spec.lineCompression);
  mix(spec.extraParagraphSpacing);
  mix(spec.paragraphIndentSpaces);
  mix(spec.characterSpacing);
  mix(spec.wordSpacingPercent);
  mix(spec.paragraphAlignment);
  mix(spec.hyphenationEnabled);
  mix(spec.embeddedStyle);
  mix(spec.imageRendering);
  mix(spec.focusReadingEnabled);
  mix(spec.paragraphIndent);
  mix(spec.characterWrap);
  // The text area. The panel's size whatever the orientation the screen is drawn in at the moment (home is portrait).
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  const auto panelLong = static_cast<uint16_t>(std::max(screenW, screenH));
  const auto panelShort = static_cast<uint16_t>(std::min(screenW, screenH));
  mix(panelLong);
  mix(panelShort);
  mix(SETTINGS.orientation);
  const BoardConfig::ViewableInsets insets = GfxRenderer::viewableInsets();
  mix(insets.top);
  mix(insets.right);
  mix(insets.bottom);
  mix(insets.left);
  // The status bar's reserved height: whether its text lane shows, the progress bar and the theme's spacing.
  const auto bar = SETTINGS.statusBarSpec();
  const uint8_t textLane = bar.textLaneVisible(true) ? 1 : 0;
  mix(textLane);
  mix(bar.progressBarHeightPx);
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int32_t barSpacing[] = {metrics.statusBarVerticalMargin, metrics.progressBarMarginTop};
  mix(barSpacing);
  mix(SETTINGS.screenMargin);
  // Korean CrossPoint reads with the font file named here (fontId is the same for every SD font): its name counts.
  {
    const char* slash = strrchr(SETTINGS.customFontPath, '/');
    const char* name = slash ? slash + 1 : SETTINGS.customFontPath;
    h = unitlink::fnv1a(name, strlen(name), h);
  }
  // The release, not the build label: the X4 and X4 Pro link builds carry different board suffixes
  // ("-x4link" / "-x4pro-link") but paginate alike, and must link.
#ifdef KO_DUAL_LAYOUT_VERSION
  constexpr const char* rules = KO_DUAL_LAYOUT_VERSION;
#else
  constexpr const char* rules = CROSSPOINT_VERSION;
#endif
  return unitlink::fnv1a(rules, strlen(rules), h);
}

namespace {
bool parseMac(const std::string& hex, uint8_t* mac) {
  if (hex.size() != 12) return false;
  for (int i = 0; i < 6; i++) {
    char* end = nullptr;
    const std::string byte = hex.substr(i * 2, 2);
    const long v = strtol(byte.c_str(), &end, 16);
    if (end == byte.c_str() || *end != '\0') return false;
    mac[i] = static_cast<uint8_t>(v);
  }
  return true;
}
}  // namespace

bool UnitLinkService::start(unitlink::Role role, GfxRenderer& renderer, bool remember) {
  if (!link.begin(role)) return false;
  owner = true;
  gfx = &renderer;
  droppedAtLastCheck = 0;  // the radio counts from zero again
  if (remember && !APP_STATE.linkPeer.empty()) {
    // A pairing started from the Link screen is a new pairing, not the saved one.
    APP_STATE.linkPeer.clear();
    link.unlockPeer();
  } else if (!remember) {
    uint8_t mac[6];
    if (parseMac(APP_STATE.linkPeer, mac)) link.lockPeer(mac);
  }
  if (remember) {
    APP_STATE.linkSide = role == unitlink::Role::Left ? 1 : 2;
    APP_STATE.saveToFile();
  }
  unitlink::Config config;
  config.role = role;
  config.bookId = 0;
  config.layoutHash = layoutHashFor(renderer);
  config.display = currentDisplay();
  config.board = BoardConfig::isX4Pro()                           ? unitlink::BOARD_X4_PRO
                 : BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX4 ? unitlink::BOARD_X4
                                                                 : unitlink::BOARD_UNKNOWN;
  config.sessionToken = esp_random() | 1u;  // the peer tells a restart of this unit from a link that only dropped
  announcedLayoutHash = config.layoutHash;
  session.start(config, millis());
  traceLink(remember ? "started (new pairing)" : "started (saved pairing)");
  return true;
}

void UnitLinkService::startFromSavedSide(GfxRenderer& renderer) {
  if (!HalLink::isSupported() || running() || APP_STATE.linkSide == 0) return;
  start(APP_STATE.linkSide == 1 ? unitlink::Role::Left : unitlink::Role::Right, renderer, false);
}

void UnitLinkService::announceSleep() {
  if (!running() || peerAskedSleep) return;
  const auto status = session.status();
  if (status != unitlink::Status::Linked && status != unitlink::Status::Lost) return;
  session.sendSleep();
  link.flush();
}

bool UnitLinkService::takePeerSleep() {
  if (peerAskedSleep || !running()) return false;
  if (!session.takeSleepRequest()) return false;
  peerAskedSleep = true;
  return true;
}

void UnitLinkService::setBook(const std::string& epubPath, const GfxRenderer& renderer) {
  if (!running()) return;
  if (epubPath.empty() && currentBookId != 0) session.sendClose(currentBookId, millis());  // Home: the peer leaves too
  server.cancel();  // the open file belongs to the book that was open
  if (serveFile.isOpen()) serveFile.close();
  currentBookId = bookIdFor(epubPath);
  currentBookPath = epubPath;
  textSettingsApplied = false;     // a book that opens now is laid out with the settings already in place
  marksDirty = !epubPath.empty();  // a newly paired right unit gets the left unit's bookmarks
  session.setBookPath(epubPath);
  syncLayout(renderer);
}

void UnitLinkService::refreshLayout(const GfxRenderer& renderer) {
  if (running()) syncLayout(renderer);
}

// The one-byte settings that decide where a page breaks, then the SD font path, then the status bar and the
// orientation (they decide how much of the screen the text gets).
namespace {
constexpr size_t BLOB_FONT_AT = 15;
constexpr size_t BLOB_AREA_AT = BLOB_FONT_AT + sizeof(CrossPointSettings::customFontPath);

void settingsToBlob(uint8_t* out) {
  const uint8_t fields[] = {SETTINGS.fontFamily,
                            SETTINGS.fontPointSize,
                            SETTINGS.paragraphIndent,
                            SETTINGS.lineSpacing,
                            SETTINGS.paragraphAlignment,
                            SETTINGS.extraParagraphSpacing,
                            SETTINGS.paragraphIndentSpaces,
                            SETTINGS.wordSpacing,
                            SETTINGS.characterSpacing,
                            SETTINGS.hyphenationEnabled,
                            SETTINGS.embeddedStyle,
                            SETTINGS.imageRendering,
                            SETTINGS.focusReadingEnabled,
                            SETTINGS.screenMargin,
                            SETTINGS.characterWrap};
  const uint8_t area[] = {SETTINGS.statusBarChapterPageCount,
                          SETTINGS.statusBarBookProgressPercentage,
                          SETTINGS.statusBarProgressBar,
                          SETTINGS.statusBarProgressBarThickness,
                          SETTINGS.statusBarTitle,
                          SETTINGS.statusBarBattery,
                          SETTINGS.statusBarClock,
                          SETTINGS.orientation};
  static_assert(sizeof(fields) == BLOB_FONT_AT);
  static_assert(BLOB_AREA_AT + sizeof(area) == unitlink::LAYOUT_BLOB_LEN);
  memcpy(out, fields, sizeof(fields));
  memcpy(out + BLOB_FONT_AT, SETTINGS.customFontPath, sizeof(SETTINGS.customFontPath));
  memcpy(out + BLOB_AREA_AT, area, sizeof(area));
}

bool blobToSettings(const uint8_t* in) {
  // The reader font is a file on this unit's SD card: one it does not have cannot be adopted (built-in: empty path).
  char fontPath[sizeof(SETTINGS.customFontPath)];
  memcpy(fontPath, in + BLOB_FONT_AT, sizeof(fontPath));
  fontPath[sizeof(fontPath) - 1] = '\0';
  if (fontPath[0] != '\0' && !Storage.exists(fontPath)) {
    LOG_ERR("LINK", "The other unit's reader font is not on this SD card: %s", fontPath);
    return false;
  }
  if (in[0] >= CrossPointSettings::FONT_FAMILY_COUNT || in[2] > 1 || in[14] > 1 ||
      in[3] >= CrossPointSettings::LINE_COMPRESSION_COUNT || in[4] >= CrossPointSettings::PARAGRAPH_ALIGNMENT_COUNT ||
      in[11] >= CrossPointSettings::IMAGE_RENDERING_COUNT) {
    return false;
  }
  const uint8_t* area = in + BLOB_AREA_AT;
  if (area[0] > 1 || area[1] > 1 || area[2] >= CrossPointSettings::STATUS_BAR_PROGRESS_BAR_COUNT ||
      area[3] >= CrossPointSettings::STATUS_BAR_PROGRESS_BAR_THICKNESS_COUNT ||
      area[4] >= CrossPointSettings::STATUS_BAR_TITLE_COUNT || area[5] > 1 ||
      area[6] >= CrossPointSettings::STATUS_BAR_CLOCK_MODE_COUNT || area[7] >= CrossPointSettings::ORIENTATION_COUNT) {
    return false;
  }
  SETTINGS.fontFamily = in[0];
  SETTINGS.fontPointSize = in[1];
  SETTINGS.paragraphIndent = in[2];
  SETTINGS.lineSpacing = in[3];
  SETTINGS.paragraphAlignment = in[4];
  SETTINGS.extraParagraphSpacing = in[5];
  SETTINGS.paragraphIndentSpaces = in[6];
  SETTINGS.wordSpacing = in[7];
  SETTINGS.characterSpacing = in[8];
  SETTINGS.hyphenationEnabled = in[9];
  SETTINGS.embeddedStyle = in[10];
  SETTINGS.imageRendering = in[11];
  SETTINGS.focusReadingEnabled = in[12];
  SETTINGS.screenMargin = in[13];
  SETTINGS.characterWrap = in[14];
  memcpy(SETTINGS.customFontPath, in + BLOB_FONT_AT, sizeof(SETTINGS.customFontPath));
  SETTINGS.customFontPath[sizeof(SETTINGS.customFontPath) - 1] = '\0';
  SETTINGS.statusBarChapterPageCount = area[0];
  SETTINGS.statusBarBookProgressPercentage = area[1];
  SETTINGS.statusBarProgressBar = area[2];
  SETTINGS.statusBarProgressBarThickness = area[3];
  SETTINGS.statusBarTitle = area[4];
  SETTINGS.statusBarBattery = area[5];
  SETTINGS.statusBarClock = area[6];
  SETTINGS.orientation = area[7];  // the reader turns the screen when it picks up the change
  return true;
}
}  // namespace

// A layout hash that moved without the other unit's settings having been adopted is a change made on this unit: the
// other unit adopts it.
void UnitLinkService::syncLayout(const GfxRenderer& renderer) {
  const uint32_t hash = layoutHashFor(renderer);
  if (hash != announcedLayoutHash) {
    uint8_t blob[unitlink::LAYOUT_BLOB_LEN];
    settingsToBlob(blob);
    session.publishLayout(blob, millis());
    announcedLayoutHash = hash;
  }
  session.setIdentity(currentBookId, hash, millis());
}

void UnitLinkService::applyRemoteLayout(const uint8_t* blob) {
  {
    // The render task reads these settings and draws with the reader font: swap both while it is not drawing (a font
    // removed under a page being drawn is a use-after-free).
    RenderLock lock;
    if (!blobToSettings(blob)) {
      LOG_ERR("LINK", "Text settings from the other unit are out of range");
      return;
    }
    if (gfx) reloadCustomReaderFont();  // the font id in the layout hash needs the SD font loaded
  }
  SETTINGS.saveToFile();
  if (gfx) {
    announcedLayoutHash = layoutHashFor(*gfx);
    session.setIdentity(currentBookId, announcedLayoutHash, millis());
  }
  textSettingsApplied = true;
  LOG_INF("LINK", "Text settings adopted from the other unit");
}

// Radio build: the other unit lying against this one (a closed case) shows as a very strong signal, about -10 dBm
// against -40 when the case is open. Closing the case locks touch, opening it unlocks.
void UnitLinkService::watchCase(unsigned long now) {
  constexpr int CLOSED_DBM = -14;
  constexpr int OPEN_DBM = -17;
  constexpr unsigned long SETTLE_OPEN_MS =
      1500;  // closing locks as soon as two packets agree: the screens touch at once
  constexpr unsigned long HOLD_AFTER_CHANGE_MS =
      8000;  // after a change the lock is not released again at once (no flapping); closing is never held
  constexpr uint32_t FRESH_MS = 3000;
  if (!caseKnown) {  // a lock kept from before sleep counts as "case closed": the first reading may open it
    caseKnown = true;
    caseClosed = touchlock::locked();
  }
  const int rssi = link.lastRssi();
  if (!SETTINGS.caseAutoLock || rssi == 0 || link.lastRssiAgeMs() > FRESH_MS) {
    caseSinceMs = 0;
    signalAverage = 0;  // an old reading must not weigh on the first ones after the link comes back
    return;
  }
  if (session.role() != unitlink::Role::Left) return;  // one unit decides; the other follows the lock and the light
  if (link.rssiSamples() != lastRssiSample) {          // one step per packet, not per loop pass
    lastRssiSample = link.rssiSamples();
    signalAverage = signalAverage == 0 ? rssi : (signalAverage + rssi) / 2;
  }
  if (signalAverage == 0) return;  // no packet since the average was cleared: 0 dBm would read as "case closed"
  const bool wantClosed = caseClosed ? signalAverage > OPEN_DBM : signalAverage >= CLOSED_DBM;
  if (!wantClosed && lastCaseChangeMs != 0 && now - lastCaseChangeMs < HOLD_AFTER_CHANGE_MS) {
    caseSinceMs = 0;
    return;
  }
  if (wantClosed == caseClosed) {
    caseSinceMs = 0;
    return;
  }
  if (caseSinceMs == 0) caseSinceMs = now;
  if (!wantClosed && now - caseSinceMs < SETTLE_OPEN_MS) return;
  caseSinceMs = 0;
  lastCaseChangeMs = now;
  caseClosed = wantClosed;
  LOG_INF("LINK", "Case %s (signal %d dBm)", caseClosed ? "closed" : "open", signalAverage);
  touchlock::set(caseClosed);
  // Closed, the units face each other: the light would only shine into the other screen. Back on when the case opens
  // (the other unit's change arrives the same way if it saw the case change later).
  if (Frontlight.present()) {
    if (caseClosed && Frontlight.isOn()) {
      lightOffByCase = true;
      Frontlight.setOn(false);
    } else if (!caseClosed && lightOffByCase) {
      lightOffByCase = false;
      Frontlight.setOn(true);
    } else {
      return;
    }
    SETTINGS.frontlightOn =
        (Frontlight.isOn() || lightOffByCase) ? 1 : 0;  // asleep in a closed case: light back on at wake
    lightSaveDueMs = now + 1000;
    session.setDisplay(currentDisplay(), now);
  }
}

unitlink::DisplayState UnitLinkService::currentDisplay() const {
  unitlink::DisplayState d;
  d.night = SETTINGS.screenInverted != 0;
  d.textAa = SETTINGS.textAntiAliasing != 0;
  d.locked = touchlock::locked();
  if (Frontlight.present()) {
    d.lightOn = Frontlight.isOn();
    d.brightness = std::min<uint8_t>(Frontlight.brightness(), 100);
    d.warmth = Frontlight.hasColorTemperature() ? std::min<uint8_t>(Frontlight.warmth(), 100) : 0;
  }
  return d;
}

void UnitLinkService::applyDisplay(const unitlink::DisplayState& target, uint8_t parts, unsigned long now) {
  // The other unit saw the case close or open before this one did: the light follows the lock, and this unit must
  // remember (or give back) the light it lost, whatever its own signal reading says.
  const bool lightWasOn = Frontlight.present() && Frontlight.isOn();
  const bool lockChanged = (parts & unitlink::DISPLAY_LOCK) != 0 && target.locked != touchlock::locked();
  if (lockChanged && target.locked && (parts & unitlink::DISPLAY_LIGHT) && lightWasOn && !target.lightOn) {
    lightOffByCase = true;
  }
  if (parts & unitlink::DISPLAY_LOCK) touchlock::set(target.locked);
  if ((parts & unitlink::DISPLAY_NIGHT) && (SETTINGS.screenInverted != 0) != target.night) {
    {
      RenderLock lock;  // not in the middle of a page being drawn
      SETTINGS.screenInverted = target.night ? 1 : 0;
    }
    SETTINGS.saveToFile();
    nightApplied = true;
    activityManager.requestUpdate();
    LOG_INF("LINK", "Night mode %s, as on the other unit", target.night ? "on" : "off");
  }
  if ((parts & unitlink::DISPLAY_AA) && (SETTINGS.textAntiAliasing != 0) != target.textAa) {
    {
      RenderLock lock;  // not in the middle of a page being drawn
      SETTINGS.textAntiAliasing = target.textAa ? 1 : 0;
    }
    SETTINGS.saveToFile();
    nightApplied = true;  // the reader draws the page again without its stale snapshot
    activityManager.requestUpdate();
    LOG_INF("LINK", "Text anti-aliasing %s, as on the other unit", target.textAa ? "on" : "off");
  }
  if ((parts & unitlink::DISPLAY_LIGHT) && Frontlight.present()) {
    Frontlight.setBrightness(target.brightness);
    if (Frontlight.hasColorTemperature()) Frontlight.setWarmth(target.warmth);
    Frontlight.setOn(target.lightOn);
    SETTINGS.frontlightBrightness = target.brightness;
    if (Frontlight.hasColorTemperature()) SETTINGS.frontlightWarmth = target.warmth;
    SETTINGS.frontlightOn = (target.lightOn || lightOffByCase) ? 1 : 0;
    lightSaveDueMs = now + 1000;
  }
  if (lockChanged && !target.locked && lightOffByCase && Frontlight.present()) {
    lightOffByCase = false;
    Frontlight.setOn(true);
    SETTINGS.frontlightOn = 1;
    lightSaveDueMs = now + 1000;
  }
  session.setDisplay(currentDisplay(), now);
}

bool UnitLinkService::takeNightApplied() {
  const bool applied = nightApplied;
  nightApplied = false;
  return applied;
}

bool UnitLinkService::takeTextSettingsApplied() {
  const bool applied = textSettingsApplied;
  textSettingsApplied = false;
  return applied;
}

void UnitLinkService::tick() {
  if (!running() || ending) return;
  const unsigned long now = millis();
  session.update(now);
  if (const uint8_t key = static_cast<uint8_t>(session.status()) | (session.incompatibleReasons() << 3);
      key != loggedStatusKey) {
    loggedStatusKey = key;
    LOG_INF("LINK", "Status %d, reasons 0x%02x, rx %u B, tx %u B", static_cast<int>(session.status()),
            session.incompatibleReasons(), static_cast<unsigned>(link.bytesReceived()),
            static_cast<unsigned>(link.bytesSent()));
    traceLink("status changed");
  }
  // CrossPoint KO Dual: what the link is doing, every 10 s, so a pair that stopped talking can be read from the log.
  constexpr unsigned long DIAG_MS = 10000;
  if (now - diagAtMs >= DIAG_MS) {
    diagAtMs = now;
    LOG_INF("LINK", "Diag: status %d reasons 0x%02x lock %s heard %lus ago rx %u tx %u dropped %u fails %u down %d",
            static_cast<int>(session.status()), session.incompatibleReasons(),
            link.peerLocked() ? APP_STATE.linkPeer.c_str() : "-",
            static_cast<unsigned long>((now - session.lastHeardMs()) / 1000),
            static_cast<unsigned>(link.bytesReceived()), static_cast<unsigned>(link.bytesSent()),
            static_cast<unsigned>(link.packetsDropped()), static_cast<unsigned>(link.sendFailures()),
            link.radioDown() ? 1 : 0);
    if (session.status() != unitlink::Status::Linked && now - unlinkedTraceMs >= 60000) {
      unlinkedTraceMs = now;
      traceLink("not linked");
    }
  }
  // Locked to an address that no longer answers while other packets keep arriving (a unit that was swapped, or a lock
  // saved from an earlier pairing): drop the lock, so the unit that is calling now becomes the partner.
  {
    constexpr unsigned long STALE_LOCK_MS = 15000;
    const bool silent = session.status() != unitlink::Status::Linked && now - session.lastHeardMs() >= STALE_LOCK_MS;
    const uint32_t dropped = link.packetsDropped();
    if (link.peerLocked() && silent && dropped > droppedAtLastCheck + 5) {
      LOG_INF("LINK", "Locked peer %s silent, others calling: lock released", APP_STATE.linkPeer.c_str());
      traceLink("lock released (locked peer silent, another calling)");
      link.unlockPeer();
      APP_STATE.linkPeer.clear();
      APP_STATE.saveToFile();  // the next partner found is locked and saved again below
    }
    if (!silent || !link.peerLocked()) droppedAtLastCheck = dropped;
  }
  // Text settings changed anywhere (Settings, not only the reader menu): a moved layout hash makes the peer check
  // again, before a book is open too.
  if (gfx && now - layoutCheckMs >= 1000) {
    layoutCheckMs = now;
    syncLayout(*gfx);
  }
  // CrossPoint KO Dual: say once whom this unit linked with ("linked with X4 Pro").
  if (!linkAnnounced && session.status() == unitlink::Status::Linked) announceLink();
  if (announceClearAtMs && now >= announceClearAtMs) {
    announceClearAtMs = 0;
    activityManager.requestUpdate();  // the screen draws over the popup
  }
  if (const uint8_t key = statusKey(); key != pendingKey) {
    pendingKey = key;
    pendingKeySince = now;
  } else if (now - pendingKeySince >= STATUS_SETTLE_MS) {
    settledKey = key;
  }
  // Radio: the first unit that links is the partner; from then on only it is heard and answered. A unit that agrees on
  // everything but the book (or the text settings) counts too: the book transfer and the settings offer need the
  // partner locked, and they are what makes such a pair link.
  const bool partnerFound =
      session.status() == unitlink::Status::Linked ||
      (session.status() == unitlink::Status::Incompatible && session.peerBook() != 0 &&
       (session.incompatibleReasons() & ~(unitlink::INCOMPATIBLE_BOOK | unitlink::INCOMPATIBLE_LAYOUT)) == 0);
  if (partnerFound && !link.peerLocked()) {
    uint8_t mac[6];
    if (link.lastSender(mac)) {
      link.lockPeer(mac);
      char hex[13];
      snprintf(hex, sizeof(hex), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
      APP_STATE.linkPeer = hex;
      APP_STATE.saveToFile();
      LOG_INF("LINK", "Locked to peer %s", hex);
      traceLink("locked to peer");
    }
  }
  // Nobody answers: set the receiver up again every few seconds, in case the cable was joined with the lines noisy.
  constexpr unsigned long DEAF_MS = 4000;
  const auto status = session.status();
  if ((status == unitlink::Status::Pairing || status == unitlink::Status::Lost) &&
      (now - session.lastHeardMs() >= DEAF_MS || link.radioDown()) && now - lastUartRestartMs >= DEAF_MS) {
    lastUartRestartMs = now;
    if (link.radioDown()) traceLink("radio restart (radio down or sends refused)");
    link.restart();
  }
  // CrossPoint KO Dual: a radio that went deaf without counting as down (seen after waking from sleep, on either unit)
  // is taken down and up again too, at growing intervals (10 s, then up to a minute) so a partner that is simply off
  // does not keep the radio cycling.
  if (status == unitlink::Status::Linked) {
    deafRestartAfterMs = 10000;
  } else if (now - session.lastHeardMs() >= deafRestartAfterMs && now - lastDeafRestartMs >= deafRestartAfterMs &&
             !link.radioDown()) {
    lastDeafRestartMs = now;
    LOG_INF("LINK", "Nothing heard for %lus: restarting the radio", (now - session.lastHeardMs()) / 1000);
    traceLink("radio restart (nothing heard)");
    link.restart(/*evenIfUp=*/true);
    deafRestartAfterMs = std::min<unsigned long>(deafRestartAfterMs * 2, 60000);
  }
  // Night mode and the frontlight follow the other unit; a change made here goes the other way. While a slider is
  // dragged the state moves continuously, so local changes are sent at most every DISPLAY_SEND_MS.
  // CrossPoint KO Dual: the last unit changed wins. While a slider moves here, the other unit sends back values it took
  // from this one a moment ago; applying them would pull the slider back (and the units could end up apart). So
  // remote night/light values are dropped for LOCAL_WINS_MS after a local change; the other unit adopts this one's
  // final value from the Hello that carries it, and its echo of that value changes nothing here.
  constexpr unsigned long DISPLAY_SEND_MS = 150;
  constexpr unsigned long LOCAL_WINS_MS = 800;
  {
    const unitlink::DisplayState local = currentDisplay();
    if (local != session.display()) {
      if (localDisplayChangeMs == 0 || now - localDisplayChangeMs >= LOCAL_WINS_MS) localDisplayParts = 0;
      localDisplayParts |= unitlink::displayDiff(local, session.display()) & ~unitlink::DISPLAY_LOCK;
      localDisplayChangeMs = now;
      displayReconcileDue = true;
      if (now - lastDisplaySendMs >= DISPLAY_SEND_MS) {
        lastDisplaySendMs = now;
        session.setDisplay(local, now);
      }
    }
  }
  unitlink::DisplayState remoteDisplay;
  uint8_t remoteParts = 0;
  if (session.takeDisplay(remoteDisplay, &remoteParts)) {
    // Only the parts changed here are held back; the case lock is not a user change and always follows.
    if (localDisplayChangeMs != 0 && now - localDisplayChangeMs < LOCAL_WINS_MS) remoteParts &= ~localDisplayParts;
    if (remoteParts) applyDisplay(remoteDisplay, remoteParts, now);
  }
  // The window has closed. A part both units changed at once may still differ: the left unit's value wins, so the right
  // unit adopts it (the left unit has already sent it; heartbeats would never offer it again).
  if (displayReconcileDue && now - localDisplayChangeMs >= LOCAL_WINS_MS) {
    displayReconcileDue = false;
    unitlink::DisplayState peer;
    if (session.role() == unitlink::Role::Right && session.peerDisplayState(peer)) {
      const uint8_t differ = unitlink::displayDiff(peer, currentDisplay()) & localDisplayParts;
      if (differ) applyDisplay(peer, differ, now);
    }
    localDisplayParts = 0;
  }
  watchCase(now);
  if (lightSaveDueMs != 0 && now >= lightSaveDueMs) {  // not on every step of a slider
    lightSaveDueMs = 0;
    SETTINGS.saveToFile();
  }

  // The study's goodbye cannot end this link: an End names the session it ends (UnitLinkSession, Type::End). A time
  // window after Anki used to stand in for that and swallowed a real end pressed right after leaving Anki.
  if (session.takeEndRequest()) {
    LOG_INF("LINK", "The other unit ended the link");
    endAndRestart(/*tellPeer=*/false);
    return;
  }
  if (session.takeClose() && currentBookId != 0) {
    LOG_INF("LINK", "The other unit left the book");
    activityManager.goHome();
  }

  tickReceive(now);
  tickServe();

  std::string path;
  if (session.takeBookRequest(path) && !receiving) openRequestedBook(path);
  unitlink::AnkiOpen ankiOpen;
  if (session.takeAnkiOpen(ankiOpen)) {
    LOG_INF("LINK", "Following the other unit into Anki");
    activityManager.goToAnki(ankiOpen.deckHash, ankiOpen.combined, ankiOpen.language);
    return;
  }

  uint8_t blob[unitlink::LAYOUT_BLOB_LEN];
  if (session.takeLayout(blob)) applyRemoteLayout(blob);
  // Units that only disagree about the text settings and have not sorted it out themselves: the left unit's win.
  if (session.role() == unitlink::Role::Left && status == unitlink::Status::Incompatible &&
      session.incompatibleReasons() == unitlink::INCOMPATIBLE_LAYOUT && !session.layoutUnconfirmed()) {
    constexpr unsigned long OFFER_AFTER_MS = 3000;
    if (layoutMismatchSinceMs == 0) {
      layoutMismatchSinceMs = now;
    } else if (now - layoutMismatchSinceMs >= OFFER_AFTER_MS) {
      layoutMismatchSinceMs = now;
      settingsToBlob(blob);
      session.publishLayout(blob, now);
    }
  } else {
    layoutMismatchSinceMs = 0;
  }

  if (session.role() == unitlink::Role::Left) {
    // A right unit that has just started has none of the bookmarks, whatever it was sent before.
    if (session.peerFreshCount() != lastPeerFresh) {
      lastPeerFresh = session.peerFreshCount();
      marksDirty = true;
    }
    if (marksDirty && status == unitlink::Status::Linked && !currentBookPath.empty() &&
        (marksRetryAtMs == 0 || now >= marksRetryAtMs)) {
      marksDirty = !sendBookmarks();
      marksRetryAtMs = marksDirty ? now + 5000 : 0;
    }
  } else if (std::string json; session.takeMarks(json)) {
    applyBookmarks(json);
  }
}

void UnitLinkService::bookmarksSaved(const std::string& epubPath) {
  if (running() && session.role() == unitlink::Role::Left && epubPath == currentBookPath) marksDirty = true;
}

namespace {
constexpr uint32_t SYNC_JUMP_MAGIC = 0x4B4F4A50;
RTC_NOINIT_ATTR uint32_t syncJumpMagic;
RTC_NOINIT_ATTR unitlink::JumpRequest syncJump;
}  // namespace

void UnitLinkService::keepSyncJump(const unitlink::JumpRequest& jump) {
  syncJump = jump;
  syncJumpMagic = SYNC_JUMP_MAGIC;
}

bool UnitLinkService::takeSyncJump(unitlink::JumpRequest& jump) {
  if (syncJumpMagic != SYNC_JUMP_MAGIC) return false;
  syncJumpMagic = 0;
  jump = syncJump;
  return true;
}

bool UnitLinkService::takeBookmarksUpdated() {
  const bool updated = marksUpdated;
  marksUpdated = false;
  return updated;
}

// The right unit gets the file as it is on this card; with no file yet it gets an empty list, so bookmarks removed here
// disappear there too.
bool UnitLinkService::sendBookmarks() {
  static constexpr char EMPTY_LIST[] = "{\"bookmarks\":[]}";
  const std::string path = BookmarkUtil::getBookmarkPath(currentBookPath);
  std::string json;
  if (!Storage.exists(path.c_str())) {
    json = EMPTY_LIST;  // no file: the right unit's list goes too
  } else if (!Storage.readFileToString("LINK", path, unitlink::MARKS_MAX_TOTAL, json)) {
    // Too large, out of memory or an SD error: an empty list would delete the right unit's bookmarks.
    LOG_ERR("LINK", "Bookmark file not read; the right unit keeps its copy (retry)");
    return false;
  }
  if (!session.publishMarks(json, millis())) {
    LOG_ERR("LINK", "Bookmark file not sent (%u bytes)", (unsigned)json.size());
  }
  return true;
}

// Written through a temporary file so a cut cable or a power loss cannot leave half a list behind.
void UnitLinkService::applyBookmarks(const std::string& json) {
  if (currentBookPath.empty()) return;
  const std::string path = BookmarkUtil::getBookmarkPath(currentBookPath);
  std::string current;
  if (Storage.readFileToString("LINK", path, unitlink::MARKS_MAX_TOTAL, current) && current == json) return;
  Storage.mkdir(BookmarkUtil::getBookmarksDir().c_str());
  const std::string tmp = path + ".tmp";
  if (!Storage.writeFile(tmp.c_str(), String(json.c_str())) || !Storage.replaceFile(tmp.c_str(), path.c_str())) {
    LOG_ERR("LINK", "Could not store the left unit's bookmarks");
    return;
  }
  LOG_INF("LINK", "Bookmarks copied from the left unit (%u bytes)", (unsigned)json.size());
  marksUpdated = true;
}

// The left unit has a book open that this unit does not: open the same file (the books are copied to both SD cards).
// The request repeats until this unit's Hello shows the book, so one try per path every few seconds is enough, and a
// missing file is not retried in a loop.
void UnitLinkService::openRequestedBook(const std::string& path) {
  constexpr unsigned long RETRY_MS = 8000;
  if (path == lastRequestedPath && millis() - lastRequestMs < RETRY_MS) return;
  lastRequestedPath = path;
  lastRequestMs = millis();
  if (bookIdFor(path) == currentBookId) return;
  if (!Storage.exists(path.c_str())) {
    if (!startReceive(path)) LOG_ERR("LINK", "The other unit's book is not on this SD card: %s", path.c_str());
    return;
  }
  LOG_INF("LINK", "Opening the left unit's book: %s", path.c_str());
  activityManager.goToReader(path);
}

bool UnitLinkService::pairedSide(unitlink::Role& role) {
  if (!HalLink::isSupported() || APP_STATE.linkSide == 0) return false;
  role = APP_STATE.linkSide == 1 ? unitlink::Role::Left : unitlink::Role::Right;
  return true;
}

void UnitLinkService::sendAnkiOpen(const uint32_t deckHash, const bool combined, const uint8_t language) {
  if (!running() || session.status() != unitlink::Status::Linked) return;
  unitlink::AnkiOpen open;
  open.seq = ++ankiOpenSeq;
  open.deckHash = deckHash;
  open.combined = combined;
  open.language = language;
  for (int i = 0; i < 3; i++) {
    session.sendAnkiOpen(open);
    link.flush();
    delay(30);
  }
  LOG_INF("LINK", "Other unit asked to follow into Anki");
}

bool UnitLinkService::suspendForAnki() {
  if (!running() || ending) return false;
  server.cancel();
  if (serveFile.isOpen()) serveFile.close();
  session.stop();
  link.end();
  owner = false;
  currentBookId = 0;
  currentBookPath.clear();
  suspended = true;
  LOG_INF("LINK", "Reading link paused for Anki");
  return true;
}

void UnitLinkService::resumeAfterAnki(GfxRenderer& renderer) {
  if (!suspended) return;
  suspended = false;
  unitlink::Role role;
  if (!pairedSide(role)) return;
  if (start(role, renderer, false)) {
    LOG_INF("LINK", "Reading link resumed after Anki");
  } else {
    LOG_ERR("LINK", "Reading link could not resume after Anki");
  }
}

namespace {
constexpr uint32_t END_TRACE_MAGIC = 0x454E4454;
RTC_NOINIT_ATTR uint32_t endTraceMagic;
constexpr const char* END_TRACE_PATH = "/.crosspoint/linkend.log";
}  // namespace

void UnitLinkService::traceEnd(const char* step) {
  std::string text;
  Storage.readFileToString("LINK", END_TRACE_PATH, 4096, text);
  if (text.size() > 3000) text.erase(0, text.size() - 2000);  // keep the latest ends
  char line[64];
  snprintf(line, sizeof(line), "%llu %s\n", static_cast<unsigned long long>(esp_rtc_get_time_us() / 1000), step);
  text += line;
  Storage.writeFile(END_TRACE_PATH, String(text.c_str()));
  LOG_INF("LINK", "End trace: %s", line);
}

namespace {
constexpr const char* LINK_LOG_PATH = "/.crosspoint/linklog.txt";
constexpr const char* LINK_LOG_OLD_PATH = "/.crosspoint/linklog.old.txt";
constexpr size_t LINK_LOG_MAX = 16 * 1024;  // then it becomes linklog.old.txt and a new file starts

void formatMac(const uint8_t* mac, char* out) {
  snprintf(out, 13, "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}
}  // namespace

// CrossPoint KO Dual: one line per link event on the card, so a unit without a serial log (X4 Pro) can be checked over
// USB after the fact. Written on status changes, radio restarts, lock changes and every minute while not linked.
void UnitLinkService::traceLink(const char* why) {
  const unsigned long now = millis();
  char lock[13] = "-", self[13] = "-", refused[13] = "-";
  uint8_t mac[6];
  if (link.peerLocked()) snprintf(lock, sizeof(lock), "%s", APP_STATE.linkPeer.c_str());
  if (link.localMac(mac)) formatMac(mac, self);
  if (link.lastRefusedSender(mac)) formatMac(mac, refused);
  char line[200];
  const int len = snprintf(line, sizeof(line),
                           "%llu up%lus %s: status %d reasons 0x%02x self %s lock %s heard %lus ago rx %u tx %u "
                           "dropped %u fails %u down %d refused-from %s\n",
                           static_cast<unsigned long long>(esp_rtc_get_time_us() / 1000), now / 1000, why,
                           static_cast<int>(session.status()), session.incompatibleReasons(), self, lock,
                           (now - session.lastHeardMs()) / 1000, static_cast<unsigned>(link.bytesReceived()),
                           static_cast<unsigned>(link.bytesSent()), static_cast<unsigned>(link.packetsDropped()),
                           static_cast<unsigned>(link.sendFailures()), link.radioDown() ? 1 : 0, refused);
  if (len <= 0) return;
  HalFile file = Storage.open(LINK_LOG_PATH, O_RDWR | O_CREAT);
  if (!file) return;
  if (file.size() > LINK_LOG_MAX) {
    file.close();
    Storage.remove(LINK_LOG_OLD_PATH);
    Storage.rename(LINK_LOG_PATH, LINK_LOG_OLD_PATH);
    file = Storage.open(LINK_LOG_PATH, O_RDWR | O_CREAT);
    if (!file) return;
  }
  if (file.seek(file.size())) file.write(reinterpret_cast<const uint8_t*>(line), std::min<size_t>(len, sizeof(line) - 1));
  file.close();
}

void UnitLinkService::traceBoot(const char* step, const bool last) {
  if (endTraceMagic != END_TRACE_MAGIC) return;
  traceEnd(step);
  if (last) endTraceMagic = 0;
}

void UnitLinkService::endAndRestart(bool tellPeer) {
  if (ending) return;
  ending = true;
  traceEnd(tellPeer ? "end: pressed here" : "end: asked by the other unit");
  endTraceMagic = END_TRACE_MAGIC;
  const auto status = session.status();
  if (tellPeer && (status == unitlink::Status::Linked || status == unitlink::Status::Lost)) {
    // The peer ends its link too. Nothing confirms this, so it goes out three times before this unit restarts.
    for (int i = 0; i < 3; i++) {
      session.sendEnd();
      link.flush();
      delay(30);
    }
  }
  traceEnd("end: told the other unit");
  APP_STATE.linkSide = 0;  // USB only comes back if the link does not start again at boot
  APP_STATE.linkPeer.clear();
  link.unlockPeer();
  APP_STATE.saveToFile();
  session.stop();
  traceEnd("end: restarting");
  // No link.end(): the restart below takes the radio down with everything else. Taking it down by hand first (Wi-Fi
  // stop and deinit) sometimes kept the left unit frozen for a long while before it came back.
  owner = false;
  silentRestartSkippingShutdown();  // home, where the pairing is started and ended
}

void UnitLinkService::announceLink() {
  linkAnnounced = true;
  if (!gfx) return;
  StrId text = StrId::STR_LINK_WITH_UNIT;
  if (session.peerBoard() == unitlink::BOARD_X4) text = StrId::STR_LINK_WITH_X4;
  if (session.peerBoard() == unitlink::BOARD_X4_PRO) text = StrId::STR_LINK_WITH_X4_PRO;
  LOG_INF("LINK", "Linked with %s", I18N.get(text));
  {
    RenderLock lock;
    GUI.drawPopup(*gfx, I18N.get(text));
  }
  announceClearAtMs = millis() + 2500;
}

bool UnitLinkService::blocksWifi(GfxRenderer& renderer) {
  if (!get().running()) return false;
  LOG_INF("LINK", "Wi-Fi refused while the link runs");
  {
    RenderLock lock;
    GUI.drawPopup(renderer, tr(STR_LINK_WIFI_BLOCKED));
  }
  delay(2500);
  return true;
}

StrId UnitLinkService::statusMessage() const {
  switch (session.status()) {
    case unitlink::Status::Linked:
      return StrId::STR_LINK_LINKED;
    case unitlink::Status::Lost:
      return StrId::STR_LINK_LOST;
    case unitlink::Status::Incompatible: {
      const uint8_t reasons = session.incompatibleReasons();
      if (sending() && reasons == unitlink::INCOMPATIBLE_BOOK) return StrId::STR_LINK_SENDING;
      if (reasons & unitlink::INCOMPATIBLE_ROLE) return StrId::STR_LINK_SAME_SIDE;
      if (reasons & unitlink::INCOMPATIBLE_VERSION) return StrId::STR_LINK_DIFFERENT_VERSION;
      if (reasons & unitlink::INCOMPATIBLE_BOOK) return StrId::STR_LINK_DIFFERENT_BOOK;
      return StrId::STR_LINK_DIFFERENT_LAYOUT;
    }
    case unitlink::Status::Idle:
    case unitlink::Status::Pairing:
      break;
  }
  return StrId::STR_LINK_PAIRING;
}

// ---- Book transfer ----------------------------------------------------------------------------------------------

namespace {
constexpr unsigned long RECEIVE_RETRY_MS = 60000;  // after a failed transfer of a path

bool endsWithEpub(const std::string& path) {
  if (path.size() < 6) return false;
  const std::string tail = path.substr(path.size() - 5);
  return strcasecmp(tail.c_str(), ".epub") == 0;
}
}  // namespace

// What a paired unit may make this unit write: an absolute .epub path without "..", empty parts or control characters.
bool UnitLinkService::receivablePath(const std::string& path) {
  if (path.empty() || path.size() > 180 || path[0] != '/' || !endsWithEpub(path)) return false;
  for (char c : path) {
    if (static_cast<unsigned char>(c) < 0x20 || c == '\\' || c == ':') return false;
  }
  if (path.find("//") != std::string::npos || path.find("/../") != std::string::npos) return false;
  const size_t slash = path.find_last_of('/');
  return path.compare(slash + 1, std::string::npos, "..") != 0 && path.size() > slash + 6;  // a name, not just ".epub"
}

class UnitLinkService::FileSink : public unitlink::Sink {
 public:
  explicit FileSink(HalFile& f) : file(f) {}
  bool write(const uint8_t* data, size_t n) override { return file.write(data, n) == n; }

 private:
  HalFile& file;
};

class UnitLinkService::FileSource : public unitlink::Source {
 public:
  FileSource(HalFile& f, const std::string& p) : file(f), path(p) {}
  // Opened when the first request names this book, so an idle link holds no file.
  uint32_t size() override {
    if (!file.isOpen() && !Storage.openFileForRead("LINK", path, file)) return 0;
    return static_cast<uint32_t>(file.size());
  }
  bool read(uint32_t offset, uint8_t* out, size_t n) override {
    return file.seekSet(offset) && file.read(out, n) == static_cast<int>(n);
  }

 private:
  HalFile& file;
  const std::string& path;
};

bool UnitLinkService::startReceive(const std::string& path) {
  if (receiving || !receivablePath(path)) return false;
  // Only the unit that was paired on purpose may send a file, and only when the two units agree on everything else.
  const uint8_t reasons = session.incompatibleReasons();
  if (!link.peerLocked() || session.peerBook() == 0 ||
      (reasons & (unitlink::INCOMPATIBLE_VERSION | unitlink::INCOMPATIBLE_ROLE))) {
    return false;
  }
  if (path == failedReceivePath && millis() - failedReceiveMs < RECEIVE_RETRY_MS) return false;
  const std::string part = path + ".part";
  const size_t slash = path.find_last_of('/');
  if (slash > 0) Storage.ensureDirectoryExists(path.substr(0, slash).c_str());
  if (!Storage.openFileForWrite("LINK", part, receiveFile)) {
    LOG_ERR("LINK", "Cannot create %s", part.c_str());
    return false;
  }
  receiving = true;
  receivePath = path;
  receiveStartMs = millis();
  receiveShownPercent = -1;
  receiver.begin(session, millis());
  LOG_INF("LINK", "Receiving %s from the other unit", path.c_str());
  showReceiveProgress();
  return true;
}

void UnitLinkService::abortReceive(bool failed) {
  if (receiveFile.isOpen()) receiveFile.close();
  Storage.remove((receivePath + ".part").c_str());
  if (failed) {
    failedReceivePath = receivePath;
    failedReceiveMs = millis();
    LOG_ERR("LINK", "Book transfer failed: %s", receivePath.c_str());
    if (gfx) {
      RenderLock lock;
      GUI.drawPopup(*gfx, tr(STR_LINK_RECEIVE_FAILED));
    }
  }
  receiving = false;
  receivePath.clear();
}

void UnitLinkService::finishReceive() {
  receiveFile.close();
  const std::string path = receivePath;
  const std::string part = path + ".part";
  if (Storage.exists(path.c_str()) || !Storage.rename(part.c_str(), path.c_str())) {
    abortReceive(true);
    return;
  }
  receiving = false;
  receivePath.clear();
  // The same name and size give the same book id on both units; anything else means the copy is not the book.
  if (bookIdFor(path) != session.peerBook()) {
    LOG_ERR("LINK", "Received book does not match the other unit's");
    Storage.remove(path.c_str());
    failedReceivePath = path;
    failedReceiveMs = millis();
    return;
  }
  const unsigned long ms = std::max(1ul, millis() - receiveStartMs);
  LOG_INF("LINK", "Received %s: %u bytes in %lu ms (%lu KB/s)", path.c_str(), static_cast<unsigned>(receiver.total()),
          ms, static_cast<unsigned long>(receiver.total()) / ms);
  lastRequestedPath = path;
  lastRequestMs = millis();
  activityManager.goToReader(path);
}

// A popup at the start and then at every tenth: each one is a panel refresh, so no more often than that.
void UnitLinkService::showReceiveProgress() {
  if (!receiving || !gfx) return;
  const int tenth = receivePercent() / 10;
  if (tenth == receiveShownPercent) return;
  receiveShownPercent = tenth;
  const std::string text = std::string(tr(STR_LINK_RECEIVING)) + " " + std::to_string(tenth * 10) + "%";
  RenderLock lock;
  GUI.drawPopup(*gfx, text.c_str());
}

void UnitLinkService::tickReceive(unsigned long now) {
  if (!receiving) return;
  if (session.status() == unitlink::Status::Idle) {
    abortReceive(true);
    return;
  }
  showReceiveProgress();
  FileSink sink(receiveFile);
  switch (receiver.update(session, sink, now)) {
    case unitlink::BookReceiver::State::Done:
      finishReceive();
      break;
    case unitlink::BookReceiver::State::Failed:
      abortReceive(true);
      break;
    default:
      break;
  }
}

// The unit that has the book open serves it. Requests name the book by its id; any other is ignored.
void UnitLinkService::tickServe() {
  if (currentBookId == 0 || currentBookPath.empty() || !link.peerLocked()) {
    server.cancel();
    return;
  }
  FileSource source(serveFile, currentBookPath);
  const unsigned long now = millis();
  if (server.update(session, source, currentBookId)) serveLastMs = now;
  if (!server.busy() && serveFile.isOpen() && now - serveLastMs >= SEND_SHOWN_MS) serveFile.close();
}
