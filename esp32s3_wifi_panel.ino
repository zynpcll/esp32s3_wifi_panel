/*
 *  ESP32-S3 Wi-Fi Panel - cebine sigan pasif Wi-Fi analiz cihazi
 *
 *  Cevredeki 2.4 GHz aglarini dinler, olcer ve 16x2 LCD'de raporlar:
 *  tarama + ag detayi, guvenlik raporu, kanal analizi, hava trafigi,
 *  BLE radar, hayalet AP izleme, uretici tespiti ve telefona canli
 *  web panel. Bir de Matrix modu var, neden olmasin.
 *
 *  Bilerek yapmadiklari: deauth/jamming, handshake/PMKID toplama,
 *  evil twin, sifre denemesi. Cihaz yalnizca dinler ve olcer; tek
 *  yayin yaptigi yer, senin actigin kendi SoftAP modudur.
 *
 *  Donanim  : ESP32-S3 DevKitC-1, 16x2 LCD (PCF8574 I2C), KY-023 joystick
 *  Baglanti : LCD SDA->GPIO8, SCL->GPIO9 | VRx->GPIO4, VRy->GPIO5, SW->GPIO7
 *  Kart     : ESP32S3 Dev Module, Huge APP (3MB No OTA/1MB SPIFFS)
 *  Kutuphane: LiquidCrystal_I2C (Library Manager)
 *
 *  Kullanim : yukari/asagi gezer, sag veya basma secer, sol geri doner.
 *             Listede basili tutunca hizlanir. Lisans: MIT (LICENSE).
 */

#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include "esp_wifi.h"
#include <Preferences.h>

/* BLE Radar: ESP32 core 4.0.0'da NimBLE-Arduino'nun yayimlanan hicbir surumu
   henuz derlenmiyor (4.0.0 BLE yapisi degisti). Bu yuzden varsayilan 0:
   diger 10 ozellik BLE'siz derlenir, menude "BLE Radar kapali" gorunur.
   - Core 3.x kullaniyorsan (ya da NimBLE core-4 destegi cikinca):
     Library Manager'dan NimBLE-Arduino kur ve bu satiri 1 yap. */
#define ENABLE_BLE_RADAR 0

#if ENABLE_BLE_RADAR
#include <NimBLEDevice.h>
#endif

/* ===== KULLANICI AYARLARI ===== */

#define LCD_ADDR      0x27      // I2C backpack adresi (cogunlukla 0x27 veya 0x3F)
#define LCD_COLS      16
#define LCD_ROWS      2

#define PIN_SDA       8         // LCD SDA
#define PIN_SCL       9         // LCD SCL
#define PIN_JOY_X     4         // joystick VRx  (ADC1_CH3)
#define PIN_JOY_Y     5         // joystick VRy  (ADC1_CH4)
#define PIN_JOY_SW    7         // joystick SW   -> GND (basinca)

/* Yon ters geliyorsa 1 yap */
#define JOY_X_INVERT  0
#define JOY_Y_INVERT  0

/* Kendi agin - "Sinyal Olcer" bunu kullanir. Bos birakirsan ekran uyarir. */
static const char* MY_SSID = "";        // orn: "EvWifi"
static const char* MY_PASS = "";        // orn: "sifrem1234"

/* Kendi erisim noktan - "Kendi AP Modu" bunu yayinlar */
static const char* AP_SSID = "ESP32-S3-Panel";
static const char* AP_PASS = "panel12345";   // WPA2 icin en az 8 karakter

/* ===== SABITLER ===== */

static const uint32_t DEBOUNCE_MS    = 25;
static const uint32_t JOY_REPEAT_MS  = 220;   // basili tutunca tekrar araligi
static const int      JOY_THRESHOLD  = 700;   // olu bolge (0-4095, merkez ~2048)
static const uint32_t MSG_TIMEOUT_MS = 5000;  // bilgi ekranlari oto-kapanma
static const uint8_t  MAX_APS        = 32;
static const uint8_t  MAX_KNOWN      = 40;    // hayalet AP hafiza kapasitesi

/* Tek olay tipi: yon veya basma */
enum UiEvent : uint8_t {
  UI_NONE = 0, UI_UP, UI_DOWN, UI_LEFT, UI_RIGHT, UI_PRESS
};

enum Screen : uint8_t {
  SCR_SPLASH, SCR_MENU, SCR_SCAN, SCR_DETAIL,
  SCR_SUMMARY, SCR_AP, SCR_SIGNAL, SCR_HELP, SCR_MSG,
  SCR_TRAFFIC, SCR_CHANNELS, SCR_BLE, SCR_GHOST, SCR_MATRIX
};

static const char* const MENU[] = {
  "Aglari Tara",
  "Kendi AP Modu",
  "Sinyal Olcer",
  "Guvenlik Rapor",
  "Kanal Doktoru",
  "Hava Trafigi",
  "BLE Radar",
  "Hayalet AP",
  "Matrix Modu",
  "Kullanim",
  "Cihaz Bilgisi"
};
static const uint8_t MENU_COUNT = sizeof(MENU) / sizeof(MENU[0]);

