// Rybarske hodiny - firmware v1.7
// Deska: LaskaKit ESPink v3.6 (ESP32-S3 N16R8), DIP prepinac DISP: 1=ON, 2=OFF
// Displej GDEY029T71H 168x384, hodiny DS3231 (I2C 0x68), voda DS18B20, tlacitko GPIO 4
//
// Jak to bezi: kazdou minutu se probudi, prekresli cas a zase usne. DS3231 drzi UTC a jednou
// za 10 minut srovna vnitrni cas ESP. Voda: presne po 5 minutach, mezitim kazdou minutu rychla
// kontrola (9 bitu) a pri zmene hned presne mereni. Obrazovka Voda po stisku meri zive.
// Nocni uspora (kresleni po 5 minutach) je od v1.7 vypnuta, zapne se pres NIGHT_FROM / NIGHT_TO.
// Na Wi-Fi se zkousi pripojit nejvys jednou za 6 hodin.
#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <GxEPD2_BW.h>
#include <esp_sleep.h>
#include <esp_sntp.h>
#include <driver/rtc_io.h>
#include <sys/time.h>
#include "screens.h"
#include "ota.h"

static const int PIN_POWER = 47;                       // napajeni displeje a uSup (DS3231)
static const int PIN_SDA = 42, PIN_SCL = 2;
static const int PIN_BAT = 9;
static const gpio_num_t PIN_BTN = GPIO_NUM_4;          // kovove tlacitko proti GND
static const int PIN_OW = 5, PIN_OWV = 6;              // cidlo vody: data, napajeni
// Oprava tohoto kusu DS18B20 v desetinach stupne (zmereno 27. 12. 2026: led -3,3 = 0,0; 32,0 = 35,2).
// Pri vymene cidla dat 0 a zmerit znovu.
static const int WATER_CAL = 33;
static const char *TZ_CZ = "CET-1CEST,M3.5.0,M10.5.0/3";
static const char *AP_NAME = "Rybarske-hodiny";
static const time_t T_MIN = 1767225600;                // 1. 1. 2026, starsi cas = neplatny
static const int MV_EMPTY = 3300, MV_RESUME = 3500, MV_WIFI = 3500;
static const int NIGHT_FROM = 24, NIGHT_TO = 0, NIGHT_STEP = 5;  // nocni uspora: od, do (24 a 0 = vypnuto), po kolika minutach
static const int NIGHT_AWAKE = 600;                    // s po stisku, kdy se v noci kresli normalne

static GxEPD2_290_GDEY029T71H epd(10, 48, 45, 38);
static Preferences prefs;
static uint8_t frameBuf[FB];

// Prezije spanek (ne vypnuti)
RTC_DATA_ATTR static View cur, shown;
RTC_DATA_ATTR static bool haveShown = false, timeOk = false, emptyMode = false, btnStuck = false;
RTC_DATA_ATTR static time_t lastSync = 0, lastTry = 0, refTime = 0, lastBtn = 0;
RTC_DATA_ATTR static float mvAvg = 0;                 // vyhlazene napeti v mV, i zlomky
RTC_DATA_ATTR static int refPct = -1, infoMin = 0, lastFullHour = -1;

static struct tm lt;
static bool homeNet = false, ghOk = false;             // pripojeno doma / GitHub odpovedel

// ---------- DS3231 ----------
static uint8_t bcd(uint8_t v) { return v / 10 * 16 + v % 10; }
static uint8_t dec(uint8_t v) { return v / 16 * 10 + v % 16; }

// Dny od 1. 1. 1970, bez zavislosti na casovem pasmu
static time_t utcToEpoch(int y, int m, int d, int hh, int mm, int ss) {
  y -= m <= 2;
  int era = y / 400, yoe = y - era * 400;
  int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return ((time_t)era * 146097 + doe - 719468) * 86400 + hh * 3600 + mm * 60 + ss;
}

static void rtcReady() {                               // po zapnuti napajeni potrebuje az 300 ms
  while (millis() < 400) delay(5);
}

