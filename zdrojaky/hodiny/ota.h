// Aktualizace z GitHubu (od v1.3). Jen pres domaci Wi-Fi a s dost nabitou baterii.
// V repozitari lezi firmware.json {"build":N,"version":"x.y","size":N,"md5":"..."} a firmware.bin.
// Pojistky: overeny certifikat GitHubu, kontrola velikosti a MD5. Nova verze se potvrdi, az kdyz
// nabehne, nakresli displej a sama zase dosahne na GitHub. Jinak se vrati predchozi verze.
#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <Update.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_ota_ops.h>
#include "version.h"

static const char *OTA_BASE = "https://raw.githubusercontent.com/PetrPetr00/rybarske-hodiny/main/";
static const int MV_OTA = 3740;                        // cca 30 %
static const int OTA_TRIES = 2;                        // kolikrat zkusit stejnou verzi, ktera nenabehla

// Jadro Arduina by jinak novou verzi potvrdilo hned pri startu.
extern "C" bool verifyRollbackLater() { return true; }

static bool otaPending() {
  esp_ota_img_states_t st;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}
static void otaConfirm() {
  if (otaPending()) esp_ota_mark_app_valid_cancel_rollback();
}

// GET, data po kouscich do sink(). Vraci true jen pri HTTP 200 a kompletnim obsahu.
template <class F> static bool otaGet(const char *file, uint32_t limitMs, F sink) {
  String url = String(OTA_BASE) + file;
  esp_http_client_config_t c = {};
  c.url = url.c_str();
  c.crt_bundle_attach = esp_crt_bundle_attach;
  c.timeout_ms = 10000;
  c.buffer_size = 2048;
  esp_http_client_handle_t h = esp_http_client_init(&c);
  if (!h) return false;
  bool ok = false;
  uint32_t t0 = millis();
  if (esp_http_client_open(h, 0) == ESP_OK) {
    int64_t len = esp_http_client_fetch_headers(h);
    if (esp_http_client_get_status_code(h) == 200 && len > 0) {
      static uint8_t buf[4096];
      int64_t got = 0;
      ok = true;
      while (ok && got < len) {
        int n = esp_http_client_read(h, (char *)buf, sizeof buf);
        ok = n > 0 && got + n <= len && millis() - t0 < limitMs && sink(buf, n);
        got += n;
      }
    }
  }
  esp_http_client_cleanup(h);
  return ok;
}

static String jsonVal(const String &j, const char *key) {
  int i = j.indexOf(String("\"") + key + "\"");
  if (i < 0 || (i = j.indexOf(':', i)) < 0) return "";
  i++;
  while (i < (int)j.length() && (j[i] == ' ' || j[i] == '"')) i++;
  int e = i;
  while (e < (int)j.length() && j[e] != '"' && j[e] != ',' && j[e] != '}' && j[e] != '\n') e++;
  String v = j.substring(i, e);
  v.trim();
  return v;
}

enum OtaRes { OTA_NONE, OTA_SAME, OTA_FAIL };          // po uspechu se nevraci, restartuje

// Wi-Fi uz musi byt pripojena a cas platny. info(text) = zprava na displej.
template <class M> static OtaRes otaCheck(Preferences &prefs, bool allowInstall, M info) {
  uint32_t mhz = getCpuFrequencyMhz();
  setCpuFrequencyMhz(240);
  String j;
  bool ok = otaGet("firmware.json", 20000, [&](uint8_t *d, int n) {
    if (j.length() + n > 1000) return false;
    j.concat((const char *)d, n);
    return true;
  });
  int build = jsonVal(j, "build").toInt();
  size_t size = jsonVal(j, "size").toInt();
  String md5 = jsonVal(j, "md5"), ver = jsonVal(j, "version");
  OtaRes r = OTA_SAME;
  if (!ok || build <= 0) r = OTA_NONE;
  else if (allowInstall && build > FW_BUILD && size > 100000 && md5.length() == 32) {
    int tries = prefs.getInt("otaB", 0) == build ? prefs.getInt("otaN", 0) : 0;
    if (tries < OTA_TRIES) {
      info(("Stahuji novou verzi " + ver.substring(0, 8) + "...").c_str());
      ok = Update.begin(size);
      if (ok) {
        Update.setMD5(md5.c_str());
        ok = otaGet("firmware.bin", 180000, [&](uint8_t *d, int n) { return Update.write(d, n) == (size_t)n; });
        if (ok) {                                      // pocitadlo jeste pred prepnutim na novou verzi
          prefs.putInt("otaB", build);
          prefs.putInt("otaN", tries + 1);
          ok = Update.end();
        } else Update.abort();
      }
      if (ok) {
        info("Hotovo, spouštím novou verzi");
        prefs.end();
        ESP.restart();
      }
      r = OTA_FAIL;
    }
  }
  setCpuFrequencyMhz(mhz);
  return r;
}