/* ===== NESNELER ===== */

LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

class Joystick {
 public:
  void begin() {
    pinMode(PIN_JOY_SW, INPUT_PULLUP);
    analogReadResolution(12);

    /* Merkez noktayi kalibre et: modulden modula kayar */
    uint32_t sx = 0, sy = 0;
    for (uint8_t i = 0; i < 32; ++i) {
      sx += analogRead(PIN_JOY_X);
      sy += analogRead(PIN_JOY_Y);
      delay(2);
    }
    cx_ = sx / 32;
    cy_ = sy / 32;
    if (cx_ < 600 || cx_ > 3500) cx_ = 2048;   // sensor takili degil
    if (cy_ < 600 || cy_ > 3500) cy_ = 2048;

    swStable_ = swRaw_ = digitalRead(PIN_JOY_SW);
    tSw_ = millis();
    Serial.printf("[joy] merkez x=%u y=%u\n", (unsigned)cx_, (unsigned)cy_);
  }

  UiEvent poll() {
    const uint32_t now = millis();

    /* --- SW: cubuga basma --- */
    const bool sw = digitalRead(PIN_JOY_SW);
    if (sw != swRaw_) { swRaw_ = sw; tSw_ = now; }
    if (now - tSw_ >= DEBOUNCE_MS && swStable_ != swRaw_) {
      swStable_ = swRaw_;
      if (!swStable_) return UI_PRESS;    // LOW = basma
    }

    /* --- eksenler --- */
    int8_t dx = axisValue(analogRead(PIN_JOY_X), cx_);
    int8_t dy = axisValue(analogRead(PIN_JOY_Y), cy_);
    if (JOY_X_INVERT) dx = -dx;
    if (JOY_Y_INVERT) dy = -dy;

    UiEvent dir = UI_NONE;
    if (dy > 0)      dir = UI_DOWN;
    else if (dy < 0) dir = UI_UP;
    else if (dx > 0) dir = UI_RIGHT;
    else if (dx < 0) dir = UI_LEFT;

    if (dir == UI_NONE) { lastDir_ = UI_NONE; return UI_NONE; }

    /* Ilk hareket hemen, basili tutulunca JOY_REPEAT_MS aralikla tekrar */
    if (dir != lastDir_ || now - tDir_ >= JOY_REPEAT_MS) {
      lastDir_ = dir;
      tDir_    = now;
      return dir;
    }
    return UI_NONE;
  }

 private:
  int8_t axisValue(int v, int center) {
    if (v > center + JOY_THRESHOLD) return +1;
    if (v < center - JOY_THRESHOLD) return -1;
    return 0;
  }

  uint32_t cx_ = 2048, cy_ = 2048;
  bool     swStable_ = true, swRaw_ = true;
  uint32_t tSw_ = 0;
  UiEvent  lastDir_ = UI_NONE;
  uint32_t tDir_ = 0;
};

Joystick joy;

/* ===== DURUM ===== */

struct ApInfo {
  String           ssid;
  uint8_t          bssid[6];
  int32_t          rssi;
  uint8_t          ch;
  wifi_auth_mode_t auth;
  bool             hidden;
};

static ApInfo  aps[MAX_APS];
static uint8_t apCount = 0;

Screen   screen      = SCR_SPLASH;
bool     dirty       = true;
bool     apRunning   = false;
uint32_t tSplash     = 0;
uint32_t tTick       = 0;

uint8_t menuIndex    = 0;
uint8_t listIndex    = 0;
uint8_t detailPage   = 0;
uint8_t summaryPage  = 0;
uint8_t chanPage     = 0;
uint8_t helpPage     = 0;

String msgL1, msgL2;
uint32_t tMsg = 0;

/* --- Hava trafigi: pasif paket sayaci durumu --- */
volatile uint32_t pktCount    = 0;
uint8_t           trafficCh   = 1;
uint32_t          rateNow     = 0;
uint32_t          tChSwitch   = 0;
uint32_t          busiestRate = 0;
uint8_t           busiestCh   = 0;
bool              promiscOn   = false;

/* Kanal degistikce cagirilan geri cagirim: sadece SAYAR */
void onPkt(void* buf, wifi_promiscuous_pkt_type_t type) {
  (void)buf;
  (void)type;
  pktCount++;
}

/* --- BLE radar: pasif duyuru dinleme durumu --- */
#if ENABLE_BLE_RADAR
NimBLEScan* bleScan   = nullptr;
bool        bleInited = false;
#endif
volatile int     bleCount        = 0;
int32_t  bleBestRssi             = -999;
char     bleBestName[20]         = "";
uint8_t  blePage                 = 0;

/* --- Hayalet AP: bilinen ag hafizasi (NVS'de kalici) --- */
Preferences prefs;
uint8_t knownBssid[MAX_KNOWN][6];
uint8_t knownCount   = 0;
int     ghostNewN    = 0;
int     ghostGoneN   = 0;
String  ghostNewSsid = "";
bool    ghostFirst   = true;
uint8_t ghostPage    = 0;

/* --- Web panel: yalnizca kendi AP aginda --- */
WiFiServer panelSrv(80);
bool srvOn = false;