static bool rtcRead(time_t &out, int16_t *temp = nullptr) {
  rtcReady();
  uint8_t r[0x13];
  Wire.beginTransmission(0x68);
  Wire.write(0);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(0x68, 0x13) != 0x13) return false;
  for (auto &x : r) x = Wire.read();
  if (temp) *temp = (int16_t)lroundf((int16_t)(r[0x11] << 8 | r[0x12]) / 25.6f);
  if (r[0x0F] & 0x80) return false;                    // oscilator stal = cas neplati
  out = utcToEpoch(2000 + dec(r[6]), dec(r[5] & 0x1F), dec(r[4] & 0x3F), dec(r[2] & 0x3F), dec(r[1] & 0x7F), dec(r[0] & 0x7F));
  return out >= T_MIN;
}

static bool rtcWrite(time_t t) {
  rtcReady();
  struct tm u;
  gmtime_r(&t, &u);
  Wire.beginTransmission(0x68);
  Wire.write(0);
  Wire.write(bcd(u.tm_sec)); Wire.write(bcd(u.tm_min)); Wire.write(bcd(u.tm_hour));
  Wire.write(u.tm_wday + 1); Wire.write(bcd(u.tm_mday)); Wire.write(bcd(u.tm_mon + 1)); Wire.write(bcd(u.tm_year - 100));
  if (Wire.endTransmission() != 0) return false;
  Wire.beginTransmission(0x68);
  Wire.write(0x0E);
  Wire.write(0x04);                                    // oscilator bezi i na baterii, bez vystupu SQW
  Wire.write(0x00);                                    // smazat priznak "cas neplati"
  return Wire.endTransmission() == 0;
}

// Stari krystalu DS3231: 1 dilek = asi 0,1 ppm, kladne cislo hodiny zpomali. Drzi ho zalozni baterie modulu.
static bool rtcAging(int8_t &v, bool write) {
  Wire.beginTransmission(0x68);
  Wire.write(0x10);
  if (write) { Wire.write((uint8_t)v); return Wire.endTransmission() == 0; }
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(0x68, 1) != 1) return false;
  v = (int8_t)Wire.read();
  return true;
}

static double sysNow() {
  timeval tv;
  gettimeofday(&tv, nullptr);
  return tv.tv_sec + tv.tv_usec / 1e6;
}
static void sysSet(double t) {
  timeval tv;
  tv.tv_sec = (time_t)t;
  tv.tv_usec = (suseconds_t)((t - (time_t)t) * 1e6);
  settimeofday(&tv, nullptr);
}

// O kolik sekund jde DS3231 napred proti prave serizenemu casu ESP (na par ms, ceka na prelom sekundy)
static bool rtcOffset(double &off) {
  time_t a, b;
  if (!rtcRead(a)) return false;
  uint32_t m = millis();
  do {
    if (!rtcRead(b) || millis() - m > 1500) return false;
  } while (b == a);
  off = b - sysNow();
  return true;
}

// Srovna vnitrni cas podle DS3231 (ten umi jen cele sekundy)
static void rtcToSys() {
  time_t t;
  int16_t temp = NOVAL;
  bool ok = rtcRead(t, &temp);
  cur.box = temp;
  if (!ok) return;
  double s = sysNow();
  if (!timeOk || s < t - 60 || s > t + 60) sysSet(t + 0.5);
  else if (s < t) sysSet(t);
  else if (s >= t + 1.0) sysSet(t + 0.99);
  timeOk = true;
}

