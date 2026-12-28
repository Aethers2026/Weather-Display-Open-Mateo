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
#include <time.h>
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
const uint32_t PAGE_MS    = 6UL * 1000UL;         // ganti halaman otomatis
const int      GRAPH_HOURS = 12;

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
// Jadwal brightness berdasarkan waktu lokal dari NTP/Open-Meteo (timezone=auto).
const uint8_t BL_DAY_BRIGHTNESS   = 120;           // 05:00-21:59
const uint8_t BL_NIGHT_BRIGHTNESS = 50;            // 22:00-04:59

void backlightSet(uint8_t duty) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcWrite(TFT_BL, duty);                         // API core 3.x: berbasis pin
#else
  ledcWrite(0, duty);                              // API core 2.x: berbasis channel
#endif
}

void updateAutoBrightness() {
  static int8_t lastBrightness = -1;
  struct tm t;
  if (!getLocalTime(&t, 0)) return;                // tunggu waktu NTP tersedia

  uint8_t target = (t.tm_hour >= 5 && t.tm_hour < 22)
                     ? BL_DAY_BRIGHTNESS
                     : BL_NIGHT_BRIGHTNESS;
  if (lastBrightness != (int8_t)target) {
    backlightSet(target);
    lastBrightness = target;
    Serial.printf("[BACKLIGHT] %02d:%02d -> brightness %u\n",
                  t.tm_hour, t.tm_min, target);
  }
}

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

// ===================== DATA TAMBAHAN =====================
// Satu baris = satu nilai. Urutan per grup: 9 item = 1 halaman (3 x 3).
struct Item { const char *key, *label, *unit; uint8_t dec; };

const Item CUR[] = {
  // Hujan, udara, tekanan
  {"dew_point_2m","RASA UDARA","C",1}, {"precipitation","TOTAL HUJAN","mm",1}, {"rain","HUJAN MERATA","mm",1},
  {"showers","HUJAN SESAAT","mm",1}, {"cloud_cover","LANGIT","%",0}, {"visibility","PANDANGAN","km",1},
  {"pressure_msl","TEKANAN UDARA","hPa",0}, {"surface_pressure","TEKANAN DI SINI","hPa",0}, {"cape","PELUANG BADAI","J/kg",0},
  // Awan, angin, matahari
  {"cloud_cover_low","AWAN RENDAH","%",0}, {"cloud_cover_mid","AWAN SEDANG","%",0}, {"cloud_cover_high","AWAN TINGGI","%",0},
  {"wind_direction_10m","ANGIN DARI","der",0}, {"wind_gusts_10m","ANGIN SESAAT","km/j",0}, {"wind_speed_80m","ANGIN DI 80 m","km/j",0},
  {"wind_speed_120m","ANGIN DI 120 m","km/j",0}, {"shortwave_radiation","SINAR MATAHARI","W/m2",0}, {"uv_index_clear_sky","UV JIKA CERAH","",1},
};
const int N_CUR = sizeof(CUR) / sizeof(CUR[0]);   // 2 halaman x 9

// ===================== DATA =====================
struct Weather {
  float cur[N_CUR];            // NAN = tidak tersedia
  bool  valid = false;
  float temp = 0, feels = 0, wind = 0;
  int   hum = 0, code = 0;
  bool  isDay = true;
  bool  rainingNow = false;
  int   nextRainHour = -1;   // jam hujan berikutnya (>= threshold), -1 = tidak ada
  int   nextRainProb = 0;
  int   maxProbLeft = 0;     // probabilitas tertinggi sisa hari ini
  char  updated[6] = "--:--";
  float uv = 0, pm25 = 0;
  int   aqi = -1;            // US AQI, -1 = belum ada data
  int   graphStart = 0, graphCount = 0;
  uint8_t graph[GRAPH_HOURS] = {0};
  float hr[4][GRAPH_HOURS];    // perkiraan per jam untuk halaman grafik
};
Weather wx;                  // hanya dipakai loop() (tampilan)
bool online = false;

