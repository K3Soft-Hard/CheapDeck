#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include <mbedtls/base64.h>

#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include <NimBLEHIDDevice.h>

extern "C" {
  int ble_hs_id_set_rnd(const uint8_t *rnd_addr);
}

#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include <lvgl.h>

/* ============================================================================
 * 1. DISPLAY & TOUCH DRIVER (ESP32-2432S028R CYD - ST7789 + XPT2046)
 * ============================================================================ */
static constexpr int SCREEN_W = 320;
static constexpr int SCREEN_H = 240;
int curScreenW = 320;
int curScreenH = 240;
bool isPortraitMode = false;
static lv_disp_drv_t dispDrv;

class LGFX_CYD : public lgfx::LGFX_Device {
  lgfx::Panel_ST7789 _panel;
  lgfx::Bus_SPI _bus;
  lgfx::Light_PWM _light;
  lgfx::Touch_XPT2046 _touch;

public:
  LGFX_CYD() {
    {
      auto cfg = _bus.config();
      cfg.spi_host = SPI2_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = false;
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = 14;
      cfg.pin_mosi = 13;
      cfg.pin_miso = 12;
      cfg.pin_dc = 2;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs = 15;
      cfg.pin_rst = -1;
      cfg.pin_busy = -1;
      cfg.panel_width = 240;
      cfg.panel_height = 320;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 2;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits = 1;
      cfg.readable = true;
      cfg.invert = false;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = false;
      _panel.config(cfg);
    }
    {
      auto cfg = _light.config();
      cfg.pin_bl = 21;
      cfg.invert = false;
      cfg.freq = 12000;
      cfg.pwm_channel = 7;
      _light.config(cfg);
      _panel.setLight(&_light);
    }
    {
      auto cfg = _touch.config();
      cfg.x_min = 3800;
      cfg.x_max = 240;
      cfg.y_min = 200;
      cfg.y_max = 3800;
      cfg.pin_int = -1;
      cfg.bus_shared = false;
      cfg.offset_rotation = 0;
      cfg.spi_host = SPI3_HOST;
      cfg.freq = 1000000;
      cfg.pin_sclk = 25;
      cfg.pin_mosi = 32;
      cfg.pin_miso = 39;
      cfg.pin_cs = 33;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};

LGFX_CYD tft;

/* ============================================================================
 * 2. MATERIAL YOU COLOR PALETTE
 * ============================================================================ */
static constexpr uint32_t COL_OLED_BG      = 0x000000;
static constexpr uint32_t COL_SURFACE      = 0x131417;
static constexpr uint32_t COL_SURFACE_HIGH = 0x1E2026;
static constexpr uint32_t COL_ACCENT       = 0xA8C7FA;
static constexpr uint32_t COL_ON_ACCENT    = 0x041E49;
static constexpr uint32_t COL_TEXT_PRIMARY = 0xE3E6EC;
static constexpr uint32_t COL_TEXT_MUTED   = 0x9AA0A6;
static constexpr uint32_t COL_DANGER       = 0xF2B8B5;
static constexpr uint32_t COL_ON_DANGER    = 0x601410;
static constexpr uint32_t COL_SUCCESS      = 0xA8DAB5;
static constexpr uint32_t COL_ON_SUCCESS   = 0x0A3818;

/* ============================================================================
 * 3. GLOBAL STATE, IMAGE CACHE & LVGL BUFFERS
 * ============================================================================ */
static lv_disp_draw_buf_t drawBuf;
static lv_color_t buf1[SCREEN_W * 8];

Preferences prefs;
WebServer server(80);
JsonDocument configDoc;

bool isApMode = false;
bool isWifiResetAp = false;
bool localHotspotActive = false;
String customApPass = "";
String apPassword = "";
String wifiSsid = "";
String wifiPass = "";
String wifiSsid2 = "";
String wifiPass2 = "";
String activeWifiSsid = "";

int activeProfileIdx = 0;
int activePageIdx = 0;
int activeBleHost = 0; // 0=BLE1, 1=BLE2, 2=BLE3, 3=None (Wi-Fi/HA/JSON only)
int currentBrightness = 85;
bool autoSleepEnabled = true;
uint32_t sleepTimeoutSec = 60;
bool isAsleep = false;
unsigned long lastActivityMs = 0;

bool bleInitialized = false;
bool bleConnected = false;
bool blePairingActive = false;
bool qsOpen = false;

volatile bool pendingUiReload = false;
volatile int pendingSwipeDir = 0; // -1=left(next), +1=right(prev)
volatile bool pendingStatusRefresh = false;
volatile bool pendingClosePairing = false;
volatile bool pendingShowPairing = false;
volatile bool pendingShowQr = false;
volatile bool pendingShowHotspotModal = false;
volatile bool pendingReboot = false;
volatile bool pendingResetWifi = false;
volatile bool pendingFactoryReset = false;
volatile bool pendingSaveConfig = false;

String pendingCustomQrTitle = "";
String pendingCustomQrPayload = "";
volatile bool pendingShowCustomQr = false;

String pendingColorEntity = "";
String pendingColorTitle = "";
volatile bool pendingShowColorPicker = false;

unsigned long lastWeatherFetch = 0;
unsigned long lastSensorFetch = 0;
unsigned long lastClockTick = 0;
unsigned long lastWifiCheck = 0;
String cachedWeatherText = "--";
String cachedClockText = "--:--";

int16_t touchStartX = 0;
int16_t touchStartY = 0;
bool touchActive = false;
bool swipeConsumed = false;

lv_obj_t *mainScreen = nullptr;
lv_obj_t *statusLabelLeft = nullptr;
lv_obj_t *statusLabelRight = nullptr;
lv_obj_t *qsShade = nullptr;
lv_obj_t *qsProfRow = nullptr;
lv_obj_t *qsCatLbl = nullptr;
bool qsShowPortrait = false;
lv_obj_t *qsWifiBtn = nullptr;
lv_obj_t *qsWifiLbl = nullptr;
lv_obj_t *qsBrightnessValLabel = nullptr;
lv_obj_t *qsSleepBtn = nullptr;
lv_obj_t *qsSleepLbl = nullptr;
lv_obj_t *qsApBtn = nullptr;
lv_obj_t *qsApLbl = nullptr;
lv_obj_t *pairingOverlay = nullptr;
lv_obj_t *qrOverlay = nullptr;
lv_obj_t *hotspotOverlay = nullptr;
lv_obj_t *colorPickerOverlay = nullptr;
lv_obj_t *activeColorWheel = nullptr;
lv_obj_t *resetConfirmOverlay = nullptr;

// Live-updating widget labels (weather, clock, HA sensors, custom JSON)
struct LiveLabelRef {
  lv_obj_t *label;
  String type;
  String entity; // HA entity_id or JSON URL|path|unit
  String prefix;
};
static constexpr int MAX_LIVE_LABELS = 14;
LiveLabelRef liveLabels[MAX_LIVE_LABELS];
int liveLabelCount = 0;

// Per-screen RAM image cache (decoded from LittleFS /imgs/<id>.bin)
struct ScreenImgSlot {
  lv_img_dsc_t dsc;
  uint8_t *buf;
};
static constexpr int MAX_SCREEN_IMGS = 12;
ScreenImgSlot screenImgs[MAX_SCREEN_IMGS];
int screenImgCount = 0;

// Forward declarations (implemented in Part 2)
void buildDashboardUI(lv_scr_load_anim_t animType = LV_SCR_LOAD_ANIM_NONE);
void toggleQuickSettings(bool open);
void showPairingOverlay();
void showWebQrModal();
void showCustomQrModal(const String &title, const String &payload);
void showHotspotModal();
void showColorPickerModal(const String &title, const String &entity);
void showResetWifiConfirm();
void saveConfigToFS();
String generateRandomPassword();
String getEffectiveApPassword();
void updateQsWifiVisual();
void fetchWeather();
void refreshHaSensorsAndJson();
void updateClockString();
void refreshLiveLabels();
extern lv_obj_t *gTimerModal;
extern lv_obj_t *gTimerAlertModal;
extern lv_obj_t *gSleepClockOverlay;
extern lv_obj_t *gSwModal;
extern lv_obj_t *gAlarmModal;
extern lv_obj_t *gAlarmAlertModal;
extern bool autoBrightEnabled;
bool isSleepProfile(int idx);
void enforceSleepBleLock();
void updateBigClockDigits(const String &hhmm);
int getBleDeviceCount();
bool isNoneBleSlot(int slot);
void tickAutoBrightnessLoop();
void tickAlarmsLoop();
void updateAllAlarmTileLabels();
extern int gSleepStage;
extern lv_obj_t *gSleepClockLbl;
extern volatile bool pendingWakeFromSleepClock;
int getEffectiveBrightness();
void tickStopwatchesLoop();

/* ============================================================================
 * 4. UTILITY HELPERS, ICON MAP & LITTLEFS RGB565 IMAGE LOADER
 * ============================================================================ */
String generateRandomPassword() {
  const char charset[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  String p = "";
  for (int i = 0; i < 8; i++) {
    p += charset[esp_random() % (sizeof(charset) - 1)];
  }
  return p;
}

String getEffectiveApPassword() {
  if (customApPass.length() >= 8) return customApPass;
  if (apPassword.length() < 8) apPassword = generateRandomPassword();
  return apPassword;
}

uint32_t parseHexColor(const char *hex, uint32_t fallback) {
  if (!hex || hex[0] == '\0') return fallback;
  if (hex[0] == '#') hex++;
  return (uint32_t)strtoul(hex, nullptr, 16);
}

String sanitizeImgName(const String &raw) {
  String out = "";
  for (size_t i = 0; i < raw.length() && out.length() < 24; i++) {
    char c = raw[i];
    if (isalnum(c) || c == '_' || c == '-') out += c;
  }
  return out;
}

void freeScreenImgs() {
  for (int i = 0; i < screenImgCount; i++) {
    if (screenImgs[i].buf) {
      free(screenImgs[i].buf);
      screenImgs[i].buf = nullptr;
    }
  }
  screenImgCount = 0;
}

const lv_img_dsc_t *loadScreenImg(const String &imgId) {
  if (imgId.isEmpty() || screenImgCount >= MAX_SCREEN_IMGS) return nullptr;
  String safe = sanitizeImgName(imgId);
  if (safe.isEmpty()) return nullptr;
  String path = "/imgs/" + safe + ".bin";
  if (!LittleFS.exists(path)) return nullptr;

  File f = LittleFS.open(path, "r");
  if (!f || f.size() < 6) {
    if (f) f.close();
    return nullptr;
  }
  uint16_t w = 0, h = 0;
  f.read((uint8_t *)&w, 2);
  f.read((uint8_t *)&h, 2);
  size_t dataLen = (size_t)w * (size_t)h * 2;
  // Heap guard: keep at least 26KB free for Wi-Fi/BLE/LVGL stability
  if (w == 0 || h == 0 || dataLen == 0 || dataLen > 24000 ||
      f.size() < dataLen + 4 || ESP.getFreeHeap() < dataLen + 26000) {
    f.close();
    return nullptr;
  }

  uint8_t *buf = (uint8_t *)malloc(dataLen);
  if (!buf) {
    f.close();
    return nullptr;
  }
  f.read(buf, dataLen);
  f.close();

  ScreenImgSlot &slot = screenImgs[screenImgCount++];
  slot.buf = buf;
  memset(&slot.dsc, 0, sizeof(lv_img_dsc_t));
  slot.dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
  slot.dsc.header.always_zero = 0;
  slot.dsc.header.w = w;
  slot.dsc.header.h = h;
  slot.dsc.data_size = dataLen;
  slot.dsc.data = buf;
  return &slot.dsc;
}

bool saveBase64ImgToFS(const String &imgId, uint16_t w, uint16_t h, const String &b64) {
  String safe = sanitizeImgName(imgId);
  if (safe.isEmpty() || w == 0 || h == 0 || b64.isEmpty()) return false;
  size_t expected = (size_t)w * (size_t)h * 2;
  if (expected > 24000) return false;

  uint8_t *raw = (uint8_t *)malloc(expected + 16);
  if (!raw) return false;
  size_t outLen = 0;
  int rc = mbedtls_base64_decode(raw, expected + 16, &outLen,
                                 (const unsigned char *)b64.c_str(), b64.length());
  if (rc != 0 || outLen < expected) {
    free(raw);
    return false;
  }

  if (!LittleFS.exists("/imgs")) LittleFS.mkdir("/imgs");
  File f = LittleFS.open("/imgs/" + safe + ".bin", "w");
  if (!f) {
    free(raw);
    return false;
  }
  f.write((uint8_t *)&w, 2);
  f.write((uint8_t *)&h, 2);
  f.write(raw, expected);
  f.close();
  free(raw);
  return true;
}

const char *resolveLvSymbol(const String &name) {
  if (name == "play")       return LV_SYMBOL_PLAY;
  if (name == "pause")      return LV_SYMBOL_PAUSE;
  if (name == "stop")       return LV_SYMBOL_STOP;
  if (name == "prev")       return LV_SYMBOL_PREV;
  if (name == "next")       return LV_SYMBOL_NEXT;
  if (name == "eject")      return LV_SYMBOL_EJECT;
  if (name == "shuffle")    return LV_SYMBOL_SHUFFLE;
  if (name == "loop")       return LV_SYMBOL_LOOP;
  if (name == "vol_max")    return LV_SYMBOL_VOLUME_MAX;
  if (name == "vol_mid")    return LV_SYMBOL_VOLUME_MID;
  if (name == "mute")       return LV_SYMBOL_MUTE;
  if (name == "audio")      return LV_SYMBOL_AUDIO;
  if (name == "video")      return LV_SYMBOL_VIDEO;
  if (name == "plus")       return LV_SYMBOL_PLUS;
  if (name == "minus")      return LV_SYMBOL_MINUS;
  if (name == "up")         return LV_SYMBOL_UP;
  if (name == "down")       return LV_SYMBOL_DOWN;
  if (name == "left")       return LV_SYMBOL_LEFT;
  if (name == "right")      return LV_SYMBOL_RIGHT;
  if (name == "home")       return LV_SYMBOL_HOME;
  if (name == "settings")   return LV_SYMBOL_SETTINGS;
  if (name == "power")      return LV_SYMBOL_POWER;
  if (name == "refresh")    return LV_SYMBOL_REFRESH;
  if (name == "wifi")       return LV_SYMBOL_WIFI;
  if (name == "bluetooth")  return LV_SYMBOL_BLUETOOTH;
  if (name == "usb")        return LV_SYMBOL_USB;
  if (name == "keyboard")   return LV_SYMBOL_KEYBOARD;
  if (name == "copy")       return LV_SYMBOL_COPY;
  if (name == "paste")      return LV_SYMBOL_PASTE;
  if (name == "cut")        return LV_SYMBOL_CUT;
  if (name == "save")       return LV_SYMBOL_SAVE;
  if (name == "edit")       return LV_SYMBOL_EDIT;
  if (name == "trash")      return LV_SYMBOL_TRASH;
  if (name == "backspace")  return LV_SYMBOL_BACKSPACE;
  if (name == "enter")      return LV_SYMBOL_NEW_LINE;
  if (name == "bell")       return LV_SYMBOL_BELL;
  if (name == "charge")     return LV_SYMBOL_CHARGE;
  if (name == "brightness") return LV_SYMBOL_IMAGE;
  if (name == "eye")        return LV_SYMBOL_EYE_OPEN;
  if (name == "warning")    return LV_SYMBOL_WARNING;
  if (name == "ok")         return LV_SYMBOL_OK;
  if (name == "close")      return LV_SYMBOL_CLOSE;
  if (name == "folder")     return LV_SYMBOL_DIRECTORY;
  if (name == "file")       return LV_SYMBOL_FILE;
  if (name == "mail")       return LV_SYMBOL_ENVELOPE;
  if (name == "call")       return LV_SYMBOL_CALL;
  if (name == "download")   return LV_SYMBOL_DOWNLOAD;
  if (name == "upload")     return LV_SYMBOL_UPLOAD;
  return "";
}

int getBleDeviceCount() {
  if (configDoc["bleCount"].isNull()) return 3;
  return constrain(configDoc["bleCount"].as<int>(), 0, 6);
}

bool isNoneBleSlot(int slot) {
  return slot < 0 || slot >= getBleDeviceCount();
}

String getBleAdvertisedNameForSlot(int slot) {
  if (isNoneBleSlot(slot)) return "CheapDeck 1";
  return "CheapDeck " + String(slot + 1);
}

String getBleDeviceNameForSlot(int slot) {
  int cnt = getBleDeviceCount();
  if (slot < 0 || slot >= cnt) return "None (Wi-Fi)";
  JsonArray names = configDoc["bleNames"];
  if (!names.isNull() && slot < (int)names.size()) {
    String custom = String((const char *)(names[slot] | ""));
    custom.trim();
    if (custom.length() > 0) return custom;
  }
  return "CheapDeck " + String(slot + 1);
}

/* ============================================================================
 * 5. BACKLIGHT & ANIMATED AUTO SCREEN-OFF
 * ============================================================================ */
void applyBacklightPercent(int pct) {
  pct = constrain(pct, 0, 100);
  uint8_t pwm = (pct == 0) ? 0 : (uint8_t)map(pct, 1, 100, 12, 255);
  tft.setBrightness(pwm);
}

void animateBacklight(int fromPct, int toPct, int durationMs = 220) {
  const int steps = 16;
  int stepDelay = max(5, durationMs / steps);
  for (int i = 1; i <= steps; i++) {
    int val = fromPct + ((toPct - fromPct) * i) / steps;
    applyBacklightPercent(val);
    delay(stepDelay);
  }
}

void setScreenBrightness(int pct, bool saveLater = false) {
  if (isSleepProfile(activeProfileIdx)) return;
  currentBrightness = constrain(pct, 10, 100);
  if (!isAsleep) applyBacklightPercent(currentBrightness);
  configDoc["brightness"] = currentBrightness;
  if (qsBrightnessValLabel) {
    String s = String(currentBrightness) + "%";
    lv_label_set_text(qsBrightnessValLabel, s.c_str());
  }
  if (saveLater) pendingSaveConfig = true;
}

void wakeScreenAnimated() {
  if (!isAsleep) return;
  isAsleep = false;
  lastActivityMs = millis();
  animateBacklight(0, currentBrightness, 200);
}

void sleepScreenAnimated() {
  if (isAsleep) return;
  isAsleep = true;
  animateBacklight(currentBrightness, 0, 260);
}

/* ============================================================================
 * 6. BLE HID ENGINE (PER-SLOT STATIC MAC, AUTO-RECONNECT, 4TH "NONE" SLOT,
 *    DUCKYSCRIPT PARSER & OPTIONAL AUTO-PROFILE SWITCH)
 * ============================================================================ */
NimBLEServer *pBleServer = nullptr;
NimBLEHIDDevice *pHid = nullptr;
NimBLECharacteristic *pInputKeyboard = nullptr;
NimBLECharacteristic *pInputMedia = nullptr;
NimBLECharacteristic *pInputCustomConsumer = nullptr;

static const uint8_t HID_REPORT_MAP[] = {
  // Report ID 1: Standard Keyboard
  0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01,
  0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
  0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
  0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
  0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65,
  0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
  0xC0,
  // Report ID 2: Consumer Media + Assistant + Search + Home + Back (16-bit)
  0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x02,
  0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0B,
  0x09, 0xCD,       // bit 0: Play/Pause
  0x09, 0xB5,       // bit 1: Next Track
  0x09, 0xB6,       // bit 2: Prev Track
  0x09, 0xB7,       // bit 3: Stop
  0x09, 0xE9,       // bit 4: Vol+
  0x09, 0xEA,       // bit 5: Vol-
  0x09, 0xE2,       // bit 6: Mute
  0x09, 0xCF,       // bit 7: Voice Command
  0x0A, 0x21, 0x02, // bit 8: AC Search
  0x0A, 0x23, 0x02, // bit 9: AC Home
  0x0A, 0x24, 0x02, // bit 10: AC Back
  0x81, 0x02,
  0x75, 0x05, 0x95, 0x01, 0x81, 0x01,
  0xC0,
  // Report ID 3: Custom 16-bit Consumer Usage Code (0x0000 - 0x03FF)
  0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x03,
  0x19, 0x00, 0x2A, 0xFF, 0x03,
  0x15, 0x00, 0x26, 0xFF, 0x03,
  0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
  0xC0
};

class DeckBleCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *pServer, NimBLEConnInfo &connInfo) override {
    bleConnected = true;
    // Immediately re-establish encrypted HID bond so host accepts keys after reboot
    pServer->updateConnParams(connInfo.getConnHandle(), 12, 24, 0, 400);
    NimBLEDevice::startSecurity(connInfo.getConnHandle());
    if (blePairingActive) {
      blePairingActive = false;
      pendingClosePairing = true;
    }
    pendingStatusRefresh = true;
  }
  void onDisconnect(NimBLEServer *pServer, NimBLEConnInfo &connInfo, int reason) override {
    bleConnected = false;
    pendingStatusRefresh = true;
    if (!isNoneBleSlot(activeBleHost)) {
      NimBLEDevice::startAdvertising();
    }
  }
};

// Deterministic Static Random Address per BLE slot (derived from ESP32 eFuse MAC)
void applySlotStaticBleAddr(int slot) {
  uint64_t efuse = ESP.getEfuseMac();
  uint8_t addr[6];
  addr[0] = (uint8_t)((efuse >> 0) & 0xFF) ^ (uint8_t)(0x11 * (slot + 1));
  addr[1] = (uint8_t)((efuse >> 8) & 0xFF);
  addr[2] = (uint8_t)((efuse >> 16) & 0xFF);
  addr[3] = (uint8_t)((efuse >> 24) & 0xFF);
  addr[4] = (uint8_t)((efuse >> 32) & 0xFF);
  addr[5] = ((uint8_t)((efuse >> 40) & 0xFF) | 0xC0); // Static Random Addr requires top 2 bits = 11
  ble_hs_id_set_rnd(addr);
  NimBLEDevice::setOwnAddrType(BLE_OWN_ADDR_RANDOM);
}

void configureAndStartAdvertising(int slot) {
  if (!bleInitialized || !pHid) return;
  NimBLEAdvertising *pAdv = NimBLEDevice::getAdvertising();
  if (pAdv->isAdvertising()) pAdv->stop();

  if (isNoneBleSlot(slot)) {
    // Slot 3 = "None" (Wi-Fi / Home Assistant / JSON only, BLE silent)
    bleConnected = false;
    return;
  }

  applySlotStaticBleAddr(slot);
  String devName = getBleAdvertisedNameForSlot(slot);
  NimBLEDevice::setDeviceName(devName.c_str());
  pAdv->setName(devName.c_str());
  pAdv->setAppearance(HID_KEYBOARD);
  pAdv->addServiceUUID(pHid->getHidService()->getUUID());
  pAdv->setMinInterval(120);
  pAdv->setMaxInterval(240);
  pAdv->start();
}

void initBleHid() {
  String devName = getBleAdvertisedNameForSlot(!isNoneBleSlot(activeBleHost) ? activeBleHost : 0);
  NimBLEDevice::init(devName.c_str());
  NimBLEDevice::setSecurityAuth(true, false, true); // Bonding + Secure Connections, no MITM PIN
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  pBleServer = NimBLEDevice::createServer();
  pBleServer->setCallbacks(new DeckBleCallbacks());

  pHid = new NimBLEHIDDevice(pBleServer);
  pInputKeyboard = pHid->getInputReport(1);
  pInputMedia = pHid->getInputReport(2);
  pInputCustomConsumer = pHid->getInputReport(3);

  pHid->setManufacturer("CheapDeck");
  pHid->setPnp(0x02, 0xe502, 0xa111, 0x0210);
  pHid->setHidInfo(0x00, 0x01);
  pHid->setReportMap((uint8_t *)HID_REPORT_MAP, sizeof(HID_REPORT_MAP));
  pHid->setBatteryLevel(100);

  pBleServer->start();
  bleInitialized = true;
  configureAndStartAdvertising(activeBleHost);
}

void applyBleAutoProfile(int slot) {
  bool autoProf = configDoc["bleAutoProfile"] | false;
  if (!autoProf) return;
  JsonArray mapArr = configDoc["bleProfiles"];
  if (mapArr.isNull() || slot < 0 || slot >= (int)mapArr.size()) return;
  int targetProf = mapArr[slot].as<int>();
  int profCount = configDoc["profiles"].size();
  if (targetProf >= 0 && targetProf < profCount && targetProf != activeProfileIdx) {
    activeProfileIdx = targetProf;
    activePageIdx = 0;
    configDoc["activeProfile"] = activeProfileIdx;
    configDoc["activePage"] = 0;
    pendingSaveConfig = true;
  }
}

void switchBleSlot(int slot, bool enterPairing) {
  if (isSleepProfile(activeProfileIdx) && !isNoneBleSlot(slot)) return;
  slot = constrain(slot, 0, getBleDeviceCount());
  activeBleHost = slot;
  prefs.putInt("bleHost", activeBleHost);
  blePairingActive = (!isNoneBleSlot(slot)) && enterPairing;

  if (pBleServer && pBleServer->getConnectedCount() > 0) {
    auto peers = pBleServer->getPeerDevices();
    for (auto h : peers) {
      pBleServer->disconnect(h);
    }
    delay(60);
  }
  configureAndStartAdvertising(activeBleHost);
  applyBleAutoProfile(activeBleHost);
  pendingStatusRefresh = true;
}

void sendMediaCommand(const String &cmd) {
  if (isNoneBleSlot(activeBleHost) || !bleConnected || !pInputMedia) return;
  uint16_t bits = 0;
  int holdMs = 25;
  if (cmd == "playpause") bits = (1 << 0);
  else if (cmd == "next") bits = (1 << 1);
  else if (cmd == "prev") bits = (1 << 2);
  else if (cmd == "stop") bits = (1 << 3);
  else if (cmd == "volup") bits = (1 << 4);
  else if (cmd == "voldown") bits = (1 << 5);
  else if (cmd == "mute") bits = (1 << 6);
  else if (cmd == "assistant") { bits = (1 << 7); holdMs = 110; }
  else if (cmd == "search") { bits = (1 << 8); holdMs = 60; }
  else if (cmd == "home") { bits = (1 << 9); holdMs = 45; }
  else if (cmd == "back") { bits = (1 << 10); holdMs = 45; }
  if (!bits) {
    uint16_t usage = 0;
    if (cmd == "chup") usage = 0x009C;
    else if (cmd == "chdown") usage = 0x009D;
    else if (cmd == "power") usage = 0x0030;
    else if (cmd == "menu") usage = 0x0040;
    else if (cmd == "ff") usage = 0x00B3;
    else if (cmd == "rw") usage = 0x00B4;
    if (usage && pInputCustomConsumer) {
      uint8_t rep[2] = { (uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8) };
      pInputCustomConsumer->setValue(rep, 2);
      pInputCustomConsumer->notify();
      delay(40);
      uint8_t zero[2] = { 0, 0 };
      pInputCustomConsumer->setValue(zero, 2);
      pInputCustomConsumer->notify();
    }
    return;
  }

  uint8_t rep[2] = { (uint8_t)(bits & 0xFF), (uint8_t)(bits >> 8) };
  pInputMedia->setValue(rep, 2);
  pInputMedia->notify();
  delay(holdMs);
  uint8_t zero[2] = { 0, 0 };
  pInputMedia->setValue(zero, 2);
  pInputMedia->notify();
}

void sendCustomBleCode(const String &val) {
  if (isNoneBleSlot(activeBleHost) || !bleConnected) return;
  int p1 = val.indexOf('|');
  String kind = (p1 > 0) ? val.substring(0, p1) : "cc";
  String rest = (p1 > 0) ? val.substring(p1 + 1) : val;
  kind.toLowerCase();
  kind.trim();
  rest.trim();

  if (kind == "kb") {
    int p2 = rest.indexOf('|');
    uint8_t mod = 0, key = 0;
    if (p2 > 0) {
      mod = (uint8_t)strtoul(rest.substring(0, p2).c_str(), nullptr, 0);
      key = (uint8_t)strtoul(rest.substring(p2 + 1).c_str(), nullptr, 0);
    } else {
      key = (uint8_t)strtoul(rest.c_str(), nullptr, 0);
    }
    if ((mod || key) && pInputKeyboard) {
      uint8_t rep[8] = { mod, 0, key, 0, 0, 0, 0, 0 };
      pInputKeyboard->setValue(rep, 8);
      pInputKeyboard->notify();
      delay(30);
      uint8_t empty[8] = { 0 };
      pInputKeyboard->setValue(empty, 8);
      pInputKeyboard->notify();
    }
  } else {
    uint16_t usage = (uint16_t)strtoul(rest.c_str(), nullptr, 0);
    if (usage && pInputCustomConsumer) {
      uint8_t rep[2] = { (uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8) };
      pInputCustomConsumer->setValue(rep, 2);
      pInputCustomConsumer->notify();
      delay(40);
      uint8_t zero[2] = { 0, 0 };
      pInputCustomConsumer->setValue(zero, 2);
      pInputCustomConsumer->notify();
    }
  }
}

uint8_t tokenToHidKey(String tok) {
  tok.toUpperCase();
  tok.trim();
  if (tok.length() == 1) {
    char c = tok[0];
    if (c >= 'A' && c <= 'Z') return 0x04 + (c - 'A');
    if (c >= '1' && c <= '9') return 0x1E + (c - '1');
    if (c == '0') return 0x27;
  }
  if (tok == "ENTER" || tok == "RETURN") return 0x28;
  if (tok == "ESC" || tok == "ESCAPE") return 0x29;
  if (tok == "BACKSPACE" || tok == "BS") return 0x2A;
  if (tok == "TAB") return 0x2B;
  if (tok == "SPACE") return 0x2C;
  if (tok == "CAPSLOCK") return 0x39;
  if (tok == "PRINTSCREEN") return 0x46;
  if (tok == "INSERT") return 0x49;
  if (tok == "HOME") return 0x4A;
  if (tok == "PAGEUP") return 0x4B;
  if (tok == "DEL" || tok == "DELETE") return 0x4C;
  if (tok == "END") return 0x4D;
  if (tok == "PAGEDOWN") return 0x4E;
  if (tok == "RIGHT" || tok == "RIGHTARROW") return 0x4F;
  if (tok == "LEFT" || tok == "LEFTARROW") return 0x50;
  if (tok == "DOWN" || tok == "DOWNARROW") return 0x51;
  if (tok == "UP" || tok == "UPARROW") return 0x52;
  if (tok.startsWith("F") && tok.length() <= 3) {
    int fn = tok.substring(1).toInt();
    if (fn >= 1 && fn <= 12) return 0x39 + fn;
  }
  return 0;
}

void sendKeyboardReport(uint8_t mod, uint8_t key) {
  if (isNoneBleSlot(activeBleHost) || !bleConnected || !pInputKeyboard) return;
  uint8_t rep[8] = { mod, 0, key, 0, 0, 0, 0, 0 };
  pInputKeyboard->setValue(rep, 8);
  pInputKeyboard->notify();
  delay(18);
  uint8_t empty[8] = { 0 };
  pInputKeyboard->setValue(empty, 8);
  pInputKeyboard->notify();
  delay(12);
}

void sendShortcut(const String &expr) {
  uint8_t mod = 0;
  uint8_t key = 0;
  int start = 0;
  while (start <= (int)expr.length()) {
    int plus = expr.indexOf('+', start);
    String tok = (plus < 0) ? expr.substring(start) : expr.substring(start, plus);
    tok.trim();
    String up = tok;
    up.toUpperCase();
    if (up == "CTRL" || up == "CONTROL") mod |= 0x01;
    else if (up == "SHIFT") mod |= 0x02;
    else if (up == "ALT") mod |= 0x04;
    else if (up == "WIN" || up == "WINDOWS" || up == "GUI" || up == "SUPER" || up == "CMD" || up == "COMMAND" || up == "META") mod |= 0x08;
    else {
      uint8_t k = tokenToHidKey(up);
      if (k) key = k;
    }
    if (plus < 0) break;
    start = plus + 1;
  }
  if (mod || key) sendKeyboardReport(mod, key);
}

void sendAsciiChar(char c) {
  uint8_t mod = 0;
  uint8_t key = 0;
  if (c >= 'a' && c <= 'z') { key = 0x04 + (c - 'a'); }
  else if (c >= 'A' && c <= 'Z') { mod = 0x02; key = 0x04 + (c - 'A'); }
  else if (c >= '1' && c <= '9') { key = 0x1E + (c - '1'); }
  else if (c == '0') { key = 0x27; }
  else if (c == '\n') { key = 0x28; }
  else if (c == '\t') { key = 0x2B; }
  else if (c == ' ')  { key = 0x2C; }
  else if (c == '-')  { key = 0x2D; }
  else if (c == '_')  { mod = 0x02; key = 0x2D; }
  else if (c == '=')  { key = 0x2E; }
  else if (c == '+')  { mod = 0x02; key = 0x2E; }
  else if (c == '[')  { key = 0x2F; }
  else if (c == '{')  { mod = 0x02; key = 0x2F; }
  else if (c == ']')  { key = 0x30; }
  else if (c == '}')  { mod = 0x02; key = 0x30; }
  else if (c == '\\') { key = 0x31; }
  else if (c == '|')  { mod = 0x02; key = 0x31; }
  else if (c == ';')  { key = 0x33; }
  else if (c == ':')  { mod = 0x02; key = 0x33; }
  else if (c == '\'') { key = 0x34; }
  else if (c == '"')  { mod = 0x02; key = 0x34; }
  else if (c == '`')  { key = 0x35; }
  else if (c == '~')  { mod = 0x02; key = 0x35; }
  else if (c == ',')  { key = 0x36; }
  else if (c == '<')  { mod = 0x02; key = 0x36; }
  else if (c == '.')  { key = 0x37; }
  else if (c == '>')  { mod = 0x02; key = 0x37; }
  else if (c == '/')  { key = 0x38; }
  else if (c == '?')  { mod = 0x02; key = 0x38; }
  else if (c == '!')  { mod = 0x02; key = 0x1E; }
  else if (c == '@')  { mod = 0x02; key = 0x1F; }
  else if (c == '#')  { mod = 0x02; key = 0x20; }
  else if (c == '$')  { mod = 0x02; key = 0x21; }
  else if (c == '%')  { mod = 0x02; key = 0x22; }
  else if (c == '^')  { mod = 0x02; key = 0x23; }
  else if (c == '&')  { mod = 0x02; key = 0x24; }
  else if (c == '*')  { mod = 0x02; key = 0x25; }
  else if (c == '(')  { mod = 0x02; key = 0x26; }
  else if (c == ')')  { mod = 0x02; key = 0x27; }
  if (key) sendKeyboardReport(mod, key);
}

void sendTextMacro(const String &txt) {
  for (size_t i = 0; i < txt.length(); i++) {
    sendAsciiChar(txt[i]);
  }
}

void runMultiAction(const String &seq) {
  int start = 0;
  while (start <= (int)seq.length()) {
    int semi = seq.indexOf(';', start);
    String step = (semi < 0) ? seq.substring(start) : seq.substring(start, semi);
    step.trim();
    if (step.startsWith("DELAY:")) {
      delay(constrain(step.substring(6).toInt(), 10, 5000));
    } else if (step.startsWith("TEXT:")) {
      sendTextMacro(step.substring(5));
    } else if (step.startsWith("MEDIA:")) {
      sendMediaCommand(step.substring(6));
    } else if (step.length() > 0) {
      sendShortcut(step);
    }
    if (semi < 0) break;
    start = semi + 1;
  }
}

// Full DuckyScript line executor (supports REM, DELAY, STRING, STRINGLN, GUI/CTRL/ALT/SHIFT combos, REPEAT)
void executeDuckyLine(const String &rawLine) {
  String line = rawLine;
  line.trim();
  if (line.isEmpty()) return;

  int sp = line.indexOf(' ');
  String cmd = (sp < 0) ? line : line.substring(0, sp);
  String arg = (sp < 0) ? "" : line.substring(sp + 1);
  cmd.toUpperCase();

  if (cmd == "REM" || cmd.startsWith("//")) return;
  if (cmd == "DELAY") {
    delay(constrain(arg.toInt(), 10, 10000));
    return;
  }
  if (cmd == "STRING") {
    sendTextMacro(arg);
    return;
  }
  if (cmd == "STRINGLN") {
    sendTextMacro(arg);
    sendKeyboardReport(0, 0x28); // ENTER
    return;
  }
  if (cmd == "MEDIA") {
    sendMediaCommand(arg);
    return;
  }
  // Convert space-separated DuckyScript key combo (e.g., "GUI r" or "CTRL ALT DELETE") to "+" syntax
  String combo = line;
  combo.replace(" ", "+");
  sendShortcut(combo);
}

void runDuckyScript(const String &script) {
  int defaultDelay = 0;
  String lastExecLine = "";
  int pos = 0;
  int len = script.length();
  while (pos <= len) {
    int nl = script.indexOf('\n', pos);
    String line = (nl < 0) ? script.substring(pos) : script.substring(pos, nl);
    line.replace("\r", "");
    line.trim();
    if (line.length() > 0) {
      int sp = line.indexOf(' ');
      String cmd = (sp < 0) ? line : line.substring(0, sp);
      String arg = (sp < 0) ? "" : line.substring(sp + 1);
      cmd.toUpperCase();
      if (cmd == "DEFAULT_DELAY" || cmd == "DEFAULTDELAY") {
        defaultDelay = constrain(arg.toInt(), 0, 2000);
      } else if (cmd == "REPEAT") {
        int count = constrain(arg.toInt(), 1, 50);
        for (int r = 0; r < count; r++) {
          executeDuckyLine(lastExecLine);
          if (defaultDelay > 0) delay(defaultDelay);
        }
      } else {
        executeDuckyLine(line);
        if (cmd != "REM" && !cmd.startsWith("//")) lastExecLine = line;
        if (defaultDelay > 0) delay(defaultDelay);
      }
    }
    if (nl < 0) break;
    pos = nl + 1;
  }
}

/* ============================================================================
 * 7. HOME ASSISTANT, WEATHER, CLOCK, CUSTOM JSON WIDGET & WEBHOOKS
 * ============================================================================ */
void callHomeAssistant(const String &domainService, const String &jsonBody) {
  if (localHotspotActive || WiFi.status() != WL_CONNECTED) return;
  String baseUrl = configDoc["ha"]["url"] | "";
  String token = configDoc["ha"]["token"] | "";
  if (baseUrl.isEmpty() || token.isEmpty()) return;

  int dot = domainService.indexOf('.');
  if (dot < 1) return;
  String domain = domainService.substring(0, dot);
  String service = domainService.substring(dot + 1);
  if (baseUrl.endsWith("/")) baseUrl.remove(baseUrl.length() - 1);

  HTTPClient http;
  http.setTimeout(1500);
  http.begin(baseUrl + "/api/services/" + domain + "/" + service);
  http.addHeader("Authorization", "Bearer " + token);
  http.addHeader("Content-Type", "application/json");
  http.POST(jsonBody);
  http.end();
}

// Pure On/Off/Toggle WITHOUT modifying light color
void callHaLightOnOff(const String &entity, const String &mode) {
  if (entity.isEmpty()) return;
  String svc = "light.toggle";
  if (mode == "on") svc = "light.turn_on";
  else if (mode == "off") svc = "light.turn_off";
  callHomeAssistant(svc, "{\"entity_id\":\"" + entity + "\"}");
}

void callHaLightColor(const String &entity, uint8_t r, uint8_t g, uint8_t b, const String &mode) {
  if (entity.isEmpty()) return;
  if (mode == "off") {
    callHomeAssistant("light.turn_off", "{\"entity_id\":\"" + entity + "\"}");
    return;
  }
  String body = "{\"entity_id\":\"" + entity + "\",\"rgb_color\":[" +
                String(r) + "," + String(g) + "," + String(b) + "]}";
  callHomeAssistant(mode == "on" ? "light.turn_on" : "light.toggle", body);
}

void callHaLightBrightnessStep(const String &entity, int stepPct) {
  if (entity.isEmpty()) return;
  String body = "{\"entity_id\":\"" + entity + "\",\"brightness_step_pct\":" + String(stepPct) + "}";
  callHomeAssistant("light.turn_on", body);
}

void callHaLightBrightnessAbs(const String &entity, int pct) {
  if (entity.isEmpty()) return;
  pct = constrain(pct, 0, 100);
  if (pct == 0) {
    callHomeAssistant("light.turn_off", "{\"entity_id\":\"" + entity + "\"}");
  } else {
    String body = "{\"entity_id\":\"" + entity + "\",\"brightness_pct\":" + String(pct) + "}";
    callHomeAssistant("light.turn_on", body);
  }
}

void triggerWebhook(const String &url) {
  if (localHotspotActive || WiFi.status() != WL_CONNECTED || url.isEmpty()) return;
  HTTPClient http;
  http.setTimeout(1500);
  http.begin(url);
  http.GET();
  http.end();
}

// Extract dot-separated JSON path (e.g., "bitcoin.usd" or "data.0.temp")
String extractJsonPath(JsonVariant root, const String &path) {
  JsonVariant cur = root;
  int start = 0;
  while (start <= (int)path.length()) {
    int dot = path.indexOf('.', start);
    String key = (dot < 0) ? path.substring(start) : path.substring(start, dot);
    key.trim();
    if (key.length() > 0) {
      if (cur.is<JsonArray>()) {
        cur = cur[key.toInt()];
      } else if (cur.is<JsonObject>()) {
        cur = cur[key];
      } else {
        return "--";
      }
    }
    if (dot < 0) break;
    start = dot + 1;
  }
  if (cur.isNull()) return "--";
  if (cur.is<const char *>()) return String(cur.as<const char *>());
  if (cur.is<float>() || cur.is<double>()) return String(cur.as<double>(), 1);
  if (cur.is<long>()) return String(cur.as<long>());
  if (cur.is<bool>()) return cur.as<bool>() ? "true" : "false";
  String s;
  serializeJson(cur, s);
  return s;
}

void fetchWeather() {
  if (localHotspotActive || WiFi.status() != WL_CONNECTED) return;
  String prov = configDoc["weather"]["provider"] | "open-meteo";
  HTTPClient http;
  http.setTimeout(1800);

  if (prov == "wttr") {
    String city = configDoc["weather"]["city"] | "Bratislava";
    city.replace(" ", "+");
    http.begin("http://wttr.in/" + city + "?format=%t");
    if (http.GET() == 200) {
      String t = http.getString();
      t.trim();
      if (t.length() > 0 && t.length() < 16) cachedWeatherText = t;
    }
  } else {
    String lat = configDoc["weather"]["lat"] | "12";
    String lon = configDoc["weather"]["lon"] | "34";
    String url = "http://api.open-meteo.com/v1/forecast?latitude=" + lat +
                 "&longitude=" + lon + "&current_weather=true";
    http.begin(url);
    if (http.GET() == 200) {
      JsonDocument doc;
      if (deserializeJson(doc, http.getString()) == DeserializationError::Ok) {
        float temp = doc["current_weather"]["temperature"] | 0.0f;
        cachedWeatherText = String(temp, 1) + " C";
      }
    }
  }
  http.end();
}

// Smart HTTP/HTTPS GET helper (handles self-signed/HTTPS APIs cleanly)
int httpGetSmart(const String &url, String &outBody, int timeoutMs = 2000) {
  HTTPClient http;
  http.setTimeout(timeoutMs);
  if (url.startsWith("https://")) {
    WiFiClientSecure client;
    client.setInsecure();
    if (!http.begin(client, url)) return -1;
    int code = http.GET();
    if (code == 200) outBody = http.getString();
    http.end();
    return code;
  } else {
    if (!http.begin(url)) return -1;
    int code = http.GET();
    if (code == 200) outBody = http.getString();
    http.end();
    return code;
  }
}

void refreshHaSensorsAndJson() {
  if (localHotspotActive || WiFi.status() != WL_CONNECTED) return;
  String baseUrl = configDoc["ha"]["url"] | "";
  String token = configDoc["ha"]["token"] | "";
  if (baseUrl.endsWith("/")) baseUrl.remove(baseUrl.length() - 1);

  for (int i = 0; i < liveLabelCount; i++) {
    if (!liveLabels[i].label || liveLabels[i].entity.isEmpty()) continue;

    if (liveLabels[i].type == "ha_sensor") {
      if (baseUrl.isEmpty() || token.isEmpty()) continue;
      HTTPClient http;
      http.setTimeout(1200);
      http.begin(baseUrl + "/api/states/" + liveLabels[i].entity);
      http.addHeader("Authorization", "Bearer " + token);
      if (http.GET() == 200) {
        JsonDocument doc;
        if (deserializeJson(doc, http.getString()) == DeserializationError::Ok) {
          String st = doc["state"] | "--";
          String unit = doc["attributes"]["unit_of_measurement"] | "";
          String txt = st + (unit.length() ? (" " + unit) : "");
          if (liveLabels[i].prefix.length()) txt += "\n" + liveLabels[i].prefix;
          lv_label_set_text(liveLabels[i].label, txt.c_str());
        }
      }
      http.end();
    } else if (liveLabels[i].type == "json_widget") {
      // Format: url|json.path|optional_unit
      int p1 = liveLabels[i].entity.indexOf('|');
      if (p1 < 4) continue;
      int p2 = liveLabels[i].entity.indexOf('|', p1 + 1);
      String url = liveLabels[i].entity.substring(0, p1);
      String jpath = (p2 > p1) ? liveLabels[i].entity.substring(p1 + 1, p2) : liveLabels[i].entity.substring(p1 + 1);
      String unit = (p2 > p1) ? liveLabels[i].entity.substring(p2 + 1) : "";

      String body;
      if (httpGetSmart(url, body, 1800) == 200) {
        JsonDocument doc;
        if (deserializeJson(doc, body) == DeserializationError::Ok) {
          String val = extractJsonPath(doc.as<JsonVariant>(), jpath);
          String txt = val + (unit.length() ? (" " + unit) : "");
          if (liveLabels[i].prefix.length()) txt += "\n" + liveLabels[i].prefix;
          lv_label_set_text(liveLabels[i].label, txt.c_str());
        }
      }
    } else if (liveLabels[i].type == "raw_widget") {
      int p1 = liveLabels[i].entity.indexOf('|');
      String url = (p1 > 0) ? liveLabels[i].entity.substring(0, p1) : liveLabels[i].entity;
      String unit = (p1 > 0) ? liveLabels[i].entity.substring(p1 + 1) : "";
      url.trim();
      String body;
      if (url.length() > 4 && httpGetSmart(url, body, 1800) == 200) {
        body.trim();
        int nl = body.indexOf('\n');
        if (nl > 0) body = body.substring(0, nl);
        body.trim();
        if (body.length() > 24) body = body.substring(0, 24);
        String txt = body + (unit.length() ? (" " + unit) : "");
        if (liveLabels[i].prefix.length()) txt += "\n" + liveLabels[i].prefix;
        lv_label_set_text(liveLabels[i].label, txt.c_str());
      }
    }
  }
}

void updateClockString() {
  struct tm timeinfo;
  if (getLocalTime(&timeinfo, 10)) {
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);
    cachedClockText = String(buf);
  }
}