// ---------- cidlo vody (stejne cteni jako overeny test 3) ----------
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static bool owReset() {
  digitalWrite(PIN_OW, LOW);
  delayMicroseconds(500);
  portENTER_CRITICAL(&mux);
  digitalWrite(PIN_OW, HIGH);
  delayMicroseconds(70);
  bool p = digitalRead(PIN_OW) == LOW;
  portEXIT_CRITICAL(&mux);
  delayMicroseconds(430);
  return p;
}
static void owWrite(uint8_t b) {
  for (int i = 0; i < 8; i++, b >>= 1) {
    portENTER_CRITICAL(&mux);
    digitalWrite(PIN_OW, LOW);
    delayMicroseconds((b & 1) ? 5 : 65);
    digitalWrite(PIN_OW, HIGH);
    delayMicroseconds((b & 1) ? 65 : 10);
    portEXIT_CRITICAL(&mux);
  }
}
static uint8_t owRead() {
  uint8_t r = 0;
  for (int i = 0; i < 8; i++) {
    portENTER_CRITICAL(&mux);
    digitalWrite(PIN_OW, LOW);
    delayMicroseconds(3);
    digitalWrite(PIN_OW, HIGH);
    delayMicroseconds(8);
    if (digitalRead(PIN_OW)) r |= 1 << i;
    delayMicroseconds(55);
    portEXIT_CRITICAL(&mux);
  }
  return r;
}
static uint8_t crc8(const uint8_t *d, int n) {
  uint8_t c = 0;
  while (n--) {
    uint8_t x = *d++;
    for (int i = 0; i < 8; i++, x >>= 1) { bool m = (c ^ x) & 1; c >>= 1; if (m) c ^= 0x8C; }
  }
  return c;
}
// quick = 9 bitu (0,5 stupne, 0,1 s), jinak 12 bitu (0,8 s).
// aborted: pri zivem mereni skoncit hned, jak nekdo zmackne tlacitko.
static int16_t readWater(bool quick = false, bool *aborted = nullptr) {
  int16_t res = NOVAL;
  pinMode(PIN_OWV, OUTPUT);
  digitalWrite(PIN_OWV, HIGH);
  pinMode(PIN_OW, OUTPUT_OPEN_DRAIN);
  digitalWrite(PIN_OW, HIGH);
  delay(100);
  setCpuFrequencyMhz(240);                             // casovani 1-Wire overene pri 240 MHz
  bool present = owReset();
  if (present) {
    // rozliseni jen do pameti cidla, po vypnuti napajeni se vraci 12 bitu
    if (quick) { owWrite(0xCC); owWrite(0x4E); owWrite(0x4B); owWrite(0x46); owWrite(0x1F); owReset(); }
    owWrite(0xCC); owWrite(0x44);
    setCpuFrequencyMhz(80);
    for (uint32_t t0 = millis(), need = quick ? 110 : 780; millis() - t0 < need; delay(10))
      if (aborted && digitalRead(PIN_BTN) == LOW) { *aborted = true; break; }
    setCpuFrequencyMhz(240);
    for (int k = 0; k < 3 && res == NOVAL && !(aborted && *aborted); k++) {
      uint8_t sp[9];
      owReset(); owWrite(0xCC); owWrite(0xBE);
      for (auto &x : sp) x = owRead();
      if (crc8(sp, 8) == sp[8] && sp[4] != 0) {
        int16_t raw = sp[0] | (sp[1] << 8);
        if (raw == 0x0550) break;                      // 85,0 = cidlo nestihlo zmerit
        if (quick) raw &= ~7;
        res = (int16_t)lroundf(raw / 1.6f) + WATER_CAL;
      }
    }
  }
  setCpuFrequencyMhz(80);
  digitalWrite(PIN_OWV, LOW);
  pinMode(PIN_OW, INPUT);
  return res;
}

// ---------- baterie ----------
static float readBattery() {
  uint32_t s = 0;
  for (int i = 0; i < 64; i++) s += analogReadMilliVolts(PIN_BAT);
  return s / 64.0f * 1.769388f;
}
static float percent(float mv) {
  static const int V[] = {3300, 3500, 3600, 3680, 3740, 3770, 3800, 3850, 3920, 4000, 4080, 4170};
  static const int P[] = {0, 5, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100};
  if (mv <= V[0]) return 0;
  for (int i = 1; i < 12; i++)
    if (mv < V[i]) return P[i - 1] + (P[i] - P[i - 1]) * (mv - V[i - 1]) / (V[i] - V[i - 1]);
  return 100;
}
static void updateBattery(float mv) {
  // vyhlazeni, aby procenta neskakala; vetsi zmena (nabijeni, vymena) plati hned
  if (mvAvg > 0 && fabsf(mv - mvAvg) < 80) mv = (mvAvg * 7 + mv) / 8;
  mvAvg = mv;
  cur.mv = lroundf(mv);
  cur.pct10 = lroundf(percent(mv) * 10);
  cur.pct = cur.pct10 / 10;
  if (!timeOk) return;
  time_t now = time(nullptr);
  if (refPct < 0 || cur.pct > refPct || now < refTime) { refPct = cur.pct; refTime = now; cur.estDays = -1; }
  int drop = refPct - cur.pct;
  if (drop >= 3 && now - refTime >= 86400) {
    int64_t left = (int64_t)(now - refTime) * cur.pct / drop;
    time_t end = now + left;
    struct tm e;
    localtime_r(&end, &e);
    cur.estDays = left / 86400; cur.estDay = e.tm_mday; cur.estMon = e.tm_mon + 1;
  }
}