/* BLE duyurusu geldikce cagirilir: sadece SAYAR ve en gucluyu tutar.
   Hicbir cihaza baglanmaz, sorgu gondermez (pasif). */
#if ENABLE_BLE_RADAR
class BleRadarCb : public NimBLEScanCallbacks {
 public:
  void onResult(const NimBLEAdvertisedDevice* d) override {
    bleCount++;
    const int32_t r = d->getRSSI();
    if (r > bleBestRssi) {
      bleBestRssi = r;
      std::string nm = d->getName();
      if (nm.empty()) nm = d->getAddress().toString();
      strncpy(bleBestName, nm.c_str(), sizeof(bleBestName) - 1);
      bleBestName[sizeof(bleBestName) - 1] = '\0';
    }
  }
};
#endif

/* ===== YARDIMCILAR ===== */

void lcdLine(uint8_t row, const String& s) {
  String t = s;
  if (t.length() > LCD_COLS) t = t.substring(0, LCD_COLS);
  while (t.length() < LCD_COLS) t += ' ';
  lcd.setCursor(0, row);
  lcd.print(t);
}

String repeatChar(char c, int n) {
  String s;
  for (int i = 0; i < n; ++i) s += c;
  return s;
}

const char* authStr(wifi_auth_mode_t m) {
  switch (m) {
    case WIFI_AUTH_OPEN:             return "ACIK";
    case WIFI_AUTH_WEP:              return "WEP";
    case WIFI_AUTH_WPA_PSK:          return "WPA";
    case WIFI_AUTH_WPA2_PSK:         return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:     return "WPA/2";
    case WIFI_AUTH_WPA2_ENTERPRISE:  return "WPA2E";
    case WIFI_AUTH_WPA3_PSK:         return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:    return "WPA2/3";
    default:                         return "?";
  }
}

const char* rssiWord(int32_t r) {
  if (r >= -55) return "Mukemmel";
  if (r >= -67) return "Iyi";
  if (r >= -75) return "Orta";
  return "Zayif";
}

String bssidStr(const uint8_t* b) {
  char buf[18];
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
           b[0], b[1], b[2], b[3], b[4], b[5]);
  return String(buf);
}

void showMsg(const String& l1, const String& l2) {
  msgL1 = l1;
  msgL2 = l2;
  tMsg   = millis();
  screen = SCR_MSG;
  dirty = true;
}

void sortAps() {
  for (int i = 1; i < apCount; ++i) {
    ApInfo key = aps[i];
    int j = i - 1;
    while (j >= 0 && aps[j].rssi < key.rssi) {
      aps[j + 1] = aps[j];
      --j;
    }
    aps[j + 1] = key;
  }
}

/* --- Uretici tespiti: MAC'in ilk 3 bayti = OUI --- */
const char* ouiVendor(const uint8_t* b) {
  static const struct { const char* oui; const char* name; } OUI_DB[] = {
    {"B8:27:EB", "Raspberry Pi"}, {"DC:A6:32", "Raspberry Pi"},
    {"5C:CF:7F", "Espressif"},    {"24:0A:C4", "Espressif"},
    {"30:AE:A4", "Espressif"},    {"00:E0:4C", "Realtek"},
    {"00:1A:11", "Google"},       {"3C:5A:B4", "Google"},
    {"64:09:80", "Xiaomi"},       {"28:6C:07", "Xiaomi"}
  };
  char p[9];
  snprintf(p, sizeof(p), "%02X:%02X:%02X", b[0], b[1], b[2]);
  for (const auto& e : OUI_DB) {
    if (strcmp(p, e.oui) == 0) return e.name;
  }
  return "";
}

bool ssidStartsWith(const String& s, const char* p) {
  return s.length() >= strlen(p) && s.substring(0, strlen(p)) == p;
}

/* Fabrika ayarli isimler: sahibi ayarlarini degistirmemis olabilir */
bool isDefaultSsid(const String& s) {
  static const char* const DEFAULT_PREFIXES[] = {
    "TP-LINK_", "TP-Link_", "HUAWEI-", "DIRECT-", "AndroidAP", "Tenda_", "ZTE_"
  };
  for (const char* d : DEFAULT_PREFIXES) {
    if (ssidStartsWith(s, d)) return true;
  }
  return false;
}

int countOnChannel(int ch) {
  int n = 0;
  for (uint8_t i = 0; i < apCount; ++i) {
    if (aps[i].ch == ch) n++;
  }
  return n;
}

/* Kanal cakismasi: bir kanal +-2 komsuluguyla yuk tasir */
int loadNear(int ch) {
  int n = 0;
  for (int c = ch - 2; c <= ch + 2; ++c) {
    if (c >= 1 && c <= 13) n += countOnChannel(c);
  }
  return n;
}

int bestChannel() {
  int best = 1, bestLoad = 999999;
  const int CANDIDATES[] = { 1, 6, 11 };
  for (int c : CANDIDATES) {
    int l = loadNear(c);
    if (l < bestLoad) { bestLoad = l; best = c; }
  }
  return best;
}