void refreshLiveLabels() {
  updateBigClockDigits(cachedClockText);
  for (int i = 0; i < liveLabelCount; i++) {
    if (!liveLabels[i].label) continue;
    if (liveLabels[i].type == "weather") {
      String txt = String(LV_SYMBOL_REFRESH) + " " + cachedWeatherText;
      if (liveLabels[i].prefix.length()) txt += "\n" + liveLabels[i].prefix;
      lv_label_set_text(liveLabels[i].label, txt.c_str());
    } else if (liveLabels[i].type == "clock") {
      String txt = cachedClockText;
      if (liveLabels[i].prefix.length()) txt += "\n" + liveLabels[i].prefix;
      lv_label_set_text(liveLabels[i].label, txt.c_str());
    }
  }
}

/* ============================================================================
 * 8. DEFAULT CONFIG & PERSISTENCE (/config.json)
 * ============================================================================ */
void seedDefaultConfig() {
  configDoc.clear();
  configDoc["schemaVer"] = 5;
  configDoc["activeProfile"] = 0;
  configDoc["activePage"] = 0;
  configDoc["brightness"] = 85;
  configDoc["autoSleep"] = true;
  configDoc["sleepSec"] = 60;
  configDoc["clockOffset"] = 3600;
  configDoc["bleAutoProfile"] = false;
  JsonArray bp = configDoc["bleProfiles"].to<JsonArray>();
  bp.add(0); bp.add(0); bp.add(0); bp.add(0);

  JsonObject w = configDoc["weather"].to<JsonObject>();
  w["provider"] = "open-meteo";
  w["city"] = "Somewhere";
  w["lat"] = "43";
  w["lon"] = "21";

  JsonObject ha = configDoc["ha"].to<JsonObject>();
  ha["url"] = "";
  ha["token"] = "";

  JsonArray profiles = configDoc["profiles"].to<JsonArray>();
  JsonObject p0 = profiles.add<JsonObject>();
  p0["name"] = "Main Deck";
  JsonArray pages = p0["pages"].to<JsonArray>();

  JsonObject pg0 = pages.add<JsonObject>();
  pg0["name"] = "Home";
  pg0["rows"] = 3;
  pg0["cols"] = 4;
  pg0["bg"] = "#000000";
  pg0["bgImg"] = "";
  JsonArray t0 = pg0["tiles"].to<JsonArray>();

  auto addTile = [](JsonArray &arr, int r, int c, int rs, int cs,
                    const char *lbl, const char *ico, const char *type, const char *val,
                    const char *bg, const char *fg) {
    JsonObject t = arr.add<JsonObject>();
    t["r"] = r; t["c"] = c; t["rs"] = rs; t["cs"] = cs;
    t["label"] = lbl; t["icon"] = ico; t["type"] = type; t["value"] = val;
    t["bg"] = bg; t["fg"] = fg; t["border"] = "#2D313A"; t["bw"] = 0; t["radius"] = 14;
    t["img"] = "";
  };

  addTile(t0, 0, 0, 1, 2, "Weather", "refresh", "weather", "", "#1E2026", "#E3E6EC");
  addTile(t0, 0, 2, 1, 1, "Clock", "none", "clock", "", "#1E2026", "#A8C7FA");
  addTile(t0, 0, 3, 3, 1, "Volume", "vol_max", "vol_capsule", "3way", "#1E2026", "#A8C7FA");

  addTile(t0, 1, 0, 1, 1, "Prev", "prev", "media", "prev", "#A8C7FA", "#041E49");
  addTile(t0, 1, 1, 1, 1, "Play", "play", "media", "playpause", "#A8C7FA", "#041E49");
  addTile(t0, 1, 2, 1, 1, "Next", "next", "media", "next", "#A8C7FA", "#041E49");

  addTile(t0, 2, 0, 1, 1, "Copy", "copy", "shortcut", "CTRL+C", "#A8C7FA", "#041E49");
  addTile(t0, 2, 1, 1, 1, "Paste", "paste", "shortcut", "CTRL+V", "#A8C7FA", "#041E49");
  addTile(t0, 2, 2, 1, 1, "Next BLE", "bluetooth", "ble_next", "", "#1E2026", "#E3E6EC");

  JsonObject pg1 = pages.add<JsonObject>();
  pg1["name"] = "Controls";
  pg1["rows"] = 3;
  pg1["cols"] = 4;
  pg1["bg"] = "#000000";
  pg1["bgImg"] = "";
  JsonArray t1 = pg1["tiles"].to<JsonArray>();
  addTile(t1, 0, 0, 1, 2, "Bright", "brightness", "brightness_capsule", "2way", "#1E2026", "#A8C7FA");
  addTile(t1, 0, 2, 1, 2, "Sleep", "eye", "toggle_sleep", "", "#1E2026", "#E3E6EC");
  addTile(t1, 1, 0, 1, 1, "Mute", "mute", "media", "mute", "#A8C7FA", "#041E49");
  addTile(t1, 1, 1, 1, 1, "Vol -", "minus", "media", "voldown", "#A8C7FA", "#041E49");
  addTile(t1, 1, 2, 1, 1, "Vol +", "plus", "media", "volup", "#A8C7FA", "#041E49");
  addTile(t1, 1, 3, 1, 1, "Web QR", "wifi", "show_qr", "", "#1E2026", "#E3E6EC");
}

void saveConfigToFS() {
  File f = LittleFS.open("/config.json", "w");
  if (!f) return;
  serializeJson(configDoc, f);
  f.close();
}

bool isProfileHidden(int idx) {
  int pc = configDoc["profiles"].size();
  if (idx < 0 || idx >= pc) return true;
  return (bool)(configDoc["profiles"][idx]["hidden"] | false);
}

bool isCategoryHidden(int cat) {
  JsonObject hc = configDoc["hiddenCats"];
  if (hc.isNull()) return false;
  if (cat == 0) return (bool)(hc["land"] | false);
  if (cat == 1) return (bool)(hc["port"] | false);
  if (cat == 2) return (bool)(hc["sleep"] | false);
  return false;
}

int getProfileCategory(int idx) {
  int pc = configDoc["profiles"].size();
  if (idx < 0 || idx >= pc) return 0;
  String cat = configDoc["profiles"][idx]["category"] | "";
  if (cat == "sleep") return 2;
  String o = configDoc["profiles"][idx]["orient"] | "landscape";
  return (o == "portrait") ? 1 : 0;
}

bool isSleepProfile(int idx) {
  return getProfileCategory(idx) == 2;
}

bool isProfilePortrait(int idx) {
  if (isSleepProfile(idx)) return false; // Sleep profile is always Horizontal
  int pc = configDoc["profiles"].size();
  if (idx < 0 || idx >= pc) return false;
  String o = configDoc["profiles"][idx]["orient"] | "landscape";
  return (o == "portrait");
}

int findSleepProfileIdx() {
  int pc = configDoc["profiles"].size();
  for (int i = 0; i < pc; i++) {
    if (isSleepProfile(i) && !isProfileHidden(i)) return i;
  }
  return -1;
}

int findFirstProfileInCategory(bool portrait) {
  int wantCat = portrait ? 1 : 0;
  int pc = configDoc["profiles"].size();
  for (int i = 0; i < pc; i++) {
    if (getProfileCategory(i) == wantCat && !isProfileHidden(i)) return i;
  }
  return -1;
}

int nextVisibleCategory(int curCat) {
  bool hasSleep = (findSleepProfileIdx() >= 0) && !isCategoryHidden(2);
  for (int step = 1; step <= 3; step++) {
    int c = (curCat + step) % 3;
    if (c == 2 && !hasSleep) continue;
    if (!isCategoryHidden(c)) return c;
  }
  return curCat;
}

int stepProfileInCategory(int curIdx, int dir) {
  int pc = configDoc["profiles"].size();
  if (pc <= 1) return curIdx;
  int wantCat = getProfileCategory(curIdx);
  int matches[16];
  int cnt = 0;
  int curPos = 0;
  for (int i = 0; i < pc && cnt < 16; i++) {
    if (getProfileCategory(i) == wantCat && !isProfileHidden(i)) {
      if (i == curIdx) curPos = cnt;
      matches[cnt++] = i;
    }
  }
  if (cnt <= 1) return curIdx;
  int nextPos = (curPos + dir + cnt) % cnt;
  return matches[nextPos];
}

void applyOrientation(bool portrait) {
  bool flip = configDoc["portraitFlip"] | false;
  int targetRot = portrait ? (flip ? 2 : 0) : 1;
  int targetW = portrait ? 240 : 320;
  int targetH = portrait ? 320 : 240;
  if (isPortraitMode == portrait && curScreenW == targetW && curScreenH == targetH && tft.getRotation() == targetRot) {
    return;
  }
  isPortraitMode = portrait;
  curScreenW = targetW;
  curScreenH = targetH;
  tft.setRotation(targetRot);
  dispDrv.hor_res = curScreenW;
  dispDrv.ver_res = curScreenH;
  lv_disp_t *disp = lv_disp_get_default();
  if (disp) lv_disp_drv_update(disp, &dispDrv);
}

void loadConfigFromFS() {
  bool ok = false;
  if (LittleFS.exists("/config.json")) {
    File f = LittleFS.open("/config.json", "r");
    if (f) {
      if (deserializeJson(configDoc, f) == DeserializationError::Ok) {
        if (configDoc["profiles"].is<JsonArray>() && configDoc["profiles"].size() > 0 &&
            configDoc["profiles"][0]["pages"].is<JsonArray>()) {
          ok = true;
        }
      }
      f.close();
    }
  }
  if (!ok) {
    seedDefaultConfig();
    saveConfigToFS();
  }
  if (!configDoc["bleProfiles"].is<JsonArray>()) {
    JsonArray bp = configDoc["bleProfiles"].to<JsonArray>();
    bp.add(0); bp.add(0); bp.add(0); bp.add(0);
  }
  activeProfileIdx = constrain((int)(configDoc["activeProfile"] | 0), 0, (int)configDoc["profiles"].size() - 1);
  int pgCount = configDoc["profiles"][activeProfileIdx]["pages"].size();
  activePageIdx = constrain((int)(configDoc["activePage"] | 0), 0, max(0, pgCount - 1));
  currentBrightness = constrain((int)(configDoc["brightness"] | 85), 10, 100);
  autoSleepEnabled = configDoc["autoSleep"] | true;
  autoBrightEnabled = configDoc["autoBright"] | false;
  sleepTimeoutSec = max(10, (int)(configDoc["sleepSec"] | 60));
}

/* ============================================================================
 * 9. LVGL DISPLAY FLUSH & TOUCH INPUT (SAFE DEFERRED SWIPE - NO FREEZES)
 * ============================================================================ */
void my_disp_flush(lv_disp_drv_t *disp, const lv_area_t *area, lv_color_t *color_p) {
  uint32_t w = (area->x2 - area->x1 + 1);
  uint32_t h = (area->y2 - area->y1 + 1);
  tft.startWrite();
  tft.setAddrWindow(area->x1, area->y1, w, h);
  tft.pushPixels((uint16_t *)&color_p->full, w * h);
  tft.endWrite();
  lv_disp_flush_ready(disp);
}

void my_touchpad_read(lv_indev_drv_t *indev_drv, lv_indev_data_t *data) {
  uint16_t tx = 0, ty = 0;
  bool touched = tft.getTouch(&tx, &ty);

  if (touched) {
    lastActivityMs = millis();
    if (isAsleep) {
      if (isSleepProfile(activeProfileIdx)) {
        isAsleep = false;
        gSleepStage = 0;
        applyBacklightPercent(getEffectiveBrightness());
        pendingWakeFromSleepClock = true;
      } else {
        wakeScreenAnimated();
      }
      data->state = LV_INDEV_STATE_REL;
      return;
    }
    if (gSleepStage == 1) {
      gSleepStage = 0;
      pendingWakeFromSleepClock = true;
      data->state = LV_INDEV_STATE_REL;
      return;
    }

    if (!touchActive) {
      touchActive = true;
      swipeConsumed = false;
      touchStartX = tx;
      touchStartY = ty;
    } else if (!swipeConsumed && !isApMode && !qsOpen && !pairingOverlay && !qrOverlay &&
               !hotspotOverlay && !colorPickerOverlay && !resetConfirmOverlay &&
               !gTimerModal && !gTimerAlertModal && !gSleepClockOverlay && !gSwModal && !gAlarmModal && !gAlarmAlertModal) {
      static unsigned long lastSwipeMs = 0;
      int16_t dx = (int16_t)tx - touchStartX;
      int16_t dy = (int16_t)ty - touchStartY;
      int swipeThresh = isPortraitMode ? 44 : 58;
      if ((millis() - lastSwipeMs > 280UL) && abs(dx) > swipeThresh && abs(dx) > abs(dy) * 2) {
        lastSwipeMs = millis();
        swipeConsumed = true;
        // Defer screen rebuild to loop() so LVGL never freezes mid-input-read
        pendingSwipeDir = (dx < 0) ? -1 : 1;
      }
    }

    data->state = swipeConsumed ? LV_INDEV_STATE_REL : LV_INDEV_STATE_PR;
    data->point.x = tx;
    data->point.y = ty;
  } else {
    touchActive = false;
    swipeConsumed = false;
    data->state = LV_INDEV_STATE_REL;
  }
}