// ---------- displej ----------
static void show(bool full = false) {
  SPI.begin(12, -1, 11, 10);
  epd.init(0, false, 10, false);
  if (!haveShown) full = true;
  if (!full) { render(shown, frameBuf); epd.writeImageToPrevious(frameBuf, 0, 0, 168, 384); }
  render(cur, frameBuf);
  if (full) { epd.writeImageForFullRefresh(frameBuf, 0, 0, 168, 384); epd.refresh(false); }
  else { epd.writeImage(frameBuf, 0, 0, 168, 384); epd.refresh(true); }
  epd.hibernate();
  shown = cur;
  haveShown = true;
}
static void message(const char *txt, int ms) {
  uint8_t s = cur.screen;
  char keep[sizeof cur.text];
  memcpy(keep, cur.text, sizeof keep);
  cur.screen = SC_MSG;
  strlcpy(cur.text, txt, sizeof cur.text);
  show(true);
  delay(ms);
  cur.screen = s;
  memcpy(cur.text, keep, sizeof keep);
}

static void fillTime() {
  time_t now = time(nullptr);
  localtime_r(&now, &lt);
  cur.timeOk = timeOk;
  cur.night = timeOk && (lt.tm_hour >= NIGHT_FROM || lt.tm_hour < NIGHT_TO) && cur.mv <= 4300
              && (now < lastBtn || now - lastBtn >= NIGHT_AWAKE);
  cur.hh = lt.tm_hour; cur.mm = lt.tm_min; cur.wday = lt.tm_wday;
  cur.year = lt.tm_year + 1900; cur.mon = lt.tm_mon + 1;
  if (cur.day != lt.tm_mday) { cur.wmin = cur.wmax = cur.water; cur.day = lt.tm_mday; }
}
static void setWater(int16_t v) {
  cur.water = v;
  if (cur.water == NOVAL) return;
  if (cur.wmin == NOVAL || cur.water < cur.wmin) cur.wmin = cur.water;
  if (cur.wmax == NOVAL || cur.water > cur.wmax) cur.wmax = cur.water;
}

static void updateWater() { setWater(readWater()); }
// Kratka minutova kontrola: presne se meri jen pri zmene (nebo kdyz se cidlo pripojilo / odpojilo)
static void checkWater() {
  int16_t q = readWater(true);
  if ((q == NOVAL) != (cur.water == NOVAL) || (q != NOVAL && abs(q - cur.water) >= 8)) updateWater();
}

// ---------- Wi-Fi a presny cas ----------
static void noteSync() {
  struct tm s;
  localtime_r(&lastSync, &s);
  cur.syD = s.tm_mday; cur.syM = s.tm_mon + 1; cur.syH = s.tm_hour; cur.syMi = s.tm_min;
}
static void wifiOff() { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }

static bool connectKnown() {
  String s[2] = {prefs.getString("s0"), prefs.getString("s1")};
  String p[2] = {prefs.getString("p0"), prefs.getString("p1")};
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);                                // bez uspory Wi-Fi prijde presny cas bez zpozdeni
  int n = WiFi.scanNetworks();
  for (int k = 0; k < 2; k++) {
    if (!s[k].length()) continue;
    // vic AP se stejnym nazvem: vzit to s nejsilnejsim signalem
    int best = -1;
    for (int i = 0; i < n; i++)
      if (WiFi.SSID(i) == s[k] && (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best))) best = i;
    if (best < 0) continue;
    uint8_t mac[6];
    memcpy(mac, WiFi.BSSID(best), 6);
    int ch = WiFi.channel(best);
    for (int t = 0; t < 2; t++) {                      // kdyz nejsilnejsi odmitne, zkusit kterekoli
      if (t == 0) WiFi.begin(s[k].c_str(), p[k].c_str(), ch, mac);
      else WiFi.begin(s[k].c_str(), p[k].c_str());
      uint32_t t0 = millis();
      while (WiFi.status() != WL_CONNECTED && millis() - t0 < (t ? 12000 : 8000)) delay(50);
      if (WiFi.status() == WL_CONNECTED) {
        strlcpy(cur.text, s[k].c_str(), sizeof cur.text);
        homeNet = k == 0;
        IPAddress ip = WiFi.localIP();
        for (int i = 0; i < 4; i++) cur.ip[i] = ip[i];
        cur.rssi = WiFi.RSSI();
        return true;
      }
      WiFi.disconnect();
      delay(100);
    }
  }
  return false;
}

enum SyncRes { SY_OK, SY_NOWIFI, SY_NOTIME, SY_NORTC };
static SyncRes syncTime() {
  if (timeOk) lastTry = time(nullptr);
  if (!connectKnown()) { wifiOff(); return SY_NOWIFI; }
  uint32_t m0 = millis();
  sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
  configTzTime(TZ_CZ, "tik.cesnet.cz", "pool.ntp.org", "time.google.com");
  bool ok = false;                                     // stav se prectenim smaze, proto jen jedno cteni
  while (!ok && millis() - m0 < 15000) {
    ok = sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
    if (!ok) delay(20);
  }
  esp_sntp_stop();
  if (!ok || time(nullptr) < T_MIN) { wifiOff(); return SY_NOTIME; }
  // Skutecna odchylka DS3231 od posledniho zapisu. Po 3 dnech (velka uz po 1) se podle ni doladi
  // krystal, takze hodiny jdou presneji i dlouho bez Wi-Fi.
  double off = 0;
  bool have = rtcOffset(off), w = true;
  time_t wr = prefs.getLong64("wrT", 0), now = time(nullptr);
  double span = wr >= T_MIN && now > wr ? now - wr : 0;
  cur.corr = have && span > 0 && fabs(off) < 300 ? (int16_t)lround(-off * 100) : NOVAL;
  bool tune = have && (span >= 3 * 86400 || (span >= 86400 && fabs(off) >= 0.25));
  if (!have || span <= 0 || tune || fabs(off) >= 0.5) {
    if (tune) {
      double ppm = off / span * 1e6;
      int8_t ag;
      if (fabs(ppm) <= 10 && rtcAging(ag, false)) {    // vic nez 10 ppm neni krystal, ale prestavene hodiny
        ag = (int8_t)constrain(ag + (int)lround(ppm * 10), -100, 100);
        rtcAging(ag, true);
        prefs.putChar("aging", ag);
      }
      Serial.printf("DS3231: %.3f s za %.1f dne = %.2f ppm\n", off, span / 86400, ppm);
    }
    // zapis presne na prelomu sekundy
    time_t t = time(nullptr);
    while (time(nullptr) == t) delayMicroseconds(200);
    now = time(nullptr);
    w = rtcWrite(now);
    prefs.putLong64("wrT", w ? now : 0);
  }
  timeOk = true;
  lastSync = lastTry = time(nullptr);
  prefs.putLong64("sync", lastSync);
  prefs.putShort("corr100", cur.corr);
  noteSync();
  // nova verze z GitHubu: jen doma (ne pres hotspot u vody) a s baterii aspon na 30 %
  if (homeNet) {
    OtaRes o = otaCheck(prefs, cur.mv >= MV_OTA && !otaPending(), [](const char *t) { message(t, 0); });
    ghOk = o != OTA_NONE;
    if (o == OTA_FAIL) message("Stažení nevyšlo, zkusím zítra", 2000);
  }
  wifiOff();
  return w ? SY_OK : SY_NORTC;
}

