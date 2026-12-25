#pragma once
// OTA lewat GitHub Releases. Di-include dari main.cpp setelah helper teks & warna.
#include <HTTPUpdate.h>

#ifndef FW_VERSION
#define FW_VERSION 0        // diisi GitHub Actions
#endif
#ifndef OTA_REPO
#define OTA_REPO ""         // "user/repo", kosong = OTA mati (build lokal)
#endif

#define BOOT_PIN 9          // tombol BOOT ESP32-C3

enum OtaState : uint8_t { OTA_NONE, OTA_ASK, OTA_RUN, OTA_FAIL };
volatile OtaState otaState = OTA_NONE;
volatile int otaVersion = 0;

void drawOtaScreen(const char *info, uint16_t col) {
  gfx->fillScreen(COL_BG);
  drawTextCenter(u8g2_font_helvB18_tf, COL_ACCENT, 210, 38, "UPDATE TERSEDIA");
  char buf[40];
  snprintf(buf, sizeof(buf), "v%d  >  v%d", FW_VERSION, otaVersion);
  drawTextCenter(u8g2_font_helvB10_tf, COL_WHITE, 210, 68, buf);
  drawTextCenter(u8g2_font_helvB10_tf, col, 210, 102, info);
}

// Dipanggil dari task jaringan
void checkUpdate() {
  if (!OTA_REPO[0] || WiFi.status() != WL_CONNECTED) return;
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(10000);
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  if (!http.begin(client, "https://github.com/" OTA_REPO "/releases/latest/download/version.txt")) return;
  int code = http.GET();
  int latest = code == HTTP_CODE_OK ? http.getString().toInt() : 0;
  http.end();
  Serial.printf("[OTA] HTTP %d, terpasang v%d, terbaru v%d\n", code, FW_VERSION, latest);
  if (latest > FW_VERSION) {
    otaVersion = latest;
    otaState = OTA_ASK;
  }
}

// Dipanggil dari task jaringan setelah BOOT ditekan
void runUpdate() {
  drawOtaScreen("Mengunduh... jangan cabut daya", COL_TEMP);
  gfx->drawRoundRect(60, 116, 300, 14, 4, COL_GRAY);
  WiFiClientSecure client;
  client.setInsecure();
  httpUpdate.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  httpUpdate.onProgress([](int done, int total) {
    if (total > 0) gfx->fillRect(62, 118, (int)(296LL * done / total), 10, COL_OK);
  });
  String url = "https://github.com/" OTA_REPO "/releases/download/v" + String(otaVersion) + "/firmware.bin";
  httpUpdate.update(client, url);      // sukses = otomatis restart
  Serial.printf("[OTA] Gagal: %s\n", httpUpdate.getLastErrorString().c_str());
  otaState = OTA_FAIL;
}

// Dipanggil dari loop(). true = layar dipakai OTA, jangan gambar cuaca.
bool otaLoop() {
  static OtaState shown = OTA_NONE;
  static bool armed = false;           // tombol harus dilepas dulu
  OtaState s = otaState;
  if (s == OTA_NONE) return false;
  if (s != shown) {
    shown = s;
    armed = false;
    if (s == OTA_ASK)  drawOtaScreen("Tekan BOOT = OK", COL_OK);
    if (s == OTA_FAIL) drawOtaScreen("Gagal. Tekan BOOT untuk ulangi", COL_ERR);
  }
  if (s == OTA_ASK || s == OTA_FAIL) {
    bool down = digitalRead(BOOT_PIN) == LOW;
    if (!down) armed = true;
    else if (armed) { otaState = OTA_RUN; shown = OTA_RUN; }
  }
  delay(30);
  return true;
}
