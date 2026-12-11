/*
 * Weather Station - ESP32-C3 + TFT 142x420 (landscape 420x142)
 * Data cuaca: Open-Meteo, tidak memerlukan API key.
 * Pin dan panel mengikuti sketch sumber yang diberikan.
 */
#include <Arduino_GFX_Library.h>
#include <U8g2lib.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <math.h>
#include "config.h"

#ifndef WIFI_SSID
#define WIFI_SSID "GANTI_NAMA_WIFI"
#endif
#ifndef WIFI_PASS
#define WIFI_PASS "GANTI_PASSWORD_WIFI"
#endif
#ifndef CITY_NAME
#define CITY_NAME "PADANG"
#endif
#ifndef LATITUDE
#define LATITUDE -0.9471
#endif
#ifndef LONGITUDE
#define LONGITUDE 100.4172
#endif

#define TFT_CS 7
#define TFT_DC 10
#define TFT_RST 8
#define TFT_SCK 4
#define TFT_MOSI 6
#define TFT_BL 3
#define PANEL_W 142
#define PANEL_H 420
#define ROTATION 1
#define BL_FREQ 5000
#define BL_RES 8

Arduino_DataBus *bus = new Arduino_HWSPI(TFT_DC, TFT_CS, TFT_SCK, TFT_MOSI, GFX_NOT_DEFINED);
Arduino_GFX *gfx = new Arduino_NV3007(bus, TFT_RST, ROTATION, true, PANEL_W, PANEL_H, 0, 0, 0, 0);

const uint16_t BG = 0x08A4, CARD = 0x194A, WHITE = 0xEF7D;
const uint16_t GRAY = 0x841B, BLUE = 0x5D7F, ORANGE = 0xFD52;
const uint16_t GREEN = 0x4E79, RED = 0xF2A8, TEAL = 0x6E7A;

struct Weather {
  bool valid = false;
  float temp = 0, feels = 0, wind = 0;
  int humidity = 0, code = 0, rain = 0;
  bool day = true;
  char updated[6] = "--:--";
} wx;

bool online = false;
uint32_t lastUpdate = 0;
const uint32_t REFRESH_MS = 10UL * 60UL * 1000UL;
const uint32_t RETRY_MS = 30UL * 1000UL;

void backlightBegin(uint8_t duty) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(TFT_BL, BL_FREQ, BL_RES);
  ledcWrite(TFT_BL, duty);
#else
  ledcSetup(0, BL_FREQ, BL_RES);
  ledcAttachPin(TFT_BL, 0);
  ledcWrite(0, duty);
#endif
}