struct NetResult { bool ok; Weather data; };
QueueHandle_t netQueue;      // task jaringan -> loop()
uint8_t page = 0;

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

#include "ota.h"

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

bool clockText(char *buf, size_t n) {
  struct tm t;
  if (!getLocalTime(&t, 0)) return false;          // 0 = jangan menunggu
  const char *hari[] = {"Min","Sen","Sel","Rab","Kam","Jum","Sab"};
  snprintf(buf, n, "%s %02d/%02d  %02d:%02d", hari[t.tm_wday],
           t.tm_mday, t.tm_mon + 1, t.tm_hour, t.tm_min);
  return true;
}

void drawHeader() {
  gfx->fillRect(0, 0, gfx->width(), 22, COL_BG);
  //drawText(u8g2_font_helvB10_tf, COL_ACCENT, 12, 16, CITY_NAME);
  char buf[32];
  if (clockText(buf, sizeof(buf)))
    drawTextCenter(u8g2_font_helvB10_tf, COL_WHITE, 210, 16, buf);
  snprintf(buf, sizeof(buf), "Update %s", wx.updated);
  drawTextRight(u8g2_font_helvR08_tf, COL_GRAY, 396, 15, buf);
  gfx->fillCircle(408, 11, 3, online ? COL_OK : COL_ERR);   // status koneksi
  gfx->drawFastHLine(10, 22, 400, COL_CARD);
}

// ===================== HALAMAN 2: UV, UDARA, GRAFIK HUJAN =====================
const char* uvDesc(float u) {
  if (u < 3) return "Rendah";
  if (u < 6) return "Sedang";
  if (u < 8) return "Tinggi";
  if (u < 11) return "Sgt tinggi";
  return "Ekstrem";
}
const char* aqiDesc(int a) {
  if (a < 0) return "Tidak ada";
  if (a <= 50) return "Baik";
  if (a <= 100) return "Sedang";
  if (a <= 150) return "Sensitif";
  if (a <= 200) return "Tdk sehat";
  if (a <= 300) return "Sgt buruk";
  return "Berbahaya";
}
void drawStat(int y, uint16_t col, const char *label, const char *value, const char *desc) {
  gfx->fillRoundRect(10, y, 150, 52, 8, COL_CARD);
  gfx->fillRoundRect(10, y + 8, 3, 36, 1, col);
  drawText(u8g2_font_helvR08_tf, COL_GRAY, 20, y + 14, label);
  drawText(u8g2_font_helvB18_tf, COL_WHITE, 20, y + 42, value);
  drawTextRight(u8g2_font_helvR10_tf, col, 152, y + 42, desc);
}
void drawPageExtra() {
  char buf[32], label[32];
  snprintf(buf, sizeof(buf), "%.1f", wx.uv);
  drawStat(28, COL_TEMP, "INDEKS UV", buf, uvDesc(wx.uv));

  if (wx.aqi >= 0) {
    snprintf(buf, sizeof(buf), "%d", wx.aqi);
    snprintf(label, sizeof(label), "AQI  |  PM2.5: %.0f", wx.pm25);
  } else {
    snprintf(buf, sizeof(buf), "--");
    snprintf(label, sizeof(label), "AQI");
  }
  drawStat(84, COL_WIND, label, buf, aqiDesc(wx.aqi));

  drawText(u8g2_font_helvR08_tf, COL_GRAY, 172, 36, "PELUANG HUJAN 12 JAM (%)");
  const int base = 122, maxH = 68;
  for (int step = 1; step <= 8; step++) {          // animasi batang tumbuh
    for (int i = 0; i < wx.graphCount; i++) {
      int p = wx.graph[i];
      int h = max(2, p * maxH / 100 * step / 8);
      gfx->fillRect(174 + i * 20, base - h, 14, h, p >= RAIN_THRESHOLD ? COL_RAIN : COL_HUM);
    }
    delay(30);
  }
  for (int i = 0; i < wx.graphCount; i++) {
    int x = 174 + i * 20, p = wx.graph[i];
    int h = max(2, p * maxH / 100);
    snprintf(buf, sizeof(buf), "%d", p);
    drawTextCenter(u8g2_font_helvR08_tf, COL_WHITE, x + 7, base - h - 3, buf);
    snprintf(buf, sizeof(buf), "%02d", (wx.graphStart + i) % 24);
    drawTextCenter(u8g2_font_helvR08_tf, COL_GRAY, x + 7, 136, buf);
  }
}

