/*
 * Weather Station - ESP32-C3 + TFT 142x420 (ST7789 compatible, landscape 420x142)
 * Data: Open-Meteo (tanpa API key)
 *
 * Board package : esp32 by Espressif v3.x (diuji untuk 3.3.x), board "ESP32C3 Dev Module"
 * Library (Library Manager):
 *   - GFX Library for Arduino (moononournation) -> pakai versi TERBARU (>= 1.6.0, kompatibel core 3.x)
 *   - U8g2   (dipakai untuk font)
 *   - ArduinoJson v7
 *
 * Pengaturan board (Tools):
 *   - USB CDC On Boot : Enabled  (agar Serial Monitor tampil via USB bawaan C3)
 */

#include <Arduino_GFX_Library.h>
#include <U8g2lib.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <math.h>
#include "config.h"

// ===================== KONFIGURASI =====================
#ifndef WIFI_SSID
#define WIFI_SSID "INDI"
#endif
#ifndef WIFI_PASS
#define WIFI_PASS "malehmah"
#endif
#ifndef CITY_NAME
#define CITY_NAME "PADANG"
#endif
#ifndef LATITUDE
#define LATITUDE -0.95556
#endif
#ifndef LONGITUDE
#define LONGITUDE 100.36056
#endif

const uint32_t REFRESH_MS = 10UL * 60UL * 1000UL;  // update tiap 10 menit
const uint32_t RETRY_MS   = 30UL * 1000UL;         // ulangi jika gagal
const int      RAIN_THRESHOLD = 50;                // % -> dianggap "akan hujan"

// ===================== PIN =====================
#define TFT_CS    7
#define TFT_DC    10
#define TFT_RST   8
#define TFT_SCK   4
#define TFT_MOSI  6
#define TFT_BL    3

// Panel native 142 (lebar) x 428 (tinggi). Rotation 1 = landscape 428x142.
// Jika gambar bergeser / ada garis kosong, ubah offset di bawah ini.
#define PANEL_W      142
#define PANEL_H      428
#define ROTATION     3
#define COL_OFFSET1  12
#define ROW_OFFSET1  0
#define COL_OFFSET2  14
#define ROW_OFFSET2  0

// Arduino_HWSPI memakai SPIClass bawaan Arduino -> paling aman lintas versi core (2.x maupun 3.x).
// Untuk SPI lebih cepat bisa diganti ke Arduino_ESP32SPI (butuh GFX Library terbaru).
Arduino_DataBus *bus = new Arduino_HWSPI(TFT_DC, TFT_CS, TFT_SCK, TFT_MOSI, GFX_NOT_DEFINED);
// Arduino_DataBus *bus = new Arduino_ESP32SPI(TFT_DC, TFT_CS, TFT_SCK, TFT_MOSI, GFX_NOT_DEFINED);
Arduino_GFX *gfx = new Arduino_NV3007(bus, TFT_RST, ROTATION, false /* IPS */,
                                      PANEL_W, PANEL_H,
                                      COL_OFFSET1, ROW_OFFSET1, COL_OFFSET2, ROW_OFFSET2);

// ===================== BACKLIGHT (PWM, kompatibel core 2.x & 3.x) =====================
#define BL_FREQ 5000
#define BL_RES  8
void backlightBegin(uint8_t duty) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcAttach(TFT_BL, BL_FREQ, BL_RES);          // API baru: berbasis pin
  ledcWrite(TFT_BL, duty);
#else
  ledcSetup(0, BL_FREQ, BL_RES);                // API lama: berbasis channel
  ledcAttachPin(TFT_BL, 0);
  ledcWrite(0, duty);
#endif
}
const uint8_t BL_BRIGHTNESS = 100;               // 0-255

// ===================== WARNA =====================
#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
const uint16_t COL_BG     = RGB(11, 18, 32);     // harus sama dengan BG di gen_icons.py
const uint16_t COL_CARD   = RGB(22, 32, 52);
const uint16_t COL_WHITE  = RGB(240, 245, 255);
const uint16_t COL_GRAY   = RGB(130, 145, 170);
const uint16_t COL_ACCENT = RGB(90, 170, 255);
const uint16_t COL_TEMP   = RGB(255, 190, 90);
const uint16_t COL_HUM    = RGB(80, 160, 255);
const uint16_t COL_WIND   = RGB(70, 215, 190);
const uint16_t COL_RAIN   = RGB(170, 140, 255);
const uint16_t COL_OK     = RGB(80, 220, 120);
const uint16_t COL_ERR    = RGB(255, 90, 90);