int hiddenCount() {
  int n = 0;
  for (uint8_t i = 0; i < apCount; ++i) {
    if (aps[i].hidden) n++;
  }
  return n;
}

int defaultNameCount() {
  int n = 0;
  for (uint8_t i = 0; i < apCount; ++i) {
    if (!aps[i].hidden && isDefaultSsid(aps[i].ssid)) n++;
  }
  return n;
}

/* Ayni ismi paylasan 2+ farkli MAC = mesh olabilir, sahte "ikiz" yayin da */
bool firstTwinSsid(String& out) {
  for (uint8_t i = 0; i < apCount; ++i) {
    if (aps[i].hidden) continue;
    int n = 0;
    for (uint8_t j = 0; j < apCount; ++j) {
      if (!aps[j].hidden && aps[j].ssid == aps[i].ssid &&
          memcmp(aps[j].bssid, aps[i].bssid, 6) != 0) n++;
    }
    if (n > 0) { out = aps[i].ssid; return true; }
  }
  return false;
}

/* --- Hayalet AP: bilinen aglari NVS'e yaz, farklari raporla --- */
void loadKnown() {
  if (!prefs.begin("appanel", true)) { ghostFirst = true; return; }
  knownCount = prefs.getUChar("cnt", 0);
  if (knownCount > MAX_KNOWN) knownCount = 0;
  if (knownCount > 0) prefs.getBytes("bss", knownBssid, (size_t)knownCount * 6);
  prefs.end();
  ghostFirst = (knownCount == 0);
}

void saveKnown() {
  prefs.begin("appanel", false);
  prefs.putUChar("cnt", knownCount);
  if (knownCount > 0) prefs.putBytes("bss", knownBssid, (size_t)knownCount * 6);
  prefs.end();
}

bool knownHas(const uint8_t* b) {
  for (uint8_t i = 0; i < knownCount; ++i) {
    if (memcmp(knownBssid[i], b, 6) == 0) return true;
  }
  return false;
}

bool scanHas(const uint8_t* b) {
  for (uint8_t i = 0; i < apCount; ++i) {
    if (memcmp(aps[i].bssid, b, 6) == 0) return true;
  }
  return false;
}

void updateGhosts() {
  ghostNewN = 0;
  ghostGoneN = 0;
  ghostNewSsid = "";
  for (uint8_t i = 0; i < apCount; ++i) {
    if (!knownHas(aps[i].bssid)) {
      ghostNewN++;
      if (ghostNewSsid.length() == 0) ghostNewSsid = aps[i].ssid;
    }
  }
  for (uint8_t i = 0; i < knownCount; ++i) {
    if (!scanHas(knownBssid[i])) ghostGoneN++;
  }
  for (uint8_t i = 0; i < apCount && knownCount < MAX_KNOWN; ++i) {
    if (!knownHas(aps[i].bssid)) {
      memcpy(knownBssid[knownCount], aps[i].bssid, 6);
      knownCount++;
    }
  }
  saveKnown();
}

/* ===== EKRANLAR ===== */

void renderMenu() {
  const int top = menuIndex - (menuIndex % 2);   // 2 satirlik pencere
  for (int r = 0; r < 2; ++r) {
    const int i = top + r;
    if (i < MENU_COUNT) {
      String line = String(i == menuIndex ? '>' : ' ') + " " + MENU[i];
      lcdLine(r, line);
    } else {
      lcdLine(r, "");
    }
  }
}

void renderScan() {
  if (apCount == 0) {
    lcdLine(0, "Ag bulunamadi");
    lcdLine(1, "Sol:geri");
    return;
  }
  const int top = listIndex - (listIndex % 2);
  for (int r = 0; r < 2; ++r) {
    const int i = top + r;
    if (i < apCount) {
      String line = String(i == listIndex ? '>' : ' ') + String(i + 1) + "." + aps[i].ssid;
      lcdLine(r, line);
    } else {
      lcdLine(r, "");
    }
  }
}

void renderDetail() {
  const ApInfo& a = aps[listIndex];

  if (detailPage == 0) {                       // SSID (32 karaktere kadar)
    lcdLine(0, a.ssid.substring(0, 16));
    lcdLine(1, a.ssid.length() > 16 ? a.ssid.substring(16, 32) : String(""));
  } else if (detailPage == 1) {                // kanal + sinyal + sifreleme
    lcdLine(0, "Kanal: " + String(a.ch));
    lcdLine(1, String(a.rssi) + "dBm " + authStr(a.auth));
  } else if (detailPage == 2) {                // BSSID iki satirda
    String b = bssidStr(a.bssid);
    lcdLine(0, b.substring(0, 8));
    lcdLine(1, b.substring(8));
  } else {                                     // uretici (OUI)
    const char* v = ouiVendor(a.bssid);
    lcdLine(0, "Uretici:");
    lcdLine(1, v[0] ? String(v)
                    : String("OUI ") + bssidStr(a.bssid).substring(0, 8));
  }
}

