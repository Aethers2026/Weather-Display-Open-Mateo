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

// ===================== DATA TAMBAHAN =====================
// Satu baris = satu nilai. Urutan per grup: 9 item = 1 halaman (3 x 3).
struct Item { const char *key, *label, *unit; uint8_t dec; };

const Item CUR[] = {
  // Atmosfer
  {"dew_point_2m","TITIK EMBUN","C",1}, {"precipitation","CURAH HUJAN","mm",1}, {"rain","HUJAN","mm",1},
  {"showers","HUJAN LOKAL","mm",1}, {"cloud_cover","AWAN TOTAL","%",0}, {"visibility","JARAK PANDANG","m",0},
  {"pressure_msl","TEKANAN LAUT","hPa",0}, {"surface_pressure","TEKANAN DARAT","hPa",0}, {"cape","ENERGI BADAI","J/kg",0},
  // Awan, angin, matahari
  {"cloud_cover_low","AWAN RENDAH","%",0}, {"cloud_cover_mid","AWAN SEDANG","%",0}, {"cloud_cover_high","AWAN TINGGI","%",0},
  {"wind_direction_10m","ARAH ANGIN","der",0}, {"wind_gusts_10m","HEMBUSAN","km/j",0}, {"wind_speed_80m","ANGIN 80 m","km/j",0},
  {"wind_speed_120m","ANGIN 120 m","km/j",0}, {"shortwave_radiation","RADIASI","W/m2",0}, {"uv_index_clear_sky","UV TANPA AWAN","",1},
  // Tanah dan radiasi
  {"soil_temperature_0cm","SUHU TANAH 0","C",1}, {"soil_temperature_6cm","SUHU TANAH 6","C",1}, {"soil_moisture_0_to_1cm","AIR TANAH 0-1","m3",2},
  {"soil_moisture_3_to_9cm","AIR TANAH 3-9","m3",2}, {"evapotranspiration","EVAPOTRANS.","mm",2}, {"vapour_pressure_deficit","DEFISIT UAP","kPa",2},
  {"direct_radiation","RAD. LANGSUNG","W/m2",0}, {"diffuse_radiation","RAD. BAUR","W/m2",0}, {"freezing_level_height","TINGGI BEKU","m",0},
  // Ketinggian, tanah dalam, radiasi lain
  {"temperature_80m","SUHU 80 m","C",1}, {"temperature_120m","SUHU 120 m","C",1}, {"temperature_180m","SUHU 180 m","C",1},
  {"wind_speed_180m","ANGIN 180 m","km/j",0}, {"wind_direction_80m","ARAH 80 m","der",0}, {"wind_direction_120m","ARAH 120 m","der",0},
  {"wind_direction_180m","ARAH 180 m","der",0}, {"snowfall","SALJU","cm",1}, {"snow_depth","TEBAL SALJU","m",2},
  {"soil_temperature_18cm","SUHU TANAH 18","C",1}, {"soil_temperature_54cm","SUHU TANAH 54","C",1}, {"soil_moisture_1_to_3cm","AIR TANAH 1-3","m3",2},
  {"soil_moisture_9_to_27cm","AIR TANAH 9-27","m3",2}, {"soil_moisture_27_to_81cm","AIR TANAH 27-81","m3",2}, {"et0_fao_evapotranspiration","ET0 SEKARANG","mm",2},
  {"direct_normal_irradiance","RAD. NORMAL","W/m2",0}, {"global_tilted_irradiance","RAD. MIRING","W/m2",0}, {"terrestrial_radiation","RAD. ATM. ATAS","W/m2",0},
};
const Item DAY[] = {
  {"temperature_2m_max","SUHU MAKS","C",1}, {"temperature_2m_min","SUHU MIN","C",1}, {"temperature_2m_mean","SUHU RATA2","C",1},
  {"apparent_temperature_max","TERASA MAKS","C",1}, {"apparent_temperature_min","TERASA MIN","C",1}, {"precipitation_sum","TOTAL HUJAN","mm",1},
  {"precipitation_hours","JAM HUJAN","jam",0}, {"precipitation_probability_max","PELUANG MAKS","%",0}, {"uv_index_max","UV MAKS","",1},
  {"wind_speed_10m_max","ANGIN MAKS","km/j",0}, {"wind_gusts_10m_max","HEMBUS MAKS","km/j",0}, {"wind_direction_10m_dominant","ARAH DOMINAN","der",0},
  {"sunshine_duration","SINAR MATAHARI","dtk",0}, {"daylight_duration","PANJANG SIANG","dtk",0}, {"shortwave_radiation_sum","ENERGI SURYA","MJ",1},
  {"et0_fao_evapotranspiration","ET0","mm",1},
  {"apparent_temperature_mean","TERASA RATA2","C",1}, {"rain_sum","TOTAL HUJAN ASLI","mm",1}, {"showers_sum","HUJAN LOKAL","mm",1},
  {"snowfall_sum","TOTAL SALJU","cm",1}, {"precipitation_probability_mean","PELUANG RATA2","%",0}, {"precipitation_probability_min","PELUANG MIN","%",0},
  {"uv_index_clear_sky_max","UV CERAH MAKS","",1},
};
const Item SEA[] = {
  {"wave_height","TINGGI OMBAK","m",1}, {"wave_direction","ARAH OMBAK","der",0}, {"wave_period","PERIODE OMBAK","s",1},
  {"sea_surface_temperature","SUHU LAUT","C",1}, {"river_discharge","DEBIT SUNGAI","m3/s",1},
};
const Item LVL[] = {
  {"temperature","SUHU","C",1}, {"relative_humidity","KELEMBAPAN","%",0}, {"dew_point","TITIK EMBUN","C",1},
  {"cloud_cover","AWAN","%",0}, {"wind_speed","ANGIN","km/j",0}, {"wind_direction","ARAH ANGIN","der",0},
  {"geopotential_height","KETINGGIAN","m",0},
};
const int LEVELS[] = {1000,975,950,925,900,850,800,700,600,500,400,300,250,200,150,100,70,50,30};
const int N_SEA = sizeof(SEA) / sizeof(SEA[0]);
const int N_LVL = sizeof(LVL) / sizeof(LVL[0]);
const int N_LEVELS = sizeof(LEVELS) / sizeof(LEVELS[0]);
const Item AIR[] = {
  {"pm10","PM10","ug",0}, {"pm2_5","PM2.5","ug",0}, {"ozone","OZON","ug",0},
  {"carbon_monoxide","CO","ug",0}, {"nitrogen_dioxide","NO2","ug",0}, {"sulphur_dioxide","SO2","ug",0},
  {"dust","DEBU","ug",0}, {"aerosol_optical_depth","AEROSOL","",2}, {"european_aqi","AQI EROPA","",0},
};
const int N_CUR = sizeof(CUR) / sizeof(CUR[0]);
const int N_DAY = sizeof(DAY) / sizeof(DAY[0]);
const int N_AIR = sizeof(AIR) / sizeof(AIR[0]);