// ===================== HALAMAN DATA (GRID 3 x 3) =====================
const int PAGE_COUNT = 7;      // utama, UV+hujan, 4 grafik, 1 halaman kotak

// Terjemahkan angka jadi kata sehari-hari (batasnya perkiraan kasar).
// nullptr = tidak ada istilah yang pas, tampilkan angkanya saja.
const char* describe(const char *key, float v) {
  String k(key);
  if (k == "dew_point_2m")
    return v < 18 ? "Nyaman" : v < 22 ? "Agak lembap" : v < 25 ? "Gerah" : "Sangat gerah";
  if (k == "precipitation" || k == "rain" || k == "showers")
    return v < 0.05f ? "Tidak ada" : v < 0.7f ? "Ringan" : v < 2 ? "Sedang" : "Lebat";
  if (k.startsWith("cloud_cover"))
    return v < 10 ? "Bersih" : v < 40 ? "Sedikit" : v < 70 ? "Sebagian" : v < 90 ? "Banyak" : "Tertutup";
  if (k == "visibility")
    return v >= 10000 ? "Jelas" : v >= 5000 ? "Cukup jelas" : v >= 1000 ? "Agak buram" : "Buram";
  if (k == "pressure_msl")
    return v < 1008 ? "Rendah" : v <= 1015 ? "Normal" : "Tinggi";
  if (k == "cape")
    return v < 1000 ? "Kecil" : v < 2500 ? "Sedang" : "Besar";
  if (k == "wind_direction_10m") {
    static const char *arah[] = {"Utara","Timur Laut","Timur","Tenggara",
                                 "Selatan","Barat Daya","Barat","Barat Laut"};
    return arah[(int)((v + 22.5f) / 45) % 8];
  }
  if (k.startsWith("wind_"))
    return v < 6 ? "Tenang" : v < 20 ? "Sepoi-sepoi" : v < 39 ? "Sedang" : v < 62 ? "Kencang" : "Bahaya";
  if (k == "shortwave_radiation")
    return v < 10 ? "Tidak ada" : v < 200 ? "Lemah" : v < 500 ? "Sedang" : v < 800 ? "Terik" : "Menyengat";
  if (k == "uv_index_clear_sky") return uvDesc(v);
  return nullptr;
}

// Kata besar di kiri, angka aslinya kecil di kanan
void drawCell(int i, const char *label, const char *value, const char *num) {
  int x = 10 + (i % 3) * 136, y = 26 + (i / 3) * 39;
  gfx->fillRoundRect(x, y, 132, 36, 6, COL_CARD);
  drawText(u8g2_font_helvR08_tf, COL_GRAY, x + 8, y + 13, label);
  drawText(u8g2_font_helvB10_tf, COL_WHITE, x + 8, y + 30, value);
  if (num) drawTextRight(u8g2_font_helvR08_tf, COL_GRAY, x + 126, y + 30, num);
  delay(35);                                       // efek muncul berurutan
}
// Siapkan kata + angka untuk satu data
void formatItem(int idx, char *num, size_t n, const char **word) {
  const Item &it = CUR[idx];
  float v = wx.cur[idx];
  *word = nullptr;
  if (isnan(v)) { snprintf(num, n, "--"); return; }
  float shown = strcmp(it.key, "visibility") == 0 ? v / 1000 : v;   // meter -> km
  if (strcmp(it.key, "wind_direction_10m") == 0) snprintf(num, n, "%.0f der", v);
  else snprintf(num, n, "%.*f %s", it.dec, shown, it.unit);
  *word = describe(it.key, v);
}