void renderSummary() {
  int openN = 0, wepN = 0, wpa2N = 0, wpa3N = 0;
  for (uint8_t i = 0; i < apCount; ++i) {
    switch (aps[i].auth) {
      case WIFI_AUTH_OPEN:  openN++; break;
      case WIFI_AUTH_WEP:   wepN++;  break;
      case WIFI_AUTH_WPA3_PSK:      wpa3N++; break;
      case WIFI_AUTH_WPA2_WPA3_PSK: wpa2N++; wpa3N++; break;
      case WIFI_AUTH_WPA2_PSK:      wpa2N++; break;
      default: break;
    }
  }

  if (summaryPage == 0) {
    lcd.setCursor(0, 0);
    lcd.write(byte(0));                        // kilit simgesi
    lcd.print("Guvenlik Raporu");              // simge + 15 harf = tam 16 kolon
    lcdLine(1, "Toplam: " + String(apCount));
  } else if (summaryPage == 1) {
    lcdLine(0, "Acik:" + String(openN) + " WEP:" + String(wepN));
    lcdLine(1, (openN + wepN) > 0 ? "Risk var!" : "Risk yok");
  } else if (summaryPage == 2) {
    lcdLine(0, "WPA2:" + String(wpa2N) + " WPA3:" + String(wpa3N));
    lcdLine(1, "Gizli ag: " + String(hiddenCount()));
  } else if (summaryPage == 3) {
    String twin;
    lcdLine(0, "Varsayilan: " + String(defaultNameCount()));
    lcdLine(1, firstTwinSsid(twin) ? String("Ikiz: ") + twin
                                   : String("Ikiz SSID: yok"));
  } else {
    lcdLine(0, "En iyi kanal K" + String(bestChannel()));
    lcdLine(1, "K1:" + String(countOnChannel(1)) + " K6:" + String(countOnChannel(6)) +
               " K11:" + String(countOnChannel(11)));
  }
}

void renderChannels() {
  if (apCount == 0) {
    lcdLine(0, "Once tarama yap");
    lcdLine(1, "Sol:geri");
    return;
  }
  if (chanPage == 0) {
    lcdLine(0, "En iyi kanal K" + String(bestChannel()));
    lcdLine(1, "K1:" + String(countOnChannel(1)) + " K6:" + String(countOnChannel(6)) +
               " K11:" + String(countOnChannel(11)));
  } else {
    int c1 = 0, c2 = 0;
    for (int ch = 1; ch <= 13; ++ch) {
      if (countOnChannel(ch) > countOnChannel(c1)) { c2 = c1; c1 = ch; }
      else if (countOnChannel(ch) > countOnChannel(c2)) c2 = ch;
    }
    lcdLine(0, "Yogun: K" + String(c1) + " (" + String(countOnChannel(c1)) + ")");
    lcdLine(1, "2.si: K" + String(c2) + " (" + String(countOnChannel(c2)) + ")");
  }
}

void renderTraffic() {
  lcdLine(0, "K" + String(trafficCh) + "  " + String(rateNow) + " pak/s");
  String l2 = busiestCh ? String("En yogun K") + String(busiestCh)
                        : String("Olcuyorum...");
  lcdLine(1, l2);
}

void renderBle() {
  if (blePage == 0) {
    lcdLine(0, "BLE: " + String(bleCount) + " cihaz");
    lcdLine(1, "Pasif dinleme");
  } else {
    if (bleCount == 0) {
      lcdLine(0, "Cihaz yok");
      lcdLine(1, "-");
    } else {
      lcdLine(0, String("En guclu ") + String(bleBestRssi) + "dBm");
      lcdLine(1, bleBestName[0] ? String(bleBestName) : String("-"));
    }
  }
}

void renderGhost() {
  if (ghostFirst) {
    lcdLine(0, "Hayalet AP");
    lcdLine(1, "Hafiza olustu");
    return;
  }
  if (ghostPage == 0) {
    lcdLine(0, "Yeni: " + String(ghostNewN));
    lcdLine(1, "Kayip: " + String(ghostGoneN));
  } else if (ghostPage == 1) {
    lcdLine(0, "Yeni gelen:");
    lcdLine(1, ghostNewSsid.length() ? ghostNewSsid : String("-"));
  } else {
    lcdLine(0, "Bilinen AP:");
    lcdLine(1, String(knownCount) + " adet hafizada");
  }
}

void renderMatrix() {
  static const char* HEXDIGITS = "0123456789ABCDEF";
  String l0, l1;
  for (int i = 0; i < 16; ++i) {
    l0 += HEXDIGITS[random(16)];
    l1 += HEXDIGITS[random(16)];
  }
  lcdLine(0, l0);
  lcdLine(1, l1);
}

void renderAP() {
  lcdLine(0, String(AP_SSID));
  lcdLine(1, WiFi.softAPIP().toString() + " C:" + String(WiFi.softAPgetStationNum()));
}

void renderSignal() {
  if (WiFi.status() != WL_CONNECTED) {
    lcdLine(0, "Baglanti yok");
    lcdLine(1, "Sol:geri");
    return;
  }
  const int32_t r = WiFi.RSSI();
  lcdLine(0, String(r) + "dBm " + rssiWord(r));

  const int filled = constrain(map(r, -95, -35, 0, 16), 0, 16);
  lcdLine(1, repeatChar('#', filled) + repeatChar('-', 16 - filled));
}