// ===================== DATA =====================
struct Weather {
  float cur[N_CUR], day[N_DAY], air[N_AIR];   // NAN = tidak tersedia
  float sea[N_SEA], lvl[N_LEVELS][N_LVL];
  char  sunrise[6] = "--:--", sunset[6] = "--:--";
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
  drawText(u8g2_font_helvB10_tf, COL_ACCENT, 12, 16, CITY_NAME);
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
const int CUR_PAGES = (N_CUR + 8) / 9, DAY_PAGES = (N_DAY + 8) / 9;
const int P_DAY = 2 + CUR_PAGES, P_AIR = P_DAY + DAY_PAGES, P_SUN = P_AIR + 1;
const int P_SEA = P_SUN + 1, P_LVL = P_SEA + 1;
const int PAGE_COUNT = P_LVL + N_LEVELS;

void drawCell(int i, const char *label, const char *value) {
  int x = 10 + (i % 3) * 136, y = 26 + (i / 3) * 39;
  gfx->fillRoundRect(x, y, 132, 36, 6, COL_CARD);
  drawText(u8g2_font_helvR08_tf, COL_GRAY, x + 8, y + 13, label);
  drawText(u8g2_font_helvB10_tf, COL_WHITE, x + 8, y + 30, value);
  delay(35);                                       // efek muncul berurutan
}
void formatValue(char *buf, size_t n, const Item &it, float v) {
  if (isnan(v)) snprintf(buf, n, "--");
  else if (strcmp(it.unit, "dtk") == 0) {          // detik -> jam:menit
    long m = (long)v / 60;
    snprintf(buf, n, "%ld j %02ld m", m / 60, m % 60);
  } else snprintf(buf, n, "%.*f %s", it.dec, v, it.unit);
}
void drawGrid(const Item *items, const float *val, int from, int total) {
  char buf[24];
  for (int i = 0; i < 9 && from + i < total; i++) {
    formatValue(buf, sizeof(buf), items[from + i], val[from + i]);
    drawCell(i, items[from + i].label, buf);
  }
}
// Urutan: saat ini, harian, udara, matahari, laut/sungai, lalu 1 halaman per level tekanan
void drawPageData(int p) {
  if (p < P_DAY)       drawGrid(CUR, wx.cur, (p - 2) * 9, N_CUR);
  else if (p < P_AIR)  drawGrid(DAY, wx.day, (p - P_DAY) * 9, N_DAY);
  else if (p == P_AIR) drawGrid(AIR, wx.air, 0, N_AIR);
  else if (p == P_SUN) {
    drawCell(0, "MATAHARI TERBIT", wx.sunrise);
    drawCell(1, "MATAHARI TERBENAM", wx.sunset);
  }
  else if (p == P_SEA) drawGrid(SEA, wx.sea, 0, N_SEA);
  else {
    int l = p - P_LVL;
    char buf[24];
    drawGrid(LVL, wx.lvl[l], 0, N_LVL);
    snprintf(buf, sizeof(buf), "%d hPa", LEVELS[l]);
    drawCell(N_LVL, "LEVEL TEKANAN", buf);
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
  } else if (p < P_DAY) {                          // kincir angin berputar
    for (int a = 0; a < 3; a++) {
      float q = a * 2.0944f + f * 0.35f;
      mini->drawLine(14, 10, 14 + 9 * cosf(q), 10 + 9 * sinf(q), COL_WIND);
    }
    mini->fillCircle(14, 10, 2, COL_WHITE);
  } else if (p < P_AIR) {                          // matahari berputar
    mini->fillCircle(14, 10, 4, COL_TEMP);
    for (int a = 0; a < 8; a++) {
      float q = a * 0.785398f + f * 0.1f;
      mini->drawLine(14 + 6 * cosf(q), 10 + 6 * sinf(q), 14 + 9 * cosf(q), 10 + 9 * sinf(q), COL_TEMP);
    }
  } else if (p == P_AIR) {                         // partikel udara melayang
    for (int i = 0; i < 5; i++)
      mini->fillCircle((f + i * 7) % 28, 10 + (int)(7 * sinf(f * 0.2f + i * 2)), 1 + i % 2, COL_WIND);
  } else if (p == P_SUN) {                         // matahari terbit
    int y = 18 - (f % 24) / 2;
    mini->fillCircle(14, y, 6, COL_TEMP);
    mini->fillRect(0, 15, 28, 5, COL_BG);
    mini->drawFastHLine(2, 15, 24, COL_GRAY);
  } else if (p == P_SEA) {                         // ombak bergerak
    for (int x = 0; x < 28; x++) {
      int y = (int)(3 * sinf((x + f * 2) * 0.4f));
      mini->drawFastVLine(x, 10 + y, 2, COL_HUM);
      mini->drawFastVLine(x, 16 + y, 2, COL_ACCENT);
    }
  } else {                                         // balon udara naik
    int y = 16 - (f % 32) / 3;
    mini->fillCircle(14, y - 2, 5, COL_RAIN);
    mini->drawLine(14, y + 3, 14, y + 7, COL_GRAY);
  }
  mini->flush();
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
  if (page == 1) { drawPageExtra(); return; }
  if (page >= 2) { drawPageData(page); return; }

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
               "&longitude=" + String(LONGITUDE, 4) + "&current=us_aqi," + joinKeys(AIR, N_AIR) + "&timezone=auto";
  JsonDocument doc;
  if (!getJson(url, doc)) return;                  // gagal: pakai nilai lama
  n.aqi  = doc["current"]["us_aqi"] | -1;
  n.pm25 = doc["current"]["pm2_5"] | 0.0f;
  for (int i = 0; i < N_AIR; i++) n.air[i] = doc["current"][AIR[i].key] | NAN;
}

void fetchSea(Weather &n) {
  String pos = "?latitude=" + String(LATITUDE, 4) + "&longitude=" + String(LONGITUDE, 4) + "&timezone=auto";
  JsonDocument doc;                                // 4 item pertama: laut
  if (getJson("https://marine-api.open-meteo.com/v1/marine" + pos +
              "&current=" + joinKeys(SEA, N_SEA - 1), doc))
    for (int i = 0; i < N_SEA - 1; i++) n.sea[i] = doc["current"][SEA[i].key] | NAN;
  JsonDocument flood;                              // item terakhir: debit sungai
  if (getJson("https://flood-api.open-meteo.com/v1/flood" + pos +
              "&daily=river_discharge&forecast_days=1", flood))
    n.sea[N_SEA - 1] = flood["daily"]["river_discharge"][0] | NAN;
}

String levelKey(int l, int i) {
  return String(LVL[i].key) + "_" + String(LEVELS[l]) + "hPa";
}
void fetchLevels(Weather &n) {
  String keys;
  keys.reserve(4096);
  for (int l = 0; l < N_LEVELS; l++)
    for (int i = 0; i < N_LVL; i++) { if (keys.length()) keys += ','; keys += levelKey(l, i); }
  JsonDocument doc;
  if (!getJson("https://api.open-meteo.com/v1/forecast?latitude=" + String(LATITUDE, 4) +
               "&longitude=" + String(LONGITUDE, 4) + "&current=" + keys + "&timezone=auto", doc)) return;
  for (int l = 0; l < N_LEVELS; l++)
    for (int i = 0; i < N_LVL; i++) n.lvl[l][i] = doc["current"][levelKey(l, i)] | NAN;
}

// n berisi data sebelumnya, diperbarui jika berhasil
bool fetchWeather(Weather &n) {
  if (!connectWiFi()) return false;

  String url = "https://api.open-meteo.com/v1/forecast?latitude=" + String(LATITUDE, 4) +
               "&longitude=" + String(LONGITUDE, 4) +
               "&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,weather_code,wind_speed_10m,uv_index," + joinKeys(CUR, N_CUR) +
               "&daily=sunrise,sunset," + joinKeys(DAY, N_DAY) +
               "&hourly=precipitation_probability"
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
  for (int i = 0; i < N_DAY; i++) n.day[i] = doc["daily"][DAY[i].key][0] | NAN;
  const char *rise = doc["daily"]["sunrise"][0] | "";   // "YYYY-MM-DDTHH:MM"
  const char *set  = doc["daily"]["sunset"][0] | "";
  if (strlen(rise) >= 16) strlcpy(n.sunrise, rise + 11, sizeof(n.sunrise));
  if (strlen(set)  >= 16) strlcpy(n.sunset,  set + 11,  sizeof(n.sunset));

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
    n.graph[n.graphCount++] = hp[h] | 0;

  // Jam NTP, zona waktu mengikuti lokasi
  configTime(doc["utc_offset_seconds"] | 25200L, 0, "pool.ntp.org", "time.google.com");
  fetchAir(n);
  fetchSea(n);
  fetchLevels(n);
  n.valid = true;
  Serial.printf("[Cuaca] OK %.1f C, RH %d%%, peluang hujan maks %d%%\n",n.temp,n.hum,n.maxProbLeft);
  return true;
}

// ===================== TASK JARINGAN =====================
void networkTask(void *) {
  static NetResult r;                              // static: hemat stack
  for (float &v : r.data.air) v = NAN;
  for (float &v : r.data.sea) v = NAN;
  for (auto &row : r.data.lvl) for (float &v : row) v = NAN;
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
  backlightBegin(BL_BRIGHTNESS);
  bool displayOk=gfx->begin();
  Serial.printf("[TFT] gfx->begin(): %s\n",displayOk?"OK":"GAGAL");
  Serial.printf("[TFT] Resolusi: %d x %d\n",gfx->width(),gfx->height());
  gfx->setUTF8Print(false);
  iconReady = icon->begin(GFX_SKIP_OUTPUT_BEGIN);   // layar sudah di-begin di atas
  miniReady = mini->begin(GFX_SKIP_OUTPUT_BEGIN);
  gfx->fillScreen(0xF800); delay(150);
  gfx->fillScreen(0x07E0); delay(150);
  gfx->fillScreen(0x001F); delay(150);

  drawLoading("Menghubungkan WiFi...");

  netQueue = xQueueCreate(1, sizeof(NetResult));
  xTaskCreate(networkTask, "net", 12288, nullptr, 1, nullptr);
}

void loop() {
  static NetResult r;
  static uint32_t lastFrame = 0, lastPage = 0, lastClock = 0;
  static char shown[32] = "";

  if (otaLoop()) return;

  if (xQueueReceive(netQueue, &r, 0) == pdTRUE) {
    bool redraw = r.ok || online || !wx.valid;     // tetap offline: tidak digambar ulang
    online = r.ok;
    if (r.ok) wx = r.data;
    if (redraw) drawAll();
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