// ===================== DATA =====================
struct Weather {
  bool  valid = false;
  float temp = 0, feels = 0, wind = 0;
  int   hum = 0, code = 0;
  bool  isDay = true;
  bool  rainingNow = false;
  int   nextRainHour = -1;   // jam hujan berikutnya (>= threshold), -1 = tidak ada
  int   nextRainProb = 0;
  int   maxProbLeft = 0;     // probabilitas tertinggi sisa hari ini
  char  updated[6] = "--:--";
};
Weather wx;
bool online = false;

// ===================== HELPER TEKS =====================
int textW(const char *s) {
  int16_t x1, y1; uint16_t w, h;
  gfx->getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  return w;
}
void drawText(const uint8_t *font, uint16_t col, int x, int y, const char *s) {
  gfx->setFont(font);
  gfx->setTextColor(col);
  gfx->setCursor(x, y);
  gfx->print(s);
}
void drawTextCenter(const uint8_t *font, uint16_t col, int cx, int y, const char *s) {
  gfx->setFont(font);
  int w = textW(s);
  int x = cx - w / 2;
  if (x < 2) x = 2;
  drawText(font, col, x, y, s);
}
void drawTextRight(const uint8_t *font, uint16_t col, int rx, int y, const char *s) {
  gfx->setFont(font);
  drawText(font, col, rx - textW(s), y, s);
}

// ===================== KODE CUACA =====================
const char* weatherDesc(int c) {
  if (c == 0) return "Cerah";
  if (c == 1) return "Cerah Berawan";
  if (c == 2) return "Agak Berawan";
  if (c == 3) return "Berawan";
  if (c == 45 || c == 48) return "Berkabut";
  if (c >= 51 && c <= 57) return "Gerimis";
  if (c == 61 || c == 80) return "Hujan Ringan";
  if (c == 63 || c == 81) return "Hujan Sedang";
  if (c == 66 || c == 67) return "Hujan Beku";
  if (c == 65 || c == 82) return "Hujan Lebat";
  if (c >= 71 && c <= 77) return "Salju";
  if (c == 85 || c == 86) return "Hujan Salju";
  if (c == 95) return "Badai Petir";
  if (c == 96 || c == 99) return "Petir & Es";
  return "Tidak Diketahui";
}

// Ikon digambar di canvas (buffer RAM) lalu dikirim sekaligus agar tidak berkedip.
#define ICON_X 10
#define ICON_Y 30
#define ICON_W 80
#define ICON_H 72
#define FRAME_MS 100
Arduino_Canvas *icon = new Arduino_Canvas(ICON_W, ICON_H, gfx, ICON_X, ICON_Y);
bool iconReady = false;
uint32_t frameNo = 0;

void drawCloud(int cx, int cy, uint16_t col) {
  icon->fillCircle(cx-10,cy+1,10,col); icon->fillCircle(cx+1,cy-6,13,col);
  icon->fillCircle(cx+13,cy+2,9,col);  icon->fillRoundRect(cx-19,cy+1,42,12,5,col);
}