// --- END OF PART 1 (Paste Part 2 directly below this line) ---

/* ============================================================================
 * 10. MODALS (PAIRING, QR, LOCAL HOTSPOT, COLOR PICKER, WIFI RESET CONFIRM)
 * ============================================================================ */
// Portrait-responsive modals (240x320 and 320x240)
void showPairingOverlay() {
  if (isNoneBleSlot(activeBleHost)) return;
  if (pairingOverlay) { lv_obj_del(pairingOverlay); pairingOverlay = nullptr; }

  pairingOverlay = lv_obj_create(lv_scr_act());
  lv_obj_set_size(pairingOverlay, curScreenW, curScreenH);
  lv_obj_set_pos(pairingOverlay, 0, 0);
  lv_obj_set_style_bg_color(pairingOverlay, lv_color_hex(COL_OLED_BG), 0);
  lv_obj_set_style_bg_opa(pairingOverlay, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(pairingOverlay, 0, 0);
  lv_obj_clear_flag(pairingOverlay, LV_OBJ_FLAG_SCROLLABLE);

  int cardW = isPortraitMode ? 220 : 286;
  int cardH = isPortraitMode ? 210 : 198;
  lv_obj_t *card = lv_obj_create(pairingOverlay);
  lv_obj_set_size(card, cardW, cardH);
  lv_obj_center(card);
  lv_obj_set_style_bg_color(card, lv_color_hex(COL_SURFACE), 0);
  lv_obj_set_style_radius(card, 20, 0);
  lv_obj_set_style_border_width(card, 1, 0);
  lv_obj_set_style_border_color(card, lv_color_hex(0x2D313A), 0);
  lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *title = lv_label_create(card);
  lv_label_set_text(title, isPortraitMode ? (LV_SYMBOL_BLUETOOTH " Pairing Mode") : (LV_SYMBOL_BLUETOOTH " Bluetooth Pairing Mode"));
  lv_obj_set_style_text_font(title, isPortraitMode ? &lv_font_montserrat_14 : &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(COL_ACCENT), 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

  lv_obj_t *devLbl = lv_label_create(card);
  String advName = getBleAdvertisedNameForSlot(activeBleHost);
  String friendly = getBleDeviceNameForSlot(activeBleHost);
  String nameTxt = "Connect to:\n" + advName + (friendly != advName ? (" (" + friendly + ")") : "");
  lv_label_set_text(devLbl, nameTxt.c_str());
  lv_obj_set_style_text_align(devLbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_font(devLbl, isPortraitMode ? &lv_font_montserrat_16 : &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(devLbl, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_align(devLbl, LV_ALIGN_CENTER, 0, -10);

  lv_obj_t *hint = lv_label_create(card);
  lv_label_set_text(hint, "Closes automatically once paired");
  lv_obj_set_width(hint, cardW - 24);
  lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(hint, lv_color_hex(COL_TEXT_MUTED), 0);
  lv_obj_align(hint, LV_ALIGN_CENTER, 0, 28);

  lv_obj_t *exitBtn = lv_btn_create(card);
  lv_obj_set_size(exitBtn, 154, 36);
  lv_obj_align(exitBtn, LV_ALIGN_BOTTOM_MID, 0, -2);
  lv_obj_set_style_bg_color(exitBtn, lv_color_hex(COL_DANGER), 0);
  lv_obj_set_style_radius(exitBtn, 18, 0);
  lv_obj_add_event_cb(exitBtn, [](lv_event_t *e) {
    blePairingActive = false;
    if (pairingOverlay) { lv_obj_del_async(pairingOverlay); pairingOverlay = nullptr; }
  }, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *eLbl = lv_label_create(exitBtn);
  lv_label_set_text(eLbl, "Exit Pairing");
  lv_obj_set_style_text_color(eLbl, lv_color_hex(COL_ON_DANGER), 0);
  lv_obj_center(eLbl);
}

void showCustomQrModal(const String &titleText, const String &payload) {
  if (qrOverlay) { lv_obj_del(qrOverlay); qrOverlay = nullptr; }

  qrOverlay = lv_obj_create(lv_scr_act());
  lv_obj_set_size(qrOverlay, curScreenW, curScreenH);
  lv_obj_set_pos(qrOverlay, 0, 0);
  lv_obj_set_style_bg_color(qrOverlay, lv_color_hex(COL_OLED_BG), 0);
  lv_obj_set_style_bg_opa(qrOverlay, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qrOverlay, 0, 0);
  lv_obj_set_style_pad_all(qrOverlay, 10, 0);
  lv_obj_clear_flag(qrOverlay, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *title = lv_label_create(qrOverlay);
  lv_label_set_text(title, titleText.c_str());
  lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_pos(title, 6, 6);

  lv_obj_t *qrCard = lv_obj_create(qrOverlay);
  lv_obj_set_size(qrCard, 138, 138);
  if (isPortraitMode) lv_obj_align(qrCard, LV_ALIGN_TOP_MID, 0, 34);
  else lv_obj_set_pos(qrCard, 6, 40);
  lv_obj_set_style_bg_color(qrCard, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_radius(qrCard, 12, 0);
  lv_obj_set_style_border_width(qrCard, 0, 0);
  lv_obj_set_style_pad_all(qrCard, 7, 0);
  lv_obj_clear_flag(qrCard, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *qr = lv_qrcode_create(qrCard, 124, lv_color_hex(0x000000), lv_color_hex(0xFFFFFF));
  lv_qrcode_update(qr, payload.c_str(), payload.length());
  lv_obj_center(qr);

  lv_obj_t *info = lv_label_create(qrOverlay);
  lv_label_set_text(info, payload.c_str());
  lv_obj_set_style_text_font(info, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(info, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_label_set_long_mode(info, LV_LABEL_LONG_WRAP);
  if (isPortraitMode) {
    lv_obj_set_width(info, 212);
    lv_obj_set_style_text_align(info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(info, LV_ALIGN_TOP_MID, 0, 184);
  } else {
    lv_obj_set_width(info, 144);
    lv_obj_set_pos(info, 154, 44);
  }

  lv_obj_t *closeBtn = lv_btn_create(qrOverlay);
  lv_obj_set_size(closeBtn, isPortraitMode ? 180 : 138, 38);
  if (isPortraitMode) lv_obj_align(closeBtn, LV_ALIGN_BOTTOM_MID, 0, -6);
  else lv_obj_set_pos(closeBtn, 154, 174);
  lv_obj_set_style_bg_color(closeBtn, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_radius(closeBtn, 19, 0);
  lv_obj_add_event_cb(closeBtn, [](lv_event_t *e) {
    if (qrOverlay) { lv_obj_del_async(qrOverlay); qrOverlay = nullptr; }
  }, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *cLbl = lv_label_create(closeBtn);
  lv_label_set_text(cLbl, LV_SYMBOL_CLOSE " Close");
  lv_obj_set_style_text_color(cLbl, lv_color_hex(COL_ON_ACCENT), 0);
  lv_obj_center(cLbl);
}

void showWebQrModal() {
  String url = localHotspotActive
    ? ("http://" + WiFi.softAPIP().toString())
    : ("http://" + WiFi.localIP().toString());
  showCustomQrModal("CheapDeck Studio", url);
}

void updateQsWifiVisual() {
  if (!qsWifiBtn || !qsWifiLbl) return;
  if (localHotspotActive) {
    lv_obj_set_style_bg_color(qsWifiBtn, lv_color_hex(COL_SUCCESS), 0);
    lv_obj_set_style_text_color(qsWifiLbl, lv_color_hex(COL_ON_SUCCESS), 0);
    String txt = String(LV_SYMBOL_WIFI) + " CheapDeck AP\n" + WiFi.softAPIP().toString();
    lv_label_set_text(qsWifiLbl, txt.c_str());
  } else if (WiFi.status() == WL_CONNECTED) {
    lv_obj_set_style_bg_color(qsWifiBtn, lv_color_hex(COL_ACCENT), 0);
    lv_obj_set_style_text_color(qsWifiLbl, lv_color_hex(COL_ON_ACCENT), 0);
    String dispSsid = activeWifiSsid.length() > 0 ? activeWifiSsid : wifiSsid;
    String txt = String(LV_SYMBOL_WIFI) + " " + dispSsid + "\n" + WiFi.localIP().toString();
    lv_label_set_text(qsWifiLbl, txt.c_str());
  } else {
    lv_obj_set_style_bg_color(qsWifiBtn, lv_color_hex(COL_SURFACE_HIGH), 0);
    lv_obj_set_style_text_color(qsWifiLbl, lv_color_hex(COL_TEXT_MUTED), 0);
    lv_label_set_text(qsWifiLbl, LV_SYMBOL_WIFI " Offline\nTap Hotspot");
  }
}

void updateQsHotspotVisual() {
  if (!qsApBtn || !qsApLbl) return;
  lv_obj_set_style_bg_color(qsApBtn, lv_color_hex(localHotspotActive ? COL_SUCCESS : COL_SURFACE_HIGH), 0);
  lv_obj_set_style_text_color(qsApLbl, lv_color_hex(localHotspotActive ? COL_ON_SUCCESS : COL_TEXT_PRIMARY), 0);
  lv_label_set_text(qsApLbl, localHotspotActive ? "AP: ON" : "AP: OFF");
}

void startLocalHotspot() {
  if (!localHotspotActive) {
    String pw = getEffectiveApPassword();
    WiFi.disconnect(false);
    delay(60);
    WiFi.mode(WIFI_AP);
    WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
    WiFi.softAP("CheapDeck AP", pw.c_str(), 1, 0, 4);
    delay(120);
    localHotspotActive = true;
    updateQsHotspotVisual();
    updateQsWifiVisual();
  }
}

void stopLocalHotspot() {
  if (localHotspotActive) {
    WiFi.softAPdisconnect(true);
    delay(60);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    if (!wifiSsid.isEmpty()) {
      WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
    }
    localHotspotActive = false;
    updateQsHotspotVisual();
    updateQsWifiVisual();
  }
}

void showHotspotModal() {
  if (hotspotOverlay) { lv_obj_del(hotspotOverlay); hotspotOverlay = nullptr; }
  startLocalHotspot();

  hotspotOverlay = lv_obj_create(lv_scr_act());
  lv_obj_set_size(hotspotOverlay, curScreenW, curScreenH);
  lv_obj_set_pos(hotspotOverlay, 0, 0);
  lv_obj_set_style_bg_color(hotspotOverlay, lv_color_hex(COL_OLED_BG), 0);
  lv_obj_set_style_bg_opa(hotspotOverlay, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(hotspotOverlay, 0, 0);
  lv_obj_set_style_pad_all(hotspotOverlay, 10, 0);
  lv_obj_clear_flag(hotspotOverlay, LV_OBJ_FLAG_SCROLLABLE);

  String pw = getEffectiveApPassword();
  String qrPayload = "WIFI:T:WPA;S:CheapDeck AP;P:" + pw + ";;";

  lv_obj_t *title = lv_label_create(hotspotOverlay);
  lv_label_set_text(title, "Local Hotspot Active");
  lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(COL_SUCCESS), 0);
  lv_obj_set_pos(title, 6, 6);

  lv_obj_t *qrCard = lv_obj_create(hotspotOverlay);
  lv_obj_set_size(qrCard, 134, 134);
  if (isPortraitMode) lv_obj_align(qrCard, LV_ALIGN_TOP_MID, 0, 32);
  else lv_obj_set_pos(qrCard, 6, 42);
  lv_obj_set_style_bg_color(qrCard, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_radius(qrCard, 12, 0);
  lv_obj_set_style_border_width(qrCard, 0, 0);
  lv_obj_set_style_pad_all(qrCard, 7, 0);
  lv_obj_clear_flag(qrCard, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *qr = lv_qrcode_create(qrCard, 120, lv_color_hex(0x000000), lv_color_hex(0xFFFFFF));
  lv_qrcode_update(qr, qrPayload.c_str(), qrPayload.length());
  lv_obj_center(qr);

  lv_obj_t *info = lv_label_create(hotspotOverlay);
  String infoTxt = "SSID: CheapDeck AP\nPass: " + pw + "\nhttp://" + WiFi.softAPIP().toString();
  lv_label_set_text(info, infoTxt.c_str());
  lv_obj_set_style_text_font(info, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(info, lv_color_hex(COL_TEXT_PRIMARY), 0);
  if (isPortraitMode) {
    lv_obj_set_width(info, 212);
    lv_obj_set_style_text_align(info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(info, LV_ALIGN_TOP_MID, 0, 174);
  } else {
    lv_obj_set_width(info, 148);
    lv_obj_set_pos(info, 152, 42);
  }

  lv_obj_t *stopBtn = lv_btn_create(hotspotOverlay);
  lv_obj_set_size(stopBtn, isPortraitMode ? 104 : 142, 34);
  if (isPortraitMode) lv_obj_align(stopBtn, LV_ALIGN_BOTTOM_LEFT, 0, -4);
  else lv_obj_set_pos(stopBtn, 152, 138);
  lv_obj_set_style_bg_color(stopBtn, lv_color_hex(COL_DANGER), 0);
  lv_obj_set_style_radius(stopBtn, 17, 0);
  lv_obj_add_event_cb(stopBtn, [](lv_event_t *e) {
    stopLocalHotspot();
    if (hotspotOverlay) { lv_obj_del_async(hotspotOverlay); hotspotOverlay = nullptr; }
  }, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *sLbl = lv_label_create(stopBtn);
  lv_label_set_text(sLbl, isPortraitMode ? "Stop AP" : "Stop Hotspot");
  lv_obj_set_style_text_font(sLbl, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(sLbl, lv_color_hex(COL_ON_DANGER), 0);
  lv_obj_center(sLbl);

  lv_obj_t *closeBtn = lv_btn_create(hotspotOverlay);
  lv_obj_set_size(closeBtn, isPortraitMode ? 104 : 142, 34);
  if (isPortraitMode) lv_obj_align(closeBtn, LV_ALIGN_BOTTOM_RIGHT, 0, -4);
  else lv_obj_set_pos(closeBtn, 152, 178);
  lv_obj_set_style_bg_color(closeBtn, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_radius(closeBtn, 17, 0);
  lv_obj_add_event_cb(closeBtn, [](lv_event_t *e) {
    if (hotspotOverlay) { lv_obj_del_async(hotspotOverlay); hotspotOverlay = nullptr; }
  }, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *cLbl = lv_label_create(closeBtn);
  lv_label_set_text(cLbl, isPortraitMode ? "Hide" : (LV_SYMBOL_CLOSE " Hide (Keep On)"));
  lv_obj_set_style_text_font(cLbl, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(cLbl, lv_color_hex(COL_ON_ACCENT), 0);
  lv_obj_center(cLbl);
}

void showColorPickerModal(const String &titleText, const String &entity) {
  if (colorPickerOverlay) { lv_obj_del(colorPickerOverlay); colorPickerOverlay = nullptr; }
  pendingColorEntity = entity;

  colorPickerOverlay = lv_obj_create(lv_scr_act());
  lv_obj_set_size(colorPickerOverlay, curScreenW, curScreenH);
  lv_obj_set_pos(colorPickerOverlay, 0, 0);
  lv_obj_set_style_bg_color(colorPickerOverlay, lv_color_hex(COL_OLED_BG), 0);
  lv_obj_set_style_bg_opa(colorPickerOverlay, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(colorPickerOverlay, 0, 0);
  lv_obj_set_style_pad_all(colorPickerOverlay, 10, 0);
  lv_obj_clear_flag(colorPickerOverlay, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *title = lv_label_create(colorPickerOverlay);
  lv_label_set_text(title, titleText.c_str());
  lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_pos(title, 6, 4);

  activeColorWheel = lv_colorwheel_create(colorPickerOverlay, true);
  lv_obj_set_size(activeColorWheel, 148, 148);
  if (isPortraitMode) lv_obj_align(activeColorWheel, LV_ALIGN_TOP_MID, 0, 32);
  else lv_obj_set_pos(activeColorWheel, 10, 42);
  lv_obj_add_event_cb(activeColorWheel, [](lv_event_t *e) {
    if (!activeColorWheel) return;
    lv_color_t c = lv_colorwheel_get_rgb(activeColorWheel);
    uint32_t c32 = lv_color_to32(c);
    callHaLightColor(pendingColorEntity, (c32 >> 16) & 0xFF, (c32 >> 8) & 0xFF, c32 & 0xFF, "on");
  }, LV_EVENT_RELEASED, nullptr);

  static const uint32_t presets[6] = { 0xFFD8A8, 0xFFFFFF, 0xFF5252, 0x4CAF50, 0x448AFF, 0xCE93D8 };
  for (int i = 0; i < 6; i++) {
    lv_obj_t *sw = lv_btn_create(colorPickerOverlay);
    if (isPortraitMode) {
      lv_obj_set_size(sw, 32, 32);
      lv_obj_set_pos(sw, 6 + i * 35, 196);
      lv_obj_set_style_radius(sw, 16, 0);
    } else {
      lv_obj_set_size(sw, 40, 40);
      lv_obj_set_pos(sw, 174 + (i % 3) * 46, 46 + (i / 3) * 48);
      lv_obj_set_style_radius(sw, 20, 0);
    }
    lv_obj_set_style_bg_color(sw, lv_color_hex(presets[i]), 0);
    lv_obj_set_user_data(sw, (void *)(uintptr_t)presets[i]);
    lv_obj_add_event_cb(sw, [](lv_event_t *e) {
      uint32_t hex = (uint32_t)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
      if (activeColorWheel) lv_colorwheel_set_rgb(activeColorWheel, lv_color_hex(hex));
      callHaLightColor(pendingColorEntity, (hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF, "on");
    }, LV_EVENT_CLICKED, nullptr);
  }

  lv_obj_t *doneBtn = lv_btn_create(colorPickerOverlay);
  lv_obj_set_size(doneBtn, isPortraitMode ? 180 : 132, 38);
  if (isPortraitMode) lv_obj_align(doneBtn, LV_ALIGN_BOTTOM_MID, 0, -6);
  else lv_obj_set_pos(doneBtn, 174, 162);
  lv_obj_set_style_bg_color(doneBtn, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_radius(doneBtn, 19, 0);
  lv_obj_add_event_cb(doneBtn, [](lv_event_t *e) {
    activeColorWheel = nullptr;
    if (colorPickerOverlay) { lv_obj_del_async(colorPickerOverlay); colorPickerOverlay = nullptr; }
  }, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *dLbl = lv_label_create(doneBtn);
  lv_label_set_text(dLbl, LV_SYMBOL_OK " Done");
  lv_obj_set_style_text_color(dLbl, lv_color_hex(COL_ON_ACCENT), 0);
  lv_obj_center(dLbl);
}

void showResetWifiConfirm() {
  if (resetConfirmOverlay) { lv_obj_del(resetConfirmOverlay); resetConfirmOverlay = nullptr; }

  resetConfirmOverlay = lv_obj_create(lv_scr_act());
  lv_obj_set_size(resetConfirmOverlay, curScreenW, curScreenH);
  lv_obj_set_pos(resetConfirmOverlay, 0, 0);
  lv_obj_set_style_bg_color(resetConfirmOverlay, lv_color_hex(COL_OLED_BG), 0);
  lv_obj_set_style_bg_opa(resetConfirmOverlay, LV_OPA_80, 0);
  lv_obj_set_style_border_width(resetConfirmOverlay, 0, 0);
  lv_obj_clear_flag(resetConfirmOverlay, LV_OBJ_FLAG_SCROLLABLE);

  int boxW = isPortraitMode ? 220 : 274;
  lv_obj_t *box = lv_obj_create(resetConfirmOverlay);
  lv_obj_set_size(box, boxW, 164);
  lv_obj_center(box);
  lv_obj_set_style_bg_color(box, lv_color_hex(COL_SURFACE), 0);
  lv_obj_set_style_radius(box, 18, 0);
  lv_obj_set_style_border_width(box, 1, 0);
  lv_obj_set_style_border_color(box, lv_color_hex(0x2D313A), 0);
  lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *title = lv_label_create(box);
  lv_label_set_text(title, "Reset Wi-Fi?");
  lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(COL_DANGER), 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 4);

  lv_obj_t *msg = lv_label_create(box);
  lv_label_set_text(msg, "Reboots into Wi-Fi setup AP.\nProfiles & buttons stay saved.");
  lv_obj_set_width(msg, boxW - 24);
  lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_font(msg, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(msg, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_align(msg, LV_ALIGN_CENTER, 0, -4);

  int btnW = isPortraitMode ? 90 : 108;
  lv_obj_t *cancelBtn = lv_btn_create(box);
  lv_obj_set_size(cancelBtn, btnW, 34);
  lv_obj_align(cancelBtn, LV_ALIGN_BOTTOM_LEFT, 4, -2);
  lv_obj_set_style_bg_color(cancelBtn, lv_color_hex(COL_SURFACE_HIGH), 0);
  lv_obj_set_style_radius(cancelBtn, 17, 0);
  lv_obj_add_event_cb(cancelBtn, [](lv_event_t *e) {
    if (resetConfirmOverlay) { lv_obj_del_async(resetConfirmOverlay); resetConfirmOverlay = nullptr; }
  }, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *cLbl = lv_label_create(cancelBtn);
  lv_label_set_text(cLbl, "Cancel");
  lv_obj_set_style_text_color(cLbl, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_center(cLbl);

  lv_obj_t *okBtn = lv_btn_create(box);
  lv_obj_set_size(okBtn, btnW, 34);
  lv_obj_align(okBtn, LV_ALIGN_BOTTOM_RIGHT, -4, -2);
  lv_obj_set_style_bg_color(okBtn, lv_color_hex(COL_DANGER), 0);
  lv_obj_set_style_radius(okBtn, 17, 0);
  lv_obj_add_event_cb(okBtn, [](lv_event_t *e) {
    pendingResetWifi = true;
  }, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *oLbl = lv_label_create(okBtn);
  lv_label_set_text(oLbl, "Reset");
  lv_obj_set_style_text_color(oLbl, lv_color_hex(COL_ON_DANGER), 0);
  lv_obj_center(oLbl);
}

/* ============================================================================
 * 11. ANIMATED GOOGLE PIXEL-STYLE QUICK SETTINGS SHADE (WITH 4TH "NONE" SLOT)
 * ============================================================================ */

// ================= V4 UPGRADES: BACK-LED, TIMERS, BADGES, QS PAGINATION =================
#define V4_PATCHED_MARKER 1

// --- Quick Settings Row Pagination State ---
lv_obj_t *qsDevRow = nullptr;
int qsDevOffset = 0;
int qsProfOffset = 0;

// --- Toggle Badge State Tracking ---
struct ToggleBadgeBind {
  lv_obj_t *badgeLbl;
  String type;
  String value;
  bool stateOn;
};
ToggleBadgeBind gToggleBadges[24];
int gToggleBadgeCount = 0;

// Back-LED disabled on CYD
bool gTimerAlertActive = false;
void initBackLed() {}
void updateBackLedLoop() {}
void cycleBackLedMode() {}

// --- Independent Countdown / Pomodoro Timers ---
#define MAX_DECK_TIMERS 16
struct DeckTimer {
  bool used = false;
  String key;
  String name;
  uint32_t presetSec = 300;
  uint32_t setSec = 300;
  uint32_t remSec = 300;
  bool running = false;
  bool paused = false;
  bool finished = false;
  unsigned long lastTickMs = 0;
};
DeckTimer gTimers[MAX_DECK_TIMERS];

struct TimerTileBind {
  lv_obj_t *statusLbl;
  int timerSlot;
};
TimerTileBind gTimerBinds[MAX_DECK_TIMERS];
int gTimerBindCount = 0;

lv_obj_t *gTimerModal = nullptr;
lv_obj_t *gTimerArc = nullptr;
lv_obj_t *gTimerTimeLbl = nullptr;
lv_obj_t *gTimerSubLbl = nullptr;
lv_obj_t *gTimerPauseBtnLbl = nullptr;
int gTimerModalSlot = -1;

lv_obj_t *gTimerAlertModal = nullptr;
int gTimerAlertSlot = -1;

static String formatTimerMMSS(uint32_t totalSec) {
  uint32_t m = totalSec / 60;
  uint32_t s = totalSec % 60;
  char buf[16];
  snprintf(buf, sizeof(buf), "%02lu:%02lu", (unsigned long)m, (unsigned long)s);
  return String(buf);
}

int getOrCreateTimerSlot(const String &key, const String &name, const String &valStr) {
  int mins = valStr.toInt();
  if (mins <= 0) mins = 5;
  if (mins > 180) mins = 180;
  uint32_t pSec = (uint32_t)mins * 60;

  for (int i = 0; i < MAX_DECK_TIMERS; i++) {
    if (gTimers[i].used && gTimers[i].key == key) {
      gTimers[i].name = name.length() ? name : "Timer";
      if (!gTimers[i].running && !gTimers[i].paused && gTimers[i].presetSec != pSec) {
        gTimers[i].presetSec = pSec;
        gTimers[i].setSec = pSec;
        gTimers[i].remSec = pSec;
      }
      return i;
    }
  }
  for (int i = 0; i < MAX_DECK_TIMERS; i++) {
    if (!gTimers[i].used) {
      gTimers[i].used = true;
      gTimers[i].key = key;
      gTimers[i].name = name.length() ? name : "Timer";
      gTimers[i].presetSec = pSec;
      gTimers[i].setSec = pSec;
      gTimers[i].remSec = pSec;
      gTimers[i].running = false;
      gTimers[i].paused = false;
      gTimers[i].finished = false;
      gTimers[i].lastTickMs = millis();
      return i;
    }
  }
  return 0;
}

void updateTimerTileLabels(int slot) {
  if (slot < 0 || slot >= MAX_DECK_TIMERS) return;
  DeckTimer &tm = gTimers[slot];
  String txt;
  if (tm.running) txt = formatTimerMMSS(tm.remSec);
  else if (tm.paused) txt = String(LV_SYMBOL_PAUSE " ") + formatTimerMMSS(tm.remSec);
  else txt = "Start";
  for (int i = 0; i < gTimerBindCount; i++) {
    if (gTimerBinds[i].timerSlot == slot && gTimerBinds[i].statusLbl && lv_obj_is_valid(gTimerBinds[i].statusLbl)) {
      lv_label_set_text(gTimerBinds[i].statusLbl, txt.c_str());
    }
  }
}

void closeTimerModal() {
  if (gTimerModal && lv_obj_is_valid(gTimerModal)) lv_obj_del(gTimerModal);
  gTimerModal = nullptr;
  gTimerArc = nullptr;
  gTimerTimeLbl = nullptr;
  gTimerSubLbl = nullptr;
  gTimerPauseBtnLbl = nullptr;
  gTimerModalSlot = -1;
}

void openTimerModal(int slot);

void closeTimerAlert() {
  if (gTimerAlertModal && lv_obj_is_valid(gTimerAlertModal)) lv_obj_del(gTimerAlertModal);
  gTimerAlertModal = nullptr;
  gTimerAlertSlot = -1;
  gTimerAlertActive = false;
}

void showTimerAlert(int slot) {
  if (slot < 0 || slot >= MAX_DECK_TIMERS) return;
  closeTimerModal();
  closeTimerAlert();
  gTimerAlertSlot = slot;
  gTimerAlertActive = true;
  if (isAsleep) wakeScreenAnimated();

  int sw = curScreenW;
  int sh = curScreenH;
  bool port = isPortraitMode;

  gTimerAlertModal = lv_obj_create(lv_scr_act());
  lv_obj_set_size(gTimerAlertModal, sw, sh);
  lv_obj_set_pos(gTimerAlertModal, 0, 0);
  lv_obj_set_style_bg_color(gTimerAlertModal, lv_color_hex(0x18090B), 0);
  lv_obj_set_style_bg_opa(gTimerAlertModal, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(gTimerAlertModal, 4, 0);
  lv_obj_set_style_border_color(gTimerAlertModal, lv_color_hex(COL_DANGER), 0);
  lv_obj_set_style_radius(gTimerAlertModal, 0, 0);
  lv_obj_clear_flag(gTimerAlertModal, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *iconLbl = lv_label_create(gTimerAlertModal);
  lv_label_set_text(iconLbl, LV_SYMBOL_BELL);
  lv_obj_set_style_text_color(iconLbl, lv_color_hex(COL_DANGER), 0);
  lv_obj_set_style_text_font(iconLbl, &lv_font_montserrat_20, 0);
  lv_obj_align(iconLbl, LV_ALIGN_TOP_MID, 0, port ? 36 : 18);

  lv_obj_t *titleLbl = lv_label_create(gTimerAlertModal);
  lv_label_set_text(titleLbl, "TIME'S UP!");
  lv_obj_set_style_text_color(titleLbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(titleLbl, &lv_font_montserrat_20, 0);
  lv_obj_align(titleLbl, LV_ALIGN_TOP_MID, 0, port ? 74 : 52);

  lv_obj_t *nameLbl = lv_label_create(gTimerAlertModal);
  lv_label_set_text(nameLbl, gTimers[slot].name.c_str());
  lv_obj_set_style_text_color(nameLbl, lv_color_hex(COL_DANGER), 0);
  lv_obj_set_style_text_font(nameLbl, &lv_font_montserrat_16, 0);
  lv_label_set_long_mode(nameLbl, LV_LABEL_LONG_DOT);
  lv_obj_set_width(nameLbl, sw - 32);
  lv_obj_set_style_text_align(nameLbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(nameLbl, LV_ALIGN_TOP_MID, 0, port ? 114 : 88);

  lv_obj_t *btnDismiss = lv_btn_create(gTimerAlertModal);
  lv_obj_set_size(btnDismiss, port ? (sw - 48) : 132, 46);
  lv_obj_set_style_bg_color(btnDismiss, lv_color_hex(COL_DANGER), 0);
  lv_obj_set_style_radius(btnDismiss, 14, 0);
  lv_obj_align(btnDismiss, port ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_BOTTOM_LEFT, port ? 0 : 20, port ? -74 : -20);
  lv_obj_t *dl = lv_label_create(btnDismiss);
  lv_label_set_text(dl, "Dismiss");
  lv_obj_set_style_text_color(dl, lv_color_hex(COL_ON_DANGER), 0);
  lv_obj_set_style_text_font(dl, &lv_font_montserrat_16, 0);
  lv_obj_center(dl);
  lv_obj_add_event_cb(btnDismiss, [](lv_event_t *e) {
    int sl = gTimerAlertSlot;
    closeTimerAlert();
    if (sl >= 0 && sl < MAX_DECK_TIMERS) {
      gTimers[sl].finished = false;
      gTimers[sl].remSec = gTimers[sl].setSec;
      updateTimerTileLabels(sl);
    }
  }, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *btnRestart = lv_btn_create(gTimerAlertModal);
  lv_obj_set_size(btnRestart, port ? (sw - 48) : 132, 46);
  lv_obj_set_style_bg_color(btnRestart, lv_color_hex(COL_SURFACE_HIGH), 0);
  lv_obj_set_style_radius(btnRestart, 14, 0);
  lv_obj_align(btnRestart, port ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_BOTTOM_RIGHT, port ? 0 : -20, port ? -18 : -20);
  lv_obj_t *rl = lv_label_create(btnRestart);
  lv_label_set_text(rl, "Restart");
  lv_obj_set_style_text_color(rl, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_set_style_text_font(rl, &lv_font_montserrat_16, 0);
  lv_obj_center(rl);
  lv_obj_add_event_cb(btnRestart, [](lv_event_t *e) {
    int sl = gTimerAlertSlot;
    closeTimerAlert();
    if (sl >= 0 && sl < MAX_DECK_TIMERS) {
      gTimers[sl].finished = false;
      gTimers[sl].remSec = gTimers[sl].setSec;
      gTimers[sl].running = true;
      gTimers[sl].paused = false;
      gTimers[sl].lastTickMs = millis();
      updateTimerTileLabels(sl);
    }
  }, LV_EVENT_CLICKED, nullptr);
}

void refreshTimerModalVisuals() {
  if (!gTimerModal || gTimerModalSlot < 0 || gTimerModalSlot >= MAX_DECK_TIMERS) return;
  DeckTimer &tm = gTimers[gTimerModalSlot];
  if (gTimerTimeLbl && lv_obj_is_valid(gTimerTimeLbl)) {
    uint32_t showSec = (tm.running || tm.paused) ? tm.remSec : tm.setSec;
    lv_label_set_text(gTimerTimeLbl, formatTimerMMSS(showSec).c_str());
  }
  if (gTimerArc && lv_obj_is_valid(gTimerArc)) {
    int pct = (tm.setSec > 0) ? (int)((tm.remSec * 1000UL) / tm.setSec) : 0;
    lv_arc_set_value(gTimerArc, pct);
  }
  if (gTimerSubLbl && lv_obj_is_valid(gTimerSubLbl)) {
    lv_label_set_text(gTimerSubLbl, tm.paused ? "PAUSED" : "RUNNING");
  }
  if (gTimerPauseBtnLbl && lv_obj_is_valid(gTimerPauseBtnLbl)) {
    lv_label_set_text(gTimerPauseBtnLbl, tm.paused ? LV_SYMBOL_PLAY " Resume" : LV_SYMBOL_PAUSE " Pause");
  }
}

void openTimerModal(int slot) {
  if (slot < 0 || slot >= MAX_DECK_TIMERS) return;
  closeTimerModal();
  gTimerModalSlot = slot;
  DeckTimer &tm = gTimers[slot];

  int sw = curScreenW;
  int sh = curScreenH;
  bool port = isPortraitMode;

  gTimerModal = lv_obj_create(lv_scr_act());
  lv_obj_set_size(gTimerModal, sw, sh);
  lv_obj_set_pos(gTimerModal, 0, 0);
  lv_obj_set_style_bg_color(gTimerModal, lv_color_hex(0x0D0F14), 0);
  lv_obj_set_style_bg_opa(gTimerModal, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(gTimerModal, 0, 0);
  lv_obj_set_style_radius(gTimerModal, 0, 0);
  lv_obj_set_style_pad_all(gTimerModal, 10, 0);
  lv_obj_clear_flag(gTimerModal, LV_OBJ_FLAG_SCROLLABLE);

  if (!tm.running && !tm.paused) {
    // === IDLE SETUP VIEW ===
    lv_obj_t *leftBox = lv_obj_create(gTimerModal);
    lv_obj_set_size(leftBox, port ? (sw - 20) : (sw / 2 - 8), port ? 156 : (sh - 20));
    lv_obj_align(leftBox, port ? LV_ALIGN_TOP_MID : LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(leftBox, lv_color_hex(COL_SURFACE), 0);
    lv_obj_set_style_border_width(leftBox, 1, 0);
    lv_obj_set_style_border_color(leftBox, lv_color_hex(0x2A2D36), 0);
    lv_obj_set_style_radius(leftBox, 16, 0);
    lv_obj_clear_flag(leftBox, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *capLbl = lv_label_create(leftBox);
    lv_label_set_text(capLbl, "SET MINUTES");
    lv_obj_set_style_text_color(capLbl, lv_color_hex(COL_TEXT_MUTED), 0);
    lv_obj_set_style_text_font(capLbl, &lv_font_montserrat_12, 0);
    lv_obj_align(capLbl, LV_ALIGN_TOP_MID, 0, 4);

    gTimerTimeLbl = lv_label_create(leftBox);
    lv_label_set_text(gTimerTimeLbl, formatTimerMMSS(tm.setSec).c_str());
    lv_obj_set_style_text_color(gTimerTimeLbl, lv_color_hex(COL_ACCENT), 0);
    lv_obj_set_style_text_font(gTimerTimeLbl, &lv_font_montserrat_20, 0);
    lv_obj_align(gTimerTimeLbl, LV_ALIGN_CENTER, 0, -14);

    const char *deltasLbl[4] = { "-5m", "-1m", "+1m", "+5m" };
    static const int deltasSec[4] = { -300, -60, 60, 300 };
    lv_obj_t *btnRow = lv_obj_create(leftBox);
    lv_obj_set_size(btnRow, lv_pct(100), 42);
    lv_obj_align(btnRow, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(btnRow, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(btnRow, 0, 0);
    lv_obj_set_style_pad_all(btnRow, 0, 0);
    lv_obj_set_flex_flow(btnRow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btnRow, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(btnRow, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < 4; i++) {
      lv_obj_t *b = lv_btn_create(btnRow);
      lv_obj_set_size(b, port ? 44 : 31, 34);
      lv_obj_set_style_bg_color(b, lv_color_hex(COL_SURFACE_HIGH), 0);
      lv_obj_set_style_radius(b, 10, 0);
      lv_obj_set_style_pad_all(b, 0, 0);
      lv_obj_t *l = lv_label_create(b);
      lv_label_set_text(l, deltasLbl[i]);
      lv_obj_set_style_text_color(l, lv_color_hex(COL_TEXT_PRIMARY), 0);
      lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
      lv_obj_center(l);
      lv_obj_add_event_cb(b, [](lv_event_t *e) {
        int dSec = *(const int *)lv_event_get_user_data(e);
        if (gTimerModalSlot < 0) return;
        DeckTimer &t = gTimers[gTimerModalSlot];
        long ns = (long)t.setSec + dSec;
        if (ns < 60) ns = 60;
        if (ns > 10800) ns = 10800;
        t.setSec = (uint32_t)ns;
        t.remSec = t.setSec;
        refreshTimerModalVisuals();
      }, LV_EVENT_CLICKED, (void *)&deltasSec[i]);
    }

    lv_obj_t *rightBox = lv_obj_create(gTimerModal);
    lv_obj_set_size(rightBox, port ? (sw - 20) : (sw / 2 - 16), port ? (sh - 184) : (sh - 20));
    lv_obj_align(rightBox, port ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_opa(rightBox, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(rightBox, 0, 0);
    lv_obj_set_style_pad_all(rightBox, 4, 0);
    lv_obj_set_flex_flow(rightBox, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(rightBox, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(rightBox, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *nameLbl = lv_label_create(rightBox);
    lv_label_set_text(nameLbl, tm.name.c_str());
    lv_obj_set_style_text_color(nameLbl, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_font(nameLbl, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(nameLbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(nameLbl, lv_pct(100));
    lv_obj_set_style_text_align(nameLbl, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t *btnStart = lv_btn_create(rightBox);
    lv_obj_set_size(btnStart, lv_pct(95), 46);
    lv_obj_set_style_bg_color(btnStart, lv_color_hex(COL_SUCCESS), 0);
    lv_obj_set_style_radius(btnStart, 14, 0);
    lv_obj_t *sl = lv_label_create(btnStart);
    lv_label_set_text(sl, LV_SYMBOL_PLAY " Start");
    lv_obj_set_style_text_color(sl, lv_color_hex(COL_ON_SUCCESS), 0);
    lv_obj_set_style_text_font(sl, &lv_font_montserrat_16, 0);
    lv_obj_center(sl);
    lv_obj_add_event_cb(btnStart, [](lv_event_t *e) {
      int sIdx = gTimerModalSlot;
      if (sIdx < 0) return;
      DeckTimer &t = gTimers[sIdx];
      t.remSec = t.setSec;
      t.running = true;
      t.paused = false;
      t.finished = false;
      t.lastTickMs = millis();
      updateTimerTileLabels(sIdx);
      openTimerModal(sIdx);
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btnClose = lv_btn_create(rightBox);
    lv_obj_set_size(btnClose, lv_pct(95), 36);
    lv_obj_set_style_bg_color(btnClose, lv_color_hex(COL_SURFACE_HIGH), 0);
    lv_obj_set_style_radius(btnClose, 12, 0);
    lv_obj_t *cl = lv_label_create(btnClose);
    lv_label_set_text(cl, "Close");
    lv_obj_set_style_text_color(cl, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_font(cl, &lv_font_montserrat_14, 0);
    lv_obj_center(cl);
    lv_obj_add_event_cb(btnClose, [](lv_event_t *e) { closeTimerModal(); }, LV_EVENT_CLICKED, nullptr);
  } else {
    // === RUNNING / PAUSED VIEW ===
    int arcSize = port ? 146 : 142;
    gTimerArc = lv_arc_create(gTimerModal);
    lv_obj_set_size(gTimerArc, arcSize, arcSize);
    lv_obj_align(gTimerArc, port ? LV_ALIGN_TOP_MID : LV_ALIGN_LEFT_MID, port ? 0 : 8, port ? 26 : 0);
    lv_arc_set_rotation(gTimerArc, 270);
    lv_arc_set_bg_angles(gTimerArc, 0, 360);
    lv_arc_set_range(gTimerArc, 0, 1000);
    int pct = (tm.setSec > 0) ? (int)((tm.remSec * 1000UL) / tm.setSec) : 0;
    lv_arc_set_value(gTimerArc, pct);
    lv_obj_remove_style(gTimerArc, nullptr, LV_PART_KNOB);
    lv_obj_clear_flag(gTimerArc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(gTimerArc, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_width(gTimerArc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(gTimerArc, lv_color_hex(COL_SURFACE_HIGH), LV_PART_MAIN);
    lv_obj_set_style_arc_color(gTimerArc, lv_color_hex(COL_ACCENT), LV_PART_INDICATOR);

    gTimerTimeLbl = lv_label_create(gTimerArc);
    lv_label_set_text(gTimerTimeLbl, formatTimerMMSS(tm.remSec).c_str());
    lv_obj_set_style_text_color(gTimerTimeLbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(gTimerTimeLbl, &lv_font_montserrat_20, 0);
    lv_obj_align(gTimerTimeLbl, LV_ALIGN_CENTER, 0, -6);

    gTimerSubLbl = lv_label_create(gTimerArc);
    lv_label_set_text(gTimerSubLbl, tm.paused ? "PAUSED" : "RUNNING");
    lv_obj_set_style_text_color(gTimerSubLbl, lv_color_hex(COL_TEXT_MUTED), 0);
    lv_obj_set_style_text_font(gTimerSubLbl, &lv_font_montserrat_12, 0);
    lv_obj_align(gTimerSubLbl, LV_ALIGN_CENTER, 0, 16);

    lv_obj_t *rightBox = lv_obj_create(gTimerModal);
    lv_obj_set_size(rightBox, port ? (sw - 20) : (sw - arcSize - 30), port ? (sh - arcSize - 54) : (sh - 20));
    lv_obj_align(rightBox, port ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_opa(rightBox, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(rightBox, 0, 0);
    lv_obj_set_style_pad_all(rightBox, 2, 0);
    lv_obj_set_flex_flow(rightBox, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(rightBox, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(rightBox, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *nameLbl = lv_label_create(port ? gTimerModal : rightBox);
    lv_label_set_text(nameLbl, tm.name.c_str());
    lv_obj_set_style_text_color(nameLbl, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_font(nameLbl, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(nameLbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(nameLbl, port ? (sw - 24) : lv_pct(100));
    lv_obj_set_style_text_align(nameLbl, LV_TEXT_ALIGN_CENTER, 0);
    if (port) lv_obj_align(nameLbl, LV_ALIGN_TOP_MID, 0, 2);

    lv_obj_t *btnPause = lv_btn_create(rightBox);
    lv_obj_set_size(btnPause, lv_pct(96), 40);
    lv_obj_set_style_bg_color(btnPause, lv_color_hex(COL_ACCENT), 0);
    lv_obj_set_style_radius(btnPause, 12, 0);
    gTimerPauseBtnLbl = lv_label_create(btnPause);
    lv_label_set_text(gTimerPauseBtnLbl, tm.paused ? LV_SYMBOL_PLAY " Resume" : LV_SYMBOL_PAUSE " Pause");
    lv_obj_set_style_text_color(gTimerPauseBtnLbl, lv_color_hex(COL_ON_ACCENT), 0);
    lv_obj_set_style_text_font(gTimerPauseBtnLbl, &lv_font_montserrat_14, 0);
    lv_obj_center(gTimerPauseBtnLbl);
    lv_obj_add_event_cb(btnPause, [](lv_event_t *e) {
      if (gTimerModalSlot < 0) return;
      DeckTimer &t = gTimers[gTimerModalSlot];
      if (t.running) {
        t.running = false;
        t.paused = true;
      } else {
        t.running = true;
        t.paused = false;
        t.lastTickMs = millis();
      }
      updateTimerTileLabels(gTimerModalSlot);
      refreshTimerModalVisuals();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btnReset = lv_btn_create(rightBox);
    lv_obj_set_size(btnReset, lv_pct(96), 38);
    lv_obj_set_style_bg_color(btnReset, lv_color_hex(COL_DANGER), 0);
    lv_obj_set_style_radius(btnReset, 12, 0);
    lv_obj_t *rl = lv_label_create(btnReset);
    lv_label_set_text(rl, LV_SYMBOL_STOP " Reset");
    lv_obj_set_style_text_color(rl, lv_color_hex(COL_ON_DANGER), 0);
    lv_obj_set_style_text_font(rl, &lv_font_montserrat_14, 0);
    lv_obj_center(rl);
    lv_obj_add_event_cb(btnReset, [](lv_event_t *e) {
      int sIdx = gTimerModalSlot;
      if (sIdx < 0) return;
      DeckTimer &t = gTimers[sIdx];
      t.running = false;
      t.paused = false;
      t.finished = false;
      t.remSec = t.setSec;
      updateTimerTileLabels(sIdx);
      openTimerModal(sIdx);
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btnClose = lv_btn_create(rightBox);
    lv_obj_set_size(btnClose, lv_pct(96), 34);
    lv_obj_set_style_bg_color(btnClose, lv_color_hex(COL_SURFACE_HIGH), 0);
    lv_obj_set_style_radius(btnClose, 12, 0);
    lv_obj_t *cl = lv_label_create(btnClose);
    lv_label_set_text(cl, "Back");
    lv_obj_set_style_text_color(cl, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_font(cl, &lv_font_montserrat_14, 0);
    lv_obj_center(cl);
    lv_obj_add_event_cb(btnClose, [](lv_event_t *e) { closeTimerModal(); }, LV_EVENT_CLICKED, nullptr);
  }
}

void tickTimersLoop() {
  tickStopwatchesLoop();
  unsigned long now = millis();
  for (int i = 0; i < MAX_DECK_TIMERS; i++) {
    if (!gTimers[i].used || !gTimers[i].running) continue;
    if (now - gTimers[i].lastTickMs >= 1000) {
      uint32_t elapsed = (now - gTimers[i].lastTickMs) / 1000;
      gTimers[i].lastTickMs += elapsed * 1000UL;
      if (elapsed >= gTimers[i].remSec) {
        gTimers[i].remSec = 0;
        gTimers[i].running = false;
        gTimers[i].paused = false;
        gTimers[i].finished = true;
        updateTimerTileLabels(i);
        showTimerAlert(i);
      } else {
        gTimers[i].remSec -= elapsed;
        updateTimerTileLabels(i);
        if (gTimerModalSlot == i) refreshTimerModalVisuals();
      }
    }
  }
}

// --- Toggle Badge Helper ---
void setBadgeVisual(lv_obj_t *badgeLbl, bool isOn) {
  if (!badgeLbl || !lv_obj_is_valid(badgeLbl)) return;
  lv_label_set_text(badgeLbl, isOn ? "ON" : "OFF");
  lv_obj_set_style_bg_color(badgeLbl, lv_color_hex(isOn ? COL_SUCCESS : COL_SURFACE_HIGH), 0);
  lv_obj_set_style_text_color(badgeLbl, lv_color_hex(isOn ? COL_ON_SUCCESS : COL_TEXT_MUTED), 0);
}

lv_obj_t *attachToggleBadge(lv_obj_t *parentTile, const String &type, const String &val, bool initialOn) {
  lv_obj_t *b = lv_label_create(parentTile);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(b, 8, 0);
  lv_obj_set_style_pad_hor(b, 4, 0);
  lv_obj_set_style_pad_ver(b, 1, 0);
  lv_obj_set_style_text_font(b, &lv_font_montserrat_12, 0);
  lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -3, 2);
  setBadgeVisual(b, initialOn);
  if (gToggleBadgeCount < 24) {
    gToggleBadges[gToggleBadgeCount++] = { b, type, val, initialOn };
  }
  return b;
}

void updateToggleBadgeState(const String &type, const String &val, bool newState) {
  for (int i = 0; i < gToggleBadgeCount; i++) {
    if (gToggleBadges[i].type == type && (val.isEmpty() || gToggleBadges[i].value == val)) {
      gToggleBadges[i].stateOn = newState;
      setBadgeVisual(gToggleBadges[i].badgeLbl, newState);
    }
  }
}

void flipToggleBadgeState(const String &type, const String &val) {
  for (int i = 0; i < gToggleBadgeCount; i++) {
    if (gToggleBadges[i].type == type && gToggleBadges[i].value == val) {
      gToggleBadges[i].stateOn = !gToggleBadges[i].stateOn;
      setBadgeVisual(gToggleBadges[i].badgeLbl, gToggleBadges[i].stateOn);
    }
  }
}
// ================= END V4 UPGRADES =================

// ================= V5 UPGRADES: SLEEP MODE, STOPWATCH, D-PAD, HA ROUTINE, MULTI-CMD =================
#define V5_PATCHED_MARKER 1

int qsCatMode = 0; // 0=Land, 1=Port, 2=Sleep
int gSleepStage = 0; // 0=Active Sleep Deck, 1=Big Clock Overlay, 2=Display Off (instant)
unsigned long gSleepClockShownMs = 0;
lv_obj_t *gSleepClockOverlay = nullptr;
lv_obj_t *gSleepClockLbl = nullptr;
volatile bool pendingWakeFromSleepClock = false;

int getEffectiveBrightness() {
  if (isSleepProfile(activeProfileIdx)) {
    return constrain((int)(configDoc["sleepBrightness"] | 15), 5, 100);
  }
  return currentBrightness;
}

// ================= V7 SLEEP CLOCK (7-SEG) & BLE LOCK =================
#define V7_PATCHED_MARKER 1

int gPreSleepBleHost = -1;
bool gWasSleepProfile = false;
lv_obj_t *gClkSegs[4][7] = {{nullptr}};

void enforceSleepBleLock() {
  bool inSleep = isSleepProfile(activeProfileIdx);
  int noneSlot = getBleDeviceCount();
  if (inSleep) {
    if (!gWasSleepProfile) {
      if (!isNoneBleSlot(activeBleHost)) gPreSleepBleHost = activeBleHost;
      gWasSleepProfile = true;
    }
    if (activeBleHost != noneSlot) {
      activeBleHost = noneSlot;
      blePairingActive = false;
      if (pBleServer && pBleServer->getConnectedCount() > 0) {
        auto peers = pBleServer->getPeerDevices();
        for (auto h : peers) pBleServer->disconnect(h);
        delay(40);
      }
      configureAndStartAdvertising(noneSlot);
      pendingStatusRefresh = true;
    }
  } else if (gWasSleepProfile) {
    gWasSleepProfile = false;
    if (gPreSleepBleHost >= 0 && gPreSleepBleHost < noneSlot) {
      int restoreSlot = gPreSleepBleHost;
      gPreSleepBleHost = -1;
      switchBleSlot(restoreSlot, false);
    }
  }
}

void updateBigClockDigits(const String &hhmm) {
  if (!gSleepClockOverlay || !lv_obj_is_valid(gSleepClockOverlay)) return;
  // Bitmask for segments a(0), b(1), c(2), d(3), e(4), f(5), g(6)
  static const uint8_t DIG_MASK[10] = {
    0x3F, // 0
    0x06, // 1
    0x5B, // 2
    0x4F, // 3
    0x66, // 4
    0x6D, // 5
    0x7D, // 6
    0x07, // 7
    0x7F, // 8
    0x6F  // 9
  };

  char chars[4] = { '-', '-', '-', '-' };
  if (hhmm.length() >= 5 && hhmm[2] == ':') {
    chars[0] = hhmm[0];
    chars[1] = hhmm[1];
    chars[2] = hhmm[3];
    chars[3] = hhmm[4];
  }

  for (int d = 0; d < 4; d++) {
    uint8_t mask = 0x40; // '-' (middle bar only)
    if (chars[d] >= '0' && chars[d] <= '9') mask = DIG_MASK[chars[d] - '0'];
    for (int seg = 0; seg < 7; seg++) {
      if (!gClkSegs[d][seg] || !lv_obj_is_valid(gClkSegs[d][seg])) continue;
      if (mask & (1 << seg)) lv_obj_clear_flag(gClkSegs[d][seg], LV_OBJ_FLAG_HIDDEN);
      else lv_obj_add_flag(gClkSegs[d][seg], LV_OBJ_FLAG_HIDDEN);
    }
  }
}

void closeSleepClockOverlay() {
  if (gSleepClockOverlay && lv_obj_is_valid(gSleepClockOverlay)) {
    lv_obj_del(gSleepClockOverlay);
  }
  gSleepClockOverlay = nullptr;
  gSleepClockLbl = nullptr;
  for (int d = 0; d < 4; d++) {
    for (int seg = 0; seg < 7; seg++) gClkSegs[d][seg] = nullptr;
  }
}

void showSleepClockOverlay() {
  closeSleepClockOverlay();
  updateClockString();
  uint32_t clkCol = parseHexColor(configDoc["sleepClockColor"] | "#666666", 0x666666);

  gSleepClockOverlay = lv_obj_create(lv_scr_act());
  lv_obj_set_size(gSleepClockOverlay, curScreenW, curScreenH);
  lv_obj_set_pos(gSleepClockOverlay, 0, 0);
  lv_obj_set_style_bg_color(gSleepClockOverlay, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(gSleepClockOverlay, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(gSleepClockOverlay, 0, 0);
  lv_obj_set_style_radius(gSleepClockOverlay, 0, 0);
  lv_obj_set_style_pad_all(gSleepClockOverlay, 0, 0);
  lv_obj_clear_flag(gSleepClockOverlay, LV_OBJ_FLAG_SCROLLABLE);

  // Crisp 7-segment digital clock centered on 320x240 landscape screen
  const int dw = 48;
  const int dh = 94;
  const int th = 9;
  const int halfH = dh / 2;
  const int xPos[4] = { 34, 94, 178, 238 };
  const int y0 = (curScreenH - dh) / 2;

  auto makeBar = [&](int x, int y, int w, int h) -> lv_obj_t * {
    lv_obj_t *r = lv_obj_create(gSleepClockOverlay);
    lv_obj_set_size(r, w, h);
    lv_obj_set_pos(r, x, y);
    lv_obj_set_style_bg_color(r, lv_color_hex(clkCol), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_set_style_radius(r, th / 2, 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_CLICKABLE);
    return r;
  };

  for (int d = 0; d < 4; d++) {
    int bx = xPos[d];
    int hLen = dw - th * 2 + 2;
    int vLen = halfH - th - 2;
    gClkSegs[d][0] = makeBar(bx + th - 1, y0,                hLen, th);    // a (top)
    gClkSegs[d][1] = makeBar(bx + dw - th, y0 + th - 1,      th,   vLen);  // b (top-right)
    gClkSegs[d][2] = makeBar(bx + dw - th, y0 + halfH + 2,   th,   vLen);  // c (bot-right)
    gClkSegs[d][3] = makeBar(bx + th - 1, y0 + dh - th,      hLen, th);    // d (bottom)
    gClkSegs[d][4] = makeBar(bx,          y0 + halfH + 2,    th,   vLen);  // e (bot-left)
    gClkSegs[d][5] = makeBar(bx,          y0 + th - 1,       th,   vLen);  // f (top-left)
    gClkSegs[d][6] = makeBar(bx + th - 1, y0 + halfH - th/2, hLen, th);    // g (middle)
  }

  // Colon dots
  int cx = (curScreenW - th) / 2;
  makeBar(cx, y0 + dh / 3 - th / 2, th, th);
  makeBar(cx, y0 + (dh * 2) / 3 - th / 2, th, th);

  updateBigClockDigits(cachedClockText);
}

// --- Independent Stopwatches ---
#define MAX_DECK_STOPWATCHES 8
struct DeckStopwatch {
  bool used = false;
  String key;
  String name;
  uint32_t elapsedSec = 0;
  bool running = false;
  bool paused = false;
  unsigned long lastTickMs = 0;
};
DeckStopwatch gStopwatches[MAX_DECK_STOPWATCHES];

struct StopwatchTileBind {
  lv_obj_t *statusLbl;
  int swSlot;
};
StopwatchTileBind gSwBinds[MAX_DECK_STOPWATCHES];
int gSwBindCount = 0;

lv_obj_t *gSwModal = nullptr;
lv_obj_t *gSwTimeLbl = nullptr;
lv_obj_t *gSwSubLbl = nullptr;
lv_obj_t *gSwToggleLbl = nullptr;
int gSwModalSlot = -1;

static String formatSwTime(uint32_t totalSec) {
  uint32_t h = totalSec / 3600;
  uint32_t m = (totalSec % 3600) / 60;
  uint32_t s = totalSec % 60;
  char buf[20];
  if (h > 0) snprintf(buf, sizeof(buf), "%lu:%02lu:%02lu", (unsigned long)h, (unsigned long)m, (unsigned long)s);
  else snprintf(buf, sizeof(buf), "%02lu:%02lu", (unsigned long)m, (unsigned long)s);
  return String(buf);
}

int getOrCreateStopwatchSlot(const String &key, const String &name) {
  for (int i = 0; i < MAX_DECK_STOPWATCHES; i++) {
    if (gStopwatches[i].used && gStopwatches[i].key == key) {
      gStopwatches[i].name = name.length() ? name : "Stopwatch";
      return i;
    }
  }
  for (int i = 0; i < MAX_DECK_STOPWATCHES; i++) {
    if (!gStopwatches[i].used) {
      gStopwatches[i].used = true;
      gStopwatches[i].key = key;
      gStopwatches[i].name = name.length() ? name : "Stopwatch";
      gStopwatches[i].elapsedSec = 0;
      gStopwatches[i].running = false;
      gStopwatches[i].paused = false;
      gStopwatches[i].lastTickMs = millis();
      return i;
    }
  }
  return 0;
}

void updateSwTileLabels(int slot) {
  if (slot < 0 || slot >= MAX_DECK_STOPWATCHES) return;
  DeckStopwatch &sw = gStopwatches[slot];
  String txt;
  if (sw.running) txt = formatSwTime(sw.elapsedSec);
  else if (sw.paused) txt = String(LV_SYMBOL_PAUSE " ") + formatSwTime(sw.elapsedSec);
  else txt = "Start";
  for (int i = 0; i < gSwBindCount; i++) {
    if (gSwBinds[i].swSlot == slot && gSwBinds[i].statusLbl && lv_obj_is_valid(gSwBinds[i].statusLbl)) {
      lv_label_set_text(gSwBinds[i].statusLbl, txt.c_str());
    }
  }
}

void closeStopwatchModal() {
  if (gSwModal && lv_obj_is_valid(gSwModal)) lv_obj_del(gSwModal);
  gSwModal = nullptr;
  gSwTimeLbl = nullptr;
  gSwSubLbl = nullptr;
  gSwToggleLbl = nullptr;
  gSwModalSlot = -1;
}

void refreshStopwatchModal() {
  if (!gSwModal || gSwModalSlot < 0 || gSwModalSlot >= MAX_DECK_STOPWATCHES) return;
  DeckStopwatch &sw = gStopwatches[gSwModalSlot];
  if (gSwTimeLbl && lv_obj_is_valid(gSwTimeLbl)) {
    lv_label_set_text(gSwTimeLbl, formatSwTime(sw.elapsedSec).c_str());
  }
  if (gSwSubLbl && lv_obj_is_valid(gSwSubLbl)) {
    lv_label_set_text(gSwSubLbl, sw.running ? "RUNNING" : (sw.paused ? "PAUSED" : "READY"));
  }
  if (gSwToggleLbl && lv_obj_is_valid(gSwToggleLbl)) {
    lv_label_set_text(gSwToggleLbl, sw.running ? (LV_SYMBOL_PAUSE " Pause") : (LV_SYMBOL_PLAY " Start"));
  }
}

void openStopwatchModal(int slot) {
  if (slot < 0 || slot >= MAX_DECK_STOPWATCHES) return;
  closeStopwatchModal();
  gSwModalSlot = slot;
  DeckStopwatch &sw = gStopwatches[slot];

  int scW = curScreenW;
  int scH = curScreenH;
  bool port = isPortraitMode;

  gSwModal = lv_obj_create(lv_scr_act());
  lv_obj_set_size(gSwModal, scW, scH);
  lv_obj_set_pos(gSwModal, 0, 0);
  lv_obj_set_style_bg_color(gSwModal, lv_color_hex(0x0D0F14), 0);
  lv_obj_set_style_bg_opa(gSwModal, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(gSwModal, 0, 0);
  lv_obj_set_style_radius(gSwModal, 0, 0);
  lv_obj_set_style_pad_all(gSwModal, 10, 0);
  lv_obj_clear_flag(gSwModal, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *leftBox = lv_obj_create(gSwModal);
  lv_obj_set_size(leftBox, port ? (scW - 20) : (scW / 2 - 4), port ? 136 : (scH - 20));
  lv_obj_align(leftBox, port ? LV_ALIGN_TOP_MID : LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_set_style_bg_color(leftBox, lv_color_hex(COL_SURFACE), 0);
  lv_obj_set_style_border_width(leftBox, 1, 0);
  lv_obj_set_style_border_color(leftBox, lv_color_hex(0x2A2D36), 0);
  lv_obj_set_style_radius(leftBox, 16, 0);
  lv_obj_clear_flag(leftBox, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *nmLbl = lv_label_create(leftBox);
  lv_label_set_text(nmLbl, sw.name.c_str());
  lv_obj_set_style_text_color(nmLbl, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_text_font(nmLbl, &lv_font_montserrat_14, 0);
  lv_label_set_long_mode(nmLbl, LV_LABEL_LONG_DOT);
  lv_obj_set_width(nmLbl, lv_pct(95));
  lv_obj_set_style_text_align(nmLbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(nmLbl, LV_ALIGN_TOP_MID, 0, 4);

  gSwTimeLbl = lv_label_create(leftBox);
  lv_label_set_text(gSwTimeLbl, formatSwTime(sw.elapsedSec).c_str());
  lv_obj_set_style_text_color(gSwTimeLbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(gSwTimeLbl, &lv_font_montserrat_20, 0);
  lv_obj_align(gSwTimeLbl, LV_ALIGN_CENTER, 0, 0);

  gSwSubLbl = lv_label_create(leftBox);
  lv_label_set_text(gSwSubLbl, sw.running ? "RUNNING" : (sw.paused ? "PAUSED" : "READY"));
  lv_obj_set_style_text_color(gSwSubLbl, lv_color_hex(COL_TEXT_MUTED), 0);
  lv_obj_set_style_text_font(gSwSubLbl, &lv_font_montserrat_12, 0);
  lv_obj_align(gSwSubLbl, LV_ALIGN_BOTTOM_MID, 0, -6);

  lv_obj_t *rightBox = lv_obj_create(gSwModal);
  lv_obj_set_size(rightBox, port ? (scW - 20) : (scW / 2 - 20), port ? (scH - 164) : (scH - 20));
  lv_obj_align(rightBox, port ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_set_style_bg_opa(rightBox, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(rightBox, 0, 0);
  lv_obj_set_style_pad_all(rightBox, 2, 0);
  lv_obj_set_flex_flow(rightBox, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(rightBox, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(rightBox, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *btnTog = lv_btn_create(rightBox);
  lv_obj_set_size(btnTog, lv_pct(96), 44);
  lv_obj_set_style_bg_color(btnTog, lv_color_hex(COL_SUCCESS), 0);
  lv_obj_set_style_radius(btnTog, 14, 0);
  gSwToggleLbl = lv_label_create(btnTog);
  lv_label_set_text(gSwToggleLbl, sw.running ? (LV_SYMBOL_PAUSE " Pause") : (LV_SYMBOL_PLAY " Start"));
  lv_obj_set_style_text_color(gSwToggleLbl, lv_color_hex(COL_ON_SUCCESS), 0);
  lv_obj_set_style_text_font(gSwToggleLbl, &lv_font_montserrat_16, 0);
  lv_obj_center(gSwToggleLbl);
  lv_obj_add_event_cb(btnTog, [](lv_event_t *e) {
    if (gSwModalSlot < 0) return;
    DeckStopwatch &sRef = gStopwatches[gSwModalSlot];
    if (sRef.running) {
      sRef.running = false;
      sRef.paused = true;
    } else {
      sRef.running = true;
      sRef.paused = false;
      sRef.lastTickMs = millis();
    }
    updateSwTileLabels(gSwModalSlot);
    refreshStopwatchModal();
  }, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *btnRst = lv_btn_create(rightBox);
  lv_obj_set_size(btnRst, lv_pct(96), 40);
  lv_obj_set_style_bg_color(btnRst, lv_color_hex(COL_DANGER), 0);
  lv_obj_set_style_radius(btnRst, 14, 0);
  lv_obj_t *rl = lv_label_create(btnRst);
  lv_label_set_text(rl, LV_SYMBOL_STOP " Reset");
  lv_obj_set_style_text_color(rl, lv_color_hex(COL_ON_DANGER), 0);
  lv_obj_set_style_text_font(rl, &lv_font_montserrat_14, 0);
  lv_obj_center(rl);
  lv_obj_add_event_cb(btnRst, [](lv_event_t *e) {
    if (gSwModalSlot < 0) return;
    DeckStopwatch &sRef = gStopwatches[gSwModalSlot];
    sRef.running = false;
    sRef.paused = false;
    sRef.elapsedSec = 0;
    updateSwTileLabels(gSwModalSlot);
    refreshStopwatchModal();
  }, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *btnBack = lv_btn_create(rightBox);
  lv_obj_set_size(btnBack, lv_pct(96), 36);
  lv_obj_set_style_bg_color(btnBack, lv_color_hex(COL_SURFACE_HIGH), 0);
  lv_obj_set_style_radius(btnBack, 12, 0);
  lv_obj_t *bl = lv_label_create(btnBack);
  lv_label_set_text(bl, "Back");
  lv_obj_set_style_text_color(bl, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_set_style_text_font(bl, &lv_font_montserrat_14, 0);
  lv_obj_center(bl);
  lv_obj_add_event_cb(btnBack, [](lv_event_t *e) { closeStopwatchModal(); }, LV_EVENT_CLICKED, nullptr);
}

void tickStopwatchesLoop() {
  unsigned long now = millis();
  for (int i = 0; i < MAX_DECK_STOPWATCHES; i++) {
    if (!gStopwatches[i].used || !gStopwatches[i].running) continue;
    if (now - gStopwatches[i].lastTickMs >= 1000) {
      uint32_t elapsed = (now - gStopwatches[i].lastTickMs) / 1000;
      gStopwatches[i].lastTickMs += elapsed * 1000UL;
      gStopwatches[i].elapsedSec += elapsed;
      updateSwTileLabels(i);
      if (gSwModalSlot == i) refreshStopwatchModal();
    }
  }
}

void callHaRoutine(const String &val) {
  int sep = val.indexOf('|');
  String kind = (sep > 0) ? val.substring(0, sep) : "script";
  String ent = (sep > 0) ? val.substring(sep + 1) : val;
  kind.toLowerCase();
  kind.trim();
  ent.trim();
  if (ent.isEmpty()) return;
  String svc = "script.turn_on";
  if (kind == "scene") svc = "scene.turn_on";
  else if (kind == "automation") svc = "automation.trigger";
  callHomeAssistant(svc, "{\"entity_id\":\"" + ent + "\"}");
}
// ================= END V5 HELPERS =================

// ================= V6 UPGRADES: AUTO-BRIGHTNESS (LDR GPIO 34) & ALARMS =================
#define V6_PATCHED_MARKER 1
#define CYD_LDR_PIN 34

bool autoBrightEnabled = false;
unsigned long gAutoBrightLastMs = 0;
int gAutoBrightSmoothAdc = -1;
int gAutoBrightApplied = -1;
lv_obj_t *qsAutoBrBtn = nullptr;
lv_obj_t *qsAutoBrLbl = nullptr;

void updateQsAutoBrightVisual() {
  if (!qsAutoBrBtn || !qsAutoBrLbl) return;
  lv_obj_set_style_bg_color(qsAutoBrBtn, lv_color_hex(autoBrightEnabled ? COL_ACCENT : COL_SURFACE_HIGH), 0);
  lv_obj_set_style_text_color(qsAutoBrLbl, lv_color_hex(autoBrightEnabled ? COL_ON_ACCENT : COL_TEXT_PRIMARY), 0);
  lv_label_set_text(qsAutoBrLbl, autoBrightEnabled ? "Auto: ON" : "Auto: OFF");
}

void tickAutoBrightnessLoop() {
  if (!autoBrightEnabled || isAsleep || isSleepProfile(activeProfileIdx)) return;
  unsigned long now = millis();
  if (now - gAutoBrightLastMs < 350) return;
  gAutoBrightLastMs = now;

  int raw = analogRead(CYD_LDR_PIN); // CYD LDR: lower ADC = brighter light, higher ADC = darker
  if (gAutoBrightSmoothAdc < 0) gAutoBrightSmoothAdc = raw;
  else gAutoBrightSmoothAdc = (gAutoBrightSmoothAdc * 3 + raw) / 4;

  int minB = constrain((int)(configDoc["autoBrightMin"] | 15), 5, 95);
  int maxB = constrain((int)(configDoc["autoBrightMax"] | 100), minB + 5, 100);
  int clamped = constrain(gAutoBrightSmoothAdc, 120, 3200);
  int target = map(clamped, 120, 3200, maxB, minB);
  target = constrain(target, minB, maxB);

  if (gAutoBrightApplied < 0) gAutoBrightApplied = currentBrightness;
  if (abs(target - gAutoBrightApplied) >= 3) {
    if (target > gAutoBrightApplied) gAutoBrightApplied += min(4, target - gAutoBrightApplied);
    else gAutoBrightApplied -= min(4, gAutoBrightApplied - target);
    applyBacklightPercent(gAutoBrightApplied);
  }
}

// --- Alarms System (Stored in configDoc["alarms"]) ---
#define MAX_DECK_ALARMS 8
struct AlarmTileBind {
  lv_obj_t *nextLbl;
};
AlarmTileBind gAlarmBinds[8];
int gAlarmBindCount = 0;

lv_obj_t *gAlarmModal = nullptr;
lv_obj_t *gAlarmListBox = nullptr;
lv_obj_t *gAlarmAddOverlay = nullptr;
lv_obj_t *gAlarmAddTimeLbl = nullptr;
int gAlarmAddH = 7;
int gAlarmAddM = 0;

lv_obj_t *gAlarmAlertModal = nullptr;
int gAlarmLastTrigKey = -1;
int gAlarmSnoozeTargetMin = -1; // minutes since midnight (0..1439) or -1

static String formatHHMM(int h, int m) {
  char buf[8];
  snprintf(buf, sizeof(buf), "%02d:%02d", h % 24, m % 60);
  return String(buf);
}

String getNextAlarmText() {
  JsonArray arr = configDoc["alarms"];
  if (arr.isNull() || arr.size() == 0) return "No Alarm";

  struct tm ti;
  int nowMin = 0;
  if (getLocalTime(&ti, 5)) nowMin = ti.tm_hour * 60 + ti.tm_min;

  int bestDiff = 99999;
  int bestH = -1, bestM = -1;
  for (int i = 0; i < (int)arr.size(); i++) {
    bool en = arr[i]["en"] | false;
    if (!en) continue;
    int h = constrain((int)(arr[i]["h"] | 7), 0, 23);
    int m = constrain((int)(arr[i]["m"] | 0), 0, 59);
    int aMin = h * 60 + m;
    int diff = aMin - nowMin;
    if (diff <= 0) diff += 1440;
    if (diff < bestDiff) {
      bestDiff = diff;
      bestH = h;
      bestM = m;
    }
  }
  if (bestH < 0) return "Off";
  return formatHHMM(bestH, bestM);
}

void updateAllAlarmTileLabels() {
  String txt = getNextAlarmText();
  for (int i = 0; i < gAlarmBindCount; i++) {
    if (gAlarmBinds[i].nextLbl && lv_obj_is_valid(gAlarmBinds[i].nextLbl)) {
      lv_label_set_text(gAlarmBinds[i].nextLbl, txt.c_str());
    }
  }
}

void closeAlarmModal() {
  if (gAlarmAddOverlay && lv_obj_is_valid(gAlarmAddOverlay)) lv_obj_del(gAlarmAddOverlay);
  gAlarmAddOverlay = nullptr;
  gAlarmAddTimeLbl = nullptr;
  if (gAlarmModal && lv_obj_is_valid(gAlarmModal)) lv_obj_del(gAlarmModal);
  gAlarmModal = nullptr;
  gAlarmListBox = nullptr;
}

void closeAlarmAlert() {
  if (gAlarmAlertModal && lv_obj_is_valid(gAlarmAlertModal)) lv_obj_del(gAlarmAlertModal);
  gAlarmAlertModal = nullptr;
}

void showAlarmAlert(const String &timeStr) {
  closeAlarmModal();
  closeAlarmAlert();
  if (isAsleep) {
    if (isSleepProfile(activeProfileIdx)) {
      isAsleep = false;
      gSleepStage = 0;
      closeSleepClockOverlay();
      applyBacklightPercent(max(40, getEffectiveBrightness()));
    } else {
      wakeScreenAnimated();
    }
  } else if (gSleepStage == 1) {
    gSleepStage = 0;
    closeSleepClockOverlay();
  }

  int sw = curScreenW;
  int sh = curScreenH;
  bool port = isPortraitMode;

  gAlarmAlertModal = lv_obj_create(lv_scr_act());
  lv_obj_set_size(gAlarmAlertModal, sw, sh);
  lv_obj_set_pos(gAlarmAlertModal, 0, 0);
  lv_obj_set_style_bg_color(gAlarmAlertModal, lv_color_hex(0x160B18), 0);
  lv_obj_set_style_bg_opa(gAlarmAlertModal, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(gAlarmAlertModal, 4, 0);
  lv_obj_set_style_border_color(gAlarmAlertModal, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_radius(gAlarmAlertModal, 0, 0);
  lv_obj_clear_flag(gAlarmAlertModal, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *ic = lv_label_create(gAlarmAlertModal);
  lv_label_set_text(ic, LV_SYMBOL_BELL " ALARM");
  lv_obj_set_style_text_color(ic, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_text_font(ic, &lv_font_montserrat_20, 0);
  lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, port ? 42 : 22);

  lv_obj_t *tl = lv_label_create(gAlarmAlertModal);
  lv_label_set_text(tl, timeStr.c_str());
  lv_obj_set_style_text_color(tl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(tl, &lv_font_montserrat_20, 0);
  lv_obj_align(tl, LV_ALIGN_CENTER, 0, -14);

  lv_obj_t *btnDis = lv_btn_create(gAlarmAlertModal);
  lv_obj_set_size(btnDis, port ? (sw - 48) : 132, 46);
  lv_obj_set_style_bg_color(btnDis, lv_color_hex(COL_DANGER), 0);
  lv_obj_set_style_radius(btnDis, 14, 0);
  lv_obj_align(btnDis, port ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_BOTTOM_LEFT, port ? 0 : 20, port ? -74 : -20);
  lv_obj_t *dl = lv_label_create(btnDis);
  lv_label_set_text(dl, "Dismiss");
  lv_obj_set_style_text_color(dl, lv_color_hex(COL_ON_DANGER), 0);
  lv_obj_set_style_text_font(dl, &lv_font_montserrat_16, 0);
  lv_obj_center(dl);
  lv_obj_add_event_cb(btnDis, [](lv_event_t *e) {
    gAlarmSnoozeTargetMin = -1;
    closeAlarmAlert();
  }, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *btnSnz = lv_btn_create(gAlarmAlertModal);
  lv_obj_set_size(btnSnz, port ? (sw - 48) : 132, 46);
  lv_obj_set_style_bg_color(btnSnz, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_radius(btnSnz, 14, 0);
  lv_obj_align(btnSnz, port ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_BOTTOM_RIGHT, port ? 0 : -20, port ? -18 : -20);
  lv_obj_t *sl = lv_label_create(btnSnz);
  lv_label_set_text(sl, "Snooze +5m");
  lv_obj_set_style_text_color(sl, lv_color_hex(COL_ON_ACCENT), 0);
  lv_obj_set_style_text_font(sl, &lv_font_montserrat_14, 0);
  lv_obj_center(sl);
  lv_obj_add_event_cb(btnSnz, [](lv_event_t *e) {
    struct tm ti;
    if (getLocalTime(&ti, 5)) {
      gAlarmSnoozeTargetMin = (ti.tm_hour * 60 + ti.tm_min + 5) % 1440;
    }
    closeAlarmAlert();
  }, LV_EVENT_CLICKED, nullptr);
}

void populateAlarmList();

void openAddAlarmPopup() {
  if (!gAlarmModal) return;
  if (gAlarmAddOverlay && lv_obj_is_valid(gAlarmAddOverlay)) lv_obj_del(gAlarmAddOverlay);
  gAlarmAddH = 7;
  gAlarmAddM = 0;

  int sw = curScreenW;
  int sh = curScreenH;

  gAlarmAddOverlay = lv_obj_create(gAlarmModal);
  lv_obj_set_size(gAlarmAddOverlay, sw, sh);
  lv_obj_set_pos(gAlarmAddOverlay, 0, 0);
  lv_obj_set_style_bg_color(gAlarmAddOverlay, lv_color_hex(0x0D0F14), 0);
  lv_obj_set_style_bg_opa(gAlarmAddOverlay, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(gAlarmAddOverlay, 0, 0);
  lv_obj_set_style_pad_all(gAlarmAddOverlay, 10, 0);
  lv_obj_clear_flag(gAlarmAddOverlay, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *hdr = lv_label_create(gAlarmAddOverlay);
  lv_label_set_text(hdr, "New Alarm");
  lv_obj_set_style_text_color(hdr, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_text_font(hdr, &lv_font_montserrat_16, 0);
  lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 2);

  gAlarmAddTimeLbl = lv_label_create(gAlarmAddOverlay);
  lv_label_set_text(gAlarmAddTimeLbl, formatHHMM(gAlarmAddH, gAlarmAddM).c_str());
  lv_obj_set_style_text_color(gAlarmAddTimeLbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(gAlarmAddTimeLbl, &lv_font_montserrat_20, 0);
  lv_obj_align(gAlarmAddTimeLbl, LV_ALIGN_TOP_MID, 0, 36);

  // Hour & Minute adjust buttons
  lv_obj_t *row1 = lv_obj_create(gAlarmAddOverlay);
  lv_obj_set_size(row1, sw - 20, 44);
  lv_obj_align(row1, LV_ALIGN_CENTER, 0, -10);
  lv_obj_set_style_bg_opa(row1, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(row1, 0, 0);
  lv_obj_set_style_pad_all(row1, 0, 0);
  lv_obj_set_flex_flow(row1, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row1, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row1, LV_OBJ_FLAG_SCROLLABLE);

  const char *r1Lbls[4] = { "-1h", "+1h", "-5m", "+5m" };
  static const int r1Deltas[4] = { -60, 60, -5, 5 };
  for (int i = 0; i < 4; i++) {
    lv_obj_t *b = lv_btn_create(row1);
    lv_obj_set_size(b, (sw - 44) / 4, 36);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_SURFACE_HIGH), 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, r1Lbls[i]);
    lv_obj_set_style_text_color(l, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, [](lv_event_t *e) {
      int dm = *(const int *)lv_event_get_user_data(e);
      int tot = (gAlarmAddH * 60 + gAlarmAddM + dm + 1440) % 1440;
      gAlarmAddH = tot / 60;
      gAlarmAddM = tot % 60;
      if (gAlarmAddTimeLbl) lv_label_set_text(gAlarmAddTimeLbl, formatHHMM(gAlarmAddH, gAlarmAddM).c_str());
    }, LV_EVENT_CLICKED, (void *)&r1Deltas[i]);
  }

  lv_obj_t *row2 = lv_obj_create(gAlarmAddOverlay);
  lv_obj_set_size(row2, sw - 20, 40);
  lv_obj_align(row2, LV_ALIGN_CENTER, 0, 36);
  lv_obj_set_style_bg_opa(row2, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(row2, 0, 0);
  lv_obj_set_style_pad_all(row2, 0, 0);
  lv_obj_set_flex_flow(row2, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row2, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row2, LV_OBJ_FLAG_SCROLLABLE);

  const char *r2Lbls[2] = { "-1m", "+1m" };
  static const int r2Deltas[2] = { -1, 1 };
  for (int i = 0; i < 2; i++) {
    lv_obj_t *b = lv_btn_create(row2);
    lv_obj_set_size(b, (sw - 40) / 2, 34);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_SURFACE_HIGH), 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, r2Lbls[i]);
    lv_obj_set_style_text_color(l, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, [](lv_event_t *e) {
      int dm = *(const int *)lv_event_get_user_data(e);
      int tot = (gAlarmAddH * 60 + gAlarmAddM + dm + 1440) % 1440;
      gAlarmAddH = tot / 60;
      gAlarmAddM = tot % 60;
      if (gAlarmAddTimeLbl) lv_label_set_text(gAlarmAddTimeLbl, formatHHMM(gAlarmAddH, gAlarmAddM).c_str());
    }, LV_EVENT_CLICKED, (void *)&r2Deltas[i]);
  }

  lv_obj_t *btnCancel = lv_btn_create(gAlarmAddOverlay);
  lv_obj_set_size(btnCancel, (sw - 32) / 2, 38);
  lv_obj_align(btnCancel, LV_ALIGN_BOTTOM_LEFT, 0, -2);
  lv_obj_set_style_bg_color(btnCancel, lv_color_hex(COL_SURFACE_HIGH), 0);
  lv_obj_set_style_radius(btnCancel, 12, 0);
  lv_obj_t *cl = lv_label_create(btnCancel);
  lv_label_set_text(cl, "Cancel");
  lv_obj_set_style_text_color(cl, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_center(cl);
  lv_obj_add_event_cb(btnCancel, [](lv_event_t *e) {
    if (gAlarmAddOverlay) { lv_obj_del_async(gAlarmAddOverlay); gAlarmAddOverlay = nullptr; gAlarmAddTimeLbl = nullptr; }
  }, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *btnSave = lv_btn_create(gAlarmAddOverlay);
  lv_obj_set_size(btnSave, (sw - 32) / 2, 38);
  lv_obj_align(btnSave, LV_ALIGN_BOTTOM_RIGHT, 0, -2);
  lv_obj_set_style_bg_color(btnSave, lv_color_hex(COL_SUCCESS), 0);
  lv_obj_set_style_radius(btnSave, 12, 0);
  lv_obj_t *sl = lv_label_create(btnSave);
  lv_label_set_text(sl, "Save");
  lv_obj_set_style_text_color(sl, lv_color_hex(COL_ON_SUCCESS), 0);
  lv_obj_center(sl);
  lv_obj_add_event_cb(btnSave, [](lv_event_t *e) {
    JsonArray arr = configDoc["alarms"].is<JsonArray>() ? configDoc["alarms"].as<JsonArray>() : configDoc["alarms"].to<JsonArray>();
    if ((int)arr.size() < MAX_DECK_ALARMS) {
      JsonObject a = arr.add<JsonObject>();
      a["h"] = gAlarmAddH;
      a["m"] = gAlarmAddM;
      a["en"] = true;
      pendingSaveConfig = true;
      updateAllAlarmTileLabels();
    }
    if (gAlarmAddOverlay) { lv_obj_del_async(gAlarmAddOverlay); gAlarmAddOverlay = nullptr; gAlarmAddTimeLbl = nullptr; }
    populateAlarmList();
  }, LV_EVENT_CLICKED, nullptr);
}

void populateAlarmList() {
  if (!gAlarmListBox || !lv_obj_is_valid(gAlarmListBox)) return;
  lv_obj_clean(gAlarmListBox);

  JsonArray arr = configDoc["alarms"];
  if (arr.isNull() || arr.size() == 0) {
    lv_obj_t *emp = lv_label_create(gAlarmListBox);
    lv_label_set_text(emp, "No alarms yet.\nTap + Add above.");
    lv_obj_set_style_text_color(emp, lv_color_hex(COL_TEXT_MUTED), 0);
    lv_obj_set_style_text_align(emp, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(emp, lv_pct(100));
    return;
  }

  for (int i = 0; i < (int)arr.size(); i++) {
    int h = constrain((int)(arr[i]["h"] | 7), 0, 23);
    int m = constrain((int)(arr[i]["m"] | 0), 0, 59);
    bool en = arr[i]["en"] | false;

    lv_obj_t *row = lv_obj_create(gAlarmListBox);
    lv_obj_set_size(row, lv_pct(100), 42);
    lv_obj_set_style_bg_color(row, lv_color_hex(COL_SURFACE), 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(0x2A2D36), 0);
    lv_obj_set_style_radius(row, 12, 0);
    lv_obj_set_style_pad_hor(row, 8, 0);
    lv_obj_set_style_pad_ver(row, 4, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *tLbl = lv_label_create(row);
    lv_label_set_text(tLbl, formatHHMM(h, m).c_str());
    lv_obj_set_style_text_font(tLbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(tLbl, lv_color_hex(en ? 0xFFFFFF : COL_TEXT_MUTED), 0);
    lv_obj_align(tLbl, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *delBtn = lv_btn_create(row);
    lv_obj_set_size(delBtn, 32, 30);
    lv_obj_align(delBtn, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(delBtn, lv_color_hex(COL_DANGER), 0);
    lv_obj_set_style_radius(delBtn, 10, 0);
    lv_obj_set_style_pad_all(delBtn, 0, 0);
    lv_obj_set_user_data(delBtn, (void *)(uintptr_t)i);
    lv_obj_add_event_cb(delBtn, [](lv_event_t *e) {
      int idx = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
      JsonArray a = configDoc["alarms"];
      if (!a.isNull() && idx >= 0 && idx < (int)a.size()) {
        a.remove(idx);
        pendingSaveConfig = true;
        updateAllAlarmTileLabels();
        populateAlarmList();
      }
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *dl = lv_label_create(delBtn);
    lv_label_set_text(dl, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_color(dl, lv_color_hex(COL_ON_DANGER), 0);
    lv_obj_center(dl);

    lv_obj_t *togBtn = lv_btn_create(row);
    lv_obj_set_size(togBtn, 56, 30);
    lv_obj_align(togBtn, LV_ALIGN_RIGHT_MID, -38, 0);
    lv_obj_set_style_bg_color(togBtn, lv_color_hex(en ? COL_SUCCESS : COL_SURFACE_HIGH), 0);
    lv_obj_set_style_radius(togBtn, 15, 0);
    lv_obj_set_style_pad_all(togBtn, 0, 0);
    lv_obj_set_user_data(togBtn, (void *)(uintptr_t)i);
    lv_obj_add_event_cb(togBtn, [](lv_event_t *e) {
      int idx = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
      JsonArray a = configDoc["alarms"];
      if (!a.isNull() && idx >= 0 && idx < (int)a.size()) {
        bool cur = a[idx]["en"] | false;
        a[idx]["en"] = !cur;
        pendingSaveConfig = true;
        updateAllAlarmTileLabels();
        populateAlarmList();
      }
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *gl = lv_label_create(togBtn);
    lv_label_set_text(gl, en ? "ON" : "OFF");
    lv_obj_set_style_text_font(gl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(gl, lv_color_hex(en ? COL_ON_SUCCESS : COL_TEXT_MUTED), 0);
    lv_obj_center(gl);
  }
}

void openAlarmModal() {
  closeAlarmModal();
  int sw = curScreenW;
  int sh = curScreenH;

  gAlarmModal = lv_obj_create(lv_scr_act());
  lv_obj_set_size(gAlarmModal, sw, sh);
  lv_obj_set_pos(gAlarmModal, 0, 0);
  lv_obj_set_style_bg_color(gAlarmModal, lv_color_hex(0x0D0F14), 0);
  lv_obj_set_style_bg_opa(gAlarmModal, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(gAlarmModal, 0, 0);
  lv_obj_set_style_pad_all(gAlarmModal, 8, 0);
  lv_obj_clear_flag(gAlarmModal, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *title = lv_label_create(gAlarmModal);
  lv_label_set_text(title, LV_SYMBOL_BELL " Alarms");
  lv_obj_set_style_text_color(title, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
  lv_obj_set_pos(title, 2, 6);

  lv_obj_t *btnAdd = lv_btn_create(gAlarmModal);
  lv_obj_set_size(btnAdd, 64, 30);
  lv_obj_align(btnAdd, LV_ALIGN_TOP_RIGHT, -66, 0);
  lv_obj_set_style_bg_color(btnAdd, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_style_radius(btnAdd, 15, 0);
  lv_obj_set_style_pad_all(btnAdd, 0, 0);
  lv_obj_add_event_cb(btnAdd, [](lv_event_t *e) { openAddAlarmPopup(); }, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *al = lv_label_create(btnAdd);
  lv_label_set_text(al, "+ Add");
  lv_obj_set_style_text_font(al, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(al, lv_color_hex(COL_ON_ACCENT), 0);
  lv_obj_center(al);

  lv_obj_t *btnBack = lv_btn_create(gAlarmModal);
  lv_obj_set_size(btnBack, 60, 30);
  lv_obj_align(btnBack, LV_ALIGN_TOP_RIGHT, 0, 0);
  lv_obj_set_style_bg_color(btnBack, lv_color_hex(COL_SURFACE_HIGH), 0);
  lv_obj_set_style_radius(btnBack, 15, 0);
  lv_obj_set_style_pad_all(btnBack, 0, 0);
  lv_obj_add_event_cb(btnBack, [](lv_event_t *e) { closeAlarmModal(); }, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *bl = lv_label_create(btnBack);
  lv_label_set_text(bl, "Back");
  lv_obj_set_style_text_font(bl, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(bl, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_center(bl);

  gAlarmListBox = lv_obj_create(gAlarmModal);
  lv_obj_set_size(gAlarmListBox, sw - 16, sh - 52);
  lv_obj_set_pos(gAlarmListBox, 0, 38);
  lv_obj_set_style_bg_opa(gAlarmListBox, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(gAlarmListBox, 0, 0);
  lv_obj_set_style_pad_all(gAlarmListBox, 2, 0);
  lv_obj_set_flex_flow(gAlarmListBox, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(gAlarmListBox, 6, 0);

  populateAlarmList();
}

void tickAlarmsLoop() {
  static unsigned long lastChk = 0;
  unsigned long now = millis();
  if (now - lastChk < 1000) return;
  lastChk = now;

  struct tm ti;
  if (!getLocalTime(&ti, 5)) return;

  int nowMin = ti.tm_hour * 60 + ti.tm_min;
  int dayKey = ti.tm_yday * 1440 + nowMin;

  if (ti.tm_sec == 0) updateAllAlarmTileLabels();

  if (gAlarmSnoozeTargetMin >= 0 && nowMin == gAlarmSnoozeTargetMin && dayKey != gAlarmLastTrigKey) {
    gAlarmLastTrigKey = dayKey;
    gAlarmSnoozeTargetMin = -1;
    showAlarmAlert(formatHHMM(ti.tm_hour, ti.tm_min));
    return;
  }

  JsonArray arr = configDoc["alarms"];
  if (arr.isNull()) return;
  for (int i = 0; i < (int)arr.size(); i++) {
    if (!(arr[i]["en"] | false)) continue;
    int h = arr[i]["h"] | -1;
    int m = arr[i]["m"] | -1;
    if (h == ti.tm_hour && m == ti.tm_min && ti.tm_sec <= 2 && dayKey != gAlarmLastTrigKey) {
      gAlarmLastTrigKey = dayKey;
      showAlarmAlert(formatHHMM(h, m));
      return;
    }
  }
}
// ================= END V6 UPGRADES =================



void updateQsSleepVisual() {
  if (!qsSleepBtn || !qsSleepLbl) return;
  lv_obj_set_style_bg_color(qsSleepBtn, lv_color_hex(autoSleepEnabled ? COL_ACCENT : COL_SURFACE_HIGH), 0);
  lv_obj_set_style_text_color(qsSleepLbl, lv_color_hex(autoSleepEnabled ? COL_ON_ACCENT : COL_TEXT_PRIMARY), 0);
  lv_label_set_text(qsSleepLbl, autoSleepEnabled ? "Sleep: ON" : "Sleep: OFF");
}

void populateQsDeviceRow() {
  if (!qsDevRow) return;
  lv_obj_clean(qsDevRow);
  lv_obj_add_flag(qsDevRow, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(qsDevRow, LV_DIR_HOR);
  lv_obj_set_scrollbar_mode(qsDevRow, LV_SCROLLBAR_MODE_OFF);
  lv_obj_scroll_to_x(qsDevRow, 0, LV_ANIM_OFF);

  if (isSleepProfile(activeProfileIdx)) {
    lv_obj_t *lk = lv_btn_create(qsDevRow);
    lv_obj_set_size(lk, lv_obj_get_width(qsDevRow), 34);
    lv_obj_set_style_bg_color(lk, lv_color_hex(COL_SURFACE_HIGH), 0);
    lv_obj_set_style_radius(lk, 17, 0);
    lv_obj_clear_flag(lk, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *ll = lv_label_create(lk);
    lv_label_set_text(ll, LV_SYMBOL_WIFI " None (Sleep Lock)");
    lv_obj_set_style_text_font(ll, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ll, lv_color_hex(COL_TEXT_MUTED), 0);
    lv_obj_center(ll);
    return;
  }

  int bleCnt = getBleDeviceCount();
  int totalItems = bleCnt + 1; // 0..bleCnt-1 + None

  for (int idx = 0; idx < totalItems; idx++) {
    bool isNoneItem = (idx == bleCnt);
    int slotVal = idx;
    lv_obj_t *b = lv_btn_create(qsDevRow);
    lv_obj_set_size(b, LV_SIZE_CONTENT, 34);
    lv_obj_set_style_min_width(b, isPortraitMode ? 52 : 60, 0);
    bool act = isNoneItem ? isNoneBleSlot(activeBleHost) : (activeBleHost == slotVal);
    lv_obj_set_style_bg_color(b, lv_color_hex(act ? COL_ACCENT : COL_SURFACE_HIGH), 0);
    lv_obj_set_style_radius(b, 17, 0);
    lv_obj_set_style_pad_hor(b, 10, 0);
    lv_obj_set_style_pad_ver(b, 0, 0);
    lv_obj_set_user_data(b, (void *)(uintptr_t)slotVal);
    lv_obj_add_event_cb(b, [](lv_event_t *e) {
      int slot = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
      switchBleSlot(slot, false);
      pendingUiReload = true;
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *bl = lv_label_create(b);
    String dName = isNoneItem ? "None" : getBleDeviceNameForSlot(slotVal);
    lv_label_set_text(bl, dName.c_str());
    lv_obj_set_style_text_font(bl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(bl, lv_color_hex(act ? COL_ON_ACCENT : COL_TEXT_PRIMARY), 0);
    lv_obj_center(bl);
  }
}

void populateQsProfileRow() {
  if (!qsProfRow) return;
  lv_obj_clean(qsProfRow);
  lv_obj_add_flag(qsProfRow, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(qsProfRow, LV_DIR_HOR);
  lv_obj_set_scrollbar_mode(qsProfRow, LV_SCROLLBAR_MODE_OFF);
  lv_obj_scroll_to_x(qsProfRow, 0, LV_ANIM_OFF);

  int profCount = configDoc["profiles"].size();
  int shown = 0;
  for (int idx = 0; idx < profCount; idx++) {
    if (getProfileCategory(idx) != qsCatMode || isProfileHidden(idx)) continue;
    shown++;
    lv_obj_t *pb = lv_btn_create(qsProfRow);
    lv_obj_set_size(pb, LV_SIZE_CONTENT, 34);
    lv_obj_set_style_min_width(pb, isPortraitMode ? 52 : 60, 0);
    bool act = (idx == activeProfileIdx);
    lv_obj_set_style_bg_color(pb, lv_color_hex(act ? COL_ACCENT : COL_SURFACE_HIGH), 0);
    lv_obj_set_style_radius(pb, 17, 0);
    lv_obj_set_style_pad_hor(pb, 10, 0);
    lv_obj_set_style_pad_ver(pb, 0, 0);
    lv_obj_set_user_data(pb, (void *)(uintptr_t)idx);
    lv_obj_add_event_cb(pb, [](lv_event_t *e) {
      int ti = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
      activeProfileIdx = ti;
      activePageIdx = 0;
      configDoc["activeProfile"] = activeProfileIdx;
      configDoc["activePage"] = 0;
      pendingSaveConfig = true;
      pendingUiReload = true;
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *pl = lv_label_create(pb);
    lv_label_set_text(pl, configDoc["profiles"][idx]["name"] | "Profile");
    lv_obj_set_style_text_font(pl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(pl, lv_color_hex(act ? COL_ON_ACCENT : COL_TEXT_PRIMARY), 0);
    lv_obj_center(pl);
  }

  if (shown == 0) {
    lv_obj_t *emptyLbl = lv_label_create(qsProfRow);
    lv_label_set_text(emptyLbl, qsCatMode == 2 ? "No Sleep" : (qsCatMode == 1 ? "No Portrait" : "No Landscape"));
    lv_obj_set_style_text_font(emptyLbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(emptyLbl, lv_color_hex(COL_TEXT_MUTED), 0);
  }

  if (qsCatLbl) {
    lv_label_set_text(qsCatLbl, qsCatMode == 2 ? "Sleep" : (qsCatMode == 1 ? "Port" : "Land"));
  }
}

void buildQuickSettingsShade(lv_obj_t *parent) {
  int qsW = curScreenW;
  int qsH = isPortraitMode ? 236 : curScreenH;
  qsShade = lv_obj_create(parent);
  lv_obj_set_size(qsShade, qsW, qsH);
  lv_obj_set_pos(qsShade, 0, 0);
  lv_obj_add_flag(qsShade, LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_style_bg_color(qsShade, lv_color_hex(COL_SURFACE), 0);
  lv_obj_set_style_bg_opa(qsShade, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qsShade, isPortraitMode ? 1 : 0, 0);
  lv_obj_set_style_border_color(qsShade, lv_color_hex(0x2D313A), 0);
  lv_obj_set_style_radius(qsShade, isPortraitMode ? 16 : 0, 0);
  lv_obj_set_style_pad_all(qsShade, isPortraitMode ? 8 : 10, 0);
  lv_obj_clear_flag(qsShade, LV_OBJ_FLAG_SCROLLABLE);

  int pad = isPortraitMode ? 8 : 10;
  int innerW = qsW - pad * 2;

  // Row 1: Wi-Fi / AP pill + Hotspot + Reset Wi-Fi
  int wWifi = isPortraitMode ? 112 : 148;
  int wAp = isPortraitMode ? 60 : 78;
  int wRst = innerW - wWifi - wAp - 8;

  qsWifiBtn = lv_btn_create(qsShade);
  lv_obj_set_size(qsWifiBtn, wWifi, 40);
  lv_obj_set_pos(qsWifiBtn, 0, 0);
  lv_obj_set_style_radius(qsWifiBtn, 20, 0);
  lv_obj_add_event_cb(qsWifiBtn, [](lv_event_t *e) {
    pendingShowQr = true;
  }, LV_EVENT_CLICKED, nullptr);

  qsWifiLbl = lv_label_create(qsWifiBtn);
  lv_obj_set_style_text_font(qsWifiLbl, &lv_font_montserrat_12, 0);
  lv_obj_set_width(qsWifiLbl, wWifi - 14);
  lv_label_set_long_mode(qsWifiLbl, LV_LABEL_LONG_CLIP);
  lv_obj_align(qsWifiLbl, LV_ALIGN_LEFT_MID, 4, 0);
  updateQsWifiVisual();

  qsApBtn = lv_btn_create(qsShade);
  lv_obj_set_size(qsApBtn, wAp, 40);
  lv_obj_set_pos(qsApBtn, wWifi + 4, 0);
  lv_obj_set_style_radius(qsApBtn, 20, 0);
  lv_obj_set_style_pad_all(qsApBtn, 0, 0);
  lv_obj_add_event_cb(qsApBtn, [](lv_event_t *e) {
    pendingShowHotspotModal = true;
  }, LV_EVENT_CLICKED, nullptr);

  qsApLbl = lv_label_create(qsApBtn);
  lv_obj_set_style_text_font(qsApLbl, &lv_font_montserrat_12, 0);
  lv_obj_center(qsApLbl);
  updateQsHotspotVisual();

  lv_obj_t *rstBtn = lv_btn_create(qsShade);
  lv_obj_set_size(rstBtn, wRst, 40);
  lv_obj_set_pos(rstBtn, wWifi + wAp + 8, 0);
  lv_obj_set_style_bg_color(rstBtn, lv_color_hex(COL_SURFACE_HIGH), 0);
  lv_obj_set_style_radius(rstBtn, 20, 0);
  lv_obj_set_style_pad_all(rstBtn, 0, 0);
  lv_obj_add_event_cb(rstBtn, [](lv_event_t *e) {
    showResetWifiConfirm();
  }, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *rLbl = lv_label_create(rstBtn);
  lv_label_set_text(rLbl, LV_SYMBOL_REFRESH);
  lv_obj_set_style_text_font(rLbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(rLbl, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_center(rLbl);

  // Row 2: Brightness slider
  int slW = innerW - 56;
  lv_obj_t *brSlider = lv_slider_create(qsShade);
  lv_obj_set_size(brSlider, slW, 18);
  lv_obj_set_pos(brSlider, 6, 54);
  lv_slider_set_range(brSlider, 10, 100);
  bool sleepLock = isSleepProfile(activeProfileIdx);
  lv_slider_set_value(brSlider, getEffectiveBrightness(), LV_ANIM_OFF);
  if (sleepLock) {
    lv_obj_add_state(brSlider, LV_STATE_DISABLED);
    lv_obj_clear_flag(brSlider, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_opa(brSlider, LV_OPA_40, 0);
  }
  lv_obj_set_style_bg_color(brSlider, lv_color_hex(COL_SURFACE_HIGH), LV_PART_MAIN);
  lv_obj_set_style_bg_color(brSlider, lv_color_hex(COL_ACCENT), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(brSlider, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
  lv_obj_add_event_cb(brSlider, [](lv_event_t *e) {
    int v = lv_slider_get_value(lv_event_get_target(e));
    setScreenBrightness(v, false);
  }, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(brSlider, [](lv_event_t *e) {
    pendingSaveConfig = true;
  }, LV_EVENT_RELEASED, nullptr);

  qsBrightnessValLabel = lv_label_create(qsShade);
  String bStr = String(getEffectiveBrightness()) + "%";
  lv_label_set_text(qsBrightnessValLabel, bStr.c_str());
  lv_obj_set_style_text_font(qsBrightnessValLabel, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(qsBrightnessValLabel, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_set_pos(qsBrightnessValLabel, slW + 16, 55);

  // Row 3: Paginated Device Row (< [devs...] >) + Pair
  int pairW = isPortraitMode ? 48 : 62;
  qsDevRow = lv_obj_create(qsShade);
  lv_obj_set_size(qsDevRow, innerW - pairW - 4, 38);
  lv_obj_set_pos(qsDevRow, 0, 86);
  lv_obj_set_style_bg_opa(qsDevRow, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(qsDevRow, 0, 0);
  lv_obj_set_style_pad_all(qsDevRow, 0, 0);
  lv_obj_set_flex_flow(qsDevRow, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(qsDevRow, 3, 0);
  lv_obj_add_flag(qsDevRow, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(qsDevRow, LV_DIR_HOR);
  lv_obj_set_scrollbar_mode(qsDevRow, LV_SCROLLBAR_MODE_OFF);

  lv_obj_t *pairBtn = lv_btn_create(qsShade);
  lv_obj_set_size(pairBtn, pairW, 34);
  lv_obj_set_pos(pairBtn, innerW - pairW, 88);
  lv_obj_set_style_bg_color(pairBtn, lv_color_hex(COL_SURFACE_HIGH), 0);
  lv_obj_set_style_radius(pairBtn, 17, 0);
  lv_obj_set_style_pad_all(pairBtn, 0, 0);
  lv_obj_add_event_cb(pairBtn, [](lv_event_t *e) {
    if (isNoneBleSlot(activeBleHost)) return;
    switchBleSlot(activeBleHost, true);
    pendingShowPairing = true;
  }, LV_EVENT_CLICKED, nullptr);
  if (sleepLock) { lv_obj_clear_flag(pairBtn, LV_OBJ_FLAG_CLICKABLE); lv_obj_set_style_opa(pairBtn, LV_OPA_40, 0); }
  lv_obj_t *pLbl = lv_label_create(pairBtn);
  lv_label_set_text(pLbl, isPortraitMode ? LV_SYMBOL_BLUETOOTH : (LV_SYMBOL_BLUETOOTH " Pair"));
  lv_obj_set_style_text_font(pLbl, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(pLbl, lv_color_hex(isNoneBleSlot(activeBleHost) ? COL_TEXT_MUTED : COL_ACCENT), 0);
  lv_obj_center(pLbl);

  populateQsDeviceRow();

  // Row 4: Category-filtered Profile pills + Portrait/Landscape category browse button
  int catBtnW = isPortraitMode ? 52 : 62;
  qsCatMode = getProfileCategory(activeProfileIdx);
  qsShowPortrait = (qsCatMode == 1);
  qsProfRow = lv_obj_create(qsShade);
  lv_obj_set_size(qsProfRow, innerW - catBtnW - 6, 38);
  lv_obj_set_pos(qsProfRow, 0, 132);
  lv_obj_set_style_bg_opa(qsProfRow, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(qsProfRow, 0, 0);
  lv_obj_set_style_pad_all(qsProfRow, 0, 0);
  lv_obj_set_flex_flow(qsProfRow, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(qsProfRow, 5, 0);

  lv_obj_t *catBtn = lv_btn_create(qsShade);
  lv_obj_set_size(catBtn, catBtnW, 34);
  lv_obj_set_pos(catBtn, innerW - catBtnW, 134);
  lv_obj_set_style_bg_color(catBtn, lv_color_hex(COL_SUCCESS), 0);
  lv_obj_set_style_radius(catBtn, 17, 0);
  lv_obj_set_style_pad_all(catBtn, 0, 0);
  lv_obj_add_event_cb(catBtn, [](lv_event_t *e) {
    qsCatMode = nextVisibleCategory(qsCatMode);
    qsShowPortrait = (qsCatMode == 1);
    qsProfOffset = 0;
    populateQsProfileRow();
  }, LV_EVENT_CLICKED, nullptr);
  qsCatLbl = lv_label_create(catBtn);
  lv_obj_set_style_text_font(qsCatLbl, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(qsCatLbl, lv_color_hex(COL_ON_SUCCESS), 0);
  lv_obj_center(qsCatLbl);

  populateQsProfileRow();

  // Row 5: Auto-Sleep | Auto-Bright | Close
  int b3W = (innerW - 8) / 3;
  qsSleepBtn = lv_btn_create(qsShade);
  lv_obj_set_size(qsSleepBtn, b3W, 34);
  lv_obj_set_pos(qsSleepBtn, 0, 180);
  lv_obj_set_style_radius(qsSleepBtn, 17, 0);
  lv_obj_set_style_pad_all(qsSleepBtn, 0, 0);
  lv_obj_add_event_cb(qsSleepBtn, [](lv_event_t *e) {
    autoSleepEnabled = !autoSleepEnabled;
    configDoc["autoSleep"] = autoSleepEnabled;
    updateQsSleepVisual();
    pendingSaveConfig = true;
  }, LV_EVENT_CLICKED, nullptr);
  qsSleepLbl = lv_label_create(qsSleepBtn);
  lv_obj_set_style_text_font(qsSleepLbl, &lv_font_montserrat_12, 0);
  lv_obj_center(qsSleepLbl);
  updateQsSleepVisual();

  qsAutoBrBtn = lv_btn_create(qsShade);
  lv_obj_set_size(qsAutoBrBtn, b3W, 34);
  lv_obj_set_pos(qsAutoBrBtn, b3W + 4, 180);
  lv_obj_set_style_radius(qsAutoBrBtn, 17, 0);
  lv_obj_set_style_pad_all(qsAutoBrBtn, 0, 0);
  lv_obj_add_event_cb(qsAutoBrBtn, [](lv_event_t *e) {
    autoBrightEnabled = !autoBrightEnabled;
    configDoc["autoBright"] = autoBrightEnabled;
    updateQsAutoBrightVisual();
    if (!autoBrightEnabled && !isAsleep) applyBacklightPercent(getEffectiveBrightness());
    pendingSaveConfig = true;
  }, LV_EVENT_CLICKED, nullptr);
  qsAutoBrLbl = lv_label_create(qsAutoBrBtn);
  lv_obj_set_style_text_font(qsAutoBrLbl, &lv_font_montserrat_12, 0);
  lv_obj_center(qsAutoBrLbl);
  updateQsAutoBrightVisual();
  if (isSleepProfile(activeProfileIdx)) {
    lv_obj_clear_flag(qsAutoBrBtn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(qsAutoBrBtn, lv_color_hex(COL_SURFACE_HIGH), 0);
    lv_obj_set_style_text_color(qsAutoBrLbl, lv_color_hex(COL_TEXT_MUTED), 0);
    lv_label_set_text(qsAutoBrLbl, "Br Lock");
  }

  lv_obj_t *closeBtn = lv_btn_create(qsShade);
  lv_obj_set_size(closeBtn, innerW - (b3W + 4) * 2, 34);
  lv_obj_set_pos(closeBtn, (b3W + 4) * 2, 180);
  lv_obj_set_style_bg_color(closeBtn, lv_color_hex(COL_SURFACE_HIGH), 0);
  lv_obj_set_style_radius(closeBtn, 17, 0);
  lv_obj_set_style_pad_all(closeBtn, 0, 0);
  lv_obj_add_event_cb(closeBtn, [](lv_event_t *e) {
    toggleQuickSettings(false);
  }, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *cLbl = lv_label_create(closeBtn);
  lv_label_set_text(cLbl, LV_SYMBOL_UP " Close");
  lv_obj_set_style_text_font(cLbl, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(cLbl, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_center(cLbl);
}

void toggleQuickSettings(bool open) {
  if (!qsShade) return;
  if (open) { updateQsWifiVisual(); qsCatMode = getProfileCategory(activeProfileIdx); qsShowPortrait = (qsCatMode == 1); qsProfOffset = 0; populateQsDeviceRow(); populateQsProfileRow(); }
  qsOpen = open;
  if (open) {
    lv_obj_set_y(qsShade, 0);
    lv_obj_clear_flag(qsShade, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(qsShade);
  } else {
    lv_obj_add_flag(qsShade, LV_OBJ_FLAG_HIDDEN);
  }
}

/* ============================================================================
 * 12. DASHBOARD GRID, PICTURE/CIRCLE WIDGETS & TILE EXECUTION
 * ============================================================================ */
void executeActionByType(const String &type, const String &val, const String &lbl, int depth = 0) {
  if (depth > 3) return;

  if (type == "multi_cmd") {
    int pos = 0;
    int len = val.length();
    while (pos <= len) {
      int nl = val.indexOf('\n', pos);
      String line = (nl < 0) ? val.substring(pos) : val.substring(pos, nl);
      line.replace("\r", "");
      line.trim();
      if (line.length() > 0 && !line.startsWith("#") && !line.startsWith("//")) {
        if (line.startsWith("DELAY:") || line.startsWith("delay:")) {
          int ms = constrain(line.substring(6).toInt(), 10, 10000);
          delay(ms);
        } else if (line.startsWith("ACT:")) {
          int c2 = line.indexOf(':', 4);
          if (c2 > 4) {
            String subType = line.substring(4, c2);
            String subVal = line.substring(c2 + 1);
            subType.trim();
            subVal.replace("\\n", "\n");
            executeActionByType(subType, subVal, lbl, depth + 1);
          }
        }
      }
      if (nl < 0) break;
      pos = nl + 1;
    }
    return;
  }

  if (type == "media") {
    sendMediaCommand(val);
  } else if (type == "shortcut") {
    sendShortcut(val);
  } else if (type == "text") {
    sendTextMacro(val);
  } else if (type == "multi") {
    runMultiAction(val);
  } else if (type == "ducky") {
    runDuckyScript(val);
  } else if (type == "ble_code") {
    sendCustomBleCode(val);
  } else if (type == "brightness_up") {
    setScreenBrightness(currentBrightness + 15, true);
  } else if (type == "brightness_down") {
    setScreenBrightness(currentBrightness - 15, true);
  } else if (type == "screen_off") {
    if (isSleepProfile(activeProfileIdx)) {
      gSleepStage = 2;
      isAsleep = true;
      applyBacklightPercent(0);
    } else {
      sleepScreenAnimated();
    }
  } else if (type == "led_mode") {
    cycleBackLedMode();
  } else if (type == "toggle_auto_bright") {
    if (isSleepProfile(activeProfileIdx)) return;
    autoBrightEnabled = !autoBrightEnabled;
    configDoc["autoBright"] = autoBrightEnabled;
    updateQsAutoBrightVisual();
#ifdef V4_PATCHED_MARKER
    updateToggleBadgeState("toggle_auto_bright", "", autoBrightEnabled);
#endif
    if (!autoBrightEnabled && !isAsleep) applyBacklightPercent(getEffectiveBrightness());
    pendingSaveConfig = true;
  } else if (type == "toggle_sleep") {
    autoSleepEnabled = !autoSleepEnabled;
    configDoc["autoSleep"] = autoSleepEnabled;
    updateQsSleepVisual();
    updateToggleBadgeState("toggle_sleep", "", autoSleepEnabled);
    pendingSaveConfig = true;
  } else if (type == "show_qr") {
    pendingShowQr = true;
  } else if (type == "custom_qr") {
    pendingCustomQrTitle = lbl;
    pendingCustomQrPayload = val.length() ? val : "https://cheapdeck.local";
    pendingShowCustomQr = true;
  } else if (type == "open_qs") {
    toggleQuickSettings(true);
  } else if (type == "page") {
    int target = val.toInt();
    int pgCount = configDoc["profiles"][activeProfileIdx]["pages"].size();
    if (target >= 0 && target < pgCount) {
      activePageIdx = target;
      configDoc["activePage"] = activePageIdx;
      pendingUiReload = true;
    }
  } else if (type == "page_next") {
    int pgCount = configDoc["profiles"][activeProfileIdx]["pages"].size();
    if (pgCount > 1) {
      activePageIdx = (activePageIdx + 1) % pgCount;
      configDoc["activePage"] = activePageIdx;
      pendingUiReload = true;
    }
  } else if (type == "page_prev") {
    int pgCount = configDoc["profiles"][activeProfileIdx]["pages"].size();
    if (pgCount > 1) {
      activePageIdx = (activePageIdx - 1 + pgCount) % pgCount;
      configDoc["activePage"] = activePageIdx;
      pendingUiReload = true;
    }
  } else if (type == "profile") {
    bool sameCatOnly = false;
    int target = 0;
    int sep = val.indexOf('|');
    if (sep > 0) {
      sameCatOnly = (val.substring(0, sep) == "same");
      target = val.substring(sep + 1).toInt();
    } else {
      target = val.toInt();
    }
    int profCount = configDoc["profiles"].size();
    if (target >= 0 && target < profCount) {
      if (!sameCatOnly || getProfileCategory(target) == getProfileCategory(activeProfileIdx)) {
        activeProfileIdx = target;
        activePageIdx = 0;
        configDoc["activeProfile"] = activeProfileIdx;
        configDoc["activePage"] = 0;
        pendingSaveConfig = true;
        pendingUiReload = true;
      }
    }
  } else if (type == "profile_next") {
    int nextIdx = stepProfileInCategory(activeProfileIdx, 1);
    if (nextIdx != activeProfileIdx) {
      activeProfileIdx = nextIdx;
      activePageIdx = 0;
      configDoc["activeProfile"] = activeProfileIdx;
      configDoc["activePage"] = 0;
      pendingSaveConfig = true;
      pendingUiReload = true;
    }
  } else if (type == "profile_prev") {
    int prevIdx = stepProfileInCategory(activeProfileIdx, -1);
    if (prevIdx != activeProfileIdx) {
      activeProfileIdx = prevIdx;
      activePageIdx = 0;
      configDoc["activeProfile"] = activeProfileIdx;
      configDoc["activePage"] = 0;
      pendingSaveConfig = true;
      pendingUiReload = true;
    }
  } else if (type == "ble_set") {
    if (isSleepProfile(activeProfileIdx)) return;
    int slot = (val == "none") ? getBleDeviceCount() : constrain(val.toInt(), 0, getBleDeviceCount());
    switchBleSlot(slot, false);
    pendingUiReload = true;
  } else if (type == "ble_prev") {
    if (isSleepProfile(activeProfileIdx)) return;
    int totSlots = getBleDeviceCount() + 1;
    int prevSlot = (activeBleHost + totSlots - 1) % totSlots;
    switchBleSlot(prevSlot, false);
    pendingUiReload = true;
  } else if (type == "ble_next") {
    if (isSleepProfile(activeProfileIdx)) return;
    int totSlots = getBleDeviceCount() + 1;
    int nextSlot = (activeBleHost + 1) % totSlots;
    switchBleSlot(nextSlot, false);
    pendingUiReload = true;
  } else if (type == "webhook") {
    triggerWebhook(val);
  } else if (type == "ha_routine") {
    callHaRoutine(val);
  } else if (type == "ha") {
    int sep = val.indexOf('|');
    if (sep > 0) {
      callHomeAssistant(val.substring(0, sep), "{\"entity_id\":\"" + val.substring(sep + 1) + "\"}");
      if (val.indexOf("toggle") >= 0) flipToggleBadgeState("ha", val);
    }
  } else if (type == "ha_light_onoff") {
    int sep = val.indexOf('|');
    String ent = (sep > 0) ? val.substring(0, sep) : val;
    String mode = (sep > 0) ? val.substring(sep + 1) : "toggle";
    callHaLightOnOff(ent, mode);
    if (mode == "on") updateToggleBadgeState("ha_light_onoff", val, true);
    else if (mode == "off") updateToggleBadgeState("ha_light_onoff", val, false);
    else flipToggleBadgeState("ha_light_onoff", val);
  } else if (type == "ha_light_color") {
    int p1 = val.indexOf('|');
    int p2 = val.indexOf('|', p1 + 1);
    if (p1 > 0) {
      String ent = val.substring(0, p1);
      String hex = (p2 > p1) ? val.substring(p1 + 1, p2) : val.substring(p1 + 1);
      String mode = (p2 > p1) ? val.substring(p2 + 1) : "toggle";
      uint32_t c = parseHexColor(hex.c_str(), 0xFFD8A8);
      callHaLightColor(ent, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, mode);
    }
  } else if (type == "ha_color_picker") {
    pendingColorTitle = lbl;
    pendingColorEntity = val;
    pendingShowColorPicker = true;
  } else if (type == "ha_bright_up") {
    callHaLightBrightnessStep(val, 15);
  } else if (type == "ha_bright_down") {
    callHaLightBrightnessStep(val, -15);
  } else if (type == "weather") {
    fetchWeather();
    refreshLiveLabels();
  } else if (type == "ha_sensor" || type == "json_widget" || type == "raw_widget") {
    refreshHaSensorsAndJson();
  }
}

void executeTileAction(int tileIdx) {
  JsonArray tiles = configDoc["profiles"][activeProfileIdx]["pages"][activePageIdx]["tiles"];
  if (tileIdx < 0 || tileIdx >= (int)tiles.size()) return;
  JsonObject t = tiles[tileIdx];
  executeActionByType(t["type"] | "", t["value"] | "", t["label"] | "CheapDeck", 0);
}

void refreshStatusHeader() {
  if (!statusLabelLeft || !statusLabelRight) return;
  JsonObject prof = configDoc["profiles"][activeProfileIdx];
  JsonArray pages = prof["pages"];
  int pgCount = pages.size();
  String pName = prof["name"] | "Deck";
  String pgName = (pgCount > 0) ? (pages[activePageIdx]["name"] | "Page") : "Empty";
  String leftTxt = pName + " / " + pgName + " (" + String(activePageIdx + 1) + "/" + String(pgCount) + ")";
  lv_label_set_text(statusLabelLeft, leftTxt.c_str());

  if (isNoneBleSlot(activeBleHost)) {
    lv_label_set_text(statusLabelRight, isPortraitMode ? (LV_SYMBOL_WIFI " Wi-Fi") : (LV_SYMBOL_WIFI " Wi-Fi Only"));
    lv_obj_set_style_text_color(statusLabelRight, lv_color_hex(COL_ACCENT), 0);
  } else {
    String rightTxt = String(LV_SYMBOL_BLUETOOTH) + " " + (isPortraitMode ? ("B" + String(activeBleHost + 1)) : getBleDeviceNameForSlot(activeBleHost));
    lv_label_set_text(statusLabelRight, rightTxt.c_str());
    lv_obj_set_style_text_color(statusLabelRight, lv_color_hex(bleConnected ? COL_SUCCESS : COL_TEXT_MUTED), 0);
  }
}

// Helper to scale an LVGL image object cleanly to cover target width/height
void fitLvImageCover(lv_obj_t *imgObj, const lv_img_dsc_t *dsc, int targetW, int targetH) {
  if (!imgObj || !dsc || dsc->header.w == 0 || dsc->header.h == 0) return;
  uint32_t zx = ((uint32_t)targetW * 256U) / dsc->header.w;
  uint32_t zy = ((uint32_t)targetH * 256U) / dsc->header.h;
  uint32_t zoom = max(zx, zy);
  if (zoom < 64) zoom = 64;
  if (zoom > 1024) zoom = 1024;
  lv_img_set_zoom(imgObj, (uint16_t)zoom);
  lv_obj_center(imgObj);
}

void buildDashboardUI(lv_scr_load_anim_t animType) {
  applyOrientation(isProfilePortrait(activeProfileIdx));
  enforceSleepBleLock();
  lv_obj_t *oldScr = mainScreen;
  bool hadImgs = (screenImgCount > 0);
  uint8_t *oldBufs[MAX_SCREEN_IMGS];
  int oldImgCount = screenImgCount;
  for (int k = 0; k < oldImgCount; k++) {
    oldBufs[k] = screenImgs[k].buf;
    screenImgs[k].buf = nullptr;
  }
  screenImgCount = 0;

  qsOpen = false;
  qsShade = nullptr;
  qsProfRow = nullptr;
  qsCatLbl = nullptr;
  qsWifiBtn = nullptr;
  qsWifiLbl = nullptr;
  qsBrightnessValLabel = nullptr;
  qsSleepBtn = nullptr;
  qsSleepLbl = nullptr;
  qsApBtn = nullptr;
  qsApLbl = nullptr;
  pairingOverlay = nullptr;
  qrOverlay = nullptr;
  hotspotOverlay = nullptr;
  colorPickerOverlay = nullptr;
  activeColorWheel = nullptr;
  resetConfirmOverlay = nullptr;
  liveLabelCount = 0;
  gSwBindCount = 0;
  gAlarmBindCount = 0;
  qsAutoBrBtn = nullptr;
  qsAutoBrLbl = nullptr;
  gSleepStage = 0;
  gSleepClockOverlay = nullptr;
  gSleepClockLbl = nullptr;
  if (!isAsleep) applyBacklightPercent(getEffectiveBrightness());

  lv_obj_t *scr = lv_obj_create(nullptr);
  JsonObject pg = configDoc["profiles"][activeProfileIdx]["pages"][activePageIdx];
  uint32_t pageBg = parseHexColor(pg["bg"] | "#000000", COL_OLED_BG);
  lv_obj_set_style_bg_color(scr, lv_color_hex(pageBg), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  // Optional Page Background Picture (Base64 -> RGB565 stored in /imgs/)
  String bgImgId = pg["bgImg"] | "";
  if (bgImgId.length() > 0) {
    const lv_img_dsc_t *bgDsc = loadScreenImg(bgImgId);
    if (bgDsc) {
      lv_obj_t *bgImg = lv_img_create(scr);
      lv_img_set_src(bgImg, bgDsc);
      fitLvImageCover(bgImg, bgDsc, curScreenW, curScreenH);
    }
  }

  // Top status bar (tap to pull down Quick Settings)
  lv_obj_t *topBar = lv_obj_create(scr);
  lv_obj_set_size(topBar, curScreenW, 28);
  lv_obj_set_pos(topBar, 0, 0);
  lv_obj_set_style_bg_color(topBar, lv_color_hex(COL_SURFACE), 0);
  lv_obj_set_style_bg_opa(topBar, LV_OPA_90, 0);
  lv_obj_set_style_border_width(topBar, 0, 0);
  lv_obj_set_style_radius(topBar, 0, 0);
  lv_obj_set_style_pad_hor(topBar, 8, 0);
  lv_obj_clear_flag(topBar, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(topBar, [](lv_event_t *e) {
    toggleQuickSettings(!qsOpen);
  }, LV_EVENT_CLICKED, nullptr);

  statusLabelLeft = lv_label_create(topBar);
  lv_obj_set_width(statusLabelLeft, isPortraitMode ? 146 : 204);
  lv_label_set_long_mode(statusLabelLeft, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_font(statusLabelLeft, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(statusLabelLeft, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_align(statusLabelLeft, LV_ALIGN_LEFT_MID, 0, 0);

  statusLabelRight = lv_label_create(topBar);
  lv_obj_set_style_text_font(statusLabelRight, &lv_font_montserrat_12, 0);
  lv_obj_align(statusLabelRight, LV_ALIGN_RIGHT_MID, 0, 0);
  refreshStatusHeader();

  // Grid geometry
  const int rows = constrain(pg["rows"].as<int>() ? pg["rows"].as<int>() : (isPortraitMode ? 4 : 3), 1, 6);
  const int cols = constrain(pg["cols"].as<int>() ? pg["cols"].as<int>() : 4, 1, 6);
  const int pad = 6;
  const int gap = 6;
  const int gridTop = 32;
  const int availW = curScreenW - pad * 2;
  const int availH = curScreenH - gridTop - pad;
  const int cellW = (availW - gap * (cols - 1)) / cols;
  const int cellH = (availH - gap * (rows - 1)) / rows;

  JsonArray tiles = pg["tiles"];
  for (int i = 0; i < (int)tiles.size(); i++) {
    JsonObject t = tiles[i];
    int r = constrain(t["r"].as<int>(), 0, rows - 1);
    int c = constrain(t["c"].as<int>(), 0, cols - 1);
    int rs = constrain(t["rs"].isNull() ? 1 : t["rs"].as<int>(), 1, rows - r);
    int cs = constrain(t["cs"].isNull() ? 1 : t["cs"].as<int>(), 1, cols - c);

    int x = pad + c * (cellW + gap);
    int y = gridTop + r * (cellH + gap);
    int w = cs * cellW + (cs - 1) * gap;
    int h = rs * cellH + (rs - 1) * gap;

    uint32_t bg = parseHexColor(t["bg"] | "#A8C7FA", COL_ACCENT);
    uint32_t fg = parseHexColor(t["fg"] | "#041E49", COL_ON_ACCENT);
    uint32_t bd = parseHexColor(t["border"] | "#2D313A", 0x2D313A);
    int bw = constrain(t["bw"].as<int>(), 0, 6);
    int rad = constrain(t["radius"].isNull() ? 14 : t["radius"].as<int>(), 0, 30);

    String type = t["type"] | "";
    String val = t["value"] | "";
    String lbl = t["label"] | "";
    String icoName = t["icon"] | "none";
    String imgId = t["img"] | "";

    // 1. Custom Color Circles Capsule (entity|#FF0000,#00FF00,#0000FF,...)
    if (type == "ha_color_circles") {
      lv_obj_t *cap = lv_obj_create(scr);
      lv_obj_set_size(cap, w, h);
      lv_obj_set_pos(cap, x, y);
      lv_obj_set_style_bg_color(cap, lv_color_hex(bg), 0);
      lv_obj_set_style_radius(cap, rad, 0);
      lv_obj_set_style_border_width(cap, bw, 0);
      lv_obj_set_style_border_color(cap, lv_color_hex(bd), 0);
      lv_obj_set_style_pad_all(cap, 4, 0);
      lv_obj_clear_flag(cap, LV_OBJ_FLAG_SCROLLABLE);

      int sep = val.indexOf('|');
      String colorList = (sep > 0) ? val.substring(sep + 1) : "#FFD8A8,#FF5252,#4CAF50,#448AFF";
      uint32_t colsArr[8];
      int cCount = 0;
      int pos = 0;
      while (pos <= (int)colorList.length() && cCount < 8) {
        int cm = colorList.indexOf(',', pos);
        String tok = (cm < 0) ? colorList.substring(pos) : colorList.substring(pos, cm);
        tok.trim();
        if (tok.length() >= 6) colsArr[cCount++] = parseHexColor(tok.c_str(), 0xFFFFFF);
        if (cm < 0) break;
        pos = cm + 1;
      }
      if (cCount == 0) { colsArr[0] = 0xFFD8A8; colsArr[1] = 0xFF5252; colsArr[2] = 0x448AFF; cCount = 3; }

      bool isVert = (h > w);
      int innerW = w - 8;
      int innerH = h - 8;
      int gridCols = isVert ? 1 : cCount;
      int gridRows = isVert ? cCount : 1;
      if (!isVert && cCount > 4 && h >= 80) { gridCols = (cCount + 1) / 2; gridRows = 2; }
      if (isVert && cCount > 4 && w >= 80) { gridRows = (cCount + 1) / 2; gridCols = 2; }

      int slotW = innerW / gridCols;
      int slotH = innerH / gridRows;
      int diam = constrain(min(slotW, slotH) - 4, 16, 44);

      for (int k = 0; k < cCount; k++) {
        int gr = k / gridCols;
        int gc = k % gridCols;
        int cx = gc * slotW + (slotW - diam) / 2;
        int cy = gr * slotH + (slotH - diam) / 2;

        lv_obj_t *dot = lv_btn_create(cap);
        lv_obj_set_size(dot, diam, diam);
        lv_obj_set_pos(dot, cx, cy);
        lv_obj_set_style_bg_color(dot, lv_color_hex(colsArr[k]), 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(dot, 1, 0);
        lv_obj_set_style_border_color(dot, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_border_opa(dot, LV_OPA_30, 0);
        lv_obj_set_style_shadow_width(dot, 0, 0);

        uintptr_t packed = ((uintptr_t)i << 8) | (uintptr_t)k;
        lv_obj_set_user_data(dot, (void *)packed);
        lv_obj_add_event_cb(dot, [](lv_event_t *e) {
          uintptr_t p = (uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
          int ti = (int)(p >> 8);
          int ci = (int)(p & 0xFF);
          String tv = configDoc["profiles"][activeProfileIdx]["pages"][activePageIdx]["tiles"][ti]["value"] | "";
          int sp = tv.indexOf('|');
          if (sp <= 0) return;
          String ent = tv.substring(0, sp);
          String cl = tv.substring(sp + 1);
          int idx = 0, st = 0;
          while (st <= (int)cl.length()) {
            int cm = cl.indexOf(',', st);
            String tok = (cm < 0) ? cl.substring(st) : cl.substring(st, cm);
            tok.trim();
            if (idx == ci) {
              uint32_t hex = parseHexColor(tok.c_str(), 0xFFFFFF);
              callHaLightColor(ent, (hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF, "on");
              return;
            }
            idx++;
            if (cm < 0) break;
            st = cm + 1;
          }
        }, LV_EVENT_CLICKED, nullptr);
      }
      continue;
    }

    // 2. Capsule widgets (Volume, Screen Brightness, HA Light Brightness)
    if (type == "vol_capsule" || type == "brightness_capsule" || type == "ha_bright_capsule") {
      lv_obj_t *cap = lv_obj_create(scr);
      lv_obj_set_size(cap, w, h);
      lv_obj_set_pos(cap, x, y);
      lv_obj_set_style_bg_color(cap, lv_color_hex(bg), 0);
      lv_obj_set_style_radius(cap, rad, 0);
      lv_obj_set_style_border_width(cap, bw, 0);
      lv_obj_set_style_border_color(cap, lv_color_hex(bd), 0);
      lv_obj_set_style_pad_all(cap, 4, 0);
      lv_obj_clear_flag(cap, LV_OBJ_FLAG_SCROLLABLE);

      bool isVert = (h >= w);
      bool is3 = (type == "vol_capsule" && val == "3way") ||
                 (type == "ha_bright_capsule" && val.endsWith("3way"));
      int segCount = is3 ? 3 : 2;
      int innerW = w - 8;
      int innerH = h - 8;
      int segGap = 4;

      for (int s = 0; s < segCount; s++) {
        lv_obj_t *sb = lv_btn_create(cap);
        int sw = isVert ? innerW : (innerW - segGap * (segCount - 1)) / segCount;
        int sh = isVert ? (innerH - segGap * (segCount - 1)) / segCount : innerH;
        int sx = isVert ? 0 : s * (sw + segGap);
        int sy = isVert ? s * (sh + segGap) : 0;

        lv_obj_set_size(sb, sw, sh);
        lv_obj_set_pos(sb, sx, sy);
        lv_obj_set_style_bg_color(sb, lv_color_hex(COL_SURFACE_HIGH), 0);
        lv_obj_set_style_radius(sb, max(6, rad - 4), 0);
        lv_obj_set_style_shadow_width(sb, 0, 0);

        int role = 0;
        if (isVert) role = (s == 0) ? 2 : (is3 && s == 1 ? 1 : 0);
        else        role = (s == 0) ? 0 : (is3 && s == 1 ? 1 : 2);

        uintptr_t packed = ((uintptr_t)i << 16) | (uintptr_t)role;
        lv_obj_set_user_data(sb, (void *)packed);

        auto capCb = [](lv_event_t *e) {
          uintptr_t p = (uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
          int ti = (int)(p >> 16);
          int rRole = (int)(p & 0xFFFF);
          JsonObject to = configDoc["profiles"][activeProfileIdx]["pages"][activePageIdx]["tiles"][ti];
          String tp = to["type"] | "";
          String tv = to["value"] | "";
          if (tp == "vol_capsule") {
            if (rRole == 2) sendMediaCommand("volup");
            else if (rRole == 0) sendMediaCommand("voldown");
            else sendMediaCommand("mute");
          } else if (tp == "brightness_capsule") {
            if (rRole == 2) setScreenBrightness(currentBrightness + 12, true);
            else if (rRole == 0) setScreenBrightness(currentBrightness - 12, true);
          } else if (tp == "ha_bright_capsule") {
            int sep = tv.indexOf('|');
            String ent = (sep > 0) ? tv.substring(0, sep) : tv;
            if (rRole == 2) callHaLightBrightnessStep(ent, 15);
            else if (rRole == 0) callHaLightBrightnessStep(ent, -15);
            else callHaLightOnOff(ent, "toggle");
          }
        };
        lv_obj_add_event_cb(sb, capCb, LV_EVENT_CLICKED, nullptr);
        if (role != 1) lv_obj_add_event_cb(sb, capCb, LV_EVENT_LONG_PRESSED_REPEAT, nullptr);

        lv_obj_t *sl = lv_label_create(sb);
        const char *sym = (role == 2) ? LV_SYMBOL_PLUS : (role == 0 ? LV_SYMBOL_MINUS : (type == "ha_bright_capsule" ? LV_SYMBOL_POWER : LV_SYMBOL_MUTE));
        lv_label_set_text(sl, sym);
        lv_obj_set_style_text_font(sl, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(sl, lv_color_hex(fg), 0);
        lv_obj_center(sl);
      }
      continue;
    }

    // 2b. D-Pad & Circular Joystick Remote Widget (cross|1, cross|0, circle|1, circle|0)
    if (type == "dpad_capsule") {
      lv_obj_t *box = lv_obj_create(scr);
      lv_obj_set_size(box, w, h);
      lv_obj_set_pos(box, x, y);
      lv_obj_set_style_bg_color(box, lv_color_hex(bg), 0);
      lv_obj_set_style_radius(box, rad, 0);
      lv_obj_set_style_border_width(box, bw, 0);
      lv_obj_set_style_border_color(box, lv_color_hex(bd), 0);
      lv_obj_set_style_pad_all(box, 4, 0);
      lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

      int sp = val.indexOf('|');
      String dStyle = (sp > 0) ? val.substring(0, sp) : (val.length() ? val : "cross");
      bool hasCenter = (sp > 0) ? (val.substring(sp + 1) != "0") : true;
      int innerW = w - 8;
      int innerH = h - 8;

      if (dStyle == "circle") {
        int dia = max(56, min(innerW, innerH));
        lv_obj_t *ring = lv_btn_create(box);
        lv_obj_set_size(ring, dia, dia);
        lv_obj_center(ring);
        lv_obj_set_style_bg_color(ring, lv_color_hex(COL_SURFACE_HIGH), 0);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(ring, 2, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(fg), 0);
        lv_obj_set_style_border_opa(ring, LV_OPA_50, 0);
        lv_obj_set_style_shadow_width(ring, 0, 0);
        lv_obj_set_style_pad_all(ring, 0, 0);

        auto ringCb = [](lv_event_t *e) {
          lv_obj_t *obj = lv_event_get_target(e);
          lv_indev_t *indev = lv_indev_get_act();
          if (!indev) return;
          lv_point_t pt;
          lv_indev_get_point(indev, &pt);
          lv_area_t area;
          lv_obj_get_coords(obj, &area);
          int cx = (area.x1 + area.x2) / 2;
          int cy = (area.y1 + area.y2) / 2;
          int dx = pt.x - cx;
          int dy = pt.y - cy;
          if (abs(dx) > abs(dy)) sendShortcut(dx > 0 ? "RIGHT" : "LEFT");
          else sendShortcut(dy > 0 ? "DOWN" : "UP");
        };
        lv_obj_add_event_cb(ring, ringCb, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(ring, ringCb, LV_EVENT_LONG_PRESSED_REPEAT, nullptr);

        const char *syms[4] = { LV_SYMBOL_UP, LV_SYMBOL_DOWN, LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT };
        lv_align_t aligns[4] = { LV_ALIGN_TOP_MID, LV_ALIGN_BOTTOM_MID, LV_ALIGN_LEFT_MID, LV_ALIGN_RIGHT_MID };
        int ox[4] = { 0, 0, 6, -6 };
        int oy[4] = { 4, -4, 0, 0 };
        for (int k = 0; k < 4; k++) {
          lv_obj_t *al = lv_label_create(ring);
          lv_label_set_text(al, syms[k]);
          lv_obj_set_style_text_color(al, lv_color_hex(fg), 0);
          lv_obj_set_style_text_font(al, &lv_font_montserrat_12, 0);
          lv_obj_align(al, aligns[k], ox[k], oy[k]);
        }

        if (hasCenter) {
          int cDia = max(26, (dia * 42) / 100);
          lv_obj_t *cBtn = lv_btn_create(box);
          lv_obj_set_size(cBtn, cDia, cDia);
          lv_obj_center(cBtn);
          lv_obj_set_style_bg_color(cBtn, lv_color_hex(fg), 0);
          lv_obj_set_style_radius(cBtn, LV_RADIUS_CIRCLE, 0);
          lv_obj_set_style_shadow_width(cBtn, 0, 0);
          lv_obj_set_style_pad_all(cBtn, 0, 0);
          lv_obj_add_event_cb(cBtn, [](lv_event_t *e) { sendShortcut("ENTER"); }, LV_EVENT_CLICKED, nullptr);
          lv_obj_t *cl = lv_label_create(cBtn);
          lv_label_set_text(cl, "OK");
          lv_obj_set_style_text_color(cl, lv_color_hex(bg), 0);
          lv_obj_set_style_text_font(cl, &lv_font_montserrat_12, 0);
          lv_obj_center(cl);
        }
      } else {
        // Cross (+) D-Pad
        int g = 3;
        int cw = (innerW - g * 2) / 3;
        int ch = (innerH - g * 2) / 3;
        struct DKey { int col; int row; const char *sym; const char *key; bool isEnter; };
        DKey keys[5] = {
          { 1, 0, LV_SYMBOL_UP,    "UP",    false },
          { 1, 2, LV_SYMBOL_DOWN,  "DOWN",  false },
          { 0, 1, LV_SYMBOL_LEFT,  "LEFT",  false },
          { 2, 1, LV_SYMBOL_RIGHT, "RIGHT", false },
          { 1, 1, "OK",            "ENTER", true  }
        };
        int cnt = hasCenter ? 5 : 4;
        for (int k = 0; k < cnt; k++) {
          lv_obj_t *db = lv_btn_create(box);
          lv_obj_set_size(db, cw, ch);
          lv_obj_set_pos(db, keys[k].col * (cw + g), keys[k].row * (ch + g));
          lv_obj_set_style_bg_color(db, lv_color_hex(keys[k].isEnter ? fg : COL_SURFACE_HIGH), 0);
          lv_obj_set_style_radius(db, keys[k].isEnter ? LV_RADIUS_CIRCLE : max(6, rad - 6), 0);
          lv_obj_set_style_shadow_width(db, 0, 0);
          lv_obj_set_style_pad_all(db, 0, 0);
          lv_obj_set_user_data(db, (void *)keys[k].key);
          auto dCb = [](lv_event_t *e) {
            const char *kStr = (const char *)lv_obj_get_user_data(lv_event_get_target(e));
            if (kStr) sendShortcut(kStr);
          };
          lv_obj_add_event_cb(db, dCb, LV_EVENT_CLICKED, nullptr);
          if (!keys[k].isEnter) lv_obj_add_event_cb(db, dCb, LV_EVENT_LONG_PRESSED_REPEAT, nullptr);
          lv_obj_t *dl = lv_label_create(db);
          lv_label_set_text(dl, keys[k].sym);
          lv_obj_set_style_text_color(dl, lv_color_hex(keys[k].isEnter ? bg : fg), 0);
          lv_obj_set_style_text_font(dl, &lv_font_montserrat_12, 0);
          lv_obj_center(dl);
        }
      }
      continue;
    }

    // 2d. Alarms Widget (shows next alarm, opens Alarms menu on tap)
    if (type == "alarm") {
      lv_obj_t *abtn = lv_btn_create(scr);
      lv_obj_set_size(abtn, w, h);
      lv_obj_set_pos(abtn, x, y);
      lv_obj_set_style_bg_color(abtn, lv_color_hex(bg), 0);
      lv_obj_set_style_radius(abtn, rad, 0);
      lv_obj_set_style_border_width(abtn, bw, 0);
      lv_obj_set_style_border_color(abtn, lv_color_hex(bd), 0);
      lv_obj_set_style_shadow_width(abtn, 0, 0);
      lv_obj_set_style_pad_all(abtn, 4, 0);
      lv_obj_clear_flag(abtn, LV_OBJ_FLAG_SCROLLABLE);

      lv_obj_set_flex_flow(abtn, LV_FLEX_FLOW_COLUMN);
      lv_obj_set_flex_align(abtn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
      lv_obj_set_style_pad_row(abtn, 2, 0);

      lv_obj_t *icL = lv_label_create(abtn);
      lv_label_set_text(icL, LV_SYMBOL_BELL);
      lv_obj_set_style_text_color(icL, lv_color_hex(fg), 0);
      lv_obj_set_style_text_font(icL, (w < 68 || h < 54) ? &lv_font_montserrat_12 : &lv_font_montserrat_16, 0);

      if (lbl.length()) {
        lv_obj_t *nmL = lv_label_create(abtn);
        lv_label_set_text(nmL, lbl.c_str());
        lv_obj_set_style_text_color(nmL, lv_color_hex(fg), 0);
        lv_obj_set_style_text_font(nmL, &lv_font_montserrat_12, 0);
        lv_label_set_long_mode(nmL, LV_LABEL_LONG_DOT);
        lv_obj_set_width(nmL, w - 8);
        lv_obj_set_style_text_align(nmL, LV_TEXT_ALIGN_CENTER, 0);
      }

      lv_obj_t *nxL = lv_label_create(abtn);
      lv_label_set_text(nxL, getNextAlarmText().c_str());
      lv_obj_set_style_text_color(nxL, lv_color_hex(COL_SUCCESS), 0);
      lv_obj_set_style_text_font(nxL, &lv_font_montserrat_12, 0);

      if (gAlarmBindCount < 8) {
        gAlarmBinds[gAlarmBindCount++] = { nxL };
      }

      lv_obj_add_event_cb(abtn, [](lv_event_t *e) {
        openAlarmModal();
      }, LV_EVENT_CLICKED, nullptr);
      continue;
    }

    // 2c. Independent Stopwatch Widget
    if (type == "stopwatch") {
      lv_obj_t *sbtn = lv_btn_create(scr);
      lv_obj_set_size(sbtn, w, h);
      lv_obj_set_pos(sbtn, x, y);
      lv_obj_set_style_bg_color(sbtn, lv_color_hex(bg), 0);
      lv_obj_set_style_radius(sbtn, rad, 0);
      lv_obj_set_style_border_width(sbtn, bw, 0);
      lv_obj_set_style_border_color(sbtn, lv_color_hex(bd), 0);
      lv_obj_set_style_shadow_width(sbtn, 0, 0);
      lv_obj_set_style_pad_all(sbtn, 4, 0);
      lv_obj_clear_flag(sbtn, LV_OBJ_FLAG_SCROLLABLE);

      String swKey = String(activeProfileIdx) + "_" + String(activePageIdx) + "_" + String(i);
      int swSlot = getOrCreateStopwatchSlot(swKey, lbl);
      DeckStopwatch &sw = gStopwatches[swSlot];

      lv_obj_set_flex_flow(sbtn, LV_FLEX_FLOW_COLUMN);
      lv_obj_set_flex_align(sbtn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
      lv_obj_set_style_pad_row(sbtn, 2, 0);

      lv_obj_t *icL = lv_label_create(sbtn);
      lv_label_set_text(icL, LV_SYMBOL_LOOP);
      lv_obj_set_style_text_color(icL, lv_color_hex(fg), 0);
      lv_obj_set_style_text_font(icL, (w < 68 || h < 54) ? &lv_font_montserrat_12 : &lv_font_montserrat_16, 0);

      if (lbl.length()) {
        lv_obj_t *nmL = lv_label_create(sbtn);
        lv_label_set_text(nmL, lbl.c_str());
        lv_obj_set_style_text_color(nmL, lv_color_hex(fg), 0);
        lv_obj_set_style_text_font(nmL, &lv_font_montserrat_12, 0);
        lv_label_set_long_mode(nmL, LV_LABEL_LONG_DOT);
        lv_obj_set_width(nmL, w - 8);
        lv_obj_set_style_text_align(nmL, LV_TEXT_ALIGN_CENTER, 0);
      }

      lv_obj_t *stL = lv_label_create(sbtn);
      String stTxt = sw.running ? formatSwTime(sw.elapsedSec) : (sw.paused ? (String(LV_SYMBOL_PAUSE " ") + formatSwTime(sw.elapsedSec)) : "Start");
      lv_label_set_text(stL, stTxt.c_str());
      lv_obj_set_style_text_color(stL, lv_color_hex(COL_ACCENT), 0);
      lv_obj_set_style_text_font(stL, &lv_font_montserrat_12, 0);

      if (gSwBindCount < MAX_DECK_STOPWATCHES) {
        gSwBinds[gSwBindCount++] = { stL, swSlot };
      }

      lv_obj_set_user_data(sbtn, (void *)(uintptr_t)swSlot);
      lv_obj_add_event_cb(sbtn, [](lv_event_t *e) {
        int slotIdx = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
        openStopwatchModal(slotIdx);
      }, LV_EVENT_CLICKED, nullptr);
      continue;
    }

    // 3a. Board Brightness Slider widget
    if (type == "brightness_slider") {
      lv_obj_t *box = lv_obj_create(scr);
      lv_obj_set_size(box, w, h);
      lv_obj_set_pos(box, x, y);
      lv_obj_set_style_bg_color(box, lv_color_hex(bg), 0);
      lv_obj_set_style_radius(box, rad, 0);
      lv_obj_set_style_border_width(box, bw, 0);
      lv_obj_set_style_border_color(box, lv_color_hex(bd), 0);
      lv_obj_set_style_pad_all(box, 6, 0);
      lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

      bool isVert = (h > w);
      lv_obj_t *sl = lv_slider_create(box);
      lv_slider_set_range(sl, 10, 100);
      lv_slider_set_value(sl, getEffectiveBrightness(), LV_ANIM_OFF);
      if (isSleepProfile(activeProfileIdx)) { lv_obj_add_state(sl, LV_STATE_DISABLED); lv_obj_clear_flag(sl, LV_OBJ_FLAG_CLICKABLE); }
      if (isVert) {
        lv_obj_set_size(sl, 16, max(40, h - 34));
        lv_obj_align(sl, LV_ALIGN_TOP_MID, 0, 4);
      } else {
        lv_obj_set_size(sl, max(40, w - 24), 16);
        lv_obj_align(sl, LV_ALIGN_TOP_MID, 0, 8);
      }
      lv_obj_set_style_bg_color(sl, lv_color_hex(COL_SURFACE), LV_PART_MAIN);
      lv_obj_set_style_bg_color(sl, lv_color_hex(fg), LV_PART_INDICATOR);
      lv_obj_set_style_bg_color(sl, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
      lv_obj_add_event_cb(sl, [](lv_event_t *e) {
        setScreenBrightness(lv_slider_get_value(lv_event_get_target(e)), false);
      }, LV_EVENT_VALUE_CHANGED, nullptr);
      lv_obj_add_event_cb(sl, [](lv_event_t *e) {
        pendingSaveConfig = true;
      }, LV_EVENT_RELEASED, nullptr);

      lv_obj_t *ll = lv_label_create(box);
      lv_label_set_text(ll, lbl.c_str());
      lv_obj_set_style_text_font(ll, &lv_font_montserrat_12, 0);
      lv_obj_set_style_text_color(ll, lv_color_hex(fg), 0);
      lv_obj_align(ll, LV_ALIGN_BOTTOM_MID, 0, 0);
      continue;
    }

    // 3b. Independent Countdown / Pomodoro Timer tile
    if (type == "timer") {
      lv_obj_t *tbtn = lv_btn_create(scr);
      lv_obj_set_size(tbtn, w, h);
      lv_obj_set_pos(tbtn, x, y);
      lv_obj_set_style_bg_color(tbtn, lv_color_hex(bg), 0);
      lv_obj_set_style_radius(tbtn, rad, 0);
      lv_obj_set_style_border_width(tbtn, bw, 0);
      lv_obj_set_style_border_color(tbtn, lv_color_hex(bd), 0);
      lv_obj_set_style_shadow_width(tbtn, 0, 0);
      lv_obj_set_style_pad_all(tbtn, 4, 0);
      lv_obj_clear_flag(tbtn, LV_OBJ_FLAG_SCROLLABLE);

      String tKey = String(activeProfileIdx) + "_" + String(activePageIdx) + "_" + String(i);
      int tSlot = getOrCreateTimerSlot(tKey, lbl, val);
      DeckTimer &tm = gTimers[tSlot];

      lv_obj_set_flex_flow(tbtn, LV_FLEX_FLOW_COLUMN);
      lv_obj_set_flex_align(tbtn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
      lv_obj_set_style_pad_row(tbtn, 2, 0);

      lv_obj_t *icL = lv_label_create(tbtn);
      lv_label_set_text(icL, LV_SYMBOL_REFRESH);
      lv_obj_set_style_text_color(icL, lv_color_hex(fg), 0);
      lv_obj_set_style_text_font(icL, (w < 68 || h < 54) ? &lv_font_montserrat_12 : &lv_font_montserrat_16, 0);

      if (lbl.length()) {
        lv_obj_t *nmL = lv_label_create(tbtn);
        lv_label_set_text(nmL, lbl.c_str());
        lv_obj_set_style_text_color(nmL, lv_color_hex(fg), 0);
        lv_obj_set_style_text_font(nmL, &lv_font_montserrat_12, 0);
        lv_label_set_long_mode(nmL, LV_LABEL_LONG_DOT);
        lv_obj_set_width(nmL, w - 8);
        lv_obj_set_style_text_align(nmL, LV_TEXT_ALIGN_CENTER, 0);
      }

      lv_obj_t *stL = lv_label_create(tbtn);
      String stTxt = tm.running ? formatTimerMMSS(tm.remSec) : (tm.paused ? (String(LV_SYMBOL_PAUSE " ") + formatTimerMMSS(tm.remSec)) : "Start");
      lv_label_set_text(stL, stTxt.c_str());
      lv_obj_set_style_text_color(stL, lv_color_hex(COL_SUCCESS), 0);
      lv_obj_set_style_text_font(stL, &lv_font_montserrat_12, 0);

      if (gTimerBindCount < MAX_DECK_TIMERS) {
        gTimerBinds[gTimerBindCount++] = { stL, tSlot };
      }

      lv_obj_set_user_data(tbtn, (void *)(uintptr_t)tSlot);
      lv_obj_add_event_cb(tbtn, [](lv_event_t *e) {
        int slotIdx = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
        openTimerModal(slotIdx);
      }, LV_EVENT_CLICKED, nullptr);
      continue;
    }

    // 3. HA Light Brightness Slider widget
    if (type == "ha_bright_slider") {
      lv_obj_t *box = lv_obj_create(scr);
      lv_obj_set_size(box, w, h);
      lv_obj_set_pos(box, x, y);
      lv_obj_set_style_bg_color(box, lv_color_hex(bg), 0);
      lv_obj_set_style_radius(box, rad, 0);
      lv_obj_set_style_border_width(box, bw, 0);
      lv_obj_set_style_border_color(box, lv_color_hex(bd), 0);
      lv_obj_set_style_pad_all(box, 6, 0);
      lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

      bool isVert = (h > w);
      lv_obj_t *sl = lv_slider_create(box);
      lv_slider_set_range(sl, 0, 100);
      lv_slider_set_value(sl, 65, LV_ANIM_OFF);
      if (isVert) {
        lv_obj_set_size(sl, 16, max(40, h - 34));
        lv_obj_align(sl, LV_ALIGN_TOP_MID, 0, 4);
      } else {
        lv_obj_set_size(sl, max(40, w - 24), 16);
        lv_obj_align(sl, LV_ALIGN_TOP_MID, 0, 8);
      }
      lv_obj_set_style_bg_color(sl, lv_color_hex(COL_SURFACE), LV_PART_MAIN);
      lv_obj_set_style_bg_color(sl, lv_color_hex(fg), LV_PART_INDICATOR);
      lv_obj_set_style_bg_color(sl, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
      lv_obj_set_user_data(sl, (void *)(uintptr_t)i);
      lv_obj_add_event_cb(sl, [](lv_event_t *e) {
        int ti = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
        int v = lv_slider_get_value(lv_event_get_target(e));
        String ent = configDoc["profiles"][activeProfileIdx]["pages"][activePageIdx]["tiles"][ti]["value"] | "";
        callHaLightBrightnessAbs(ent, v);
      }, LV_EVENT_RELEASED, nullptr);

      lv_obj_t *ll = lv_label_create(box);
      lv_label_set_text(ll, lbl.c_str());
      lv_obj_set_style_text_font(ll, &lv_font_montserrat_12, 0);
      lv_obj_set_style_text_color(ll, lv_color_hex(fg), 0);
      lv_obj_align(ll, LV_ALIGN_BOTTOM_MID, 0, 0);
      continue;
    }

    // 4. Standard Action / Widget / Full-Picture Button / Picture Frame
    lv_obj_t *btn = lv_btn_create(scr);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_style_bg_color(btn, lv_color_hex(bg), 0);
    lv_obj_set_style_radius(btn, rad, 0);
    lv_obj_set_style_border_width(btn, bw, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(bd), 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_set_style_clip_corner(btn, true, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

    if (type != "picture_frame") {
      lv_obj_set_user_data(btn, (void *)(uintptr_t)i);
      lv_obj_add_event_cb(btn, [](lv_event_t *e) {
        int ti = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
        executeTileAction(ti);
      }, LV_EVENT_CLICKED, nullptr);
    }

    bool hasPic = false;
    if (imgId.length() > 0) {
      const lv_img_dsc_t *dsc = loadScreenImg(imgId);
      if (dsc) {
        lv_obj_t *pic = lv_img_create(btn);
        lv_img_set_src(pic, dsc);
        fitLvImageCover(pic, dsc, w, h);
        hasPic = true;
      }
    }

    if (type == "picture_frame" && hasPic) {
      continue;
    }

    lv_obj_t *label = lv_label_create(btn);
    lv_obj_set_style_text_color(label, lv_color_hex(fg), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(label, w - 8);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);

    if (type == "weather" || type == "clock" || type == "ha_sensor" || type == "json_widget" || type == "raw_widget") {
      lv_obj_set_style_text_font(label, (w < 68 || h < 54) ? &lv_font_montserrat_12 : &lv_font_montserrat_14, 0);
      String initTxt = (type == "clock") ? cachedClockText : (type == "weather" ? (String(LV_SYMBOL_REFRESH) + " " + cachedWeatherText) : "--");
      if (lbl.length()) initTxt += "\n" + lbl;
      lv_label_set_text(label, initTxt.c_str());
      if (liveLabelCount < MAX_LIVE_LABELS) {
        liveLabels[liveLabelCount++] = { label, type, val, lbl };
      }
      lv_obj_center(label);
    } else if (hasPic) {
      if (lbl.length() > 0) {
        lv_obj_set_style_text_font(label, &lv_font_montserrat_12, 0);
        lv_obj_set_style_bg_color(label, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(label, LV_OPA_60, 0);
        lv_obj_set_style_pad_ver(label, 2, 0);
        lv_label_set_text(label, lbl.c_str());
        lv_obj_align(label, LV_ALIGN_BOTTOM_MID, 0, 0);
      } else {
        lv_obj_del(label);
      }
    } else {
      const char *sym = resolveLvSymbol(icoName);
      String fullTxt = "";
      if (sym && sym[0] != '\0') {
        fullTxt = String(sym);
        if (lbl.length()) fullTxt += "\n" + lbl;
      } else {
        fullTxt = lbl;
      }
      lv_obj_set_style_text_font(label, (w < 68 || h < 54) ? &lv_font_montserrat_12 : &lv_font_montserrat_14, 0);
      lv_label_set_text(label, fullTxt.c_str());
      lv_obj_center(label);
      if (type == "toggle_sleep") attachToggleBadge(btn, "toggle_sleep", "", autoSleepEnabled);
      else if (type == "toggle_auto_bright") attachToggleBadge(btn, "toggle_auto_bright", "", autoBrightEnabled);
      else if (type == "ha_light_onoff" || (type == "ha" && val.indexOf("toggle") >= 0)) attachToggleBadge(btn, type, val, false);
    }
  }

  buildQuickSettingsShade(scr);

  // Clean instant screen switch prevents dual-screen RAM spikes & swipe glitches
  lv_scr_load(scr);
  if (oldScr && oldScr != scr) lv_obj_del(oldScr);
  mainScreen = scr;

  // Safely free old screen image buffers after old screen is removed
  for (int k = 0; k < oldImgCount; k++) {
    if (oldBufs[k]) free(oldBufs[k]);
  }
}

void buildApSetupUI() {
  lv_obj_t *scr = lv_obj_create(nullptr);
  lv_obj_set_style_bg_color(scr, lv_color_hex(COL_OLED_BG), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  String apSsid = isWifiResetAp ? "CheapDeck WiFi" : "CheapDeck Setup";
  String pw = getEffectiveApPassword();
  String qrPayload = "WIFI:T:WPA;S:" + apSsid + ";P:" + pw + ";;";

  lv_obj_t *title = lv_label_create(scr);
  lv_label_set_text(title, isWifiResetAp ? "CHEAPDECK WIFI RESET" : "CHEAPDECK SETUP");
  lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(COL_ACCENT), 0);
  lv_obj_set_pos(title, 12, 12);

  lv_obj_t *qrCard = lv_obj_create(scr);
  lv_obj_set_size(qrCard, 138, 138);
  lv_obj_set_pos(qrCard, 12, 48);
  lv_obj_set_style_bg_color(qrCard, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_radius(qrCard, 12, 0);
  lv_obj_set_style_border_width(qrCard, 0, 0);
  lv_obj_set_style_pad_all(qrCard, 7, 0);
  lv_obj_clear_flag(qrCard, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *qr = lv_qrcode_create(qrCard, 124, lv_color_hex(0x000000), lv_color_hex(0xFFFFFF));
  lv_qrcode_update(qr, qrPayload.c_str(), qrPayload.length());
  lv_obj_center(qr);

  lv_obj_t *info = lv_label_create(scr);
  String txt = "1. Connect Wi-Fi:\n" + apSsid + "\n\n2. Password:\n" + pw + "\n\n3. Open browser:\nhttp://192.168.4.1";
  lv_label_set_text(info, txt.c_str());
  lv_obj_set_style_text_font(info, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(info, lv_color_hex(COL_TEXT_PRIMARY), 0);
  lv_obj_set_width(info, 148);
  lv_obj_set_pos(info, 162, 48);

  lv_scr_load(scr);
}

/* ============================================================================
 * 13. BUILT-IN SINGLE-CORE WEBSERVER (NO FREEZES, BASE64 IMG, HA/JSON TEST)
 * ============================================================================ */
String buildStatusJson() {
  JsonDocument doc;
  doc["apMode"] = isApMode;
  doc["wifiReset"] = isWifiResetAp;
  doc["hotspot"] = localHotspotActive;
  doc["ssid"] = localHotspotActive ? "CheapDeck AP" : (activeWifiSsid.length() > 0 ? activeWifiSsid : wifiSsid);
  doc["ip"] = (isApMode || localHotspotActive) ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  doc["apPass"] = customApPass;
  doc["wifiSsid"] = wifiSsid;
  doc["wifiSsid2"] = wifiSsid2;
  doc["bleSlot"] = activeBleHost;
  doc["bleName"] = getBleDeviceNameForSlot(activeBleHost);
  doc["bleConnected"] = bleConnected;
  doc["activeProfile"] = activeProfileIdx;
  doc["activePage"] = activePageIdx;
  doc["brightness"] = currentBrightness;
  doc["autoSleep"] = autoSleepEnabled;
  doc["freeHeap"] = ESP.getFreeHeap();
  String out;
  serializeJson(doc, out);
  return out;
}

void setupWebServer() {
  server.on("/", HTTP_GET, []() {
    File f = LittleFS.open("/index.html", "r");
    if (!f) {
      server.send(404, "text/plain", "index.html missing - run uploadfs");
      return;
    }
    server.sendHeader("Cache-Control", "no-cache");
    server.streamFile(f, "text/html");
    f.close();
  });

  server.on("/api/status", HTTP_GET, []() {
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", buildStatusJson());
  });

  server.on("/api/config", HTTP_GET, []() {
    server.sendHeader("Cache-Control", "no-store");
    String out;
    serializeJson(configDoc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/config", HTTP_POST, []() {
    String body = server.arg("plain");
    JsonDocument incoming;
    if (deserializeJson(incoming, body) == DeserializationError::Ok &&
        incoming["profiles"].is<JsonArray>() && incoming["profiles"].size() > 0) {
      configDoc.clear();
      configDoc.set(incoming.as<JsonVariantConst>());
      activeProfileIdx = constrain((int)(configDoc["activeProfile"] | 0), 0, (int)configDoc["profiles"].size() - 1);
      int pgCount = configDoc["profiles"][activeProfileIdx]["pages"].size();
      activePageIdx = constrain((int)(configDoc["activePage"] | 0), 0, max(0, pgCount - 1));
      currentBrightness = constrain((int)(configDoc["brightness"] | 85), 10, 100);
      autoSleepEnabled = configDoc["autoSleep"] | true;
  autoBrightEnabled = configDoc["autoBright"] | false;
      sleepTimeoutSec = max(10, (int)(configDoc["sleepSec"] | 60));

      saveConfigToFS();
      long tzOff = configDoc["clockOffset"] | 3600L;
      configTime(tzOff, 0, "pool.ntp.org", "time.nist.gov");
      applyBacklightPercent(getEffectiveBrightness());
      pendingUiReload = true;
      server.send(200, "application/json", "{\"ok\":true}");
    } else {
      server.send(400, "application/json", "{\"ok\":false}");
    }
  });

  // Base64 RGB565 Image Upload Endpoint
  server.on("/api/img", HTTP_POST, []() {
    String body = server.arg("plain");
    JsonDocument doc;
    if (deserializeJson(doc, body) == DeserializationError::Ok) {
      String id = doc["id"] | "";
      uint16_t w = doc["w"] | 0;
      uint16_t h = doc["h"] | 0;
      String b64 = doc["b64"] | "";
      if (saveBase64ImgToFS(id, w, h, b64)) {
        server.send(200, "application/json", "{\"ok\":true}");
        return;
      }
    }
    server.send(400, "application/json", "{\"ok\":false,\"err\":\"Image save failed or too large\"}");
  });

  // Test Home Assistant Connection Endpoint
  server.on("/api/test-ha", HTTP_POST, []() {
    if (localHotspotActive || WiFi.status() != WL_CONNECTED) {
      server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Not connected to Wi-Fi\"}");
      return;
    }
    String body = server.arg("plain");
    JsonDocument doc;
    deserializeJson(doc, body);
    String url = doc["url"] | (configDoc["ha"]["url"] | "");
    String tok = doc["token"] | (configDoc["ha"]["token"] | "");
    if (url.isEmpty() || tok.isEmpty()) {
      server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Enter HA URL and Token first\"}");
      return;
    }
    if (url.endsWith("/")) url.remove(url.length() - 1);
    HTTPClient http;
    http.setTimeout(2500);
    http.begin(url + "/api/");
    http.addHeader("Authorization", "Bearer " + tok);
    int code = http.GET();
    http.end();
    if (code == 200) {
      server.send(200, "application/json", "{\"ok\":true,\"msg\":\"Home Assistant connected!\"}");
    } else {
      String msg = "{\"ok\":false,\"msg\":\"HTTP Error " + String(code) + "\"}";
      server.send(200, "application/json", msg);
    }
  });

  // CORS-free HTTP/HTTPS GET proxy for JSON Field Picker & Raw Value test
  server.on("/api/proxy-get", HTTP_POST, []() {
    if (localHotspotActive || WiFi.status() != WL_CONNECTED) {
      server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Not connected to Wi-Fi\"}");
      return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain")) != DeserializationError::Ok) {
      server.send(400, "application/json", "{\"ok\":false,\"msg\":\"Bad JSON\"}");
      return;
    }
    String url = doc["url"] | "";
    url.trim();
    if (url.isEmpty()) {
      server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Enter URL first\"}");
      return;
    }
    if (url.startsWith("https://") && ESP.getFreeHeap() < 36000) {
      server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Low RAM for HTTPS proxy\"}");
      return;
    }
    String body;
    int code = httpGetSmart(url, body, 2200);
    if (code == 200) {
      if (body.length() > 8192) body = body.substring(0, 8192);
      JsonDocument out;
      out["ok"] = true;
      out["body"] = body;
      String s;
      serializeJson(out, s);
      server.send(200, "application/json", s);
    } else {
      server.send(200, "application/json", "{\"ok\":false,\"msg\":\"HTTP Error " + String(code) + "\"}");
    }
  });

  // Test Custom JSON URL + Path Endpoint
  server.on("/api/test-json", HTTP_POST, []() {
    if (localHotspotActive || WiFi.status() != WL_CONNECTED) {
      server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Not connected to Wi-Fi\"}");
      return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain")) != DeserializationError::Ok) {
      server.send(400, "application/json", "{\"ok\":false,\"msg\":\"Bad JSON\"}");
      return;
    }
    String url = doc["url"] | "";
    String jpath = doc["path"] | "";
    if (url.isEmpty()) {
      server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Enter URL\"}");
      return;
    }
    HTTPClient http;
    http.setTimeout(2500);
    http.begin(url);
    int code = http.GET();
    if (code == 200) {
      JsonDocument resDoc;
      if (deserializeJson(resDoc, http.getString()) == DeserializationError::Ok) {
        String val = extractJsonPath(resDoc.as<JsonVariant>(), jpath);
        JsonDocument out;
        out["ok"] = true;
        out["value"] = val;
        String s;
        serializeJson(out, s);
        http.end();
        server.send(200, "application/json", s);
        return;
      }
    }
    http.end();
    server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Fetch/Parse failed (" + String(code) + ")\"}");
  });

  server.on("/api/setup-wifi", HTTP_POST, []() {
    String body = server.arg("plain");
    JsonDocument doc;
    if (deserializeJson(doc, body) == DeserializationError::Ok) {
      String s = doc["ssid"] | "";
      String p = doc["pass"] | "";
      String s2 = doc["ssid2"] | "";
      String p2 = doc["pass2"] | "";
      String apP = doc["apPass"] | "";
      bool changed = false;

      if (s.length() > 0) {
        wifiSsid = s;
        wifiPass = p;
        prefs.putString("ssid", s);
        prefs.putString("pass", p);
        prefs.putBool("wifiReset", false);
        changed = true;
      }
      if (doc["ssid2"].is<const char *>()) {
        wifiSsid2 = s2;
        wifiPass2 = p2;
        prefs.putString("ssid2", s2);
        prefs.putString("pass2", p2);
        changed = true;
      }
      if (doc["apPass"].is<const char *>()) {
        if (apP.length() == 0 || apP.length() >= 8) {
          customApPass = apP;
          prefs.putString("apPass", customApPass);
          if (customApPass.length() >= 8) apPassword = customApPass;
          changed = true;
        } else {
          server.send(400, "application/json", "{\"ok\":false,\"err\":\"Hotspot password must be 8+ chars\"}");
          return;
        }
      }
      if (changed) {
        server.send(200, "application/json", "{\"ok\":true}");
        return;
      }
    }
    server.send(400, "application/json", "{\"ok\":false}");
  });

  server.on("/api/reboot", HTTP_POST, []() {
    server.send(200, "application/json", "{\"ok\":true}");
    pendingReboot = true;
  });

  server.on("/api/reset-wifi", HTTP_POST, []() {
    server.send(200, "application/json", "{\"ok\":true}");
    pendingResetWifi = true;
  });

  server.on("/api/factory-reset", HTTP_POST, []() {
    server.send(200, "application/json", "{\"ok\":true}");
    pendingFactoryReset = true;
  });

  server.onNotFound([]() {
    server.send(404, "text/plain", "Not Found");
  });

  server.begin();
}

/* ============================================================================
 * 14. SETUP & LOOP
 * ============================================================================ */
bool connectToWifiNetwork(const String &ssid, const String &pass, unsigned long timeoutMs) {
  if (ssid.isEmpty()) return false;
  WiFi.disconnect(true);
  delay(80);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setHostname("cheapdeck");
  WiFi.begin(ssid.c_str(), pass.c_str());
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
    delay(150);
  }
  if (WiFi.status() == WL_CONNECTED) {
    activeWifiSsid = ssid;
    return true;
  }
  return false;
}

void setup() {
  Serial.begin(115200);
  LittleFS.begin(true);

  prefs.begin("cheapdeck", false);
  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("pass", "");
  wifiSsid2 = prefs.getString("ssid2", "");
  wifiPass2 = prefs.getString("pass2", "");
  customApPass = prefs.getString("apPass", "");
  isWifiResetAp = prefs.getBool("wifiReset", false);
  activeBleHost = constrain(prefs.getInt("bleHost", 0), 0, 8);

  if (wifiSsid.isEmpty()) {
    Preferences legacy;
    legacy.begin("yellowdeck", true);
    String oldSsid = legacy.getString("ssid", "");
    String oldPass = legacy.getString("pass", "");
    legacy.end();
    if (!oldSsid.isEmpty()) {
      wifiSsid = oldSsid;
      wifiPass = oldPass;
      prefs.putString("ssid", wifiSsid);
      prefs.putString("pass", wifiPass);
    }
  }

  loadConfigFromFS();
  {
    int stDev = configDoc["startupDevice"] | -1;
    if (stDev >= 0 && stDev <= getBleDeviceCount()) activeBleHost = stDev;
    int stProf = configDoc["startupProfile"] | -1;
    if (stProf >= 0 && stProf < (int)configDoc["profiles"].size()) {
      activeProfileIdx = stProf;
      activePageIdx = 0;
      configDoc["activeProfile"] = activeProfileIdx;
      configDoc["activePage"] = 0;
    }
  }

  tft.init();
  tft.setRotation(1);
  tft.setSwapBytes(true);
  applyBacklightPercent(currentBrightness);

  lv_init();
  lv_disp_draw_buf_init(&drawBuf, buf1, nullptr, SCREEN_W * 8);

  // global dispDrv
  lv_disp_drv_init(&dispDrv);
  dispDrv.hor_res = SCREEN_W;
  dispDrv.ver_res = SCREEN_H;
  dispDrv.flush_cb = my_disp_flush;
  dispDrv.draw_buf = &drawBuf;
  lv_disp_drv_register(&dispDrv);

  static lv_indev_drv_t indevDrv;
  lv_indev_drv_init(&indevDrv);
  indevDrv.type = LV_INDEV_TYPE_POINTER;
  indevDrv.read_cb = my_touchpad_read;
  lv_indev_drv_register(&indevDrv);

  lastActivityMs = millis();

  bool connected = false;
  if (!isWifiResetAp) {
    if (!wifiSsid.isEmpty()) {
      connected = connectToWifiNetwork(wifiSsid, wifiPass, 9000);
    }
    if (!connected && !wifiSsid2.isEmpty()) {
      connected = connectToWifiNetwork(wifiSsid2, wifiPass2, 9000);
    }
  }

  if (connected) {
    isApMode = false;
    MDNS.begin("cheapdeck");
    long tzOffset = configDoc["clockOffset"] | 3600L;
    configTime(tzOffset, 0, "pool.ntp.org", "time.nist.gov");
    initBleHid();
    buildDashboardUI();
    lastWeatherFetch = 1;
  } else {
    isApMode = true;
    String pw = getEffectiveApPassword();
    WiFi.mode(WIFI_AP);
    WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
    String apSsid = isWifiResetAp ? "CheapDeck WiFi" : "CheapDeck Setup";
    WiFi.softAP(apSsid.c_str(), pw.c_str(), 1, 0, 4);
    buildApSetupUI();
  }

  setupWebServer();
  Serial.printf("CheapDeck ready. Free heap: %u\n", ESP.getFreeHeap());
}

void loop() {
  server.handleClient();
#if !LV_TICK_CUSTOM
  static unsigned long _lt=0; unsigned long _tn=millis(); lv_tick_inc(_tn-_lt); _lt=_tn;
#endif
  lv_timer_handler();
  tickAutoBrightnessLoop();
  tickAlarmsLoop();
  {
    unsigned long clkNow = millis();
    if (clkNow - lastClockTick > (gSleepStage == 1 ? 1000UL : 5000UL)) {
      lastClockTick = clkNow;
      updateClockString();
      refreshLiveLabels();
    }
  }
  tickTimersLoop();
  updateBackLedLoop();
  unsigned long now = millis();

  if (pendingSwipeDir != 0 && !isApMode) {
    int dir = pendingSwipeDir;
    pendingSwipeDir = 0;
    int pgCount = configDoc["profiles"][activeProfileIdx]["pages"].size();
    if (pgCount > 1) {
      if (dir < 0) {
        activePageIdx = (activePageIdx + 1) % pgCount;
        buildDashboardUI(LV_SCR_LOAD_ANIM_MOVE_LEFT);
      } else {
        activePageIdx = (activePageIdx - 1 + pgCount) % pgCount;
        buildDashboardUI(LV_SCR_LOAD_ANIM_MOVE_RIGHT);
      }
      configDoc["activePage"] = activePageIdx;
    }
  }

  if (pendingSaveConfig) {
    pendingSaveConfig = false;
    saveConfigToFS();
  }

  if (pendingUiReload && !isApMode) {
    pendingUiReload = false;
    buildDashboardUI();
  }

  if (pendingStatusRefresh && !isApMode) {
    pendingStatusRefresh = false;
    refreshStatusHeader();
  }

  if (pendingShowPairing && !isApMode) {
    pendingShowPairing = false;
    showPairingOverlay();
  }

  if (pendingClosePairing) {
    pendingClosePairing = false;
    if (pairingOverlay) {
      lv_obj_del_async(pairingOverlay);
      pairingOverlay = nullptr;
    }
  }

  if (pendingShowQr && !isApMode) {
    pendingShowQr = false;
    showWebQrModal();
  }

  if (pendingShowHotspotModal && !isApMode) {
    pendingShowHotspotModal = false;
    showHotspotModal();
  }

  if (pendingShowCustomQr && !isApMode) {
    pendingShowCustomQr = false;
    showCustomQrModal(pendingCustomQrTitle, pendingCustomQrPayload);
  }

  if (pendingShowColorPicker && !isApMode) {
    pendingShowColorPicker = false;
    showColorPickerModal(pendingColorTitle, pendingColorEntity);
  }

  if (pendingReboot) {
    pendingReboot = false;
    delay(250);
    prefs.end();
    ESP.restart();
  }

  if (pendingResetWifi) {
    pendingResetWifi = false;
    prefs.putBool("wifiReset", true);
    delay(250);
    prefs.end();
    ESP.restart();
  }

  if (pendingFactoryReset) {
    pendingFactoryReset = false;
    prefs.clear();
    LittleFS.remove("/config.json");
    delay(250);
    prefs.end();
    ESP.restart();
  }

  if (pendingWakeFromSleepClock) {
    pendingWakeFromSleepClock = false;
    closeSleepClockOverlay();
  }

  if (!isApMode && !pairingOverlay) {
    if (isSleepProfile(activeProfileIdx)) {
      uint32_t clkSec = max(5, (int)(configDoc["sleepClockSec"] | 15));
      uint32_t offSec = max(5, (int)(configDoc["sleepOffSec"] | 30));
      if (gSleepStage == 0 && !qsOpen && !gTimerModal && !gSwModal &&
          (now - lastActivityMs > (unsigned long)clkSec * 1000UL)) {
        gSleepStage = 1;
        gSleepClockShownMs = now;
        showSleepClockOverlay();
      } else if (gSleepStage == 1 && !isAsleep &&
                 (now - gSleepClockShownMs > (unsigned long)offSec * 1000UL)) {
        gSleepStage = 2;
        isAsleep = true;
        applyBacklightPercent(0); // Instant off, no fade animation
      }
    } else if (autoSleepEnabled && !isAsleep) {
      if (now - lastActivityMs > (unsigned long)sleepTimeoutSec * 1000UL) {
        sleepScreenAnimated();
      }
    }
  }

  if (!isApMode && !localHotspotActive) {
    if (WiFi.status() == WL_CONNECTED) {
      if (now - lastWeatherFetch > 600000UL) {
        lastWeatherFetch = now;
        fetchWeather();
        refreshLiveLabels();
      }
      if (liveLabelCount > 0 && (now - lastSensorFetch > 30000UL)) {
        lastSensorFetch = now;
        refreshHaSensorsAndJson();
      }
      if (cachedClockText == "--:--" && now - lastClockTick > 15000UL) {
        long tzOff = configDoc["clockOffset"] | 3600L;
        configTime(tzOff, 0, "pool.ntp.org", "time.nist.gov");
      }
    } else if (now - lastWifiCheck > 15000UL) {
      lastWifiCheck = now;
      WiFi.reconnect();
    }
  }

  delay(2);
}
