# Ganci — ESP32-S3 Smart Round Keychain Display

Firmware 60 FPS untuk smart keychain / desk display berbentuk layar bulat **240×240 (GC9A01A)** berbasis **Seeed Studio XIAO ESP32-S3** (8 MB Flash, 8 MB OPI PSRAM), dilengkapi navigasi satu sensor sentuh, penyimpanan microSD, sinkronisasi jam via Bluetooth/Wi-Fi, pemutar media (`.gif`, `.qoi`, `.bin`), dan remote musik BLE dengan **lirik word-by-word real-time**.

---

## Fitur Utama

### 1. Lockscreen 60 FPS (2 Gaya)
- **Classic (CMF Style):** Jam & tanggal anti-aliased dengan dukungan wallpaper statis dari SD card (`.qoi` / `.bin`), vignette lembut, dan **Dynamic Color** otomatis yang menyesuaikan palet aksen dengan warna dominan wallpaper.
- **Horizon Minimalis:** Gradasi langit dinamis mengikuti waktu (pagi, siang, senja, malam), bintang malam yang berkedip pelan, dan animasi **bintang jatuh** (jejak gradasi + kilau bintang di ujung) saat malam hari.
- **Unlock Swipe-Up & Auto-Lock:** Double-tap pada lockscreen langsung membuka Main Menu dengan animasi swipe-up halus berbasis `PsramCanvas16` (tanpa layar hitam). Timeout auto-lock dapat diatur (`10s`, `15s`, `30s`, atau `OFF`).

### 2. Music Controller & Word-by-Word Lyrics (BLE Always-On)
- **Dua Tampilan Musik:**
  - **Music UI 1 (Classic):** Layout smartwatch klasik dengan auto-hide UI saat idle, album art background, dan overlay lirik parsial 60 FPS.
  - **Music UI 2 (Watch UI):** Glass-dome control bar, **Album Art 240×240 RGB565** real-time via BLE, pilihan bezel **Halftone** atau **Wave 60 FPS**, serta transisi mulus ke Music BG pilihan saat Bluetooth terputus ≥ 5 detik.
- **Lirik Word-by-Word Real-Time (LyricsPlus + Fallback LRCLIB):**
  - Mendukung sinkronisasi kata-per-kata berlatensi rendah lewat characteristic `CHR_LYRIC_WORDS` (`...90b6`) dengan BLE low-latency (`15–30 ms`, slave latency `0`) dan pre-send lookahead bertanda.
  - Animasi **muncul naik halus dari bawah ke atas per kata** (*ease-out cubic* + *smoothstep fade*), penggabungan sub-suku kata Latin otomatis, serta transisi baris 440 ms yang lembut untuk lirik line-by-line (LRCLIB).
- **Dukungan Font Lengkap:**
  - Font Latin bawaan: **FreeSans** & **HarmonyOS Sans** (tertanam di flash, bisa diganti di Settings).
  - Font Unicode CJK (**Jepang & Korea**): dirender langsung memakai **FreeType** dari file `.ttf` di `/fonts` pada SD card.

### 3. Media Player (PSRAM Accelerated)
- Mendukung gambar statis **`.qoi`** dan **`.bin`** (RGB565 240×240 maupun monokrom), animasi **`.gif`** (instant preload ke PSRAM tanpa kedipan hitam), serta **folder animasi frame-by-frame**.

### 4. Sinkronisasi Jam Fleksibel (BT / Wi-Fi NTP)
- **Bluetooth Time Sync (Default saat Boot):** Otomatis menyinkronkan jam hingga presisi milidetik + zona waktu langsung dari HP saat BLE terhubung — tidak perlu menyalakan hotspot Wi-Fi saat di luar rumah.
- **Wi-Fi NTP Sync:** Tersedia sebagai opsi di `Settings → Time Sync` untuk sinkronisasi via internet.