// ===================== HALAMAN GRAFIK: 2 KOTAK + PERKIRAAN 12 JAM =====================
struct Chart {
  const char *key, *title;
  float minTop, div;           // skala minimal, pembagi angka di atas batang
  uint8_t dec, boxA, boxB;     // desimal, indeks CUR untuk 2 kotak
};
const Chart CHART[4] = {
  {"precipitation",  "CURAH HUJAN 12 JAM (mm)",        2,    1,   1, 2,  3},
  {"cloud_cover",    "AWAN TOTAL 12 JAM (%)",          100,  1,   0, 5,  16},
  {"wind_gusts_10m", "ANGIN SESAAT 12 JAM (km/j)",     20,   1,   0, 12, 17},
  {"cape",           "PELUANG BADAI 12 JAM (x100 J/kg)", 1000, 100, 0, 6,  7},
};

void drawBox(int y, int idx) {
  char num[24];
  const char *word;
  formatItem(idx, num, sizeof(num), &word);
  gfx->fillRoundRect(10, y, 150, 52, 8, COL_CARD);
  drawText(u8g2_font_helvR08_tf, COL_GRAY, 20, y + 13, CUR[idx].label);
  drawText(u8g2_font_helvB14_tf, COL_WHITE, 20, y + 33, word ? word : num);
  if (word) drawText(u8g2_font_helvR08_tf, COL_GRAY, 20, y + 47, num);
}

void drawPageChart(int c) {
  const Chart &ch = CHART[c];
  drawBox(28, ch.boxA);
  drawBox(84, ch.boxB);
  drawText(u8g2_font_helvR08_tf, COL_GRAY, 172, 36, ch.title);
  float top = ch.minTop;
  for (int i = 0; i < wx.graphCount; i++)
    if (!isnan(wx.hr[c][i]) && wx.hr[c][i] > top) top = wx.hr[c][i];
  const int base = 122, maxH = 68;
  char buf[16];
  for (int i = 0; i < wx.graphCount; i++) {
    int x = 174 + i * 20;
    float v = wx.hr[c][i];
    int h = isnan(v) ? 2 : max(2, (int)(v * maxH / top));
    gfx->fillRect(x, base - h, 14, h, COL_HUM);
    if (isnan(v)) snprintf(buf, sizeof(buf), "-");
    else snprintf(buf, sizeof(buf), "%.*f", (v > 0 ? ch.dec : 0), v / ch.div);
    drawTextCenter(u8g2_font_helvR08_tf, COL_WHITE, x + 7, base - h - 3, buf);
    snprintf(buf, sizeof(buf), "%02d", (wx.graphStart + i) % 24);
    drawTextCenter(u8g2_font_helvR08_tf, COL_GRAY, x + 7, 136, buf);
    delay(30);
  }
}

// Data yang tidak punya halaman grafik
void drawPageData() {
  static const uint8_t SISA[] = {0, 9, 10, 11, 14, 15};
  for (int i = 0; i < 6; i++) {
    char num[24];
    const char *word;
    formatItem(SISA[i], num, sizeof(num), &word);
    drawCell(i, CUR[SISA[i]].label, word ? word : num, word ? num : nullptr);
  }
}

// ===================== ANIMASI HEADER =====================
Arduino_Canvas *mini = new Arduino_Canvas(28, 20, gfx, 100, 1);
bool miniReady = false;

void drawMiniIcon(int p, uint32_t f) {
  if (!miniReady || p == 0) return;                // halaman 1 sudah punya ikon besar
  mini->fillScreen(COL_BG);
  if (p == 1) {                                    // tetes hujan jatuh
    for (int i = 0; i < 3; i++) {
      int y = (f * 2 + i * 6) % 16;
      mini->drawLine(8 + i * 7, y, 6 + i * 7, y + 4, COL_HUM);
    }
  } else {                                         // kincir angin berputar
    for (int a = 0; a < 3; a++) {
      float q = a * 2.0944f + f * 0.35f;
      mini->drawLine(14, 10, 14 + 9 * cosf(q), 10 + 9 * sinf(q), COL_WIND);
    }
    mini->fillCircle(14, 10, 2, COL_WHITE);
  }
  mini->flush();
}