static String esc(const String &s) {
  String o;
  for (char c : s) {
    if (c == '&') o += "&amp;"; else if (c == '<') o += "&lt;"; else if (c == '"') o += "&quot;"; else if (c == '\'') o += "&#39;"; else o += c;
  }
  return o;
}

static void portal() {
  // heslo nastavovaci site je nahodne a ukaze se jen na displeji
  snprintf(cur.text, sizeof cur.text, "%08lu", (unsigned long)(esp_random() % 100000000UL));
  uint8_t back = cur.screen;
  cur.screen = SC_PORTAL;
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  int n = WiFi.scanNetworks();
  String list;
  for (int i = 0; i < n; i++) if (WiFi.SSID(i).length()) list += "<option value=\"" + esc(WiFi.SSID(i)) + "\">";
  WiFi.softAP(AP_NAME, cur.text);
  show(true);
  while (digitalRead(PIN_BTN) == LOW) delay(10);

  DNSServer dns;
  WebServer web(80);
  bool saved = false;
  dns.start(53, "*", WiFi.softAPIP());
  auto page = [&]() {
    String h = "<!doctype html><html lang=cs><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<title>Rybářské hodiny</title><style>body{font:18px sans-serif;max-width:420px;margin:20px auto;padding:0 16px}"
               "input,button{font:inherit;width:100%;box-sizing:border-box;padding:10px;margin:4px 0 12px}button{background:#111;color:#fff;border:0;border-radius:6px}</style>"
               "<h2>Rybářské hodiny</h2><form method=post action=/save><datalist id=l>" + list + "</datalist>";
    const char *nm[2] = {"Domácí Wi-Fi", "Záložní (hotspot z mobilu)"};
    for (int k = 0; k < 2; k++) {
      String i(k);
      String s = prefs.getString(("s" + i).c_str());
      h += "<h3>" + String(nm[k]) + "</h3><input name=s" + i + " list=l maxlength=32 placeholder='název sítě' value=\"" + esc(s) + "\">"
           "<input name=p" + i + " type=password maxlength=63 placeholder='" + (s.length() ? "heslo (prázdné = beze změny)" : "heslo") + "'>";
    }
    h += "<button>Uložit a seřídit čas</button></form>";
    web.send(200, "text/html; charset=utf-8", h);
  };
  web.on("/save", HTTP_POST, [&]() {
    for (int k = 0; k < 2; k++) {
      String i(k), s = web.arg("s" + i), p = web.arg("p" + i), old = prefs.getString(("s" + i).c_str());
      prefs.putString(("s" + i).c_str(), s);
      if (p.length() || s != old) prefs.putString(("p" + i).c_str(), p);
    }
    web.send(200, "text/html; charset=utf-8", "<meta charset=utf-8><meta name=viewport content='width=device-width'><h2>Uloženo</h2><p>Hodiny se teď připojují, sleduj displej.");
    saved = true;
  });
  web.onNotFound(page);
  web.begin();
  uint32_t t0 = millis();
  while (!saved && millis() - t0 < 300000UL && digitalRead(PIN_BTN) == HIGH) {
    dns.processNextRequest();
    web.handleClient();
    delay(2);
  }
  if (saved) { uint32_t t = millis(); while (millis() - t < 800) { web.handleClient(); delay(2); } }
  web.stop();
  dns.stop();
  WiFi.softAPdisconnect(true);
  wifiOff();
  while (digitalRead(PIN_BTN) == LOW && millis() - t0 < 330000UL) delay(10);

  strlcpy(cur.text, prefs.getString("s0").c_str(), sizeof cur.text);
  cur.hasNet = prefs.getString("s0").length() || prefs.getString("s1").length();
  cur.screen = back;
  if (saved && cur.hasNet) {
    message("Připojuji se a seřizuji čas...", 0);
    SyncRes r = syncTime();
    message(r == SY_OK ? "Hotovo, čas je seřízený" : r == SY_NOWIFI ? "Nepřipojeno: zkontroluj heslo"
            : r == SY_NOTIME ? "Wi-Fi jede, ale čas nepřišel" : "Pozor: modul hodin neodpovídá", 3000);
  }
}