void renderHelp() {
  if (helpPage == 0) {
    lcdLine(0, "Yukari/asagi gez");
    lcdLine(1, "Sag/bas: sec");
  } else {
    lcdLine(0, "Sol: geri");
    lcdLine(1, "Basili tut=hizli");
  }
}

void renderMsg() {
  lcdLine(0, msgL1);
  lcdLine(1, msgL2);
}

void render() {
  switch (screen) {
    case SCR_MENU:    renderMenu();    break;
    case SCR_SCAN:    renderScan();    break;
    case SCR_DETAIL:  renderDetail();  break;
    case SCR_SUMMARY: renderSummary(); break;
    case SCR_AP:      renderAP();      break;
    case SCR_SIGNAL:  renderSignal();  break;
    case SCR_HELP:    renderHelp();    break;
    case SCR_MSG:     renderMsg();     break;
    case SCR_TRAFFIC: renderTraffic(); break;
    case SCR_CHANNELS: renderChannels(); break;
    case SCR_BLE:     renderBle();     break;
    case SCR_GHOST:   renderGhost();   break;
    case SCR_MATRIX:  renderMatrix();  break;
    default: break;
  }
}

/* ===== EYLEMLER ===== */

void doScan() {
  lcdLine(0, "Wi-Fi taraniyor");
  lcdLine(1, "2.4 GHz ...");

  if (apRunning) {
    WiFi.softAPdisconnect(true);
    apRunning = false;
  }
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(80);

  const int16_t n = WiFi.scanNetworks(false, true);   // gizli aglar dahil

  apCount = 0;
  for (int16_t i = 0; i < n && apCount < MAX_APS; ++i) {
    String s = WiFi.SSID(i);
    aps[apCount].hidden = (s.length() == 0);
    if (s.length() == 0) s = "<gizli>";
    aps[apCount].ssid = s;
    aps[apCount].rssi = WiFi.RSSI(i);
    aps[apCount].ch   = (uint8_t)WiFi.channel(i);
    aps[apCount].auth = WiFi.encryptionType(i);
    const uint8_t* b  = WiFi.BSSID(i);
    memcpy(aps[apCount].bssid, b, 6);
    apCount++;
  }
  WiFi.scanDelete();
  sortAps();
  updateGhosts();

  listIndex  = 0;
  detailPage = 0;
  screen     = SCR_SCAN;
  dirty      = true;

  Serial.printf("[scan] %u ag bulundu\n", (unsigned)apCount);
}

void startAP() {
  WiFi.mode(WIFI_AP);
  const bool ok = WiFi.softAP(AP_SSID, AP_PASS);
  apRunning = ok;

  if (!ok) {
    showMsg("AP baslatilamadi", "Sol:geri");
    return;
  }
  panelSrv.begin();
  srvOn = true;

  screen = SCR_AP;
  tTick  = millis();
  dirty  = true;
  Serial.printf("[ap] %s -> %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
}

void stopAP() {
  if (srvOn) {
    panelSrv.stop();
    srvOn = false;
  }
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apRunning = false;
}

/* --- Web panel: kendi AP aginda telefona HTML rapor --- */
String htmlEsc(const String& s) {
  String t = s;
  t.replace("&", "&amp;");
  t.replace("<", "&lt;");
  t.replace(">", "&gt;");
  return t;
}

void handlePanel() {
  if (!srvOn) return;
  WiFiClient c = panelSrv.available();
  if (!c) return;

  c.readStringUntil('\r');   // istek satirini at; yanit her zaman ayni tek sayfa

  c.println(F("HTTP/1.1 200 OK"));
  c.println(F("Content-Type: text/html; charset=utf-8"));
  c.println(F("Connection: close"));
  c.println();
  c.println(F("<!doctype html><html><head><meta charset='utf-8'>"));
  c.println(F("<meta name='viewport' content='width=device-width,initial-scale=1'>"));
  c.println(F("<title>ESP32-S3 Panel</title><style>"));
  c.println(F("body{background:#0a0a0a;color:#0f0;font-family:ui-monospace,Consolas,monospace;padding:14px}"));
  c.println(F("table{border-collapse:collapse;width:100%}th,td{border:1px solid #030;padding:5px 7px;font-size:13px;text-align:left}"));
  c.println(F("th{background:#020}.r{color:#f33}.g{color:#0f0}</style></head><body>"));
  c.println(F("<h2>ESP32-S3 Wi-Fi Panel</h2>"));
  c.printf("<p>AP istemci: %u &middot; Taramadaki ag: %u</p>",
           (unsigned)WiFi.softAPgetStationNum(), (unsigned)apCount);
  c.println(F("<table><tr><th>#</th><th>SSID</th><th>Kanal</th><th>dBm</th><th>Sifreleme</th></tr>"));
  for (uint8_t i = 0; i < apCount; ++i) {
    const char* cls = (aps[i].auth == WIFI_AUTH_OPEN || aps[i].auth == WIFI_AUTH_WEP) ? "r" : "g";
    c.printf("<tr class='%s'><td>%u</td><td>%s</td><td>%u</td><td>%d</td><td>%s</td></tr>",
             cls, (unsigned)(i + 1), htmlEsc(aps[i].ssid).c_str(),
             (unsigned)aps[i].ch, (int)aps[i].rssi, authStr(aps[i].auth));
  }
  c.println(F("</table><p style='color:#666'>Pasif analiz cihazi - sadece olcum, mudahale yok</p></body></html>"));

  uint32_t t0 = millis();
  while (c.connected() && millis() - t0 < 300) {
    while (c.available()) c.read();
    delay(5);
  }
  c.stop();
}

void startSignal() {
  if (strlen(MY_SSID) == 0) {
    showMsg("MY_SSID bos", "Kodu duzenle");
    return;
  }

  lcdLine(0, "Baglaniyor...");
  lcdLine(1, String(MY_SSID));

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.disconnect();
  WiFi.begin(MY_SSID, MY_PASS);

  const uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(250);
    lcd.setCursor(15, 1);
    lcd.print((millis() / 250) % 2 ? '.' : ' ');
  }

  if (WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect(true);
    showMsg("Baglanti yok", "Sol:geri");
    return;
  }

  screen = SCR_SIGNAL;
  tTick  = millis();
  dirty  = true;
}