// ===================== BOOT =====================
const char *bootMsg = nullptr;                     // pesan gagal

// Matahari terbit, awan datang, lalu hujan. Memakai canvas ikon (hemat RAM).
void bootArt(uint32_t f) {
  if (!iconReady) return;
  icon->fillScreen(COL_BG);
  int sy = max(26, 70 - (int)f * 3);
  icon->fillCircle(32, sy, 13, COL_TEMP);
  for (int a = 0; a < 8; a++) {
    float q = a * 0.785398f + f * 0.08f;
    icon->drawLine(32 + 17 * cosf(q), sy + 17 * sinf(q), 32 + 23 * cosf(q), sy + 23 * sinf(q), COL_TEMP);
  }
  int cx = min(44, -30 + (int)f * 4);
  drawCloud(cx, 40, COL_GRAY);
  if (f > 20)
    for (int i = 0; i < 3; i++) {
      int y = 55 + (f * 2 + i * 5) % 12;
      icon->drawLine(cx - 8 + i * 11, y, cx - 11 + i * 11, y + 5, COL_HUM);
    }
  gfx->draw16bitRGBBitmap(170, 2, icon->getFramebuffer(), ICON_W, ICON_H);
}

// Rintik di kiri & kanan layar
void bootRain(uint32_t f) {
  static const int16_t X[] = {18, 44, 71, 98, 322, 351, 379, 404};
  for (int i = 0; i < 8; i++) {
    int now = (f * 6 + i * 47) % 134, old = ((f - 1) * 6 + i * 47) % 134;
    gfx->drawLine(X[i], old, X[i] - 2, old + 7, COL_BG);
    gfx->drawLine(X[i], now, X[i] - 2, now + 7, COL_CARD);
  }
}

void bootFrame(uint32_t f) {
  bootArt(f);
  bootRain(f);
  static char last[40] = "";
  char buf[40];
  const char *msg = bootMsg ? bootMsg :
                    WiFi.status() == WL_CONNECTED ? "Mengambil data cuaca" : "Menghubungkan WiFi";
  snprintf(buf, sizeof(buf), "%s%.*s", msg, (int)(f / 4 % 4), "...");
  if (f == 1 || strcmp(buf, last) != 0) {
    strcpy(last, buf);
    gfx->fillRect(110, 100, 200, 16, COL_BG);
    drawTextCenter(u8g2_font_helvR08_tf, bootMsg ? COL_ERR : COL_GRAY, 210, 112, buf);
  }
  int p = f * 6 % 240;                             // batang bolak-balik
  if (p > 120) p = 240 - p;
  gfx->fillRect(132, 126, 156, 2, COL_CARD);
  gfx->fillRect(132 + p, 126, 36, 2, COL_ACCENT);
}

void bootIntro() {
  gfx->fillScreen(COL_BG);
  const char *title = "WEATHER STATION";
  gfx->setFont(u8g2_font_helvB10_tf);
  int x = 210 - textW(title) / 2;
  char part[20];
  for (int i = 1; i <= (int)strlen(title); i++) {  // judul muncul per huruf
    strlcpy(part, title, i + 1);
    drawText(u8g2_font_helvB10_tf, COL_ACCENT, x, 94, part);
    bootArt(i);
    delay(70);
  }
}

void drawAll() {
  gfx->fillScreen(COL_BG);
  drawHeader();
  if (page == 1) { drawPageExtra(); return; }
  if (page >= 2 && page <= 5) { drawPageChart(page - 2); return; }
  if (page == 6) { drawPageData(); return; }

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
    snprintf(buf, sizeof(buf), "Jam %02d.00 (%d%%)", wx.nextRainHour, wx.nextRainProb);
  else
    snprintf(buf, sizeof(buf), "Kecil (%d%%)", wx.maxProbLeft);
  drawTile(tx, 104, tw, th, COL_RAIN, 2, "PERKIRAAN HUJAN", buf);
}