// ---------- tlacitko ----------
// kratce = dalsi obrazovka, podrzet 5 s a pustit = Wi-Fi. Drzene pres 15 s = zmacknute v batohu, ignorovat.
static void handleButton() {
  uint32_t t0 = millis();
  bool hint = false;
  if (timeOk) lastBtn = time(nullptr);
  while (digitalRead(PIN_BTN) == LOW) {
    uint32_t d = millis() - t0;
    if (d > 15000) { btnStuck = true; return; }
    if (d > 4600 && !hint) { hint = true; message("Pusť tlačítko = nastavení Wi-Fi", 0); }
    delay(10);
  }
  if (hint) { portal(); return; }
  cur.screen = cur.screen >= SC_INFO ? SC_MAIN : cur.screen + 1;
  infoMin = 0;
  cur.live = cur.screen == SC_WATER;                   // meri se az v liveWater()
}

// Zive mereni na obrazovce Voda: aspon 60 s (at je cas hodit cidlo do vody), pak dokud se
// teplota meni, nejdele 3 minuty. Dalsi stisk = dalsi obrazovka.
static void liveWater() {
  if (cur.screen != SC_WATER || !cur.live) return;
  uint32_t t0 = millis(), moved = t0;
  int16_t base = NOVAL;
  while (millis() - t0 < 180000UL && (millis() - t0 < 60000UL || millis() - moved < 15000UL)) {
    bool ab = false;
    int16_t v = readWater(false, &ab);
    if (ab || digitalRead(PIN_BTN) == LOW) {
      cur.live = 0;
      handleButton();
      fillTime();
      show(shown.screen > SC_INFO);
      return;
    }
    setWater(v);
    if ((v == NOVAL) != (base == NOVAL) || abs(v - base) >= 2) { base = v; moved = millis(); }
    fillTime();
    if (cur.water != shown.water || cur.mm != shown.mm) show(false);
    // pauza mezi merenimi, tlacitko reaguje hned
    for (int i = 0; i < 70 && digitalRead(PIN_BTN) == HIGH; i++) delay(10);
  }
  cur.live = 0;
  fillTime();
  show(false);
}