### 5. Transfer File 3 Jalur (Auto-Open & Verifikasi Ukuran)
- **Bluetooth (BLE):** Ringbuffer PSRAM 128 KB thread-safe (ditulis ke SD di Core 1) dengan konfirmasi `[MEDIA_OK]`/`[MEDIA_ERR]`. Layar transfer terbuka otomatis dari layar mana pun saat HP mulai mengirim file.
- **Wi-Fi AP (`Ganci-AP` / `12345678`):** WebServer HTTP lokal dengan endpoint upload terverifikasi ukuran byte (`/upload?path=...&size=...`), daftar file (`/list`), hapus (`/delete`), dan streaming preview (`/file`).
- **USB Serial (`#PUT` / `#LS` / `#REBOOT`):** Transfer file langsung dari PC lewat kabel USB dengan verifikasi CRC32 (cocok untuk upload font `.ttf` berukuran besar).

### 6. UI Settings 60 FPS & Jam Life (Dot-Matrix Clock)
- Menu **Settings** interaktif dengan fisika pegas (*spring physics*) dan 14 konfigurasi tersimpan di NVS (`Preferences`).
- **Jam Life (`clock_life.cpp`):** Jam digital real-time bergaya **dot-matrix anti-aliased** (hari, tanggal, dan jam) dengan ring 60 titik detik di bezel luar serta sinkronisasi jam otomatis (BLE / Wi-Fi NTP).

---

## Hardware & Pinout

Board target: **Seeed Studio XIAO ESP32-S3** (`8 MB Flash`, `8 MB OPI PSRAM`, `240 MHz`).

| Komponen | Pin Modul | Pin XIAO ESP32-S3 | Keterangan |
| :--- | :---: | :---: | :--- |
| **TFT GC9A01A (240×240)** | `CS` | `D0` | Chip Select layar (SPI 80 MHz) |
| | `DC` | `D1` | Data / Command |
| | `RST` | `D2` | Reset |
| | `BLK` | `D4` | Backlight PWM (auto-dim) |
| **Shared SPI Bus** | `SCLK` | `D8` | Clock SPI (TFT + microSD) |
| | `MISO` | `D9` | Master In Slave Out (microSD) |
| | `MOSI` | `D10` | Master Out Slave In (TFT + microSD) |
| **MicroSD Module** | `CS` | `D7` | Chip Select SD (SPI 16 MHz) |
| **Touch Sensor** | `SIG` | `D3` | Active HIGH (1 tombol navigasi penuh) |

---

## Navigasi Satu Tombol (Touch Sensor)

| Layar | 1× Tap | 2× Tap | Hold (Tahan ≥ 500 ms) |
| :--- | :--- | :--- | :--- |
| **Lockscreen** | Bangunkan layar | Unlock (swipe-up ke Main Menu) | — |
| **Main Menu / Media List** | Pindah item berikutnya | Buka item terpilih | Kembali / Lock |
| **Music UI 2 (Watch UI)** | Pindah fokus (`Play`, `Next`, `Prev`, `Lyric`) | Eksekusi tombol / toggle lirik | Keluar ke Main Menu |
| **Music UI 1 (Classic)** | Pindah fokus (`Prev`, `Play`, `Next`, `•••`) | Eksekusi item (`•••` = keluar) | Toggle mode lirik |
| **Settings** | Geser item / ubah nilai saat edit | Masuk / simpan mode edit | Keluar ke Main Menu |
| **Media Player** | — | — | Keluar ke daftar media |

---

## Daftar Pengaturan (`Settings`)

| # | Menu | Opsi |
| :-: | :--- | :--- |
| 1 | `Low Bright` | Tingkat kecerahan redup saat idle |
| 2 | `Dim After` | Timeout auto-dim (`OFF`, detik) |
| 3 | `Font` | `Default` (FreeSans) / `HarmonyOS` |
| 4 | `Music UI` | `UI 1` (Classic) / `UI 2` (Watch UI) |
| 5 | `Timer Ring` | `Halftone` / `Wave` (60 FPS) |
| 6 | `Music Fade` | Auto-hide UI musik (`ON` / `OFF`) |
| 7 | `Music BG` | `Gradient` atau `.bin`/`.qoi`/`.gif` dari SD |
| 8 | `Lock UI` | `Classic` / `Horizon` |
| 9 | `Lock BG` | `Black` atau gambar statis `.qoi`/`.bin` dari SD |
| 10 | `Lock After` | Auto-lock (`OFF`, `10s`, `15s`, `30s`) |
| 11 | `Dyn Color` | Warna aksen lockscreen ikut wallpaper (`ON` / `OFF`) |
| 12 | `Time Sync` | Sumber sinkronisasi boot (`BT` / `WiFi`) |
| 13 | `WiFi` | Scan & hubungkan jaringan Wi-Fi |
| 14 | `Bluetooth` | Status BLE & info koneksi |