// ===================== JARINGAN =====================
bool connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  Serial.printf("[WiFi] Menghubungkan ke %s\n",WIFI_SSID);
  WiFi.begin(WIFI_SSID,WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // dipanggil SETELAH begin(); membantu board C3 kecil yang sulit konek
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(250);
  bool connected=WiFi.status()==WL_CONNECTED;
  if(connected) Serial.printf("[WiFi] IP=%s RSSI=%d dBm\n",WiFi.localIP().toString().c_str(),WiFi.RSSI());
  else Serial.printf("[WiFi] Gagal, status=%d\n",(int)WiFi.status());
  return connected;
}

bool getJson(const String &url, JsonDocument &doc) {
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
  DeserializationError err = deserializeJson(doc, payload);
  if (err) Serial.printf("[JSON] %s\n", err.c_str());
  return !err;
}

String joinKeys(const Item *items, int n) {
  String s;
  for (int i = 0; i < n; i++) { if (i) s += ','; s += items[i].key; }
  return s;
}

void fetchAir(Weather &n) {
  String url = "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=" + String(LATITUDE, 4) +
               "&longitude=" + String(LONGITUDE, 4) + "&current=us_aqi,pm2_5&timezone=auto";
  JsonDocument doc;
  if (!getJson(url, doc)) return;                  // gagal: pakai nilai lama
  n.aqi  = doc["current"]["us_aqi"] | -1;
  n.pm25 = doc["current"]["pm2_5"] | 0.0f;
}

// n berisi data sebelumnya, diperbarui jika berhasil
bool fetchWeather(Weather &n) {
  if (!connectWiFi()) return false;

  String url = "https://api.open-meteo.com/v1/forecast?latitude=" + String(LATITUDE, 4) +
               "&longitude=" + String(LONGITUDE, 4) +
               "&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,weather_code,wind_speed_10m,uv_index," + joinKeys(CUR, N_CUR) +
               "&hourly=precipitation_probability,precipitation,cloud_cover,wind_gusts_10m,cape"
               "&timezone=auto&forecast_days=2&wind_speed_unit=kmh";

  JsonDocument doc;
  if (!getJson(url, doc)) return false;

  JsonObject cur = doc["current"];
  if (cur.isNull()) return false;

  n.maxProbLeft = 0;
  n.nextRainHour = -1;
  n.nextRainProb = 0;
  n.uv    = cur["uv_index"] | 0.0f;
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

  for (int i = 0; i < N_CUR; i++) n.cur[i] = cur[CUR[i].key] | NAN;
  JsonArray hp = doc["hourly"]["precipitation_probability"];
  for (int h = curHour; h < (int)hp.size() && h < 24; h++) {
    int p = hp[h] | 0;
    if (p > n.maxProbLeft) n.maxProbLeft = p;
    if (n.nextRainHour < 0 && p >= RAIN_THRESHOLD) {
      n.nextRainHour = h;
      n.nextRainProb = p;
    }
  }
  n.graphStart = curHour;
  n.graphCount = 0;
  for (int h = curHour; h < (int)hp.size() && n.graphCount < GRAPH_HOURS; h++)
  {
    for (int c = 0; c < 4; c++)
      n.hr[c][n.graphCount] = doc["hourly"][CHART[c].key][h] | NAN;
    n.graph[n.graphCount++] = hp[h] | 0;
  }

  // Jam NTP, zona waktu mengikuti lokasi
  configTime(doc["utc_offset_seconds"] | 25200L, 0, "pool.ntp.org", "time.google.com");
  fetchAir(n);
  n.valid = true;
  Serial.printf("[Cuaca] OK %.1f C, RH %d%%, peluang hujan maks %d%%\n",n.temp,n.hum,n.maxProbLeft);
  return true;
}