void drawWeatherIcon(int code, bool day, uint32_t f) {
  if (!iconReady) return;
  bool sunny=(code==0||code==1), partly=(code==2);
  bool fog=(code==45||code==48);
  bool rain=((code>=51&&code<=67)||(code>=80&&code<=82));
  bool snow=((code>=71&&code<=77)||code==85||code==86);
  bool storm=(code>=95);
  const int cx=40, cy=35;
  int drift=(int)roundf(3*sinf(f*0.15f));          // awan bergeser pelan

  icon->fillScreen(COL_BG);
  if (sunny||partly) {
    int sx=cx-(partly?8:0), sy=cy-(partly?5:0);
    if (day) {                                       // matahari: sinar berputar
      icon->fillCircle(sx,sy,12,COL_TEMP);
      for (int a=0;a<8;a++) {
        float q=a*0.785398f+f*0.06f;
        icon->drawLine(sx+16*cosf(q),sy+16*sinf(q),sx+22*cosf(q),sy+22*sinf(q),COL_TEMP);
      }
    } else {                                         // bulan sabit + bintang berkelip
      icon->fillCircle(sx,sy,13,COL_RAIN);
      icon->fillCircle(sx+7,sy-5,11,COL_BG);
      if ((f/5)%2)   icon->fillCircle(sx+18,sy-12,2,COL_WHITE);
      if ((f/7)%2)   icon->fillCircle(sx-19,sy-6,1,COL_WHITE);
      if ((f/9)%2==0) icon->fillCircle(sx+20,sy+9,1,COL_WHITE);
    }
  }
  if (partly)      drawCloud(cx+4+drift, cy+5, COL_GRAY);
  else if (!sunny) drawCloud(cx+drift, cy, COL_GRAY);

  for (int i=0;i<3;i++) {
    int fall=(f*2+i*4)%12;                           // posisi jatuh tiap tetes
    if (rain||storm) icon->drawLine(cx-10+i*12-fall/3, cy+15+fall, cx-13+i*12-fall/3, cy+21+fall, COL_HUM);
    if (snow) icon->fillCircle(cx-12+i*12+(int)(2*sinf(f*0.3f+i)), cy+16+(f+i*4)%12, 2, COL_WHITE);
  }
  if (fog) {
    icon->drawFastHLine(cx-20+drift*2,cy+17,40,COL_GRAY);
    icon->drawFastHLine(cx-15-drift*2,cy+22,30,COL_GRAY);
  }
  if (storm && f%20<3) {                             // kilat sesekali
    icon->drawLine(cx+4,cy+10,cx-2,cy+20,COL_TEMP);
    icon->drawLine(cx-2,cy+20,cx+3,cy+20,COL_TEMP);
    icon->drawLine(cx+3,cy+20,cx-3,cy+32,COL_TEMP);
  }
  icon->flush();
}

bool isRainCode(int c) {
  return (c >= 51 && c <= 67) || (c >= 80 && c <= 82) || c >= 95;
}

// ===================== UI =====================
void drawIconHumidity(int cx, int cy, uint16_t col) {
  gfx->fillCircle(cx, cy + 3, 6, col);
  gfx->fillTriangle(cx - 6, cy + 1, cx + 6, cy + 1, cx, cy - 10, col);
}
void drawIconWind(int cx, int cy, uint16_t col) {
  gfx->fillRoundRect(cx - 10, cy - 7, 15, 3, 1, col);
  gfx->fillRoundRect(cx - 10, cy - 1, 21, 3, 1, col);
  gfx->fillRoundRect(cx - 10, cy + 5, 11, 3, 1, col);
  gfx->drawCircle(cx + 7, cy - 7, 3, col);
  gfx->drawCircle(cx + 13, cy + 1, 3, col);
}
void drawIconRain(int cx, int cy, uint16_t col) {
  gfx->fillCircle(cx - 5, cy - 3, 5, col);
  gfx->fillCircle(cx + 3, cy - 6, 6, col);
  gfx->fillCircle(cx + 8, cy - 1, 4, col);
  gfx->fillRoundRect(cx - 10, cy - 3, 22, 7, 3, col);
  gfx->drawLine(cx - 6, cy + 7, cx - 8, cy + 12, col);
  gfx->drawLine(cx,     cy + 7, cx - 2, cy + 12, col);
  gfx->drawLine(cx + 6, cy + 7, cx + 4, cy + 12, col);
}

// type: 0 = kelembapan, 1 = angin, 2 = hujan
void drawTile(int x, int y, int w, int h, uint16_t col, int type,
              const char *label, const char *value) {
  gfx->fillRoundRect(x, y, w, h, 8, COL_CARD);
  gfx->fillRoundRect(x, y + 6, 3, h - 12, 1, col);   // aksen kiri
  int cx = x + 20, cy = y + h / 2;
  if (type == 0) drawIconHumidity(cx, cy, col);
  else if (type == 1) drawIconWind(cx, cy, col);
  else drawIconRain(cx, cy, col);
  drawText(u8g2_font_helvR08_tf, COL_GRAY, x + 38, y + 14, label);
  drawText(u8g2_font_helvB10_tf, COL_WHITE, x + 38, y + 29, value);
}