static void sleepNow(uint64_t us, bool button) {
  digitalWrite(PIN_POWER, LOW);
  esp_sleep_enable_timer_wakeup(us);
  if (button) {
    rtc_gpio_init(PIN_BTN);
    rtc_gpio_set_direction(PIN_BTN, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(PIN_BTN);
    rtc_gpio_pulldown_dis(PIN_BTN);
    esp_sleep_enable_ext0_wakeup(PIN_BTN, 0);
  }
  otaConfirm();                                        // sem dojde jen verze, ktera cela probehla
  Serial.flush();
  esp_deep_sleep_start();
}

void setup() {
  setCpuFrequencyMhz(80);
  float mv = readBattery();                              // jeste pred zatezi
  pinMode(PIN_POWER, OUTPUT);
  digitalWrite(PIN_POWER, HIGH);
  rtc_gpio_deinit(PIN_BTN);
  pinMode(PIN_BTN, INPUT_PULLUP);
  Serial.begin(115200);
  setenv("TZ", TZ_CZ, 1);
  tzset();
  esp_sleep_wakeup_cause_t why = esp_sleep_get_wakeup_cause();
  bool cold = why != ESP_SLEEP_WAKEUP_TIMER && why != ESP_SLEEP_WAKEUP_EXT0;
  prefs.begin("hodiny", false);
  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setTimeOut(50);

  // vybita baterie: setrit clanek, hlidat jen nabiti
  if (emptyMode ? mv < MV_RESUME : mv < MV_EMPTY) {
    if (!emptyMode || cold) {
      emptyMode = true;
      uint8_t s = cur.screen;
      cur.screen = SC_EMPTY;
      show(true);
      cur.screen = s;
    }
    sleepNow(15ULL * 60 * 1000000, false);
  }
  bool wasEmpty = emptyMode;
  emptyMode = false;
  cold |= wasEmpty;

  if (cold) {
    memset(&cur, 0, sizeof cur);
    cur.water = cur.wmin = cur.wmax = cur.box = NOVAL;
    cur.estDays = -1;
    haveShown = false;
    strlcpy(cur.text, prefs.getString("s0").c_str(), sizeof cur.text);
    cur.hasNet = prefs.getString("s0").length() || prefs.getString("s1").length();
    lastSync = prefs.getLong64("sync", 0);
    cur.corr = prefs.getShort("corr100", NOVAL);
    if (lastSync) noteSync();
    rtcToSys();
  }
  bool btn = why == ESP_SLEEP_WAKEUP_EXT0, portalRan = false;
  if (digitalRead(PIN_BTN) == HIGH) btnStuck = false;

  // probuzeni o chlup driv: pockat na celou minutu
  if (why == ESP_SLEEP_WAKEUP_TIMER && timeOk) {
    double s = fmod(sysNow(), 60.0);
    if (s > 57.0) delay((uint32_t)((60.0 - s) * 1000) + 5);
  }
  updateBattery(mv);
  fillTime();
  cur.live = 0;
  if (cold || (!btn && cur.mm % (cur.night ? 30 : 5) == 0)) updateWater();
  else if (!btn) checkWater();                         // po stisku nezdrzovat
  fillTime();
  if (btn) handleButton();
  if (cold && !cur.hasNet) { portal(); portalRan = true; }  // prvni spusteni
  if (cur.screen == SC_INFO && why == ESP_SLEEP_WAKEUP_TIMER && ++infoMin >= 3) cur.screen = SC_MAIN;

  fillTime();
  bool full = cold || shown.screen > SC_INFO || lastFullHour != lt.tm_hour;
  if (full) lastFullHour = lt.tm_hour;
  show(full);

  // DS3231 az po prekresleni, mezitim nabehl
  if (!cold && cur.mm % 10 == 0) rtcToSys();

  // Wi-Fi: po studenem startu hned, jinak 1x denne; kdyz neni v dosahu, zkusit zas za 6 h
  time_t now = time(nullptr);
  bool due = !timeOk ? cur.mm % 15 == 0 : (now - lastSync > 86400 && now - lastTry > 6 * 3600);
  if (cur.hasNet && mv > MV_WIFI && !btn && !portalRan && esp_reset_reason() != ESP_RST_BROWNOUT && (due || cold)) {
    syncTime();
    // prvni start po aktualizaci: kdyz nova verze nedosahne na GitHub, neslo by ji uz opravit na dalku
    if (otaPending() && !ghOk) syncTime();
    if (otaPending() && !ghOk) {
      message("Chyba, vracím starou verzi", 1500);
      prefs.end();
      esp_ota_mark_app_invalid_rollback_and_reboot();
    }
    fillTime();
    show(shown.screen > SC_INFO);
  }

  // stisk behem prekreslovani
  if (!btnStuck && digitalRead(PIN_BTN) == LOW) { handleButton(); fillTime(); show(shown.screen > SC_INFO); }
  liveWater();

  // zmenila se mezitim minuta?
  for (int i = 0; i < 3; i++) {
    time_t n = time(nullptr);
    struct tm x;
    localtime_r(&n, &x);
    if (x.tm_min == shown.mm) break;
    fillTime();
    show(false);
  }
  Serial.printf("v" FW_VER " %02d:%02d cas=%d voda=%d krabicka=%d bat=%d mV %d%% bdeni=%lu ms\n",
                cur.hh, cur.mm, timeOk, cur.water, cur.box, cur.mv, cur.pct, (unsigned long)millis());

  prefs.end();
  double rest = 60.0 - fmod(sysNow(), 60.0);
  if (rest < 0.3) rest += 60;
  if (cur.night) {                                     // v noci az na dalsi petiminutu (i 5:00 vyjde presne)
    int next = (int)lround(fmod(sysNow() + rest, 3600.0) / 60.0) % NIGHT_STEP;
    if (next) rest += (NIGHT_STEP - next) * 60;
  }
  sleepNow((uint64_t)(rest * 1e6), !btnStuck);
}

void loop() {}