int textWidth(const char *s) {
  int16_t x, y; uint16_t w, h;
  gfx->getTextBounds(s, 0, 0, &x, &y, &w, &h);
  return (int)w;
}
void text(const uint8_t *font, uint16_t color, int x, int y, const char *s) {
  gfx->setFont(font); gfx->setTextColor(color); gfx->setCursor(x, y); gfx->print(s);
}
void centered(const uint8_t *font, uint16_t color, int cx, int y, const char *s) {
  gfx->setFont(font); text(font, color, max(2, cx - textWidth(s) / 2), y, s);
}
const char *description(int c) {
  if (c == 0) return "Cerah";
  if (c == 1) return "Cerah berawan";
  if (c == 2) return "Berawan sebagian";
  if (c == 3) return "Berawan";
  if (c == 45 || c == 48) return "Berkabut";
  if (c >= 51 && c <= 57) return "Gerimis";
  if (c == 61 || c == 80) return "Hujan ringan";
  if (c == 63 || c == 81) return "Hujan sedang";
  if (c == 65 || c == 82 || c == 66 || c == 67) return "Hujan lebat";
  if (c >= 71 && c <= 77) return "Salju";
  if (c == 95 || c == 96 || c == 99) return "Badai petir";
  return "Tidak diketahui";
}
void drawWeatherSymbol(int x, int y, int code) {
  uint16_t c = (code == 0 || code == 1) ? ORANGE : BLUE;
  if (code == 0) {
    gfx->drawCircle(x, y, 17, c); gfx->fillCircle(x, y, 11, c);
    for (int a=0; a<8; ++a) {
      float r=a*0.785398f;
      gfx->drawLine(x+22*cosf(r),y+22*sinf(r),x+29*cosf(r),y+29*sinf(r),c);
    }
  } else {
    gfx->fillCircle(x-9,y,12,GRAY); gfx->fillCircle(x+5,y-7,16,GRAY);
    gfx->fillCircle(x+19,y+1,11,GRAY); gfx->fillRoundRect(x-20,y,49,12,5,GRAY);
    if ((code>=51 && code<=67) || (code>=80 && code<=82) || code>=95)
      for (int i=0;i<3;i++) gfx->drawLine(x-12+i*14,y+15,x-17+i*14,y+25,BLUE);
  }
}
void drawTile(int x, int y, uint16_t accent, const char *label, const char *value) {
  gfx->fillRoundRect(x,y,156,34,7,CARD);
  gfx->fillRoundRect(x+5,y+7,3,20,1,accent);
  text(u8g2_font_helvR08_tf,GRAY,x+15,y+14,label);
  text(u8g2_font_helvB10_tf,WHITE,x+15,y+29,value);
}
void drawScreen() {
  gfx->fillScreen(BG);
  text(u8g2_font_helvB10_tf,BLUE,12,16,CITY_NAME);
  char b[32]; snprintf(b,sizeof(b),"Update %s",wx.updated);
  gfx->setFont(u8g2_font_helvR08_tf);
  text(u8g2_font_helvR08_tf,GRAY,396-textWidth(b),15,b);
  gfx->fillCircle(408,11,3,online?GREEN:RED);
  gfx->drawFastHLine(10,22,400,CARD);
  if (!wx.valid) { centered(u8g2_font_helvB10_tf,RED,210,80,"Data belum tersedia"); return; }

  drawWeatherSymbol(50,66,wx.code);
  centered(u8g2_font_helvB10_tf,WHITE,50,126,description(wx.code));
  text(u8g2_font_helvR08_tf,GRAY,112,40,"SUHU SAAT INI");
  snprintf(b,sizeof(b),"%.0f",wx.temp);
  text(u8g2_font_logisoso42_tn,ORANGE,112,91,b);
  int w=textWidth(b);
  gfx->drawCircle(117+w,55,4,ORANGE);
  text(u8g2_font_helvB18_tf,ORANGE,125+w,68,"C");
  snprintf(b,sizeof(b),"Terasa %.0f C",wx.feels);
  text(u8g2_font_helvR10_tf,WHITE,112,118,b);

  gfx->drawFastVLine(248,30,104,CARD);
  snprintf(b,sizeof(b),"%d %%",wx.humidity); drawTile(256,28,BLUE,"KELEMBAPAN",b);
  snprintf(b,sizeof(b),"%.0f km/j",wx.wind); drawTile(256,66,TEAL,"KECEPATAN ANGIN",b);
  snprintf(b,sizeof(b),"%d %%",wx.rain); drawTile(256,104,0xB5BF,"POTENSI HUJAN",b);
}
bool connectWiFi() {
  if (WiFi.status()==WL_CONNECTED) return true;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  Serial.printf("[WiFi] Mulai koneksi ke SSID: %s\\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID,WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  uint32_t start=millis(), lastLog=0;
  while(WiFi.status()!=WL_CONNECTED && millis()-start<20000) {
    if(millis()-lastLog>=2000) {
      lastLog=millis();
      Serial.printf("[WiFi] Menunggu... status=%d\\n", (int)WiFi.status());
    }
    delay(100);
  }
  bool ok=WiFi.status()==WL_CONNECTED;
  if(ok) Serial.printf("[WiFi] Terhubung, IP=%s RSSI=%d dBm\\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  else Serial.printf("[WiFi] GAGAL, status=%d\\n", (int)WiFi.status());
  return ok;
}
bool fetchWeather() {
  Serial.println("[Cuaca] Memulai pengambilan data...");
  if(!connectWiFi()) return false;
  String url="https://api.open-meteo.com/v1/forecast?latitude="+String(LATITUDE,4)+
    "&longitude="+String(LONGITUDE,4)+
    "&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,weather_code,wind_speed_10m"+
    "&hourly=precipitation_probability&forecast_days=1&timezone=auto&wind_speed_unit=kmh";
  WiFiClientSecure client; client.setInsecure();
  HTTPClient http; http.setConnectTimeout(8000); http.setTimeout(10000);
  if(!http.begin(client,url)) { Serial.println("[HTTP] http.begin gagal"); return false; }
  int status=http.GET();
  if(status!=HTTP_CODE_OK){ Serial.printf("HTTP error: %d\n",status); http.end(); return false; }
  String payload=http.getString(); http.end();
  JsonDocument doc;
  DeserializationError jsonErr=deserializeJson(doc,payload);
  if(jsonErr) { Serial.printf("[JSON] Gagal parse: %s\\n", jsonErr.c_str()); return false; }
  JsonObject cur=doc["current"];
  if(cur.isNull()) return false;
  Weather next;
  next.temp=cur["temperature_2m"]|0.0f;
  next.feels=cur["apparent_temperature"]|0.0f;
  next.humidity=cur["relative_humidity_2m"]|0;
  next.wind=cur["wind_speed_10m"]|0.0f;
  next.code=cur["weather_code"]|0;
  next.day=(cur["is_day"]|1)==1;
  const char *stamp=cur["time"]|"0000-00-00T00:00";
  strncpy(next.updated,stamp+11,5); next.updated[5]='\0';
  JsonArray probs=doc["hourly"]["precipitation_probability"];
  int currentHour=atoi(stamp+11), best=0;
  for(int i=0;i<probs.size();i++) {
    const char *ht=doc["hourly"]["time"][i]|"";
    if(strlen(ht)>=13 && atoi(ht+11)>=currentHour) {
      int p=probs[i]|0; if(p>best) best=p;
    }
  }
  next.rain=best; next.valid=true; wx=next;
  return true;
}
void showStartupScreen() {
  // Tes panel tiga warna: memastikan inisialisasi TFT berjalan sebelum Wi-Fi.
  gfx->fillScreen(0xF800); delay(180);
  gfx->fillScreen(0x07E0); delay(180);
  gfx->fillScreen(0x001F); delay(180);
  gfx->fillScreen(BG);
  centered(u8g2_font_helvB10_tf,BLUE,210,60,"WEATHER STATION");
  centered(u8g2_font_helvR08_tf,GRAY,210,84,"Memulai ESP32-C3...");
}
void setup() {
  Serial.begin(115200);
  delay(1200);
  Serial.println();
  Serial.println("=== WEATHER STATION BOOT ===");
  Serial.printf("[BOOT] Reset reason: %d\\n", (int)esp_reset_reason());
  backlightBegin(220);
  bool displayOk=gfx->begin();
  Serial.printf("[TFT] gfx->begin(): %s\\n", displayOk ? "OK" : "GAGAL");
  Serial.printf("[TFT] Ukuran logis: %d x %d\\n", gfx->width(), gfx->height());
  gfx->setUTF8Print(false);
  showStartupScreen();
  online=fetchWeather();
  drawScreen();
  lastUpdate=millis();
  Serial.println("[BOOT] Setup selesai");
}
void loop() {
  uint32_t interval=online?REFRESH_MS:RETRY_MS;
  if(millis()-lastUpdate>=interval) {
    lastUpdate=millis(); online=fetchWeather(); drawScreen();
  }
  delay(200);
}