// ===================== TASK JARINGAN =====================
void networkTask(void *) {
  static NetResult r;                              // static: hemat stack
  for (;;) {
    r.ok = fetchWeather(r.data);
    xQueueOverwrite(netQueue, &r);
    checkUpdate();
    uint32_t t0 = millis(), tunggu = r.ok ? REFRESH_MS : RETRY_MS;
    while (otaState != OTA_NONE || millis() - t0 < tunggu) {
      if (otaState == OTA_RUN) runUpdate();
      vTaskDelay(pdMS_TO_TICKS(100));
    }
  }
}

// ===================== SETUP / LOOP =====================
void setup() {
  Serial.begin(115200);
  delay(1200);
  Serial.println();
  Serial.println("=== WEATHER STATION BOOT ===");
  Serial.printf("[BOOT] Reset reason: %d\n", (int)esp_reset_reason());
  pinMode(BOOT_PIN, INPUT_PULLUP);
  backlightBegin(BL_NIGHT_BRIGHTNESS); // tingkat aman sementara sebelum waktu NTP tersedia
  bool displayOk=gfx->begin();
  Serial.printf("[TFT] gfx->begin(): %s\n",displayOk?"OK":"GAGAL");
  Serial.printf("[TFT] Resolusi: %d x %d\n",gfx->width(),gfx->height());
  gfx->setUTF8Print(false);
  iconReady = icon->begin(GFX_SKIP_OUTPUT_BEGIN);   // layar sudah di-begin di atas
  miniReady = mini->begin(GFX_SKIP_OUTPUT_BEGIN);
  bootIntro();
  frameNo = 15;        // lanjutkan animasi, jangan ulang dari awal

  netQueue = xQueueCreate(1, sizeof(NetResult));
  xTaskCreate(networkTask, "net", 12288, nullptr, 1, nullptr);
}

void loop() {
  static NetResult r;
  static uint32_t lastFrame = 0, lastPage = 0, lastClock = 0;
  static char shown[32] = "";

  if (otaLoop()) return;

  // Periksa berkala; perubahan PWM hanya dikirim saat berpindah jadwal.
  static uint32_t lastBrightnessCheck = 0;
  if (millis() - lastBrightnessCheck >= 1000) {
    lastBrightnessCheck = millis();
    updateAutoBrightness();
  }

  if (xQueueReceive(netQueue, &r, 0) == pdTRUE) {
    bool redraw = r.ok || (online && wx.valid);    // tetap offline: tidak digambar ulang
    if (r.ok && !wx.valid) lastPage = millis();
    online = r.ok;
    if (r.ok) wx = r.data;
    else if (!wx.valid) bootMsg = "Gagal, mencoba lagi";
    if (redraw) drawAll();
  }
  if (!wx.valid && millis() - lastFrame >= FRAME_MS) {
    lastFrame = millis();
    bootFrame(++frameNo);
  }
  if (wx.valid && millis() - lastPage >= PAGE_MS) {
    lastPage = millis();
    static uint8_t nx = 1; if (page) page = 0; else { page = nx; nx = nx % (PAGE_COUNT - 1) + 1; }
    drawAll();
  }
  if (millis() - lastClock >= 1000) {              // header hanya saat menit berubah
    lastClock = millis();
    char now[32];
    if (wx.valid && clockText(now, sizeof(now)) && strcmp(now, shown) != 0) {
      strcpy(shown, now);
      drawHeader();
      drawMiniIcon(page, frameNo);
    }
  }
  if (wx.valid && millis() - lastFrame >= FRAME_MS) {
    lastFrame = millis();
    frameNo++;
    if (page == 0) drawWeatherIcon(wx.code, wx.isDay, frameNo);
    drawMiniIcon(page, frameNo);
    int w = min((uint32_t)400, (uint32_t)((millis() - lastPage) * 400 / PAGE_MS));
    gfx->fillRect(10, 23, w, 2, COL_ACCENT);       // progres menuju halaman berikutnya
  }
  delay(10);
}