---

## Struktur Proyek

```text
.
├── platformio.ini                 # Konfigurasi board XIAO ESP32-S3, PSRAM, & library
├── partitions_custom.csv          # Skema partisi 8 MB Flash
├── sd_card/
│   └── fonts/
│       ├── 1-NotoSansJP-Bold.ttf  # Font Jepang (Kanji, Hiragana, Katakana)
│       └── 2-NotoSansKR-Bold.ttf  # Font Korea (Hangul)
├── lib/
│   ├── SpotifyRemote/             # BLE Server (NimBLE), Music UI 1, Album Art, Media Transfer
│   └── WatchGfx/                  # Engine grafis anti-aliased RGB565, HarmonyOS Sans, & FreeType TTF
└── src/
    ├── ganci.ino                  # Entry point, init SPI/SD/BLE, dan state machine utama
    ├── qoi.h                      # Decoder gambar QOI
    └── app/
        ├── core/                  # app_config, app_state, wifi_transfer (HTTP AP), serial_transfer (USB)
        ├── input/                 # Deteksi gesture 1x tap, 2x tap, hold
        ├── media/                 # media_bin (.bin/.qoi), media_gif (PSRAM), music_bg
        └── ui/                    # lockscreen, proto_menu, proto_music (UI 2), settings_ui, clock_life, ui_canvas, backlight
```

---

## Protokol BLE (Untuk Companion App)

- **Main Service:** `12345678-1234-1234-1234-1234567890ab`
  - `...90a1` Title · `...90a2` Artist · `...90a3` Duration · `...90a4` Position · `...90a5` Control (`NOTIFY`: `0=Prev`, `1=Play/Pause`, `2=Next`) · `...90a6` Playing Status
  - `...90b1` Lyric Prev · `...90b2` Lyric Active · `...90b3` Lyric Next · `...90b6` **Lyric Word Timings** (`1|<hash16>|<signedElapsedMs>|<sb>,<eb>,<relMs>,<durMs>;...`)
  - `...90c1` Device Name · `...90c2` System Info (`READ` JSON) · `...90c3` File Command (`LIST`, `WIFI_ON`, `WIFI_OFF`, `DEL:...`, `[MEDIA_OK]`/`[MEDIA_ERR]`) · `...90c4` **Time Sync** (`<epochMs>,<tzOffsetSec>`)
- **Media Service:** `12345678-1234-1234-1234-1234567890f0`
  - `...90f1` Media Start · `...90f2` Media Data · `...90f3` Media End
  - `...90b4` Album Art Command · `...90b5` Album Art Data (`240×240` RGB565)

---

## Cara Build & Upload

### 1. Build & Flash Firmware (PlatformIO)
```bash
# Compile firmware
pio run

# Upload ke Seeed Studio XIAO ESP32-S3
pio run -t upload

# Buka Serial Monitor (115200 baud)
pio device monitor -b 115200
```

### 2. Setup SD Card (Opsional untuk Lirik Jepang/Korea & Media)
Format microSD ke **FAT32**, lalu salin folder `fonts/` dari `sd_card/fonts/` ke root SD card agar lirik Jepang/Korea langsung tampil:
```text
/
├── fonts/
│   ├── 1-NotoSansJP-Bold.ttf
│   └── 2-NotoSansKR-Bold.ttf
└── (file .gif / .qoi / .bin / folder animasi)
```
> File juga bisa dikirim langsung ke SD card lewat aplikasi pendamping (Bluetooth / Wi-Fi `Ganci-AP`) atau via USB Serial (`#PUT <path> <size>`, `#LS <dir>`, `#REBOOT`).
