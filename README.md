# Weather Display – Open-Meteo

Firmware Weather Station untuk ESP32-C3 Dev Module dan TFT 142×420 berbasis driver NV3007. Data cuaca diambil dari Open-Meteo tanpa API key.

## Build otomatis di GitHub Actions

Setiap push ke branch main atau menjalankan workflow secara manual akan:
1. Menyiapkan PlatformIO.
2. Menginstal board framework dan library dari platformio.ini.
3. Mengompilasi firmware.
4. Mengunggah firmware.bin sebagai artifact bernama weather-station-esp32-c3.

Unduh BIN dari tab Actions → pilih workflow run → Artifacts.

## Build lokal

    pip install platformio
    cp include/config.example.h include/config.h
    # Edit include/config.h dan isi WIFI_SSID serta WIFI_PASS
    pio run

Hasil build: .pio/build/esp32-c3-devkitm-1/firmware.bin

## Konfigurasi

Edit include/config.h. File ini tidak dilacak Git agar kata sandi tidak ikut terunggah. Default lokasi adalah Padang; ubah CITY_NAME, LATITUDE, dan LONGITUDE bila diperlukan. Template include/config.example.h dipakai CI dan berisi placeholder Wi-Fi.

## Pin TFT

| Sinyal | GPIO |
|---|---:|
| CS | 7 |
| DC | 10 |
| RST | 8 |
| SCK | 4 |
| MOSI | 6 |
| Backlight | 3 |

Panel dikonfigurasi 142×420, rotasi landscape. Sesuaikan offset/driver jika modul layar berbeda.

## Update OTA

Setiap push ke main membuat GitHub Release baru. Perangkat mengecek versi saat boot dan tiap 10 menit, lalu menampilkan layar update. Tekan BOOT (GPIO9) untuk memasang.

- Repo harus public.
- Flash pertama wajib lewat USB memakai merged.bin (alamat 0x0) karena tabel partisi berubah.