void drawHeader() {
  drawText(u8g2_font_helvB10_tf, COL_ACCENT, 12, 16, CITY_NAME);
  char buf[24];
  snprintf(buf, sizeof(buf), "Update %s", wx.updated);
  drawTextRight(u8g2_font_helvR08_tf, COL_GRAY, 396, 15, buf);
  gfx->fillCircle(408, 11, 3, online ? COL_OK : COL_ERR);   // status koneksi
  gfx->drawFastHLine(10, 22, 400, COL_CARD);
}

void drawLoading(const char *msg) {
  gfx->fillScreen(COL_BG);
  drawTextCenter(u8g2_font_helvB10_tf, COL_ACCENT, 210, 60, "WEATHER STATION");
  drawTextCenter(u8g2_font_helvR08_tf, COL_GRAY, 210, 84, msg);
  gfx->drawRoundRect(130, 98, 160, 6, 3, COL_CARD);
}

void drawAll() {
  gfx->fillScreen(COL_BG);
  drawHeader();
  if (!wx.valid) {
    drawTextCenter(u8g2_font_helvB10_tf, COL_ERR, 210, 80, "Data belum tersedia");
    return;
  }

  // --- kolom kiri: icon + deskripsi ---
  drawWeatherIcon(wx.code, wx.isDay, frameNo);
  drawTextCenter(u8g2_font_helvB10_tf, COL_WHITE, 50, 126, weatherDesc(wx.code));

  // --- kolom tengah: suhu ---
  drawText(u8g2_font_helvR08_tf, COL_GRAY, 112, 40, "SUHU SAAT INI");
  char buf[32];
  int t = (int)roundf(wx.temp);
  int x = 112, base = 90;
  if (t < 0) {                         // font numerik tidak punya tanda minus
    gfx->fillRoundRect(x, base - 22, 12, 5, 2, COL_TEMP);
    x += 16;
  }
  snprintf(buf, sizeof(buf), "%d", abs(t));
  drawText(u8g2_font_logisoso42_tn, COL_TEMP, x, base, buf);
  gfx->setFont(u8g2_font_logisoso42_tn);
  int w = textW(buf);
  gfx->drawCircle(x + w + 9, base - 36, 5, COL_TEMP);      // simbol derajat
  gfx->drawCircle(x + w + 9, base - 36, 4, COL_TEMP);
  drawText(u8g2_font_helvB18_tf, COL_TEMP, x + w + 18, base - 24, "C");

  snprintf(buf, sizeof(buf), "Terasa %d", (int)roundf(wx.feels));
  drawText(u8g2_font_helvR10_tf, COL_WHITE, 112, 118, buf);
  gfx->setFont(u8g2_font_helvR10_tf);
  int fw = textW(buf);
  gfx->drawCircle(112 + fw + 5, 110, 2, COL_WHITE);
  drawText(u8g2_font_helvR10_tf, COL_WHITE, 112 + fw + 10, 118, "C");

  // --- kolom kanan: 3 kartu ---
  gfx->drawFastVLine(248, 30, 104, COL_CARD);
  const int tx = 256, tw = 156, th = 34;

  snprintf(buf, sizeof(buf), "%d %%", wx.hum);
  drawTile(tx, 28, tw, th, COL_HUM, 0, "KELEMBAPAN", buf);

  snprintf(buf, sizeof(buf), "%.0f km/j", wx.wind);
  drawTile(tx, 66, tw, th, COL_WIND, 1, "KECEPATAN ANGIN", buf);

  if (wx.rainingNow)
    snprintf(buf, sizeof(buf), "Sedang hujan");
  else if (wx.nextRainHour >= 0)
    snprintf(buf, sizeof(buf), "%02d:00 - %d%%", wx.nextRainHour, wx.nextRainProb);
  else
    snprintf(buf, sizeof(buf), "Aman - %d%%", wx.maxProbLeft);
  drawTile(tx, 104, tw, th, COL_RAIN, 2, "PERKIRAAN HUJAN", buf);
}

// ===================== JARINGAN =====================
bool connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  Serial.printf("[WiFi] Menghubungkan ke %s\\n",WIFI_SSID);
  WiFi.begin(WIFI_SSID,WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // dipanggil SETELAH begin(); membantu board C3 kecil yang sulit konek
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(250);
  bool connected=WiFi.status()==WL_CONNECTED;
  if(connected) Serial.printf("[WiFi] IP=%s RSSI=%d dBm\\n",WiFi.localIP().toString().c_str(),WiFi.RSSI());
  else Serial.printf("[WiFi] Gagal, status=%d\\n",(int)WiFi.status());
  return connected;
}