void stopSignal() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}

void stopTraffic() {
  if (promiscOn) {
    esp_wifi_set_promiscuous(false);
    promiscOn = false;
  }
}

void startTraffic() {
  if (apRunning) {
    WiFi.softAPdisconnect(true);
    apRunning = false;
  }
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(80);

  pktCount    = 0;
  rateNow     = 0;
  trafficCh   = 1;
  busiestCh   = 0;
  busiestRate = 0;

  esp_wifi_set_promiscuous_rx_cb(&onPkt);
  esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(true);
  promiscOn  = true;
  tChSwitch  = millis();

  screen = SCR_TRAFFIC;
  dirty  = true;
}

#if ENABLE_BLE_RADAR
void stopBle() {
  if (bleInited && bleScan) bleScan->stop();
}

void startBleRadar() {
  if (apRunning) {
    WiFi.softAPdisconnect(true);
    apRunning = false;
  }
  WiFi.mode(WIFI_OFF);
  delay(80);

  if (!bleInited) {
    NimBLEDevice::init("");
    bleScan = NimBLEDevice::getScan();
    static BleRadarCb cb;
    bleScan->setScanCallbacks(&cb, false);    // wantDuplicates = false
    bleScan->setActiveScan(false);            // pasif: sadece duyurular
    bleInited = true;
  }

  bleCount         = 0;
  bleBestRssi      = -999;
  bleBestName[0]   = '\0';

  lcdLine(0, "BLE taraniyor...");
  lcdLine(1, "3 sn, pasif");

  bleScan->clearResults();
  bleScan->start(3000, false);                // milisaniye

  blePage = 0;
  screen  = SCR_BLE;
  dirty   = true;
}
#else
void stopBle() {}

void startBleRadar() {
  showMsg("BLE Radar kapali", "Kodda 0 -> 1 yap");
}
#endif

void showDeviceInfo() {
  char l1[24];
  snprintf(l1, sizeof(l1), "Heap %uk %.1fC",
           (unsigned)(ESP.getFreeHeap() / 1024), temperatureRead());
  String mac = WiFi.macAddress();
  mac.replace(":", "");
  char l2[24];
  snprintf(l2, sizeof(l2), "MAC %s", mac.c_str());
  showMsg(String(l1), String(l2));
}

void enterMenuItem() {
  switch (menuIndex) {
    case 0: doScan();                                   break;
    case 1: startAP();                                  break;
    case 2: startSignal();                              break;
    case 3:                                             // Guvenlik Raporu
      if (apCount == 0) { showMsg("Once tarama yap", "Sol:geri"); }
      else { summaryPage = 0; screen = SCR_SUMMARY; dirty = true; }
      break;
    case 4:                                             // Kanal Doktoru
      if (apCount == 0) { showMsg("Once tarama yap", "Sol:geri"); }
      else { chanPage = 0; screen = SCR_CHANNELS; dirty = true; }
      break;
    case 5: startTraffic();                             break;  // Hava Trafigi
    case 6: startBleRadar();                            break;  // BLE Radar
    case 7:                                             // Hayalet AP
      if (apCount == 0) { showMsg("Once tarama yap", "Sol:geri"); }
      else { ghostPage = 0; screen = SCR_GHOST; dirty = true; }
      break;
    case 8:                                             // Matrix Modu
      screen = SCR_MATRIX;
      tTick  = millis();
      dirty  = true;
      break;
    case 9: helpPage = 0; screen = SCR_HELP; dirty = true; break;
    case 10: showDeviceInfo();                          break;
    default: break;
  }
}

void backToMenu() {
  if (screen == SCR_AP)      stopAP();
  if (screen == SCR_SIGNAL)  stopSignal();
  if (screen == SCR_TRAFFIC) stopTraffic();
  if (screen == SCR_BLE)     stopBle();
  screen = SCR_MENU;
  dirty  = true;
}

