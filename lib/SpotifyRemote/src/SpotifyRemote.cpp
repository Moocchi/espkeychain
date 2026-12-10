#include "SpotifyRemote.h"
#include <NimBLEDevice.h>
#include <WiFi.h>
#include <Preferences.h>
#include <SD.h>
#include <FS.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <time.h>
#include <sys/time.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <WatchGfx.h>
#include <Fonts/FreeSansBold24pt7b.h>
#include <Fonts/FreeSans24pt7b.h>

#define SCREEN_W   240
#define SCREEN_H   240

#define COLOR_BG 0x0000 // GC9A01A_BLACK
#define COLOR_FG 0xFFFF // GC9A01A_WHITE

// ─── BLE UUIDs ───────────────────────────────────────────────
#define SVC_UUID          "12345678-1234-1234-1234-1234567890ab"
#define CHR_TITLE         "12345678-1234-1234-1234-1234567890a1"
#define CHR_ARTIST        "12345678-1234-1234-1234-1234567890a2"
#define CHR_DURATION      "12345678-1234-1234-1234-1234567890a3"
#define CHR_POSITION      "12345678-1234-1234-1234-1234567890a4"
#define CHR_CONTROL       "12345678-1234-1234-1234-1234567890a5"
#define CHR_STATUS        "12345678-1234-1234-1234-1234567890a6"
#define CHR_LYRIC_PREV    "12345678-1234-1234-1234-1234567890b1"
#define CHR_LYRIC_ACTIVE  "12345678-1234-1234-1234-1234567890b2"
#define CHR_LYRIC_NEXT    "12345678-1234-1234-1234-1234567890b3"
#define CHR_LYRIC_WORDS   "12345678-1234-1234-1234-1234567890b6"
#define CHR_ART_CMD       "12345678-1234-1234-1234-1234567890b4"
#define CHR_ART_DATA      "12345678-1234-1234-1234-1234567890b5"
#define CHR_DEV_NAME      "12345678-1234-1234-1234-1234567890c1"
#define CHR_SYS_INFO      "12345678-1234-1234-1234-1234567890c2"
#define CHR_FILE_CMD      "12345678-1234-1234-1234-1234567890c3"
#define CHR_TIME_SYNC     "12345678-1234-1234-1234-1234567890c4"

#define MEDIA_SVC_UUID    "12345678-1234-1234-1234-1234567890f0"
#define CHR_MEDIA_START   "12345678-1234-1234-1234-1234567890f1"
#define CHR_MEDIA_DATA    "12345678-1234-1234-1234-1234567890f2"
#define CHR_MEDIA_END     "12345678-1234-1234-1234-1234567890f3"

// ─── BLE objects & state ─────────────────────────────────────
static NimBLEServer*         bleServer      = nullptr;
static NimBLECharacteristic* chrControl     = nullptr;
static uint16_t bleConnHandle = 0xFFFF;   // handle koneksi aktif (untuk ubah parameter koneksi)
static bool bleConnected = false;
static volatile uint32_t bleDisconnectMs = 0; // timestamp saat BT terakhir terputus (0 = terhubung / belum pernah putus)
static constexpr uint32_t BT_DISCONNECT_BG_MS = 5000UL;
static volatile bool     bleTimeSynced = false;
static volatile uint32_t bleTimeSyncVer = 0;
static String currentDeviceName = "Moocchi esp";

static inline bool isBtBgExpired() {
  uint32_t d = bleDisconnectMs;
  return (!bleConnected && d != 0 && (millis() - d) >= BT_DISCONNECT_BG_MS);
}

// ─── Media receive state (thread-safe PSRAM ringbuffer -> SD ditulis hanya di Core 1!) ───
static volatile bool receivingMedia = false;
static volatile bool wifiApRequested = false;
static volatile bool wifiStopRequested = false;
static File mediaFile;
static uint32_t mediaTotalBytes = 0;
static volatile uint32_t mediaReceivedBytes = 0;
static uint32_t mediaWrittenBytes = 0;
static String mediaFileName = "";
static NimBLECharacteristic* pFileCmdChr = nullptr;

static portMUX_TYPE bleMediaMux = portMUX_INITIALIZER_UNLOCKED;
static constexpr uint32_t BLE_RING_SIZE = 131072; // 128 KB di PSRAM
static uint8_t* bleMediaRing = nullptr;
static volatile uint32_t bleRingHead = 0;
static volatile uint32_t bleRingTail = 0;
static volatile bool pendingMediaStart = false;
static volatile bool pendingMediaEnd = false;
static volatile bool pendingMediaCancel = false;
static volatile bool mediaRingOverflow = false;
static bool mediaWriteErr = false;
static char pendingMediaPathBuf[160] = {0};
static volatile uint32_t pendingMediaTotal = 0;

static void ensureBleMediaRing() {
  if (!bleMediaRing) {
    bleMediaRing = (uint8_t*)ps_malloc(BLE_RING_SIZE);
    if (!bleMediaRing) bleMediaRing = (uint8_t*)malloc(BLE_RING_SIZE);
  }
}

static uint16_t* albumArtBuf = nullptr;
static uint32_t albumArtOffset = 0;
static uint32_t albumArtExpected = 0;
static bool albumArtReady = false;
static volatile uint32_t albumArtVersion = 0;
static volatile uint32_t albumArtTime = 0;   // millis() saat album art terakhir selesai diterima

namespace { void allocUiBuffers(); }  // didefinisikan di bagian PLAYER UI

// Pengaturan layar musik (NVS "music")
static bool   cfgAutoHide = true;   // UI memudar setelah 10 dtk tanpa interaksi
static String cfgBgPath = "";       // background default dari SD ("" = gradient)

// Background default dari SD — diimplementasikan di src/app/media/music_bg.cpp
bool musicBgOpen(const char* path, uint16_t* dst);
bool musicBgIsAnimated();
bool musicBgNextFrame(uint16_t* dst, unsigned long now);
void musicBgClose();

// ─── Player state ────────────────────────────────────────────
#define TXT_MAX 128   // byte; cukup untuk ~42 karakter Jepang/Korea (UTF-8 3 byte)
static char     songTitle[TXT_MAX]  = "No Track";
static char     songArtist[TXT_MAX] = "Unknown";
static uint32_t songDuration   = 0;
static uint32_t songPosition   = 0;
static bool     isPlaying      = false;

static unsigned long lastPosUpdate = 0;
static uint32_t localPosition = 0;
static float    animPosition  = 0;

enum ControlCmd { CTRL_PREV, CTRL_PAUSE, CTRL_NEXT };

#define LYRIC_WORDS_MAX 384
static portMUX_TYPE lyricMux = portMUX_INITIALIZER_UNLOCKED;
static char lyricActPrev[TXT_MAX] = "";
static char lyricActive[TXT_MAX] = "";
static char lyricNext[TXT_MAX]   = "";
static char lyricWordsBuf[LYRIC_WORDS_MAX] = "";
static volatile uint32_t lyricWordsRecvMs  = 0;
static volatile uint32_t lyricWordsVersion = 0;

// Buang byte UTF-8 yang terpotong di akhir string (akibat batas buffer BLE).
static void fixUtf8Tail(char* s) {
  int len = strlen(s);
  int i = len;
  while (i > 0 && ((uint8_t)s[i - 1] & 0xC0) == 0x80) i--;  // mundur ke byte awal karakter terakhir
  if (i > 0) {
    uint8_t c = (uint8_t)s[i - 1];
    int need = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
    if (len - (i - 1) < need) s[i - 1] = 0;
  }
}

static void sendControlCommand(ControlCmd c) {
  if (!bleConnected || chrControl == nullptr) return;
  uint8_t cmd = (c == CTRL_PREV) ? 0 : (c == CTRL_PAUSE) ? 1 : 2;
  chrControl->setValue(&cmd, 1);
  chrControl->notify();
  Serial.printf("CMD sent: %d (%s)\n", cmd,
    c == CTRL_PREV ? "PREV" : c == CTRL_PAUSE ? "PLAY/PAUSE" : "NEXT");
}

// Forward declaration of Wi-Fi Transfer controls
void wifiTransferStart();
void wifiTransferStop();
bool deletePathRecursive(String path);

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, ble_gap_conn_desc* desc) override {
    bleConnected = true;
    bleDisconnectMs = 0;
    bleConnHandle = desc->conn_handle;
    Serial.println("BLE Connected (Low Power)");
    // Low-latency connection interval: 15-30ms, latency 0 (responsif untuk lirik word-by-word & kontrol)
    pServer->updateConnParams(desc->conn_handle, 12, 24, 0, 400);
  }
  void onDisconnect(NimBLEServer* pServer) override {
    bleConnected = false;
    uint32_t ms = millis();
    bleDisconnectMs = (ms == 0) ? 1 : ms;
    bleConnHandle = 0xFFFF;
    Serial.println("BLE Disconnected");
    NimBLEDevice::startAdvertising();
  }
};

class TitleCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    strncpy(songTitle, val.c_str(), sizeof(songTitle) - 1);
    songTitle[sizeof(songTitle) - 1] = '\0';
    fixUtf8Tail(songTitle);
  }
};

class ArtistCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    strncpy(songArtist, val.c_str(), sizeof(songArtist) - 1);
    songArtist[sizeof(songArtist) - 1] = '\0';
    fixUtf8Tail(songArtist);
  }
};

class DurationCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    if (pChr->getValue().length() >= 4) {
      uint8_t* d = (uint8_t*)pChr->getValue().data();
      songDuration = (uint32_t)d[0] | ((uint32_t)d[1] << 8) |
                     ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24);
    }
  }
};

class PositionCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    if (pChr->getValue().length() >= 4) {
      uint8_t* d = (uint8_t*)pChr->getValue().data();
      localPosition = (uint32_t)d[0] | ((uint32_t)d[1] << 8) |
                      ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24);
      lastPosUpdate = millis();
    }
  }
};

class StatusCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    if (pChr->getValue().length() >= 1) {
      isPlaying = (pChr->getValue()[0] == 1);
    }
  }
};

class LyricPrevCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    strncpy(lyricActPrev, val.c_str(), sizeof(lyricActPrev) - 1);
    lyricActPrev[sizeof(lyricActPrev) - 1] = '\0';
    fixUtf8Tail(lyricActPrev);
  }
};

class LyricActiveCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    char tmp[TXT_MAX];
    strncpy(tmp, val.c_str(), sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    fixUtf8Tail(tmp);
    portENTER_CRITICAL(&lyricMux);
    strcpy(lyricActive, tmp);
    portEXIT_CRITICAL(&lyricMux);
  }
};

class LyricNextCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    strncpy(lyricNext, val.c_str(), sizeof(lyricNext) - 1);
    lyricNext[sizeof(lyricNext) - 1] = '\0';
    fixUtf8Tail(lyricNext);
  }
};

class LyricWordsCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    uint32_t now = millis();
    portENTER_CRITICAL(&lyricMux);
    strncpy(lyricWordsBuf, val.c_str(), sizeof(lyricWordsBuf) - 1);
    lyricWordsBuf[sizeof(lyricWordsBuf) - 1] = '\0';
    lyricWordsRecvMs = now;
    lyricWordsVersion++;
    portEXIT_CRITICAL(&lyricMux);
  }
};

class DevNameCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    if (val.length() > 0) {
      String newName = String(val.c_str());
      newName.trim();
      if (newName.length() > 24) newName = newName.substring(0, 24);
      if (newName.length() > 0) {
        Preferences prefs;
        prefs.begin("ble_cfg", false);
        prefs.putString("bt_name", newName);
        prefs.end();
        currentDeviceName = newName;
        Serial.printf("[BLE] DevName changed to '%s', restarting ESP in 1.5s...\n", newName.c_str());
        xTaskCreate([](void* arg){
          delay(1500);
          ESP.restart();
        }, "restart_task", 2048, NULL, 5, NULL);
      }
    }
  }
};

class TimeSyncCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    if (val.empty()) return;
    // Format: "<epochMs>,<tzOffsetSec>" (contoh: "1796489388452,25200")
    long long epochMs = 0;
    long tzOffsetSec = 7L * 3600L; // default WIB UTC+7
    int parsed = sscanf(val.c_str(), "%lld,%ld", &epochMs, &tzOffsetSec);
    if (parsed >= 1 && epochMs > 1600000000000LL) {
      // Set POSIX TZ (tanda POSIX terbalik: UTC+7 = "UTC-07:00")
      int tzMin = (int)(tzOffsetSec / 60L);
      char sign = (tzMin >= 0) ? '-' : '+';
      int absMin = abs(tzMin);
      char tzBuf[24];
      snprintf(tzBuf, sizeof(tzBuf), "UTC%c%02d:%02d", sign, absMin / 60, absMin % 60);
      setenv("TZ", tzBuf, 1);
      tzset();

      struct timeval tv;
      tv.tv_sec  = (time_t)(epochMs / 1000LL);
      tv.tv_usec = (suseconds_t)((epochMs % 1000LL) * 1000LL);
      settimeofday(&tv, nullptr);

      bleTimeSynced = true;
      bleTimeSyncVer++;

      struct tm t;
      localtime_r(&tv.tv_sec, &t);
      Serial.printf("[BLE Time] Synced: %02d:%02d:%02d %02d/%02d/%04d (%s)\n",
                    t.tm_hour, t.tm_min, t.tm_sec,
                    t.tm_mday, t.tm_mon + 1, t.tm_year + 1900, tzBuf);
    }
  }
};

class SysInfoCallback : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic* pChr) override {
    double totalMb = (double)SD.totalBytes() / (1024.0 * 1024.0);
    double usedMb  = (double)SD.usedBytes() / (1024.0 * 1024.0);
    double freeMb  = totalMb - usedMb;
    double ramTotalKb = (double)ESP.getHeapSize() / 1024.0;
    double ramFreeKb  = (double)ESP.getFreeHeap() / 1024.0;
    double tempC = temperatureRead();

    char buf[256];
    snprintf(buf, sizeof(buf),
             "{\"fs_total_mb\":%.1f,\"fs_used_mb\":%.1f,\"fs_free_mb\":%.1f,\"ram_total_kb\":%.1f,\"ram_free_kb\":%.1f,\"temp_c\":%.1f}",
             totalMb, usedMb, freeMb, ramTotalKb, ramFreeKb, tempC);
    