bool fetchWeather() {
  if (!connectWiFi()) return false;

  String url = "https://api.open-meteo.com/v1/forecast?latitude=" + String(LATITUDE, 4) +
               "&longitude=" + String(LONGITUDE, 4) +
               "&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,weather_code,wind_speed_10m"
               "&hourly=precipitation_probability"
               "&timezone=auto&forecast_days=1&wind_speed_unit=kmh";

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(10000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(client, url)) return false;

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("HTTP error: %d\n", code);
    http.end();
    return false;
  }
  String payload = http.getString();
  http.end();

  JsonDocument filter;
  filter["current"] = true;
  filter["hourly"]["precipitation_probability"] = true;

  JsonDocument doc;
  DeserializationError jsonError=deserializeJson(doc,payload,DeserializationOption::Filter(filter));
  if(jsonError){Serial.printf("[JSON] %s\\n",jsonError.c_str());return false;}

  JsonObject cur = doc["current"];
  if (cur.isNull()) return false;

  Weather n;
  n.temp  = cur["temperature_2m"] | 0.0f;
  n.feels = cur["apparent_temperature"] | 0.0f;
  n.hum   = cur["relative_humidity_2m"] | 0;
  n.wind  = cur["wind_speed_10m"] | 0.0f;
  n.code  = cur["weather_code"] | 0;
  n.isDay = (cur["is_day"] | 1) == 1;

  const char *ts = cur["time"] | "0000-00-00T00:00";   // "2026-12-04T13:15"
  strncpy(n.updated, ts + 11, 5);
  n.updated[5] = 0;
  int curHour = atoi(ts + 11);

  n.rainingNow = isRainCode(n.code);

  JsonArray hp = doc["hourly"]["precipitation_probability"];
  for (int h = curHour; h < (int)hp.size() && h < 24; h++) {
    int p = hp[h] | 0;
    if (p > n.maxProbLeft) n.maxProbLeft = p;
    if (n.nextRainHour < 0 && p >= RAIN_THRESHOLD) {
      n.nextRainHour = h;
      n.nextRainProb = p;
    }
  }
  n.valid = true;
  wx=n;
  Serial.printf("[Cuaca] OK %.1f C, RH %d%%, peluang hujan maks %d%%\\n",wx.temp,wx.hum,wx.maxProbLeft);
  return true;
}

// ===================== SETUP / LOOP =====================
uint32_t lastTry = 0, interval = 0;

void setup() {
  Serial.begin(115200);
  delay(1200);
  Serial.println();
  Serial.println("=== WEATHER STATION BOOT ===");
  Serial.printf("[BOOT] Reset reason: %d\\n", (int)esp_reset_reason());
  backlightBegin(BL_BRIGHTNESS);
  bool displayOk=gfx->begin();
  Serial.printf("[TFT] gfx->begin(): %s\\n",displayOk?"OK":"GAGAL");
  Serial.printf("[TFT] Resolusi: %d x %d\\n",gfx->width(),gfx->height());
  gfx->setUTF8Print(false);
  iconReady = icon->begin(GFX_SKIP_OUTPUT_BEGIN);   // layar sudah di-begin di atas
  gfx->fillScreen(0xF800); delay(150);
  gfx->fillScreen(0x07E0); delay(150);
  gfx->fillScreen(0x001F); delay(150);

  drawLoading("Menghubungkan WiFi...");
  online = connectWiFi();
  drawLoading(online ? "Mengambil data cuaca..." : "WiFi gagal, mencoba lagi...");

  online = fetchWeather();
  drawAll();
  lastTry = millis();
  interval = online ? REFRESH_MS : RETRY_MS;
}

void loop() {
  if (millis() - lastTry >= interval) {
    lastTry = millis();
    bool wasOnline = online;
    online = fetchWeather();
    interval = online ? REFRESH_MS : RETRY_MS;
    if (online || wasOnline) drawAll();   // saat tetap offline, layar tidak digambar ulang
  }
  static uint32_t lastFrame = 0;
  if (wx.valid && millis() - lastFrame >= FRAME_MS) {
    lastFrame = millis();
    drawWeatherIcon(wx.code, wx.isDay, ++frameNo);
  }
  delay(10);
}