/* ===== SETUP / LOOP ===== */

void setup() {
  Serial.begin(115200);
  delay(150);

  randomSeed(esp_random());
  loadKnown();

  joy.begin();

  Wire.begin(PIN_SDA, PIN_SCL);
  lcd.init();
  lcd.backlight();
  lcd.clear();

  static uint8_t LOCK_GLYPH[8] = {0x0E, 0x11, 0x11, 0x1F, 0x15, 0x1F, 0x1F, 0x00};
  lcd.createChar(0, LOCK_GLYPH);

  lcdLine(0, "ESP32-S3 Panel");
  lcdLine(1, "Wi-Fi + LCD");
  tSplash = millis();

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  Serial.println("[boot] hazir");
}

void loop() {
  if (screen == SCR_SPLASH) {
    if (millis() - tSplash > 1500) {
      screen = SCR_MENU;
      dirty  = true;
    }
  }

  const UiEvent ev = joy.poll();

  switch (screen) {
    case SCR_MENU:
      if (ev == UI_DOWN) { menuIndex = (menuIndex + 1) % MENU_COUNT; dirty = true; }
      if (ev == UI_UP)   { menuIndex = (menuIndex + MENU_COUNT - 1) % MENU_COUNT; dirty = true; }
      if (ev == UI_PRESS || ev == UI_RIGHT) { enterMenuItem(); }
      break;

    case SCR_SCAN:
      if (apCount > 0) {
        if (ev == UI_DOWN) { listIndex = (listIndex + 1) % apCount;        dirty = true; }
        if (ev == UI_UP)   { listIndex = (listIndex + apCount - 1) % apCount; dirty = true; }
      }
      if ((ev == UI_PRESS || ev == UI_RIGHT) && apCount > 0) { detailPage = 0; screen = SCR_DETAIL; dirty = true; }
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    case SCR_DETAIL:
      if (ev == UI_RIGHT || ev == UI_PRESS || ev == UI_DOWN) { detailPage = (detailPage + 1) % 4; dirty = true; }
      if (ev == UI_UP)   { detailPage = (detailPage + 3) % 4; dirty = true; }
      if (ev == UI_LEFT) { screen = SCR_SCAN; dirty = true; }
      break;

    case SCR_SUMMARY:
      if (ev != UI_NONE && ev != UI_LEFT) { summaryPage = (summaryPage + 1) % 5; dirty = true; }
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    case SCR_CHANNELS:
      if (ev != UI_NONE && ev != UI_LEFT) { chanPage ^= 1; dirty = true; }
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    case SCR_HELP:
      if (ev != UI_NONE && ev != UI_LEFT) { helpPage ^= 1; dirty = true; }
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    case SCR_MSG:
      /* Sadece SOL cikarir; diger hareketler (cubuk hala yatikken gelen
         tekrarlar dahil) yok sayilir. 5 sn dokunulmazsa kendi kapanir. */
      if (ev == UI_LEFT || millis() - tMsg > MSG_TIMEOUT_MS) { backToMenu(); }
      break;

    case SCR_AP:
      if (millis() - tTick > 1000) { tTick = millis(); dirty = true; }
      handlePanel();
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    case SCR_SIGNAL:
      if (millis() - tTick > 700) { tTick = millis(); dirty = true; }
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    case SCR_TRAFFIC:
      if (millis() - tChSwitch >= 1000) {          // saniyede kanal degistir
        tChSwitch = millis();
        rateNow   = pktCount;
        pktCount  = 0;
        if (rateNow > busiestRate) { busiestRate = rateNow; busiestCh = trafficCh; }
        trafficCh = (trafficCh >= 13) ? 1 : (trafficCh + 1);
        esp_wifi_set_channel(trafficCh, WIFI_SECOND_CHAN_NONE);
        dirty = true;
      }
      if (ev == UI_UP || ev == UI_DOWN) {          // elle kanal kilitle
        trafficCh = (ev == UI_DOWN) ? ((trafficCh >= 13) ? 1 : (trafficCh + 1))
                                    : ((trafficCh <= 1) ? 13 : (trafficCh - 1));
        esp_wifi_set_channel(trafficCh, WIFI_SECOND_CHAN_NONE);
        tChSwitch = millis();
        rateNow   = pktCount;
        pktCount  = 0;
        if (rateNow > busiestRate) { busiestRate = rateNow; busiestCh = trafficCh; }
        dirty = true;
      }
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    case SCR_BLE:
      if (ev == UI_UP || ev == UI_DOWN || ev == UI_RIGHT || ev == UI_PRESS) { blePage ^= 1; dirty = true; }
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    case SCR_GHOST:
      if (ev != UI_NONE && ev != UI_LEFT) { ghostPage = (ghostPage + 1) % 3; dirty = true; }
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    case SCR_MATRIX:
      if (millis() - tTick > 120) { tTick = millis(); dirty = true; }
      if (ev == UI_LEFT) { backToMenu(); }
      break;

    default: break;
  }

  if (dirty) {
    render();
    dirty = false;
  }
}