    // Convert to std::string so NimBLE only sends the actual text length
    // instead of sending the entire 256-byte array (which includes memory junk).
    pChr->setValue(std::string(buf));
  }
};

class FileCmdCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    String cmd = String(pChr->getValue().c_str());
    Serial.printf("[BLE] FileCmd onWrite raw: '%s'\n", cmd.c_str());
    cmd.trim();
    if (cmd == "LIST") {
      Serial.println("[BLE] LIST command received");
      File root = SD.open("/");
      if (root) {
        Serial.println("[BLE] Root opened successfully");
        File file = root.openNextFile();
        int count = 0;
        while (file) {
          String name = String(file.name());
          if (name.startsWith("/")) name = name.substring(1);
          String isDirFlag = file.isDirectory() ? "1" : "0";
          String entry = name + "|" + String(file.size()) + "|" + isDirFlag;
          Serial.printf("[BLE] Sending file: %s\n", entry.c_str());
          pChr->setValue(std::string(entry.c_str()));
          pChr->notify();
          delay(15); // Beri waktu BLE mengirim notifikasi
          file = root.openNextFile();
          count++;
        }
        Serial.printf("[BLE] Total entries: %d\n", count);
      } else {
        Serial.println("[BLE] Failed to open root directory!");
      }
      pChr->setValue(std::string("[END]"));
      pChr->notify();
      Serial.println("[BLE] Sent [END]");
    } else if (cmd == "WIFI_ON") {
      Serial.println("[BLE] Command WIFI_ON received -> Request buka menu Wi-Fi Transfer");
      wifiStopRequested = false;
      wifiApRequested = true;
      pChr->setValue(std::string("[WIFI_ON_OK]"));
      pChr->notify();
    } else if (cmd == "WIFI_OFF") {
      Serial.println("[BLE] Command WIFI_OFF received -> Request matikan Wi-Fi AP");
      wifiApRequested = false;
      wifiStopRequested = true;
      pChr->setValue(std::string("[WIFI_OFF_OK]"));
      pChr->notify();
    } else if (cmd.startsWith("DEL|")) {
      String filename = cmd.substring(4);
      if (deletePathRecursive(filename)) {
        pChr->setValue(std::string("[OK]"));
      } else {
        pChr->setValue(std::string("[ERR]"));
      }
      pChr->notify();
    }
  }
};

class MediaStartCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    String info = String(val.c_str());
    Serial.printf("[BLE] MediaStart onWrite raw: '%s'\n", info.c_str());
    info.trim();
    int comma = info.indexOf(',');
    if (comma != -1) {
      String fname = info.substring(0, comma);
      fname.trim();
      uint32_t total = (uint32_t)info.substring(comma + 1).toInt();
      if (!fname.startsWith("/")) fname = "/" + fname;

      ensureBleMediaRing();
      portENTER_CRITICAL(&bleMediaMux);
      strncpy(pendingMediaPathBuf, fname.c_str(), sizeof(pendingMediaPathBuf) - 1);
      pendingMediaPathBuf[sizeof(pendingMediaPathBuf) - 1] = '\0';
      pendingMediaTotal = total;
      mediaTotalBytes = total;
      mediaReceivedBytes = 0;
      bleRingHead = 0;
      bleRingTail = 0;
      mediaRingOverflow = false;
      pendingMediaEnd = false;
      pendingMediaCancel = false;
      pendingMediaStart = true;
      receivingMedia = true;
      portEXIT_CRITICAL(&bleMediaMux);
      Serial.printf("[BLE Media] Queued start: %s (size: %u)\n", fname.c_str(), total);
    }
  }
};

class MediaDataCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    if (!receivingMedia || !bleMediaRing) return;
    const uint8_t* data = (const uint8_t*)pChr->getValue().data();
    size_t len = pChr->getValue().length();
    if (len == 0) return;

    portENTER_CRITICAL(&bleMediaMux);
    uint32_t head = bleRingHead;
    uint32_t tail = bleRingTail;
    uint32_t used = (head >= tail) ? (head - tail) : (BLE_RING_SIZE - tail + head);
    uint32_t freeSpace = (BLE_RING_SIZE - 1) - used;
    if (len > freeSpace) {
      mediaRingOverflow = true;
      len = freeSpace;
    }
    if (len > 0) {
      uint32_t firstPart = min((uint32_t)len, BLE_RING_SIZE - head);
      memcpy(bleMediaRing + head, data, firstPart);
      if (len > firstPart) {
        memcpy(bleMediaRing, data + firstPart, len - firstPart);
      }
      bleRingHead = (head + len) % BLE_RING_SIZE;
    }
    portEXIT_CRITICAL(&bleMediaMux);
  }
};

class MediaEndCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    if (!receivingMedia) return;
    const uint8_t* data = (const uint8_t*)pChr->getValue().data();
    bool canceled = (pChr->getValue().length() > 0 && data[0] == 1);
    portENTER_CRITICAL(&bleMediaMux);
    pendingMediaCancel = canceled;
    pendingMediaEnd = true;
    portEXIT_CRITICAL(&bleMediaMux);
  }
};

// ─── Album art: START,<len>[,<crc32hex>] -> data -> END ───
// CRC32 (opsional, dari app baru) dicek saat END: art rusak (paket hilang /
// tercampur transfer lain) ditolak dan TIDAK ditampilkan. Hasil dikirim balik
// lewat notify: "ART_OK" / "ART_BAD". Selama transfer, koneksi BLE dipercepat.
static bool     albumArtReceiving = false;
static bool     albumArtHasCrc = false;
static uint32_t albumArtCrc = 0;

static uint32_t crc32Buf(const uint8_t* data, size_t len) {
  static uint32_t table[256];
  static bool ready = false;
  if (!ready) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      table[i] = c;
    }
    ready = true;
  }
  uint32_t crc = 0xFFFFFFFFu;
  while (len--) crc = table[(crc ^ *data++) & 0xFF] ^ (crc >> 8);
  return crc ^ 0xFFFFFFFFu;
}

static void setFastConnection(bool fast) {
  if (bleServer == nullptr || bleConnHandle == 0xFFFF) return;
  if (fast) bleServer->updateConnParams(bleConnHandle, 6, 12, 0, 400);   // 7.5-15 ms
  else      bleServer->updateConnParams(bleConnHandle, 32, 64, 4, 600);  // hemat daya
}

class ArtCmdCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    String cmd = String(pChr->getValue().c_str());
    cmd.trim();
    if (cmd.startsWith("START,")) {
      String rest = cmd.substring(6);
      int comma = rest.indexOf(',');
      albumArtExpected = (comma >= 0 ? rest.substring(0, comma) : rest).toInt();
      albumArtHasCrc = comma >= 0;
      albumArtCrc = albumArtHasCrc ? (uint32_t)strtoul(rest.substring(comma + 1).c_str(), nullptr, 16) : 0;
      albumArtOffset = 0;
      albumArtReady = false;
      albumArtReceiving = true;
      setFastConnection(true);
      Serial.printf("[BLE Art] Start: %u bytes%s\n", albumArtExpected, albumArtHasCrc ? " (CRC)" : "");
    } else if (cmd == "END") {
      bool ok = albumArtReceiving && albumArtOffset == albumArtExpected && albumArtBuf != nullptr;
      uint32_t got = 0;
      if (ok && albumArtHasCrc) {
        got = crc32Buf((const uint8_t*)albumArtBuf, albumArtOffset);
        ok = (got == albumArtCrc);
      }
      albumArtReceiving = false;
      setFastConnection(false);
      if (ok) {
        albumArtReady = true;
        albumArtVersion++;
        albumArtTime = millis();
        Serial.printf("[BLE Art] OK: %u bytes\n", albumArtOffset);
      } else {
        Serial.printf("[BLE Art] DITOLAK: %u/%u bytes, crc %08lx vs %08lx\n", albumArtOffset, albumArtExpected,
                      (unsigned long)got, (unsigned long)albumArtCrc);
      }
      pChr->setValue(std::string(ok ? "ART_OK" : "ART_BAD"));
      pChr->notify();
    }
  }
};

class ArtDataCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    if (!albumArtReceiving) return;  // abaikan data di luar transfer
    std::string data = pChr->getValue();
    if (albumArtBuf != nullptr && albumArtOffset + data.length() <= 115200) {
      memcpy((uint8_t*)albumArtBuf + albumArtOffset, data.data(), data.length());
      albumArtOffset += data.length();
    }
  }
};

void SpotifyRemoteClass::begin() {
  if (bleServer != nullptr) {
      NimBLEDevice::getAdvertising()->start();
      return;
  }

  if (albumArtBuf == nullptr) {
    albumArtBuf = (uint16_t*)ps_malloc(115200);
    if (albumArtBuf == nullptr) {
       Serial.println("[BLE Art] Failed to allocate PSRAM for Album Art!");
    } else {
       Serial.println("[BLE Art] Allocated 115KB PSRAM for Album Art");
    }
  }
  // Alokasikan buffer background UI sejak boot, sebelum PSRAM dipakai cache media.
  allocUiBuffers();

  Preferences prefs;
  prefs.begin("ble_cfg", true);
  currentDeviceName = prefs.getString("bt_name", "Moocchi esp");
  prefs.end();

  // Font .ttf untuk judul/artis/lirik Unicode (Jepang, Korea, ā, dll.)
  int nf = wg::loadUnicodeFonts("/fonts");
  Serial.printf("[Spotify UI] Font Unicode: %d file .ttf dari /fonts\n", nf);

  prefs.begin("music", true);
  cfgAutoHide = prefs.getBool("autohide", true);
  cfgBgPath = prefs.getString("bg", "");
  prefs.end();

  NimBLEDevice::init(currentDeviceName.c_str());
  NimBLEDevice::setMTU(512);
  NimBLEDevice::setPower(ESP_PWR_LVL_P3);
  
  bleServer = NimBLEDevice::createServer();
  bleServer->setCallbacks(new ServerCallbacks());
  NimBLEService* pSvc = bleServer->createService(SVC_UUID);

  auto chrTitle = pSvc->createCharacteristic(CHR_TITLE, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrTitle->setCallbacks(new TitleCallback());
  auto chrArtist = pSvc->createCharacteristic(CHR_ARTIST, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrArtist->setCallbacks(new ArtistCallback());
  auto chrDuration = pSvc->createCharacteristic(CHR_DURATION, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrDuration->setCallbacks(new DurationCallback());
  auto chrPosition = pSvc->createCharacteristic(CHR_POSITION, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrPosition->setCallbacks(new PositionCallback());
  
  chrControl = pSvc->createCharacteristic(CHR_CONTROL, NIMBLE_PROPERTY::NOTIFY);
  
  auto chrStatus = pSvc->createCharacteristic(CHR_STATUS, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrStatus->setCallbacks(new StatusCallback());

  auto chrLyricP = pSvc->createCharacteristic(CHR_LYRIC_PREV, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrLyricP->setCallbacks(new LyricPrevCallback());
  auto chrLyricA = pSvc->createCharacteristic(CHR_LYRIC_ACTIVE, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrLyricA->setCallbacks(new LyricActiveCallback());
  auto chrLyricN = pSvc->createCharacteristic(CHR_LYRIC_NEXT, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrLyricN->setCallbacks(new LyricNextCallback());
  auto chrLyricW = pSvc->createCharacteristic(CHR_LYRIC_WORDS, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrLyricW->setCallbacks(new LyricWordsCallback());
  
  auto chrDevName = pSvc->createCharacteristic(CHR_DEV_NAME, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrDevName->setCallbacks(new DevNameCallback());
  auto chrSysInfo = pSvc->createCharacteristic(CHR_SYS_INFO, NIMBLE_PROPERTY::READ);
  chrSysInfo->setCallbacks(new SysInfoCallback());
  auto chrFileCmd = pSvc->createCharacteristic(CHR_FILE_CMD, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::NOTIFY);
  chrFileCmd->setCallbacks(new FileCmdCallback());
  pFileCmdChr = chrFileCmd;
  auto chrTimeSync = pSvc->createCharacteristic(CHR_TIME_SYNC, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrTimeSync->setCallbacks(new TimeSyncCallback());

  pSvc->start();
  
  NimBLEService* pMediaSvc = bleServer->createService(MEDIA_SVC_UUID);
  auto chrMStart = pMediaSvc->createCharacteristic(CHR_MEDIA_START, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrMStart->setCallbacks(new MediaStartCallback());
  auto chrMData = pMediaSvc->createCharacteristic(CHR_MEDIA_DATA, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrMData->setCallbacks(new MediaDataCallback());
  auto chrMEnd = pMediaSvc->createCharacteristic(CHR_MEDIA_END, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrMEnd->setCallbacks(new MediaEndCallback());

  auto chrArtCmd = pMediaSvc->createCharacteristic(CHR_ART_CMD, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::NOTIFY);
  chrArtCmd->setCallbacks(new ArtCmdCallback());
  auto chrArtData = pMediaSvc->createCharacteristic(CHR_ART_DATA, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrArtData->setCallbacks(new ArtDataCallback());

  pMediaSvc->start();

  NimBLEAdvertising* pAdv = NimBLEDevice::getAdvertising();
  pAdv->addServiceUUID(SVC_UUID);
  pAdv->addServiceUUID(MEDIA_SVC_UUID);
  pAdv->setScanResponse(true);
  pAdv->start();
  Serial.printf("BLE Server started with name: %s\n", currentDeviceName.c_str());
}

void SpotifyRemoteClass::end() {
  // BLE stays Always-On in background!
  Serial.println("SpotifyRemote: BLE stays Always-On in background.");
}

// ═════════════════════════════════════════════════════════════
//  PLAYER UI — gaya smartwatch (album art, ring progress, fokus)
// ═════════════════════════════════════════════════════════════
// Navigasi:  tap 1x = pindah fokus (PREV → PLAY → NEXT → ••• → ...)
//            tap 2x = eksekusi item yang difokus (••• = keluar ke menu)
//            hold   = toggle mode lirik (waktu diganti teks lirik)
// Background = album art lagu; jika belum ada -> background default
//              (gradient, atau gambar/GIF dari SD sesuai Settings).
// Auto-hide  = 10 dtk tanpa interaksi -> UI memudar, tinggal background
//              (bisa dimatikan di Settings). Sentuhan pertama hanya memunculkan UI.
//
// Pipeline render (agar fade mulus):
//   bg     = background aktif (crossfade saat berganti)
//   full   = bg + penggelap + seluruh UI (dirender ulang hanya jika isi berubah)
//   output = blend(bg, full, opasitasUI)  -> fade UI cukup 1 blend per piksel

namespace {

// ─── Layout (layar bulat 240x240) ───
const float SCR_C       = 120.0f;  // pusat layar
const float DISC_Y      = 118.0f;  // pusat tombol play
const float DISC_R      = 36.0f;
const float DISC_ARC_R  = 40.0f;   // busur progress di sekeliling tombol play
const float RING_R      = 113.0f;  // ring progress luar
const float BTN_DX      = 80.0f;   // jarak tombol prev/next dari tengah
const float BTN_R       = 12.0f;
const float TITLE_BASE  = 50.0f;
const float ARTIST_BASE = 67.0f;
const float TIME_BASE   = 182.0f;
const float DOTS_Y      = 210.0f;
const float TITLE_MAX_W = 136.0f;  // lebih lebar dari ini -> font kecil / marquee
const float ARTIST_MAX_W = 170.0f;
const int16_t TITLE_CLIP_X0 = 52, TITLE_CLIP_X1 = 188;
const int16_t ARTIST_CLIP_X0 = 35, ARTIST_CLIP_X1 = 205;
const int16_t LYRIC_CLIP_Y0 = 158, LYRIC_CLIP_Y1 = 205;
const uint32_t FRAME_MS = 16;      // ~60 fps maksimum

// Font: glyph 24pt diperkecil ke tinggi huruf kapital (px) berikut.
const wg::Font FONT_TITLE   = {&FreeSansBold24pt7b, 12.0f, true};
const wg::Font FONT_TITLE_S = {&FreeSansBold24pt7b, 9.0f, true};
const wg::Font FONT_ARTIST  = {&FreeSans24pt7b, 8.0f, true};
const wg::Font FONT_TIME    = {&FreeSansBold24pt7b, 12.0f, false};
const wg::Font FONT_LYRIC   = {&FreeSansBold24pt7b, 10.0f, true};  // satu ukuran untuk semua lirik
const wg::Font FONT_NOTE    = {&FreeSansBold24pt7b, 8.5f, false};

const uint32_t UI_IDLE_MS     = 10000;  // UI disembunyikan setelah 10 dtk tanpa input
const float    UI_FADE_OUT_S  = 1.0f;   // durasi fade-out UI
const float    UI_FADE_IN_S   = 0.45f;  // durasi fade-in UI
const uint32_t WAKE_SWALLOW_MS = 1000;  // aksi dari sentuhan "bangun" diabaikan
const uint32_t BG_FADE_MS     = 700;    // crossfade antar background
const uint8_t  SCRIM_MAX      = 135;    // penggelap atas/bawah (di belakang teks)
const uint32_t ART_STALE_MS   = 6000;   // lagu ganti tanpa art baru -> kembali ke default

const uint16_t WHITE = 0xFFFF;
const int      NPIX = 240 * 240;
const size_t   FB_BYTES = NPIX * 2;

enum FocusItem { F_PREV = 0, F_PLAY, F_NEXT, F_MORE, F_COUNT };
enum BgSrc { SRC_DEFAULT = 0, SRC_ART };

// ─── Buffer (dialokasikan sekali saat boot) ───
uint16_t* artCopy  = nullptr;   // salinan album art yang stabil
uint16_t* defBuf   = nullptr;   // background default (gradient / gambar / frame GIF)
uint16_t* fadeFrom = nullptr;   // snapshot background lama saat crossfade
uint16_t* fullBuf  = nullptr;   // frame UI lengkap (statis + ring progress + waktu)
uint16_t* staticBuf = nullptr;  // layer statis: bg + scrim + tombol + teks (tanpa progress/waktu)

// ─── Background ───
BgSrc    activeSrc = SRC_DEFAULT;
bool     bgReady = false;
bool     defLoaded = false;
bool     defCustom = false;      // default dari SD (bukan gradient)
bool     defAnimated = false;    // default = GIF
bool     bgFading = false;
unsigned long bgFadeStart = 0;
uint32_t bgVersion = 0;          // bertambah setiap isi background berubah
uint32_t seenArtVersion = 0;
unsigned long titleChangedAt = 0;
float    scrimAmt = 0;           // 0..1, transisi halus penggelap & warna disc
uint8_t  scrimProfile[240];      // bentuk penggelap per baris (0..255)
bool     scrimProfileReady = false;

// ─── State UI ───
int   focus = F_PLAY;
float focusAmt[F_COUNT] = {0, 1, 0, 0};
bool  lyricMode = false;
float modeAmt = 0;           // 0 = waktu, 1 = lirik
bool  exitReq = false;
int   flashItem = -1;
unsigned long flashUntil = 0;
const uint32_t FLASH_MS = 240;

unsigned long lastInteraction = 0;
float uiFrom = 1, uiTarget = 1;  // fade UI berbasis waktu
unsigned long uiStart = 0;
bool  swallowAction = false;
unsigned long swallowUntil = 0;

char  cachedTitle[TXT_MAX] = "";
char  titleDisp[TXT_MAX] = "";   // teks judul yang benar-benar digambar

// Tanpa font .ttf, huruf Jepang/Korea/ā tidak bisa digambar -> tampilkan petunjuk.
const char* FONT_HINT = "Salin font .ttf ke /fonts";
bool hasNonAscii(const char* s) {
  while (*s) if ((uint8_t)*s++ >= 0x80) return true;
  return false;
}
const char* visibleText(const char* s) {
  return (wg::unicodeReady() || !hasNonAscii(s)) ? s : FONT_HINT;
}

char  cachedArtistSrc[TXT_MAX] = "";
bool  cachedConn = false;
char  artistDisp[TXT_MAX + 8] = "";

static constexpr int UI1_MAX_WORD_SPANS = 36;
struct Ui1WordSpan {
  uint8_t  lineIdx;
  int16_t  x0, x1;
  uint32_t startMs;
  uint32_t durMs;
};

struct LyricLayout {
  char lines[3][TXT_MAX];
  float base[3];
  float lineW[3];
  uint16_t lineByteStart[3];
  uint16_t lineByteEnd[3];
  uint8_t n;
  bool dim;
  bool hasWordSync;
  uint8_t wordCount;
  Ui1WordSpan words[UI1_MAX_WORD_SPANS];
  uint32_t totalDurMs;
  const wg::Font* font;
};
char lyricSrc[TXT_MAX] = "";
char lyricClean[TXT_MAX] = "";
uint32_t seenLyricWordsVer = 0;
float wordClockMs = 0.0f;
unsigned long wordClockLastTickMs = 0;
LyricLayout lyrCur = {}, lyrOld = {};
unsigned long lyricAnimStart = 0;
const uint32_t LYRIC_ANIM_MS = 440;

unsigned long lastFrame = 0;
bool     forceRedraw = true;
int16_t  dirtyY0 = 0, dirtyH = 240;   // baris yang berubah pada frame terakhir (gabungan)
// Pita-pita terpisah yang berubah (mis. marquee atas + lirik bawah) -> dikirim sendiri-sendiri.
const int MAX_DIRTY = 4;
int16_t  dirtyRY0[MAX_DIRTY], dirtyRH[MAX_DIRTY];
int      dirtyCount = 1;

// Statistik fps (dicetak ke Serial saat uji #UITEST)
bool     fpsLog = false;
uint32_t fpsFull = 0, fpsPartial = 0;
uint32_t usRender = 0, usCompose = 0, usPushFull = 0, usPushPart = 0;
unsigned long fpsWindow = 0;
unsigned long debugStart = 0, debugEnd = 0;
bool     debugTouched = false;
bool     debugPrevLyricMode = false;
unsigned long debugLyricAt = 0;
int      debugLyricIdx = 0;
void debugTick(unsigned long now);
bool     fullValid = false;      // fullBuf sesuai layer statis + dinamis terakhir
bool     staticValid = false;
uint32_t staticSig = 0;
uint32_t staticBgVersion = 0;
uint32_t dynSig = 0;
float    drawnSweep = 0;         // sapuan ring progress yang terakhir digambar
int16_t  spanX0[240], spanX1[240]; // rentang x lingkaran layar per baris
float    shownU = -1;            // opasitas UI pada frame penuh terakhir
float    dynModeAmt = -1;        // modeAmt yang dipakai renderDynamic terakhir

// Lirik digambar sebagai overlay (bukan bagian layer statis): saat baris berganti
// cukup pita baris lirik yang digambar ulang & dikirim -> animasi 60 fps.
uint32_t lyrSerial = 0;          // bertambah tiap lirik berganti
uint32_t lyricDrawnSig = 0xFFFFFFFFu;

// Frame penuh dikirim langsung per pita 16 baris dari RAM internal (lebih cepat
// daripada menulis ke canvas PSRAM lalu SPI membacanya lagi).
const int  BAND_ROWS = 16;
uint16_t*  bandBuf = nullptr;        // pita 0
uint16_t*  bandBuf2 = nullptr;       // pita 1 (double buffer)
SpotifyRemoteClass::PushRectFn pushRect = nullptr;

// Pipeline 2 core: core 1 mem-blend pita berikutnya, core 0 mengirim pita
// sebelumnya ke layar lewat SPI -> waktu frame ~ max(blend, kirim).
struct PushJob { int16_t x, y, w, h; const uint16_t* px; uint8_t slot; };
QueueHandle_t     pushQ = nullptr;
SemaphoreHandle_t slotFree[2] = {nullptr, nullptr};
volatile uint32_t usPushAsync = 0;

void pushTaskFn(void*) {
  PushJob j;
  for (;;) {
    if (xQueueReceive(pushQ, &j, portMAX_DELAY) == pdTRUE) {
      uint32_t t = micros();
      pushRect(j.x, j.y, j.w, j.h, j.px, 240);
      usPushAsync += micros() - t;
      xSemaphoreGive(slotFree[j.slot]);
    }
  }
}

bool pipelineReady() {
  if (pushQ) return true;
  if (!bandBuf || !bandBuf2) return false;
  pushQ = xQueueCreate(2, sizeof(PushJob));
  slotFree[0] = xSemaphoreCreateBinary();
  slotFree[1] = xSemaphoreCreateBinary();
  if (!pushQ || !slotFree[0] || !slotFree[1]) return false;
  xSemaphoreGive(slotFree[0]);
  xSemaphoreGive(slotFree[1]);
  if (xTaskCreatePinnedToCore(pushTaskFn, "uiPush", 4096, nullptr, 3, nullptr, 0) != pdPASS) {
    vQueueDelete(pushQ);
    pushQ = nullptr;
    return false;
  }
  return true;
}
bool     spansReady = false;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline uint8_t a8(float v) { return (uint8_t)clampf(v + 0.5f, 0, 255); }
inline float smooth(float t) { return t * t * (3.0f - 2.0f * t); }

uint32_t fnv(uint32_t h, const char* s) {
  while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
  return h;
}
uint32_t fnvU(uint32_t h, uint32_t v) {
  for (int i = 0; i < 4; i++) { h ^= (v >> (i * 8)) & 0xFF; h *= 16777619u; }
  return h;
}

// ─── Opasitas UI (berbasis waktu → tidak "pop" meski fps turun) ───
float uiLinAt(unsigned long now) {
  float d = fabsf(uiTarget - uiFrom);
  if (d < 0.001f) return uiTarget;
  float durMs = (uiTarget > uiFrom ? UI_FADE_IN_S : UI_FADE_OUT_S) * 1000.0f * d;
  float p = clampf((now - uiStart) / durMs, 0, 1);
  if (p >= 1.0f) return uiTarget;  // nilai akhir persis (0 atau 1)
  return uiFrom + (uiTarget - uiFrom) * p;
}
void setUiTarget(float t, unsigned long now) {
  if (t == uiTarget) return;
  uiFrom = uiLinAt(now);
  uiTarget = t;
  uiStart = now;
}
bool uiSettled(unsigned long now) { return fabsf(uiLinAt(now) - uiTarget) < 0.001f; }

// ─── Gradient bawaan ───
struct Blob { float x, y, sigma, k; uint8_t r, g, b; };
const Blob BLOBS[] = {
  {  40,  45, 55, 0.80f, 255, 130, 205 },  // pink muda kiri atas
  { 170,  72, 48, 0.90f,  86,  76, 238 },  // biru-ungu kanan atas
  {  62, 142, 42, 0.95f,  44,  42, 205 },  // biru tua (swirl kiri)
  { 112, 108, 58, 0.65f, 128,  58, 220 },  // ungu inti
  { 122, 122, 30, 0.85f,  36,  26, 100 },  // navy di belakang tombol play
  { 205, 172, 52, 0.80f, 245,  32, 152 },  // magenta kanan bawah
  { 100, 208, 44, 0.75f, 255, 140, 205 },  // pink lembut bawah
};

void bakeGradient(uint16_t* out) {
  static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  const int NB = sizeof(BLOBS) / sizeof(BLOBS[0]);
  float inv2s2[NB];
  for (int i = 0; i < NB; i++) inv2s2[i] = 1.0f / (2.0f * BLOBS[i].sigma * BLOBS[i].sigma);

  for (int y = 0; y < 240; y++) {
    for (int x = 0; x < 240; x++) {
      float wx = x + 9.0f * sinf(y * 0.045f + 1.3f);
      float wy = y + 9.0f * sinf(x * 0.050f + 0.4f);
      float r = 250, g = 62, b = 168;  // dasar hot pink
      for (int i = 0; i < NB; i++) {
        float dx = wx - BLOBS[i].x, dy = wy - BLOBS[i].y;
        float w = BLOBS[i].k * expf(-(dx * dx + dy * dy) * inv2s2[i]);
        r += (BLOBS[i].r - r) * w;
        g += (BLOBS[i].g - g) * w;
        b += (BLOBS[i].b - b) * w;
      }
      float d = BAYER[y & 3][x & 3] / 16.0f - 0.5f;  // dithering anti-banding
      int R = (int)(r + d * 8.0f), G = (int)(g + d * 4.0f), B = (int)(b + d * 8.0f);
      out[y * 240 + x] = wg::rgb(clampf(R, 0, 255), clampf(G, 0, 255), clampf(B, 0, 255));
    }
  }
}

void allocUiBuffers() {
  if (!artCopy)  artCopy  = (uint16_t*)ps_malloc(FB_BYTES);
  if (!defBuf)   defBuf   = (uint16_t*)ps_malloc(FB_BYTES);
  if (!fadeFrom) fadeFrom = (uint16_t*)ps_malloc(FB_BYTES);
  if (!fullBuf)  fullBuf  = (uint16_t*)ps_malloc(FB_BYTES);
  if (!bandBuf)  bandBuf  = (uint16_t*)heap_caps_malloc(BAND_ROWS * 240 * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!bandBuf2) bandBuf2 = (uint16_t*)heap_caps_malloc(BAND_ROWS * 240 * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!staticBuf) staticBuf = (uint16_t*)ps_malloc(FB_BYTES);
  if (!artCopy || !defBuf || !fadeFrom || !fullBuf || !staticBuf) Serial.println("[Spotify UI] Gagal alokasi PSRAM!");
}

bool buffersOk() { return artCopy && defBuf && fadeFrom && fullBuf && staticBuf; }

bool artAvailable() {
  if (isBtBgExpired()) return false;
  return albumArtBuf != nullptr && albumArtExpected == 115200 && albumArtVersion > 0;
}

const uint16_t* activeBuf() { return activeSrc == SRC_ART ? artCopy : defBuf; }

float bgFadeT(unsigned long now) {
  return smooth(clampf((now - bgFadeStart) / (float)BG_FADE_MS, 0, 1));
}

// Snapshot background yang sedang tampil -> awal crossfade.
void beginBgTransition(unsigned long now, bool animate) {
  if (animate && bgReady) {
    const uint16_t* act = activeBuf();
    if (bgFading) {
      uint8_t ta = a8(255.0f * bgFadeT(now));
      for (int i = 0; i < NPIX; i++) fadeFrom[i] = wg::blend(fadeFrom[i], act[i], ta);
    } else {
      memcpy(fadeFrom, act, FB_BYTES);
    }
    bgFading = true;
    bgFadeStart = now;
  } else {
    bgFading = false;
  }
  bgReady = true;
  bgVersion++;
}

void loadDefaultBackground() {
  defCustom = false;
  defAnimated = false;
  if (cfgBgPath.length() > 0 && musicBgOpen(cfgBgPath.c_str(), defBuf)) {
    defCustom = true;
    defAnimated = musicBgIsAnimated();
  } else {
    bakeGradient(defBuf);
  }
  defLoaded = true;
}

void showArt(unsigned long now, bool animate) {
  beginBgTransition(now, animate);
  memcpy(artCopy, albumArtBuf, FB_BYTES);
  activeSrc = SRC_ART;
}

void showDefault(unsigned long now, bool animate) {
  beginBgTransition(now, animate);
  activeSrc = SRC_DEFAULT;
}

bool scrimWanted() { return activeSrc == SRC_ART || defCustom; }

// Background yang tampil (dengan crossfade) -> dst.
void composeBg(uint16_t* dst, unsigned long now) {
  const uint16_t* act = activeBuf();
  if (bgFading) {
    uint8_t ta = a8(255.0f * bgFadeT(now));
    for (int i = 0; i < NPIX; i++) dst[i] = wg::blend(fadeFrom[i], act[i], ta);
  } else {
    memcpy(dst, act, FB_BYTES);
  }
}

void buildScrimProfile() {
  // Gelap hanya di area teks atas (judul/artis) & bawah (waktu/lirik);
  // bagian tengah gambar dibiarkan apa adanya.
  for (int y = 0; y < 240; y++) {
    float top = clampf((95.0f - y) / 75.0f, 0, 1);
    float bot = clampf((y - 148.0f) / 62.0f, 0, 1);
    scrimProfile[y] = a8(255.0f * smooth(max(top, bot)));
  }
  scrimProfileReady = true;
}

// ─── Ikon ───
void drawSkipIcon(wg::Surface& s, float cx, float cy, bool next) {
  // Panah melingkar (gaya ikon "10 detik" di referensi), celah di atas.
  const float start = 40.0f, sweep = 280.0f;
  wg::arc(s, cx, cy, BTN_R, 2.0f, start, sweep, WHITE);

  float th = (next ? (start + sweep) : start) * DEG_TO_RAD;
  float ex = cx + BTN_R * sinf(th), ey = cy - BTN_R * cosf(th);
  float tx = cosf(th), ty = sinf(th);           // tangen searah jarum jam
  if (!next) { tx = -tx; ty = -ty; }            // prev = berlawanan jarum jam
  float nx = sinf(th), ny = -cosf(th);          // arah radial
  wg::fillTriangle(s, ex + tx * 4.5f, ey + ty * 4.5f,
                   ex - tx * 1.5f + nx * 4.0f, ey - ty * 1.5f + ny * 4.0f,
                   ex - tx * 1.5f - nx * 4.0f, ey - ty * 1.5f - ny * 4.0f, WHITE);

  // Glyph skip di dalam lingkaran: ▶| atau |◀
  float g = next ? 1.0f : -1.0f;
  wg::fillTriangle(s, cx + g * 2.5f, cy, cx - g * 3.5f, cy - 4.5f, cx - g * 3.5f, cy + 4.5f, WHITE);
  wg::fillRoundRect(s, next ? cx + 2.5f : cx - 4.5f, cy - 4.5f, 2.0f, 9.0f, 0.8f, WHITE);
}

void drawPlayPause(wg::Surface& s, bool playing, float scale) {
  const float cx = SCR_C, cy = DISC_Y;
  if (playing) {
    float h = 18.0f * scale, w = 5.5f * scale, gap = 5.0f * scale;
    wg::fillRoundRect(s, cx - gap / 2 - w, cy - h / 2, w, h, 1.6f, WHITE);
    wg::fillRoundRect(s, cx + gap / 2, cy - h / 2, w, h, 1.6f, WHITE);
  } else {
    float h = 20.0f * scale, w = 17.0f * scale;
    wg::fillTriangle(s, cx - w * 0.36f, cy - h / 2, cx - w * 0.36f, cy + h / 2, cx + w * 0.64f, cy, WHITE);
  }
}

// ─── Lirik: satu ukuran font, word-wrap mengikuti lebar lingkaran ───
float chordW(float y, float r) {
  float dy = fabsf(y - SCR_C);
  if (dy >= r) return 0;
  return 2.0f * sqrtf(r * r - dy * dy);
}

// Jepang/Tionghoa tidak memakai spasi -> boleh dipotong di antara karakter.
bool isCjkBreakable(uint32_t cp) {
  return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFF00 && cp <= 0xFFEF);
}

// Token berikutnya: satu kata (Latin/Korea, dipisah spasi/newline) atau satu karakter CJK.
bool nextToken(const char*& p, char* out, int outSize, bool& spaceBefore) {
  spaceBefore = false;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { spaceBefore = true; p++; }
  if (!*p) return false;
  const char* start = p;
  const char* q = p;
  uint32_t cp = wg::utf8Next(q);
  p = q;
  if (!isCjkBreakable(cp)) {
    while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
      const char* r = p;
      if (isCjkBreakable(wg::utf8Next(r))) break;
      p = r;
    }
  }
  int n = min((int)(p - start), outSize - 1);
  n = wg::utf8Clip(start, n);
  memcpy(out, start, n);
  out[n] = 0;
  return true;
}

void sanitizeUi1Lyric(const char* src, char* dst, int dstSz) {
  int out = 0;
  bool prevSpace = true;
  while (*src && out < dstSz - 1) {
    char c = *src++;
    if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
      if (!prevSpace) {
        dst[out++] = ' ';
        prevSpace = true;
      }
    } else {
      dst[out++] = c;
      prevSpace = false;
    }
  }
  while (out > 0 && dst[out - 1] == ' ') out--;
  dst[out] = 0;
}

uint16_t ui1LyricHash16(const char* s) {
  uint32_t h = 0x811C9DC5u;
  while (*s) {
    h ^= (uint8_t)*s++;
    h *= 0x01000193u;
  }
  return (uint16_t)((h >> 16) ^ (h & 0xFFFFu));
}

bool tryLayout(const char* txt, int nMax, const float* bases, LyricLayout& L, bool force) {
  const wg::Font& f = FONT_LYRIC;
  const float descent = 3.0f;
  L.n = 0; L.font = &FONT_LYRIC; L.dim = false;
  L.hasWordSync = false; L.wordCount = 0; L.totalDurMs = 0;
  char line[TXT_MAX] = "";
  char tok[TXT_MAX];
  char cand[TXT_MAX * 2];
  int li = 0;
  bool sp;
  const char* p = txt;
  int lineByteStart = 0, lineByteEnd = 0;
  while (true) {
    const char* q = p;
    while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
    int tokStart = (int)(q - txt);
    if (!nextToken(p, tok, sizeof(tok), sp)) break;
    int tokEnd = (int)(p - txt);
    snprintf(cand, sizeof(cand), "%s%s%s", line, (line[0] && sp) ? " " : "", tok);
    float maxW = chordW(bases[li] + descent, 104.0f) - 8.0f;
    if (line[0] == 0 || wg::textWidth(f, cand) <= maxW) {
      if (line[0] == 0) lineByteStart = tokStart;
      lineByteEnd = tokEnd;
      int n = wg::utf8Clip(cand, TXT_MAX - 1);
      memcpy(line, cand, n); line[n] = 0;
    } else {
      strcpy(L.lines[li], line);
      L.base[li] = bases[li];
      L.lineByteStart[li] = (uint16_t)lineByteStart;
      L.lineByteEnd[li] = (uint16_t)lineByteEnd;
      li++;
      if (li >= nMax) {
        if (!force) return false;
        // Potong baris terakhir dengan "..."
        char* last = L.lines[nMax - 1];
        float lastMax = chordW(bases[nMax - 1] + descent, 104.0f) - 8.0f;
        int len = strlen(last);
        char tmp[TXT_MAX + 8];
        do {
          snprintf(tmp, sizeof(tmp), "%.*s...", len, last);
          len = wg::utf8Clip(last, len - 1);
        } while (len > 0 && wg::textWidth(f, tmp) > lastMax);
        int n = wg::utf8Clip(tmp, TXT_MAX - 1);
        memcpy(last, tmp, n); last[n] = 0;
        L.n = nMax;
        for (int k = 0; k < L.n; k++) L.lineW[k] = wg::textWidth(*L.font, L.lines[k]);
        return true;
      }
      strcpy(line, tok);
      lineByteStart = tokStart;
      lineByteEnd = tokEnd;
    }
  }
  if (line[0]) {
    strcpy(L.lines[li], line);
    L.base[li] = bases[li];
    L.lineByteStart[li] = (uint16_t)lineByteStart;
    L.lineByteEnd[li] = (uint16_t)lineByteEnd;
    li++;
  }
  L.n = li;
  for (int k = 0; k < L.n; k++) L.lineW[k] = wg::textWidth(*L.font, L.lines[k]);
  return true;
}

bool ui1IsLatinWordByte(uint8_t b) {
  return (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') ||
         (b >= '0' && b <= '9') || b == '\'' || b == '-';
}

// Return: 1 = cocok & terpasang, 0 = payload kosong (clear), -1 = hash tidak cocok (paket baris lain)
int applyUi1WordTimings(const char* cleanTxt, const char* payload, LyricLayout& L, int32_t& outElapsedMs) {
  if (!payload || payload[0] == 0) {
    L.hasWordSync = false;
    L.wordCount = 0;
    L.totalDurMs = 0;
    return 0;
  }
  if (L.dim || L.n == 0 || !cleanTxt || cleanTxt[0] == 0) return -1;
  if (strcmp(visibleText(cleanTxt), cleanTxt) != 0) return -1;

  unsigned int ver = 0, hashHex = 0;
  long elapsed = 0;
  int consumed = 0;
  if (sscanf(payload, "%u|%x|%ld|%n", &ver, &hashHex, &elapsed, &consumed) < 3 || ver != 1 || consumed <= 0) {
    return -1;
  }
  if ((uint16_t)hashHex != ui1LyricHash16(cleanTxt)) return -1;

  L.wordCount = 0;
  L.totalDurMs = 0;
  const char* p = payload + consumed;
  char pref[TXT_MAX], tok[TXT_MAX];
  int prevCe = -1;
  int prevLine = -1;

  while (*p && L.wordCount < UI1_MAX_WORD_SPANS) {
    unsigned int sb = 0, eb = 0;
    unsigned long relStart = 0, dur = 0;
    int n = 0;
    if (sscanf(p, "%u,%u,%lu,%lu%n", &sb, &eb, &relStart, &dur, &n) < 4 || n <= 0) break;
    p += n;
    if (*p == ';') p++;
    if (eb <= sb) continue;
    if (dur < 40) dur = 40;

    for (int li = 0; li < L.n && L.wordCount < UI1_MAX_WORD_SPANS; li++) {
      int cs = max((int)sb, (int)L.lineByteStart[li]);
      int ce = min((int)eb, (int)L.lineByteEnd[li]);
      if (ce <= cs) continue;
      int lineLen = (int)strlen(L.lines[li]);
      int locS = max(0, min(cs - (int)L.lineByteStart[li], lineLen));
      int locE = max(0, min(ce - (int)L.lineByteStart[li], lineLen));
      if (locE <= locS) continue;

      memcpy(pref, L.lines[li], locE);
      pref[locE] = 0;
      int tokLen = locE - locS;
      memcpy(tok, L.lines[li] + locS, tokLen);
      tok[tokLen] = 0;

      float lineX = SCR_C - L.lineW[li] * 0.5f;
      float x1f = lineX + wg::textWidth(*L.font, pref);
      float x0f = (locS == 0) ? lineX : (x1f - wg::textWidth(*L.font, tok));

      bool mergePrev = (L.wordCount > 0 && prevLine == li && cs == prevCe && cs > 0 &&
                        ui1IsLatinWordByte((uint8_t)cleanTxt[cs - 1]) &&
                        ui1IsLatinWordByte((uint8_t)cleanTxt[cs]));
      if (mergePrev) {
        Ui1WordSpan& prev = L.words[L.wordCount - 1];
        int16_t nx1 = (int16_t)ceilf(x1f);
        if (nx1 > prev.x1) prev.x1 = nx1;
        uint32_t newEnd = (uint32_t)relStart + (uint32_t)dur;
        if (newEnd > prev.startMs + prev.durMs) prev.durMs = newEnd - prev.startMs;
        uint32_t animEnd = max(prev.startMs + prev.durMs, prev.startMs + 480u);
        if (animEnd > L.totalDurMs) L.totalDurMs = animEnd;
        prevCe = ce;
        continue;
      }

      if (L.wordCount > 0 && L.words[L.wordCount - 1].lineIdx == li) {
        if (x0f < (float)L.words[L.wordCount - 1].x1) x0f = (float)L.words[L.wordCount - 1].x1;
      }
      if (x1f < x0f + 1.0f) x1f = x0f + 1.0f;

      Ui1WordSpan& ws = L.words[L.wordCount++];
      ws.lineIdx = (uint8_t)li;
      ws.x0      = (int16_t)floorf(x0f);
      ws.x1      = (int16_t)ceilf(x1f);
      ws.startMs = (uint32_t)relStart;
      ws.durMs   = (uint32_t)dur;
      uint32_t animEnd = max(ws.startMs + ws.durMs, ws.startMs + 480u);
      if (animEnd > L.totalDurMs) L.totalDurMs = animEnd;
      prevCe = ce;
      prevLine = li;
    }
  }

  L.hasWordSync = (L.wordCount > 0);
  outElapsedMs = (int32_t)elapsed;
  return L.hasWordSync ? 1 : 0;
}

void layoutLyric(const char* txt, LyricLayout& L) {
  L.n = 0;
  L.dim = false;
  L.hasWordSync = false;
  L.wordCount = 0;
  L.totalDurMs = 0;
  L.font = &FONT_LYRIC;
  sanitizeUi1Lyric(txt ? txt : "", lyricClean, sizeof(lyricClean));
  // Kosong = lagu baru / belum ada lirik -> jangan tampilkan apa pun (bukan "tidak tersedia").
  if (lyricClean[0] == 0) return;
  const char* note = nullptr;
  if (strcmp(lyricClean, "...") == 0) note = "...";  // app sedang mencari lirik
  else if (strcmp(lyricClean, "Lyric Not Found") == 0 || strcmp(lyricClean, "No lyrics") == 0) note = "Lirik tidak tersedia";
  else if (strncmp(lyricClean, "No Internet", 11) == 0) note = "Tidak ada internet";
  if (note) {
    L.n = 1; L.dim = true; L.font = &FONT_NOTE;
    strcpy(L.lines[0], note);
    L.base[0] = TIME_BASE - 2;
    L.lineW[0] = wg::textWidth(*L.font, L.lines[0]);
    return;
  }
  const char* show = visibleText(lyricClean);
  static const float b1[] = {TIME_BASE};
  static const float b2[] = {176.0f, 191.0f};
  static const float b3[] = {171.0f, 185.0f, 199.0f};
  if (tryLayout(show, 1, b1, L, false)) return;
  if (tryLayout(show, 2, b2, L, false)) return;
  tryLayout(show, 3, b3, L, true);
}

void drawLyric(wg::Surface& s, const LyricLayout& L, float dy, float alpha, float elapsedMs) {
  if (L.n == 0 || alpha <= 0.01f) return;
  const int16_t y0 = max((int)LYRIC_CLIP_Y0, (int)s.oy), y1 = min((int)LYRIC_CLIP_Y1, s.oy + s.h);
  if (y1 <= y0) return;
  if (!L.hasWordSync || L.wordCount == 0) {
    wg::TextClip clip = {0, 240, y0, y1, 0};
    uint8_t a = a8(alpha * (L.dim ? 175.0f : 255.0f));
    for (int i = 0; i < L.n; i++) {
      wg::textCentered(s, *L.font, L.lines[i], SCR_C, L.base[i] + roundf(dy), WHITE, a, &clip, a8(a * 0.45f));
    }
    return;
  }

  for (int i = 0; i < L.n; i++) {
    float lineX = SCR_C - L.lineW[i] * 0.5f;
    float baseY = L.base[i] + roundf(dy);

    int firstK = -1, lastK = -1;
    for (int k = 0; k < L.wordCount; k++) {
      if (L.words[k].lineIdx == i) {
        if (firstK < 0) firstK = k;
        lastK = k;
      }
    }

    if (firstK < 0) {
      if (elapsedMs >= (float)L.totalDurMs) {
        wg::TextClip clip = {0, 240, y0, y1, 0};
        uint8_t a = a8(alpha * 255.0f);
        wg::text(s, *L.font, L.lines[i], lineX, baseY, WHITE, a, &clip, a8(a * 0.45f));
      }
      continue;
    }

    int16_t ly0 = (int16_t)max((int)y0, (int)floorf(baseY - 15.0f));
    int16_t ly1 = (int16_t)min((int)y1, (int)ceilf(baseY + 5.5f));
    if (ly1 <= ly0) continue;

    int16_t settledX0 = 0, settledX1 = 0;
    bool hasSettled = false;
    auto flushSettled = [&]() {
      if (!hasSettled || settledX1 <= settledX0) { hasSettled = false; return; }
      wg::TextClip c = {settledX0, settledX1, ly0, ly1, 0};
      uint8_t a = a8(alpha * 255.0f);
      wg::text(s, *L.font, L.lines[i], lineX, baseY, WHITE, a, &c, a8(a * 0.45f));
      hasSettled = false;
    };

    for (int k = firstK; k <= lastK; k++) {
      const Ui1WordSpan& w = L.words[k];
      float startRise = (float)w.startMs - 55.0f;
      if (elapsedMs < startRise) {
        flushSettled();
        continue;
      }

      int16_t cx0 = (k == firstK) ? 0   : (int16_t)(((int)L.words[k - 1].x1 + (int)w.x0) / 2);
      int16_t cx1 = (k == lastK)  ? 240 : (int16_t)(((int)w.x1 + (int)L.words[k + 1].x0) / 2);
      cx0 = (int16_t)constrain((int)cx0, 0, 240);
      cx1 = (int16_t)constrain((int)cx1, (int)cx0, 240);
      if (cx1 <= cx0) continue;

      float animDur = clampf((float)w.durMs * 1.15f, 320.0f, 440.0f);
      float p = clampf((elapsedMs - startRise) / animDur, 0.0f, 1.0f);

      if (p >= 1.0f) {
        if (!hasSettled) { settledX0 = cx0; settledX1 = cx1; hasSettled = true; }
        else { settledX1 = cx1; }
      } else {
        flushSettled();
        float u = 1.0f - p;
        float e = 1.0f - u * u * u;
        float wDy = 10.0f * (1.0f - e);
        uint8_t a = a8(alpha * smooth(clampf(p * 1.18f, 0.0f, 1.0f)) * 255.0f);
        wg::TextClip c = {cx0, cx1, ly0, ly1, 0};
        wg::text(s, *L.font, L.lines[i], lineX, baseY + wDy, WHITE, a, &c, a8(a * 0.45f));
      }
    }
    flushSettled();
  }
}

// ─── Teks judul/artis: statis, atau marquee jika terlalu panjang ───
// Teks yang bergulir TIDAK digambar ke fullBuf. Saat hanya posisinya yang
// berubah, update() cukup menyalin pita barisnya dari fullBuf, menggambar
// teksnya, lalu hanya pita itu yang dikirim ke layar (jauh lebih cepat).
const float    MARQ_GAP   = 40.0f;   // jarak antar pengulangan teks (px)
const float    MARQ_SPEED = 0.030f;  // px per ms (30 px/dtk)
const uint32_t MARQ_PAUSE = 1500;    // diam sebelum mulai bergulir (ms)

struct Marquee {
  const char* text;
  const wg::Font* font;
  float w, base, maxW;
  uint16_t color;
  uint8_t alpha, shadow;
  int16_t clipX0, clipX1, bandY0, bandY1;  // pita baris [bandY0, bandY1)
  bool scrolls;
  unsigned long start;
  int32_t lastQ;   // posisi terakhir yang digambar (satuan 1/4 px)
};
Marquee mTitle  = {titleDisp,  &FONT_TITLE,  0, TITLE_BASE,  TITLE_MAX_W,  WHITE, 255, 110,
                   TITLE_CLIP_X0, TITLE_CLIP_X1, 28, 59, false, 0, -1};
Marquee mArtist = {artistDisp, &FONT_ARTIST, 0, ARTIST_BASE, ARTIST_MAX_W, wg::rgb(240, 232, 255), 225, 100,
                   ARTIST_CLIP_X0, ARTIST_CLIP_X1, 54, 76, false, 0, -1};

void setupMarquee(Marquee& m, unsigned long now) {
  m.w = wg::textWidth(*m.font, m.text);
  m.scrolls = m.w > m.maxW;
  m.start = now;
  m.lastQ = -1;
}

int32_t marqueeQ(const Marquee& m, unsigned long now) {
  const float loopW = m.w + MARQ_GAP;
  const uint32_t cycle = MARQ_PAUSE + (uint32_t)(loopW / MARQ_SPEED);
  uint32_t t = (now - m.start) % cycle;
  float off = (t < MARQ_PAUSE) ? 0.0f : (t - MARQ_PAUSE) * MARQ_SPEED;
  return (int32_t)lroundf(off * 4.0f);
}

// Teks yang muat digambar statis ke fullBuf.
void drawStaticText(wg::Surface& s, const Marquee& m) {
  if (!m.scrolls) wg::textCentered(s, *m.font, m.text, SCR_C, m.base, m.color, m.alpha, nullptr, m.shadow);
}

// Teks bergulir digambar di atas output akhir dengan opasitas UI u.
void drawMarquee(wg::Surface& s, Marquee& m, unsigned long now, float u) {
  if (!m.scrolls) return;
  const int32_t q = marqueeQ(m, now);
  m.lastQ = q;
  if (u <= 0.001f) return;
  const int16_t y0 = max((int)m.bandY0, (int)s.oy), y1 = min((int)m.bandY1, s.oy + s.h);
  if (y1 <= y0) return;
  const float x = m.clipX0 + 4 - q / 4.0f;
  wg::TextClip clip = {m.clipX0, m.clipX1, y0, y1, 12};
  const uint8_t a = a8(m.alpha * u), sh = a8(m.shadow * u);
  wg::textSubpixel(s, *m.font, m.text, x, m.base, m.color, a, &clip, sh);
  wg::textSubpixel(s, *m.font, m.text, x + m.w + MARQ_GAP, m.base, m.color, a, &clip, sh);
}

void refreshTextCache(const char* title, const char* artist, unsigned long now) {
  if (strcmp(title, cachedTitle) != 0) {
    if (cachedTitle[0] != 0) titleChangedAt = now;  // lagu berganti
    strncpy(cachedTitle, title, TXT_MAX - 1); cachedTitle[TXT_MAX - 1] = 0;
    strcpy(titleDisp, visibleText(cachedTitle));
    // Judul pendek: font besar. Terlalu lebar: font kecil, lalu marquee jika masih tidak muat.
    mTitle.font = &FONT_TITLE;
    mTitle.base = TITLE_BASE;
    if (wg::textWidth(FONT_TITLE, titleDisp) > TITLE_MAX_W) {
      mTitle.font = &FONT_TITLE_S;
      mTitle.base = TITLE_BASE - 1.0f;
    }
    setupMarquee(mTitle, now);
  }
  if (strcmp(artist, cachedArtistSrc) != 0 || cachedConn != bleConnected) {
    strncpy(cachedArtistSrc, artist, TXT_MAX - 1); cachedArtistSrc[TXT_MAX - 1] = 0;
    cachedConn = bleConnected;
    const char* src = bleConnected ? visibleText(artist) : "Bluetooth belum terhubung";
    strncpy(artistDisp, src, TXT_MAX - 1); artistDisp[TXT_MAX - 1] = 0;
    setupMarquee(mArtist, now);
  }
}

float itemGlow(int item, unsigned long now) {
  float g = focusAmt[item];
  if (item == flashItem && now < flashUntil) g += 1.3f * (flashUntil - now) / (float)FLASH_MS;
  return g;
}

// Layer statis (semua elemen kecuali ring progress, waktu, dan teks bergulir) -> staticBuf.
// Hanya dirender ulang saat isinya berubah (fokus, lirik, tombol, background, ...).
void renderStatic(unsigned long now) {
  wg::Surface s = {staticBuf, 240, 240};
  composeBg(staticBuf, now);

  // Penggelap atas/bawah supaya teks terbaca di atas album art / gambar.
  if (scrimAmt > 0.01f) {
    if (!scrimProfileReady) buildScrimProfile();
    uint8_t rows[240];
    for (int y = 0; y < 240; y++) rows[y] = (uint8_t)((scrimProfile[y] * (uint32_t)a8(SCRIM_MAX * scrimAmt)) / 255);
    wg::darkenRows(staticBuf, 240, 240, rows);
  }

  // Disc tombol play: navy di atas gradient, kaca gelap di atas gambar.
  wg::fillCircle(s, SCR_C, DISC_Y + 1.5f, DISC_R + 3.0f, 0x0000, 45);
  uint16_t discCol = wg::blend(wg::rgb(30, 22, 72), wg::rgb(8, 8, 12), a8(255 * scrimAmt));
  wg::fillCircle(s, SCR_C, DISC_Y, DISC_R, discCol, a8(228 - 70 * scrimAmt));
  wg::arc(s, SCR_C, SCR_C, RING_R, 2.0f, 0, 360, WHITE, 70);

  // Judul & artis (yang bergulir digambar terpisah, lihat drawMarquee)
  drawStaticText(s, mTitle);
  drawStaticText(s, mArtist);

  // Tombol prev / next (bayangan lembut agar terbaca di atas gambar terang)
  for (int i = 0; i < 2; i++) {
    int item = i == 0 ? F_PREV : F_NEXT;
    float bx = SCR_C + (i == 0 ? -BTN_DX : BTN_DX);
    if (scrimAmt > 0.01f) wg::fillCircle(s, bx, DISC_Y, BTN_R + 5.0f, 0x0000, a8(60 * scrimAmt));
    float g = itemGlow(item, now);
    if (g > 0.01f) wg::fillCircle(s, bx, DISC_Y, BTN_R + 6.0f, WHITE, a8(clampf(70.0f * g, 0, 200)));
    drawSkipIcon(s, bx, DISC_Y, item == F_NEXT);
  }

  // Tombol play / pause
  float gp = itemGlow(F_PLAY, now);
  if (gp > 0.01f) {
    wg::fillCircle(s, SCR_C, DISC_Y, DISC_R, WHITE, a8(clampf(26.0f * gp, 0, 90)));
    wg::arc(s, SCR_C, DISC_Y, DISC_R + 11.0f, 2.0f, 0, 360, WHITE, a8(clampf(110.0f * gp, 0, 230)));
  }
  drawPlayPause(s, isPlaying, 1.0f + 0.08f * clampf(gp, 0, 1));

  // ••• (keluar)
  float gm = itemGlow(F_MORE, now);
  if (gm > 0.01f) wg::fillRoundRect(s, SCR_C - 17, DOTS_Y - 6, 34, 12, 6, WHITE, a8(clampf(60.0f * gm, 0, 200)));
  uint8_t da = a8(clampf(170.0f + 85.0f * gm, 0, 255));
  for (int i = -1; i <= 1; i++) wg::fillCircle(s, SCR_C + i * 7.0f, DOTS_Y, 1.8f, WHITE, da);
}

// Layer dinamis (berubah tiap detik): ring progress & waktu di atas layer statis -> fullBuf.
void renderDynamic(float progress) {
  memcpy(fullBuf, staticBuf, FB_BYTES);
  wg::Surface s = {fullBuf, 240, 240};
  float sweep = 360.0f * progress;
  if (sweep > 0.5f) {
    wg::arc(s, SCR_C, SCR_C, RING_R, 3.0f, 0, sweep, WHITE);
    wg::arc(s, SCR_C, DISC_Y, DISC_ARC_R, 2.0f, 0, sweep, WHITE, 235);
  }
  // Waktu (m:ss) — memudar keluar saat mode lirik
  float timeA = 1.0f - modeAmt;
  if (timeA > 0.01f) {
    uint32_t sec = (uint32_t)(animPosition + 0.5f);
    char tbuf[12];
    snprintf(tbuf, sizeof(tbuf), "%lu:%02lu", (unsigned long)(sec / 60), (unsigned long)(sec % 60));
    uint8_t a = a8(255 * timeA);
    wg::textCentered(s, FONT_TIME, tbuf, SCR_C, TIME_BASE, WHITE, a, nullptr, a8(a * 0.45f));
  }
  drawnSweep = sweep;
  dynModeAmt = modeAmt;
}

// Status overlay lirik (berubah selama animasi ganti baris / ganti mode / sweep kata).
uint32_t lyricOverlaySig(unsigned long now) {
  if (modeAmt <= 0.01f) return 0;
  float t = clampf((now - lyricAnimStart) / (float)LYRIC_ANIM_MS, 0, 1);
  uint32_t h = fnvU(2166136261u, lyrSerial);
  h = fnvU(h, (uint32_t)(t * 1000.0f));
  h = fnvU(h, (uint32_t)(modeAmt * 1000.0f));
  if (lyrCur.hasWordSync) {
    uint32_t shiftedMs = (uint32_t)clampf(wordClockMs + 100.0f, 0.0f, (float)lyrCur.totalDurMs + 220.0f);
    h = fnvU(h, shiftedMs / 16u);
  }
  return h;
}

// Lirik: geser naik + cross-fade saat baris berganti, dengan opasitas UI u.
void drawLyricOverlay(wg::Surface& s, unsigned long now, float u) {
  if (modeAmt <= 0.01f || u <= 0.001f) return;
  float t = clampf((now - lyricAnimStart) / (float)LYRIC_ANIM_MS, 0, 1);
  float lu = 1.0f - t;
  float e = 1.0f - lu * lu * lu * lu;
  float fade = smooth(t);
  if (t < 1.0f) {
    float oldFade = lyrCur.hasWordSync ? smooth(clampf(t * 1.65f, 0.0f, 1.0f)) : fade;
    if (oldFade < 0.995f) {
      drawLyric(s, lyrOld, -12.0f * e, modeAmt * u * (1.0f - oldFade), (float)lyrOld.totalDurMs + 1000.0f);
    }
  }
  if (lyrCur.hasWordSync) {
    drawLyric(s, lyrCur, 0.0f, modeAmt * u, wordClockMs);
  } else {
    drawLyric(s, lyrCur, 12.0f * (1.0f - e), modeAmt * u * fade, wordClockMs);
  }
}

// Baris yang berubah saat hanya layer dinamis yang berganti (detik berjalan).
void dynamicDirtyRows(float oldSweep, float newSweep, int& y0, int& y1) {
  float a0 = min(oldSweep, newSweep), a1 = max(oldSweep, newSweep);
  if (a1 - a0 > 0.001f) {
    int bx0, by0, bx1, by1;
    wg::arcBounds(SCR_C, SCR_C, RING_R, 3.0f, a0, a1 - a0, bx0, by0, bx1, by1);
    y0 = min(y0, by0); y1 = max(y1, by1 + 1);
    wg::arcBounds(SCR_C, DISC_Y, DISC_ARC_R, 2.0f, a0, a1 - a0, bx0, by0, bx1, by1);
    y0 = min(y0, by0); y1 = max(y1, by1 + 1);
  }
  y0 = min(y0, (int)TIME_BASE - 16);  // baris waktu
  y1 = max(y1, (int)TIME_BASE + 7);
}

void buildSpans() {
  for (int y = 0; y < 240; y++) {
    float dy = y + 0.5f - SCR_C;
    float half = sqrtf(max(0.0f, SCR_C * SCR_C - dy * dy));
    spanX0[y] = (int16_t)max(0, (int)floorf(SCR_C - half));
    spanX1[y] = (int16_t)min(240, (int)ceilf(SCR_C + half));
  }
  spansReady = true;
}

// Frame penuh: blend background & frame UI per pita, gambar teks bergulir, kirim.
void pushFullFrameBanded(float u, unsigned long now) {
  if (!spansReady) buildSpans();
  const uint8_t ua = a8(255.0f * u);
  const bool fadeBg = bgFading;
  const uint8_t ta = fadeBg ? a8(255.0f * bgFadeT(now)) : 0;
  const uint16_t* act = activeBuf();
  const bool async = pipelineReady();
  int band = 0;
  for (int by = 0; by < 240; by += BAND_ROWS, band++) {
    const int bh = min(BAND_ROWS, 240 - by);
    const uint8_t slot = async ? (band & 1) : 0;
    uint16_t* bandBuf = slot ? bandBuf2 : ::bandBuf;
    if (async) xSemaphoreTake(slotFree[slot], portMAX_DELAY);  // tunggu pita ini selesai dikirim
    int x0 = 240, x1 = 0;
    for (int r = 0; r < bh; r++) { x0 = min(x0, (int)spanX0[by + r]); x1 = max(x1, (int)spanX1[by + r]); }
    const int w = x1 - x0;
    for (int r = 0; r < bh; r++) {
      const int base = (by + r) * 240;
      uint16_t* dst = bandBuf + r * 240;
      if (!fadeBg && ua == 255) { memcpy(dst + x0, fullBuf + base + x0, w * 2); continue; }
      if (!fadeBg && ua == 0)   { memcpy(dst + x0, act + base + x0, w * 2); continue; }
      for (int x = x0; x < x1; x++) {
        const int i = base + x;
        const uint16_t b = fadeBg ? wg::blend(fadeFrom[i], act[i], ta) : act[i];
        dst[x] = (ua == 0) ? b : wg::blend(b, fullBuf[i], ua);
      }
    }
    wg::Surface bs = {bandBuf, 240, (int16_t)bh, (int16_t)by};
    drawMarquee(bs, mTitle, now, u);
    drawMarquee(bs, mArtist, now, u);
    drawLyricOverlay(bs, now, u);
    if (async) {
      PushJob j = {(int16_t)x0, (int16_t)by, (int16_t)w, (int16_t)bh, bandBuf + x0, slot};
      xQueueSend(pushQ, &j, portMAX_DELAY);
    } else {
      uint32_t tp = micros();
      pushRect(x0, by, w, bh, bandBuf + x0, 240);
      usPushFull += micros() - tp;
    }
  }
  if (async) {
    // Tunggu semua pita terkirim sebelum layar/SPI dipakai lagi.
    for (int k = 0; k < 2; k++) { xSemaphoreTake(slotFree[k], portMAX_DELAY); xSemaphoreGive(slotFree[k]); }
    usPushFull += usPushAsync;
    usPushAsync = 0;
  }
}

// Gabungkan background & frame UI sesuai opasitas UI -> canvas.
void composeOutput(uint16_t* out, float u, unsigned long now) {
  if (u >= 0.999f) { memcpy(out, fullBuf, FB_BYTES); return; }
  if (u <= 0.001f) { composeBg(out, now); return; }
  const uint8_t ua = a8(255.0f * u);
  const uint16_t* act = activeBuf();
  if (!spansReady) buildSpans();
  if (bgFading) {
    uint8_t ta = a8(255.0f * bgFadeT(now));
    for (int y = 0; y < 240; y++) {
      for (int i = y * 240 + spanX0[y], e = y * 240 + spanX1[y]; i < e; i++)
        out[i] = wg::blend(wg::blend(fadeFrom[i], act[i], ta), fullBuf[i], ua);
    }
  } else {
    for (int y = 0; y < 240; y++) {
      for (int i = y * 240 + spanX0[y], e = y * 240 + spanX1[y]; i < e; i++)
        out[i] = wg::blend(act[i], fullBuf[i], ua);
    }
  }
}

void drawReceivingMedia(Adafruit_GFX* display) {
  display->fillScreen(COLOR_BG);
  display->setFont(nullptr);
  display->setTextSize(1);
  display->setTextColor(COLOR_FG);
  display->setCursor(20, 80);
  display->print("MENERIMA MEDIA...");
  display->setCursor(20, 105);
  display->print(mediaFileName);

  int prog = SpotifyRemote.getMediaProgress();
  int barW = 180, barX = 30, barY = 140, barH = 12;
  display->drawRect(barX, barY, barW, barH, COLOR_FG);
  int fillW = (int)((prog * barW) / 100);
  if (fillW > 0) display->fillRect(barX, barY, fillW, barH, COLOR_FG);

  display->setCursor(100, 165);
  display->printf("%d%%", prog);
}

}  // namespace

namespace {
void debugTick(unsigned long now) {
  if (!fpsLog) return;
  if (fpsWindow == 0) fpsWindow = now;
  if (now - fpsWindow >= 1000) {
    float u = smooth(uiLinAt(now));
    Serial.printf("[UI] t=%4.1fs fps=%2lu (penuh=%lu parsial=%lu) ui=%.2f | render=%lums compose=%lums pushFull=%lums pushPart=%lums\n",
                  (now - debugStart) / 1000.0f, (unsigned long)(fpsFull + fpsPartial),
                  (unsigned long)fpsFull, (unsigned long)fpsPartial, u,
                  (unsigned long)(usRender / 1000), (unsigned long)(usCompose / 1000),
                  (unsigned long)(usPushFull / 1000), (unsigned long)(usPushPart / 1000));
    fpsFull = fpsPartial = 0;
    usRender = usCompose = usPushFull = usPushPart = 0;
    fpsWindow = now;
  }
}
}  // namespace

// ─── Pengaturan layar musik (disimpan di NVS "music") ───
bool SpotifyRemoteClass::getAutoHide() { return cfgAutoHide; }

void SpotifyRemoteClass::setAutoHide(bool on) {
  cfgAutoHide = on;
  Preferences prefs;
  prefs.begin("music", false);
  prefs.putBool("autohide", on);
  prefs.end();
}

String SpotifyRemoteClass::getDefaultBackground() { return cfgBgPath; }

void SpotifyRemoteClass::setDefaultBackground(const String& path) {
  cfgBgPath = path;
  Preferences prefs;
  prefs.begin("music", false);
  prefs.putString("bg", path);
  prefs.end();
  defLoaded = false;  // dimuat ulang saat layar musik dibuka
}

void SpotifyRemoteClass::notifyTouch() {
  unsigned long now = millis();
  lastInteraction = now;
  if (uiTarget < 0.5f || uiLinAt(now) < 0.5f) {
    // UI sedang tersembunyi: sentuhan ini hanya memunculkan UI.
    swallowAction = true;
    swallowUntil = now + WAKE_SWALLOW_MS;
  }
  setUiTarget(1.0f, now);
}

void SpotifyRemoteClass::enterScreen() {
  unsigned long now = millis();
  focus = F_PLAY;
  for (int i = 0; i < F_COUNT; i++) focusAmt[i] = (i == focus) ? 1.0f : 0.0f;
  modeAmt = lyricMode ? 1.0f : 0.0f;
  exitReq = false;
  flashItem = -1;
  forceRedraw = true;
  fullValid = false;
  staticValid = false;
  lastFrame = 0;
  cachedTitle[0] = 0;
  cachedArtistSrc[0] = 0;
  lyricSrc[0] = 0;
  lyricClean[0] = 0;
  seenLyricWordsVer = 0;
  wordClockMs = 0.0f;
  wordClockLastTickMs = now;
  mTitle.start = mArtist.start = now;
  mTitle.lastQ = mArtist.lastQ = -1;
  lyricAnimStart = 0;
  lyricDrawnSig = 0xFFFFFFFFu;
  dynModeAmt = -1;
  lastInteraction = now;
  uiFrom = uiTarget = 1.0f;
  uiStart = now;
  shownU = -1;
  swallowAction = false;

  allocUiBuffers();
  if (!buffersOk()) return;
  if (!defLoaded) loadDefaultBackground();
  if (!bgReady || activeSrc == SRC_DEFAULT || (activeSrc == SRC_ART && !artAvailable())) {
    if (artAvailable() && albumArtReady) {
      seenArtVersion = albumArtVersion;
      showArt(now, false);
    } else {
      seenArtVersion = albumArtVersion;
      showDefault(now, false);
    }
  }
  bgFading = false;
  scrimAmt = scrimWanted() ? 1.0f : 0.0f;
}

void SpotifyRemoteClass::leaveScreen() {
  // GIF background dibebaskan dari PSRAM; dibuka lagi saat layar musik dibuka.
  if (defAnimated) {
    musicBgClose();
    defLoaded = false;
    defAnimated = false;
  }
}

bool SpotifyRemoteClass::exitRequested() {
  bool r = exitReq;
  exitReq = false;
  return r;
}

bool SpotifyRemoteClass::update(int btnAction, GFXcanvas16* canvas) {
  unsigned long now = millis();
  if (!buffersOk()) return false;

  // Uji otomatis (#UITEST): sentuh di detik ke-13, keluar setelah durasi uji.
  if (fpsLog) {
    static const char* DEMO[] = {"I've been searching for the meaning of my life",
                                 "Every road leads me back to you",
                                 "沈むように溶けてゆくように", "Get back to me"};
    if (now - debugLyricAt >= 1500) {
      debugLyricAt = now;
      strncpy(lyricActive, DEMO[debugLyricIdx++ % 4], TXT_MAX - 1);
    }
    if (!debugTouched && now - debugStart >= 13000) { debugTouched = true; notifyTouch(); }
    if ((long)(now - debugEnd) >= 0) {
      fpsLog = false;
      exitReq = true;
      lyricMode = debugPrevLyricMode;
      Serial.println("[UI] uji selesai");
    }
  }

  // ─── Input & auto-hide ───
  if (btnAction != 0) {
    lastInteraction = now;
    if (swallowAction) {
      if ((long)(now - swallowUntil) < 0) btnAction = 0;  // aksi dari sentuhan pembangun
      swallowAction = false;
    }
    setUiTarget(1.0f, now);
  }
  if (cfgAutoHide && uiTarget > 0.5f && now - lastInteraction >= UI_IDLE_MS) setUiTarget(0.0f, now);
  if (!cfgAutoHide && uiTarget < 0.5f) setUiTarget(1.0f, now);

  if (!receivingMedia) {
    if (btnAction == 1) {
      focus = (focus + 1) % F_COUNT;
    } else if (btnAction == 2) {
      flashItem = focus;
      flashUntil = now + FLASH_MS;
      if (focus == F_PREV) {
        sendControlCommand(CTRL_PREV);
      } else if (focus == F_NEXT) {
        sendControlCommand(CTRL_NEXT);
      } else if (focus == F_PLAY) {
        sendControlCommand(CTRL_PAUSE);
        if (bleConnected) { isPlaying = !isPlaying; lastPosUpdate = now; }  // respons instan
      } else if (focus == F_MORE) {
        exitReq = true;
      }
    } else if (btnAction == 3) {
      lyricMode = !lyricMode;
    }
  }

  // ─── Timer posisi lagu ───
  if (isPlaying && (now - lastPosUpdate >= 1000)) {
    lastPosUpdate = now;
    if (localPosition < songDuration) localPosition++;
  }

  // ─── Snapshot data dari BLE ───
  char title[TXT_MAX], artist[TXT_MAX], lyric[TXT_MAX], wordsCopy[LYRIC_WORDS_MAX];
  uint32_t wordsRecv = 0, wordsVer = 0;
  strncpy(title, songTitle, TXT_MAX - 1); title[TXT_MAX - 1] = 0;
  strncpy(artist, songArtist, TXT_MAX - 1); artist[TXT_MAX - 1] = 0;
  portENTER_CRITICAL(&lyricMux);
  strncpy(lyric, lyricActive, TXT_MAX - 1); lyric[TXT_MAX - 1] = 0;
  strncpy(wordsCopy, lyricWordsBuf, LYRIC_WORDS_MAX - 1); wordsCopy[LYRIC_WORDS_MAX - 1] = 0;
  wordsRecv = lyricWordsRecvMs;
  wordsVer  = lyricWordsVersion;
  portEXIT_CRITICAL(&lyricMux);

  // Lagu berganti -> munculkan UI (fade-in), lalu memudar lagi 10 dtk kemudian.
  static char wakeTitle[TXT_MAX] = "";
  if (strcmp(title, wakeTitle) != 0) {
    if (wakeTitle[0] != 0) {
      lastInteraction = now;
      setUiTarget(1.0f, now);
    }
    strcpy(wakeTitle, title);
  }
  // Lagu di-pause -> UI tetap tampil; hitungan 10 dtk baru mulai saat lagu dilanjutkan.
  if (!isPlaying) {
    lastInteraction = now;
    setUiTarget(1.0f, now);
  }

  refreshTextCache(title, artist, now);
  if (wordClockLastTickMs != 0 && isPlaying && lyrCur.hasWordSync) {
    unsigned long dw = now - wordClockLastTickMs;
    if (dw > 100UL) dw = 100UL;
    wordClockMs += (float)dw;
  }
  wordClockLastTickMs = now;

  if (strcmp(lyric, lyricSrc) != 0) {
    strcpy(lyricSrc, lyric);
    lyrOld = lyrCur;
    layoutLyric(lyricSrc, lyrCur);
    int32_t el = 0;
    if (applyUi1WordTimings(lyricClean, wordsCopy, lyrCur, el) == 1) {
      int32_t rawAge = (int32_t)(now - wordsRecv);
      uint32_t age = (isPlaying && rawAge > 0) ? min((uint32_t)rawAge, 2000u) : 0u;
      wordClockMs = (float)el + (float)age;
      seenLyricWordsVer = wordsVer;
    } else {
      wordClockMs = 0.0f;
    }
    lyricAnimStart = now;
    lyrSerial++;
  } else if (wordsVer != seenLyricWordsVer) {
    seenLyricWordsVer = wordsVer;
    int32_t el = 0;
    int rc = applyUi1WordTimings(lyricClean, wordsCopy, lyrCur, el);
    if (rc == 1) {
      int32_t rawAge = (int32_t)(now - wordsRecv);
      uint32_t age = (isPlaying && rawAge > 0) ? min((uint32_t)rawAge, 2000u) : 0u;
      wordClockMs = (float)el + (float)age;
      lyrSerial++;
    } else if (rc == 0) {
      lyrSerial++;
    }
  }

  if (receivingMedia) {
    static unsigned long lastRecvDraw = 0;
    if (now - lastRecvDraw >= 100) {
      lastRecvDraw = now;
      drawReceivingMedia(canvas);
      dirtyY0 = 0;
      dirtyH = 240;
      dirtyCount = 1;
      dirtyRY0[0] = 0;
      dirtyRH[0] = 240;
      forceRedraw = true;  // gambar ulang player setelah transfer selesai
      return true;
    }
    return false;
  }

  // ─── Background ───
  uint32_t artV = albumArtVersion;
  if (artV != seenArtVersion && artAvailable()) {
    seenArtVersion = artV;
    showArt(now, true);                       // album art baru -> crossfade masuk
  } else if (activeSrc == SRC_ART && isBtBgExpired()) {
    // BT terputus >= 5 detik -> crossfade kembali ke background sesuai Settings
    if (!defLoaded) loadDefaultBackground();
    seenArtVersion = artV;
    showDefault(now, true);
  }
  if (titleChangedAt != 0 && now - titleChangedAt >= ART_STALE_MS) {
    // Lagu berganti tanpa album art baru -> art lama tidak relevan.
    if (activeSrc == SRC_ART && (long)(titleChangedAt - albumArtTime) > (long)ART_STALE_MS) showDefault(now, true);
    titleChangedAt = 0;
  }
  if (bgFading && now - bgFadeStart >= BG_FADE_MS) { bgFading = false; bgVersion++; }
  if (defAnimated && activeSrc == SRC_DEFAULT && musicBgNextFrame(defBuf, now)) bgVersion++;  // frame GIF baru

  // ─── Perlu render? ───
  const float uLin = uiLinAt(now);
  const bool uiVisibleNow = uLin > 0.001f || uiTarget > 0.5f;
  const float scrimTarget = scrimWanted() ? 1.0f : 0.0f;

  bool uiAnim = false;  // animasi di dalam frame UI
  for (int i = 0; i < F_COUNT; i++) {
    if (fabsf(focusAmt[i] - (i == focus ? 1.0f : 0.0f)) > 0.01f) uiAnim = true;
  }
  if (fabsf(scrimAmt - scrimTarget) > 0.01f) uiAnim = true;
  if (now < flashUntil) uiAnim = true;
  const bool modeAnim = fabsf(modeAmt - (lyricMode ? 1.0f : 0.0f)) > 0.01f;  // toggle mode lirik

  // Isi layer statis (tanpa posisi lagu) & layer dinamis (posisi tiap detik)
  uint32_t ssig = 2166136261u;
  ssig = fnv(ssig, title);
  ssig = fnv(ssig, artistDisp);
  ssig = fnvU(ssig, (isPlaying ? 1 : 0) | (bleConnected ? 2 : 0) | (focus << 4));
  const uint32_t dsig = fnvU(fnvU(2166136261u, localPosition), songDuration);

  static uint32_t shownBgVersion = 0;
  const bool staticStale = !staticValid || ssig != staticSig || staticBgVersion != bgVersion || uiAnim || bgFading;
  const bool dynStale = staticStale || !fullValid || dsig != dynSig || modeAnim || dynModeAmt != modeAmt;
  // UI tampil 100% & tidak sedang fade -> boleh update parsial (pita baris saja).
  const bool uiFull = uiTarget > 0.5f && uLin >= 1.0f;
  // Frame penuh: selama fade (setiap frame, sampai opasitas akhir persis tercapai),
  // background berubah, atau layer statis berubah.
  const bool fullFrame = forceRedraw || !uiSettled(now) || smooth(uLin) != shownU || bgFading ||
                         shownBgVersion != bgVersion || (uiVisibleNow && staticStale);
  // Hanya detik berjalan / mode lirik: cukup baris ring progress & waktu yang dikirim.
  const bool dynOnly = !fullFrame && uiFull && dynStale;

  // Marquee bergerak? (cukup pita barisnya)
  bool marqMoved = false;
  if (uiFull) {
    if (mTitle.scrolls && marqueeQ(mTitle, now) != mTitle.lastQ) marqMoved = true;
    if (mArtist.scrolls && marqueeQ(mArtist, now) != mArtist.lastQ) marqMoved = true;
  }
  // Lirik berganti / beranimasi? (cukup pita baris lirik)
  const uint32_t lyrSig = lyricOverlaySig(now);
  const bool lyricMoved = uiFull && lyrSig != lyricDrawnSig;
  if (!fullFrame && !dynOnly && !marqMoved && !lyricMoved) return false;
  if (now - lastFrame < FRAME_MS) return false;

  // ─── Langkah animasi (dt dibatasi agar tidak melompat setelah jeda) ───
  float dt = (lastFrame == 0) ? 0.0f : (now - lastFrame) / 1000.0f;
  if (dt > 0.05f) dt = 0.05f;
  float kFast = 1.0f - expf(-dt * 14.0f);
  float kBg   = 1.0f - expf(-dt * 5.0f);
  for (int i = 0; i < F_COUNT; i++) {
    float target = (i == focus) ? 1.0f : 0.0f;
    focusAmt[i] += (target - focusAmt[i]) * kFast;
    if (fabsf(target - focusAmt[i]) < 0.01f) focusAmt[i] = target;
  }
  float modeTarget = lyricMode ? 1.0f : 0.0f;
  modeAmt += (modeTarget - modeAmt) * kFast;
  if (fabsf(modeTarget - modeAmt) < 0.01f) modeAmt = modeTarget;
  animPosition = localPosition;  // ring progress maju per detik, tidak perlu animasi
  scrimAmt += (scrimTarget - scrimAmt) * kBg;
  if (fabsf(scrimTarget - scrimAmt) < 0.01f) scrimAmt = scrimTarget;

  lastFrame = now;
  forceRedraw = false;

  const float u = smooth(uLin);
  uint16_t* out = canvas->getBuffer();
  wg::Surface os = {out, 240, 240};
  const float progress = (songDuration > 0) ? clampf(animPosition / (float)songDuration, 0, 1) : 0.0f;

  if (fullFrame) {
    if (u > 0.001f) {
      uint32_t t0 = micros();
      if (staticStale) {
        renderStatic(now);
        staticValid = true;
        staticSig = ssig;
        staticBgVersion = bgVersion;
      }
      if (dynStale) {
        renderDynamic(progress);
        fullValid = true;
        dynSig = dsig;
      }
      usRender += micros() - t0;
    }
    shownBgVersion = bgVersion;
    shownU = u;
    fpsFull++;
    if (pushRect && bandBuf) {
      // Jalur cepat: blend + kirim per pita (canvas tidak dipakai).
      uint32_t t1 = micros();
      pushFullFrameBanded(u, now);
      usCompose += micros() - t1;  // total frame (blend & kirim berjalan paralel)
      lyricDrawnSig = lyrSig;
      debugTick(now);
      return false;  // sudah dikirim langsung ke layar
    }
    uint32_t t1 = micros();
    composeOutput(out, u, now);
    drawMarquee(os, mTitle, now, u);
    drawMarquee(os, mArtist, now, u);
    drawLyricOverlay(os, now, u);
    lyricDrawnSig = lyrSig;
    usCompose += micros() - t1;
    dirtyY0 = 0;
    dirtyH = 240;
    dirtyCount = 1;
    dirtyRY0[0] = 0;
    dirtyRH[0] = 240;
  } else {
    // UI tampil penuh: salin hanya pita baris yang berubah dari fullBuf, lalu
    // gambar teks bergulir / lirik di atasnya. Pita yang berjauhan dikirim terpisah.
    struct Range { int y0, y1; };
    Range rr[8];
    int nr = 0;
    auto addRange = [&](int a, int b) {
      a = max(a, 0); b = min(b, 240);
      if (b > a && nr < 8) rr[nr++] = {a, b};
    };
    if (dynOnly) {
      uint32_t t0 = micros();
      float oldSweep = drawnSweep;
      renderDynamic(progress);
      fullValid = true;
      dynSig = dsig;
      int a = 240, b = 0;
      dynamicDirtyRows(oldSweep, drawnSweep, a, b);
      addRange(a, b);
      usRender += micros() - t0;
    }
    if (marqMoved) {
      if (mTitle.scrolls)  addRange(mTitle.bandY0, mTitle.bandY1);
      if (mArtist.scrolls) addRange(mArtist.bandY0, mArtist.bandY1);
    }
    if (lyricMoved) addRange(LYRIC_CLIP_Y0, LYRIC_CLIP_Y1);

    // Pita marquee / lirik yang tersentuh harus digambar utuh -> perluas rentangnya.
    const Range bands[3] = {{mTitle.scrolls ? mTitle.bandY0 : -1, mTitle.bandY1},
                            {mArtist.scrolls ? mArtist.bandY0 : -1, mArtist.bandY1},
                            {LYRIC_CLIP_Y0, LYRIC_CLIP_Y1}};
    for (int pass = 0; pass < 2; pass++) {
      for (int k = 0; k < nr; k++) {
        for (const Range& b : bands) {
          if (b.y0 >= 0 && b.y0 < rr[k].y1 && b.y1 > rr[k].y0) {
            rr[k].y0 = min(rr[k].y0, b.y0);
            rr[k].y1 = max(rr[k].y1, b.y1);
          }
        }
      }
    }
    // Urutkan & gabungkan rentang yang bertumpuk / berdekatan (< 8 baris).
    for (int a = 1; a < nr; a++) {
      for (int b = a; b > 0 && rr[b].y0 < rr[b - 1].y0; b--) { Range t = rr[b]; rr[b] = rr[b - 1]; rr[b - 1] = t; }
    }
    int m = 0;
    for (int k = 0; k < nr; k++) {
      if (m > 0 && rr[k].y0 <= rr[m - 1].y1 + 8) rr[m - 1].y1 = max(rr[m - 1].y1, rr[k].y1);
      else rr[m++] = rr[k];
    }
    nr = min(m, MAX_DIRTY);
    if (nr == 0) return false;

    auto covered = [&](int a, int b) {
      for (int k = 0; k < nr; k++) if (a >= rr[k].y0 && b <= rr[k].y1) return true;
      return false;
    };
    for (int k = 0; k < nr; k++) {
      memcpy(out + rr[k].y0 * 240, fullBuf + rr[k].y0 * 240, (size_t)(rr[k].y1 - rr[k].y0) * 240 * 2);
    }
    if (mTitle.scrolls && covered(mTitle.bandY0, mTitle.bandY1)) drawMarquee(os, mTitle, now, 1.0f);
    if (mArtist.scrolls && covered(mArtist.bandY0, mArtist.bandY1)) drawMarquee(os, mArtist, now, 1.0f);
    if (covered(LYRIC_CLIP_Y0, LYRIC_CLIP_Y1)) {
      drawLyricOverlay(os, now, 1.0f);
      lyricDrawnSig = lyrSig;
    }
    dirtyCount = nr;
    for (int k = 0; k < nr; k++) { dirtyRY0[k] = rr[k].y0; dirtyRH[k] = rr[k].y1 - rr[k].y0; }
    dirtyY0 = rr[0].y0;
    dirtyH = rr[nr - 1].y1 - rr[0].y0;
    fpsPartial++;
  }
  debugTick(now);
  return true;
}

void SpotifyRemoteClass::debugPushTime(uint32_t us, bool full) {
  if (full) usPushFull += us; else usPushPart += us;
}

void SpotifyRemoteClass::setPushRect(PushRectFn fn) { pushRect = fn; }

int SpotifyRemoteClass::getDirtyRanges(int16_t* y0, int16_t* h, int maxCount) {
  int n = min(dirtyCount, maxCount);
  for (int k = 0; k < n; k++) { y0[k] = dirtyRY0[k]; h[k] = dirtyRH[k]; }
  return n;
}

void SpotifyRemoteClass::getDirtyRows(int16_t& y0, int16_t& h) {
  y0 = dirtyY0;
  h = dirtyH;
}

void SpotifyRemoteClass::debugBegin(const char* title, const char* artist, uint32_t durationMs) {
  strncpy(songTitle, title, TXT_MAX - 1); songTitle[TXT_MAX - 1] = 0;
  strncpy(songArtist, artist, TXT_MAX - 1); songArtist[TXT_MAX - 1] = 0;
  songDuration = 215;
  localPosition = 42;
  isPlaying = true;
  lastPosUpdate = millis();
  debugStart = millis();
  debugEnd = debugStart + durationMs;
  debugTouched = false;
  debugPrevLyricMode = lyricMode;
  lyricMode = true;
  debugLyricAt = 0;
  fpsLog = true;
}

void SpotifyRemoteClass::getTrackSnapshot(TrackSnapshot& out) {
  strncpy(out.title, songTitle, sizeof(out.title) - 1);
  out.title[sizeof(out.title) - 1] = 0;
  strncpy(out.artist, songArtist, sizeof(out.artist) - 1);
  out.artist[sizeof(out.artist) - 1] = 0;
  strncpy(out.lyricPrev, lyricActPrev, sizeof(out.lyricPrev) - 1);
  out.lyricPrev[sizeof(out.lyricPrev) - 1] = 0;
  portENTER_CRITICAL(&lyricMux);
  strncpy(out.lyricActive, lyricActive, sizeof(out.lyricActive) - 1);
  out.lyricActive[sizeof(out.lyricActive) - 1] = 0;
  strncpy(out.lyricWords, lyricWordsBuf, sizeof(out.lyricWords) - 1);
  out.lyricWords[sizeof(out.lyricWords) - 1] = 0;
  out.lyricWordsRecvMs  = lyricWordsRecvMs;
  out.lyricWordsVersion = lyricWordsVersion;
  portEXIT_CRITICAL(&lyricMux);
  strncpy(out.lyricNext, lyricNext, sizeof(out.lyricNext) - 1);
  out.lyricNext[sizeof(out.lyricNext) - 1] = 0;
  out.durationSec     = songDuration;
  out.positionSec     = localPosition;
  out.lastPosUpdateMs = lastPosUpdate;
  out.isPlaying       = isPlaying;
  out.bleConnected    = bleConnected;
}

const uint16_t* SpotifyRemoteClass::getAlbumArtBuffer() {
  if (isBtBgExpired()) return nullptr;
  return (albumArtBuf != nullptr && albumArtExpected == 115200 && albumArtVersion > 0) ? albumArtBuf : nullptr;
}

uint32_t SpotifyRemoteClass::getAlbumArtVersion() {
  return albumArtVersion;
}

void SpotifyRemoteClass::sendPrev() {
  sendControlCommand(CTRL_PREV);
}

void SpotifyRemoteClass::sendPlayPause() {
  sendControlCommand(CTRL_PAUSE);
}

void SpotifyRemoteClass::sendNext() {
  sendControlCommand(CTRL_NEXT);
}

bool SpotifyRemoteClass::isConnected() {
  return bleConnected;
}

bool SpotifyRemoteClass::isTimeSyncedByBle() {
  return bleTimeSynced;
}

uint32_t SpotifyRemoteClass::getBleTimeSyncVersion() {
  return bleTimeSyncVer;
}

String SpotifyRemoteClass::getDeviceName() {
  return currentDeviceName;
}

bool SpotifyRemoteClass::isReceivingMedia() {
  return receivingMedia;
}

bool SpotifyRemoteClass::isTransferRequested() {
  return receivingMedia || wifiApRequested;
}

bool SpotifyRemoteClass::takeWifiApRequest() {
  if (!wifiApRequested) return false;
  wifiApRequested = false;
  return true;
}

bool SpotifyRemoteClass::takeWifiStopRequest() {
  if (!wifiStopRequested) return false;
  wifiStopRequested = false;
  return true;
}

void SpotifyRemoteClass::processBleMediaTransfer() {
  bool doStart = false;
  char localPath[160] = {0};
  uint32_t localTotal = 0;

  portENTER_CRITICAL(&bleMediaMux);
  if (pendingMediaStart) {
    doStart = true;
    pendingMediaStart = false;
    strncpy(localPath, pendingMediaPathBuf, sizeof(localPath) - 1);
    localTotal = pendingMediaTotal;
  }
  portEXIT_CRITICAL(&bleMediaMux);

  if (doStart) {
    if (mediaFile) {
      mediaFile.close();
    }
    mediaFileName = String(localPath);
    mediaTotalBytes = localTotal;
    mediaWrittenBytes = 0;
    mediaWriteErr = false;

    int lastSlash = mediaFileName.lastIndexOf('/');
    if (lastSlash > 0) {
      String dir = mediaFileName.substring(0, lastSlash);
      if (!SD.exists(dir)) SD.mkdir(dir);
    }
    if (SD.exists(mediaFileName)) SD.remove(mediaFileName);
    mediaFile = SD.open(mediaFileName, FILE_WRITE);
    if (!mediaFile) {
      mediaWriteErr = true;
      Serial.printf("[BLE Media] Failed to open %s for write!\n", mediaFileName.c_str());
    } else {
      Serial.printf("[BLE Media] Opened %s (expect %u bytes)\n", mediaFileName.c_str(), mediaTotalBytes);
    }
  }

  if (bleMediaRing) {
    static uint8_t chunkBuf[4096];
    while (true) {
      uint32_t toRead = 0;
      portENTER_CRITICAL(&bleMediaMux);
      uint32_t head = bleRingHead;
      uint32_t tail = bleRingTail;
      uint32_t avail = (head >= tail) ? (head - tail) : (BLE_RING_SIZE - tail + head);
      if (avail > 0) {
        toRead = min(avail, (uint32_t)sizeof(chunkBuf));
        uint32_t firstPart = min(toRead, BLE_RING_SIZE - tail);
        memcpy(chunkBuf, bleMediaRing + tail, firstPart);
        if (toRead > firstPart) {
          memcpy(chunkBuf + firstPart, bleMediaRing, toRead - firstPart);
        }
        bleRingTail = (tail + toRead) % BLE_RING_SIZE;
      }
      portEXIT_CRITICAL(&bleMediaMux);

      if (toRead == 0) break;
      if (mediaFile && !mediaWriteErr) {
        size_t off = 0;
        while (off < toRead) {
          size_t n = mediaFile.write(chunkBuf + off, toRead - off);
          if (n == 0) {
            mediaWriteErr = true;
            break;
          }
          off += n;
        }
        mediaWrittenBytes += (uint32_t)off;
        mediaReceivedBytes = mediaWrittenBytes;
      }
    }
  }

  bool doEnd = false;
  bool wasCancel = false;
  bool hadOverflow = false;
  portENTER_CRITICAL(&bleMediaMux);
  if (pendingMediaEnd && bleRingHead == bleRingTail) {
    doEnd = true;
    pendingMediaEnd = false;
    wasCancel = pendingMediaCancel;
    hadOverflow = mediaRingOverflow;
  }
  portEXIT_CRITICAL(&bleMediaMux);

  if (doEnd) {
    if (mediaFile) {
      mediaFile.flush();
      mediaFile.close();
    }

    size_t actualOnDisk = 0;
    if (!wasCancel && !mediaWriteErr && !hadOverflow) {
      File chk = SD.open(mediaFileName, FILE_READ);
      if (chk) {
        actualOnDisk = chk.size();
        chk.close();
      }
    }

    bool ok = !wasCancel && !mediaWriteErr && !hadOverflow &&
              (mediaWrittenBytes == mediaTotalBytes) &&
              (actualOnDisk == mediaTotalBytes);

    if (ok) {
      Serial.printf("[BLE Media] Verified OK: %s (%u / %u bytes)\n",
                    mediaFileName.c_str(), (unsigned)actualOnDisk, mediaTotalBytes);
      mediaFileName = "SELESAI";
    } else {
      Serial.printf("[BLE Media] FAILED/CANCELED: %s (written=%u disk=%u expect=%u err=%d ovf=%d cancel=%d)\n",
                    mediaFileName.c_str(), mediaWrittenBytes, (unsigned)actualOnDisk,
                    mediaTotalBytes, mediaWriteErr ? 1 : 0, hadOverflow ? 1 : 0, wasCancel ? 1 : 0);
      if (SD.exists(mediaFileName)) SD.remove(mediaFileName);
      mediaFileName = wasCancel ? "CANCELED" : "GAGAL";
    }

    receivingMedia = false;

    if (pFileCmdChr) {
      pFileCmdChr->setValue(std::string(ok ? "[MEDIA_OK]" : "[MEDIA_ERR]"));
      pFileCmdChr->notify();
    }
  }
}

int SpotifyRemoteClass::getMediaProgress() {
  if (mediaTotalBytes == 0) return 0;
  return (int)((mediaReceivedBytes * 100) / mediaTotalBytes);
}

void SpotifyRemoteClass::drawBleReceivingScreen(Adafruit_GFX* display) {
  drawReceivingMedia(display);
}

void SpotifyRemoteClass::drawBleStatusScreen(Adafruit_GFX* display) {
  display->fillScreen(COLOR_BG);
  display->setTextWrap(false);
  
  display->setTextColor(COLOR_FG);
  display->setTextSize(1);
  int w = strlen("BLE READY STATUS") * 6;
  display->setCursor((SCREEN_W - w) / 2, 20);
  display->print("BLE READY STATUS");
  display->drawLine(20, 32, SCREEN_W - 20, 32, COLOR_FG);

  display->setTextSize(2);
  int nw = currentDeviceName.length() * 12;
  int nx = (SCREEN_W - nw) / 2;
  if (nx < 5) nx = 5;
  display->setCursor(nx, 60);
  display->print(currentDeviceName);

  display->setTextSize(1);
  String stat = bleConnected ? "[ TERHUBUNG ]" : "[ MENUNGGU HP ]";
  int sw = stat.length() * 6;
  display->setCursor((SCREEN_W - sw) / 2, 100);
  display->print(stat);

  String inst = "Kirim media via App!";
  if (receivingMedia) {
    inst = "Receiving: " + String(getMediaProgress()) + "%";
  } else if (mediaFileName == "CANCELED") {
    inst = "Upload Batal!";
  } else if (mediaFileName == "SELESAI") {
    inst = "Upload Berhasil!";
  }
  int iw = inst.length() * 6;
  display->setCursor((SCREEN_W - iw) / 2, 140);
  display->print(inst);

  display->setCursor(20, 190);
  display->print("Tekan tombol u/ kembali");
}

SpotifyRemoteClass SpotifyRemote;

