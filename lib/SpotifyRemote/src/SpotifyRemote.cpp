#include "SpotifyRemote.h"
#include <NimBLEDevice.h>
#include <WiFi.h>
#include <Preferences.h>
#include <SD.h>
#include <FS.h>
#include <esp_heap_caps.h>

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
#define CHR_DEV_NAME      "12345678-1234-1234-1234-1234567890c1"
#define CHR_SYS_INFO      "12345678-1234-1234-1234-1234567890c2"
#define CHR_FILE_CMD      "12345678-1234-1234-1234-1234567890c3"

#define MEDIA_SVC_UUID    "12345678-1234-1234-1234-1234567890f0"
#define CHR_MEDIA_START   "12345678-1234-1234-1234-1234567890f1"
#define CHR_MEDIA_DATA    "12345678-1234-1234-1234-1234567890f2"
#define CHR_MEDIA_END     "12345678-1234-1234-1234-1234567890f3"

// ─── BLE objects & state ─────────────────────────────────────
static NimBLEServer*         bleServer      = nullptr;
static NimBLECharacteristic* chrControl     = nullptr;
static bool bleConnected = false;
static String currentDeviceName = "Moocchi esp";

// ─── Media receive state ─────────────────────────────────────
static bool receivingMedia = false;
static File mediaFile;
static uint32_t mediaTotalBytes = 0;
static uint32_t mediaReceivedBytes = 0;
static String mediaFileName = "";

// ─── Player state ────────────────────────────────────────────
static char     songTitle[64]  = "No Track";
static char     songArtist[64] = "Unknown";
static uint32_t songDuration   = 0;
static uint32_t songPosition   = 0;
static bool     isPlaying      = false;

static unsigned long lastPosUpdate = 0;
static uint32_t localPosition = 0;
static float    animPosition  = 0;
static float    lerpSpeed     = 0.25;

// ─── UI state ────────────────────────────────────────────────
enum UIView { VIEW_PLAYER, VIEW_LYRICS };
static UIView currentView = VIEW_PLAYER;

enum ControlCmd { CTRL_BACK, CTRL_MENU, CTRL_PREV, CTRL_PAUSE, CTRL_NEXT };
static ControlCmd selectedCtrl = CTRL_PAUSE;

static char lyricActPrev[64] = "";
static char lyricActive[64] = "";
static char lyricNext[64]   = "";
static char currentLyric[64] = "";
static char outgoingLyric[64] = "";
static float lyricAnimY = 0.0f;

static int      scrollX      = SCREEN_W;
static unsigned long lastScrollTime = 0;
static int      titlePixelW  = 0;

static void sendControlCommand(ControlCmd c) {
  if (!bleConnected || chrControl == nullptr) return;
  uint8_t cmd = (c == CTRL_PREV) ? 0 : (c == CTRL_PAUSE) ? 1 : 2;
  chrControl->setValue(&cmd, 1);
  chrControl->notify();
  Serial.printf("CMD sent: %d (%s)\n", cmd,
    c == CTRL_PREV ? "PREV" : c == CTRL_PAUSE ? "PLAY/PAUSE" : "NEXT");
}

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, ble_gap_conn_desc* desc) override {
    bleConnected = true;
    Serial.println("BLE Connected");
    pServer->updateConnParams(desc->conn_handle, 6, 12, 0, 400);
  }
  void onDisconnect(NimBLEServer* pServer) override {
    bleConnected = false;
    Serial.println("BLE Disconnected");
    NimBLEDevice::startAdvertising();
  }
};

class TitleCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    strncpy(songTitle, val.c_str(), sizeof(songTitle) - 1);
    songTitle[sizeof(songTitle) - 1] = '\0';
    scrollX = SCREEN_W;
  }
};

class ArtistCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    strncpy(songArtist, val.c_str(), sizeof(songArtist) - 1);
    songArtist[sizeof(songArtist) - 1] = '\0';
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
  }
};

class LyricActiveCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    strncpy(lyricActive, val.c_str(), sizeof(lyricActive) - 1);
    lyricActive[sizeof(lyricActive) - 1] = '\0';
  }
};

class LyricNextCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    std::string val = pChr->getValue();
    strncpy(lyricNext, val.c_str(), sizeof(lyricNext) - 1);
    lyricNext[sizeof(lyricNext) - 1] = '\0';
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
    } else if (cmd.startsWith("DEL|")) {
      String filename = cmd.substring(4);
      if (!filename.startsWith("/")) filename = "/" + filename;
      if (SD.remove(filename)) {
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
      mediaFileName = info.substring(0, comma);
      mediaFileName.trim();
      mediaTotalBytes = info.substring(comma + 1).toInt();
      if (!mediaFileName.startsWith("/")) mediaFileName = "/" + mediaFileName;
      if (SD.exists(mediaFileName)) SD.remove(mediaFileName);
      mediaFile = SD.open(mediaFileName, FILE_WRITE);
      if (mediaFile) {
        receivingMedia = true;
        mediaReceivedBytes = 0;
        Serial.printf("[BLE Media] Start file: %s (size: %u)\n", mediaFileName.c_str(), mediaTotalBytes);
      } else {
        Serial.printf("[BLE Media] Failed to open %s for write!\n", mediaFileName.c_str());
      }
    }
  }
};

class MediaDataCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    if (receivingMedia && mediaFile) {
      const uint8_t* data = (const uint8_t*)pChr->getValue().data();
      size_t len = pChr->getValue().length();
      mediaFile.write(data, len);
      mediaReceivedBytes += len;
    }
  }
};

class MediaEndCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChr) override {
    if (receivingMedia && mediaFile) {
      mediaFile.close();
      const uint8_t* data = (const uint8_t*)pChr->getValue().data();
      if (pChr->getValue().length() > 0 && data[0] == 1) {
        Serial.printf("[BLE Media] Canceled file: %s\n", mediaFileName.c_str());
        if (SD.exists(mediaFileName)) SD.remove(mediaFileName);
        mediaFileName = "CANCELED";
      } else {
        Serial.printf("[BLE Media] Finished file: %s (%u bytes)\n", mediaFileName.c_str(), mediaReceivedBytes);
        mediaFileName = "SELESAI";
      }
      receivingMedia = false;
    }
  }
};

void SpotifyRemoteClass::begin() {
  if (bleServer != nullptr) {
      NimBLEDevice::getAdvertising()->start();
      return;
  }

  Preferences prefs;
  prefs.begin("ble_cfg", true);
  currentDeviceName = prefs.getString("bt_name", "Moocchi esp");
  prefs.end();

  NimBLEDevice::init(currentDeviceName.c_str());
  NimBLEDevice::setMTU(512);
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  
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
  
  auto chrDevName = pSvc->createCharacteristic(CHR_DEV_NAME, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrDevName->setCallbacks(new DevNameCallback());
  auto chrSysInfo = pSvc->createCharacteristic(CHR_SYS_INFO, NIMBLE_PROPERTY::READ);
  chrSysInfo->setCallbacks(new SysInfoCallback());
  auto chrFileCmd = pSvc->createCharacteristic(CHR_FILE_CMD, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::NOTIFY);
  chrFileCmd->setCallbacks(new FileCmdCallback());

  pSvc->start();
  
  NimBLEService* pMediaSvc = bleServer->createService(MEDIA_SVC_UUID);
  auto chrMStart = pMediaSvc->createCharacteristic(CHR_MEDIA_START, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrMStart->setCallbacks(new MediaStartCallback());
  auto chrMData = pMediaSvc->createCharacteristic(CHR_MEDIA_DATA, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrMData->setCallbacks(new MediaDataCallback());
  auto chrMEnd = pMediaSvc->createCharacteristic(CHR_MEDIA_END, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  chrMEnd->setCallbacks(new MediaEndCallback());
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

static void drawPlayerUI(Adafruit_GFX* display) {
  display->fillScreen(COLOR_BG);
  display->setTextWrap(false);

  // ─── 1. DRAW LYRICS FIRST ───
  if (currentView == VIEW_PLAYER) {
    display->setTextSize(1);
    display->setTextColor(COLOR_FG);

    auto drawWrapped = [&](const char* text, int yOffset) {
        char buf[64];
        strncpy(buf, text, 63); buf[63] = '\0';
        int len = strlen(buf);
        
        // Handle Ellipsis for very long lyrics
        if (len > 55) {
            strcpy(buf + 52, "...");
            len = 55;
        }

        if (len <= 28) {
            display->setCursor(30, yOffset);
            display->print(buf);
        } else {
            int split = 28;
            for (int i = 28; i > 10; i--) {
                if (buf[i] == ' ') { split = i; break; }
            }
            char line1[35] = {0};
            strncpy(line1, buf, split);
            display->setCursor(30, yOffset - 5);
            display->print(line1);

            char line2[35] = {0};
            strncpy(line2, buf + split + 1, 28);
            if (strlen(buf + split + 1) > 28) strcat(line2, "...");
            display->setCursor(30, yOffset + 7);
            display->print(line2);
        }
    };

    if (lyricAnimY > 0.0f && strlen(outgoingLyric) > 0 && strcmp(outgoingLyric, "No lyrics") != 0) {
        int drawY_old = 115 - (25 - (int)lyricAnimY);
        drawWrapped(outgoingLyric, drawY_old);
    }

    if (strlen(currentLyric) > 0 && strcmp(currentLyric, "No lyrics") != 0) {
        int drawY_new = 115 + (int)lyricAnimY;
        drawWrapped(currentLyric, drawY_new);
    }
  }

  // ─── 2. MASK THE OVERFLOW LYRICS ───
  display->fillRect(0, 0, SCREEN_W, 99, COLOR_BG); 
  display->fillRect(0, 133, SCREEN_W, 107, COLOR_BG);

  // ─── 3. DRAW UI ON TOP ───
  display->setTextSize(1);
  display->setTextColor(COLOR_FG);

  if (selectedCtrl == CTRL_BACK) {
    display->fillRect(0, 0, 14, 9, COLOR_FG);
    display->setTextColor(COLOR_BG);
  } else {
    display->setTextColor(COLOR_FG);
  }
  display->setCursor(2, 1);
  display->print("<");

  if (selectedCtrl == CTRL_MENU) {
    display->fillRect(SCREEN_W - 20, 0, 20, 9, COLOR_FG);
    display->setTextColor(COLOR_BG);
  } else {
    display->setTextColor(COLOR_FG);
  }
  display->setCursor(SCREEN_W - 17, 1);
  display->print("...");

  display->setTextColor(COLOR_FG);
  if (bleConnected) {
    display->setCursor(58, 1); display->print("BT");
  } else {
    display->setCursor(54, 1); display->print("..."); 
  }
  
  display->drawLine(0, 30, SCREEN_W, 30, COLOR_FG);

  if (currentView == VIEW_PLAYER) {
    display->setTextSize(2);
    titlePixelW = strlen(songTitle) * 12;
    if (titlePixelW <= SCREEN_W - 20) {
      int16_t x = (SCREEN_W - titlePixelW) / 2;
      display->setCursor(x, 60);
    } else {
      display->setCursor(scrollX, 60);
    }
    display->print(songTitle);

    display->setTextSize(1);
    int artistW = strlen(songArtist) * 6;
    int16_t ax = (SCREEN_W - artistW) / 2;
    if (ax < 0) ax = 0;
    display->setCursor(ax, 90);
    display->print(songArtist);
  }

  uint32_t dur = (songDuration > 0) ? songDuration : 1;
  float pos = (animPosition <= dur) ? animPosition : (float)dur;
  int barW = 180, barX = 30, barY = 140, barH = 6;
  display->drawRect(barX, barY, barW, barH, COLOR_FG);
  int fillW = (int)((pos / (float)dur) * barW);
  if (fillW > 0) display->fillRect(barX, barY, fillW, barH, COLOR_FG);
  display->fillCircle(barX + fillW, barY + barH / 2, 4, COLOR_FG);

  struct CtrlBtn { ControlCmd ctrl; int x; } btns[] = {
    { CTRL_PREV, 60 }, { CTRL_PAUSE, 110 }, { CTRL_NEXT, 160 }
  };

  for (auto& b : btns) {
    bool sel = (b.ctrl == selectedCtrl);
    int bx = b.x, by = 165, bw = 30, bh = 20;
    if (sel) {
      display->fillRoundRect(bx - 3, by - 3, bw + 6, bh + 6, 5, COLOR_FG);
      display->setTextColor(COLOR_BG);
    } else {
      display->setTextColor(COLOR_FG);
    }
    
    const char* sym = (b.ctrl == CTRL_PREV) ? "|<" : (b.ctrl == CTRL_NEXT) ? ">|" : (isPlaying ? "||" : ">");
    int sw = strlen(sym) * 6;
    display->setCursor(bx + (bw - sw) / 2, by + 6);
    display->print(sym);
    display->setTextColor(COLOR_FG);
  }
}

static void drawLyricsUI(Adafruit_GFX* display) {
  display->fillScreen(COLOR_BG);
  display->setTextWrap(false);

  auto printCenter = [&](const char* text, int y, int size) {
    display->setTextSize(size);
    int w = strlen(text) * 6 * size;
    int x = (SCREEN_W - w) / 2;
    if (x < 0) x = 0;
    display->setCursor(x, y); 
    display->print(text);
  };

  if (strlen(lyricActPrev) > 0) {
    display->setTextColor(COLOR_FG);
    printCenter(lyricActPrev, 40, 1);
  }

  if (strlen(lyricActive) == 0) {
    display->setTextColor(COLOR_FG);
    printCenter("No lyrics", 110, 1);
  } else {
    display->setTextColor(COLOR_FG);
    char buf[64]; strncpy(buf, lyricActive, 63); buf[63] = '\0';
    int len = strlen(buf), lineIdx = 0, start = 0, startY = 90, lineH = 20;
    while (start < len && lineIdx < 3) {
      int end = start + 18;
      if (end >= len) end = len;
      else {
        int sp = end;
        while (sp > start && buf[sp] != ' ') sp--;
        if (sp > start) end = sp;
      }
      char seg[22] = {0}; strncpy(seg, buf + start, end - start);
      char* trimmed = seg; while (*trimmed == ' ') trimmed++;
      int cy = startY + lineIdx * lineH;
      
      int tw = strlen(trimmed) * 12; // Size 2 width
      int cx = (SCREEN_W - tw) / 2;
      if (cx < 0) cx = 0;
      
      display->setTextSize(2);
      display->setCursor(cx+1, cy); display->print(trimmed); // Bold effect
      display->setCursor(cx, cy); display->print(trimmed);
      start = end; lineIdx++;
    }
  }

  if (strlen(lyricNext) > 0) {
    display->setTextColor(COLOR_FG);
    printCenter(lyricNext, 180, 1);
  }
}

bool SpotifyRemoteClass::update(int btnAction, Adafruit_GFX* display) {
  unsigned long now = millis();

  // Button logic
  if (btnAction == 1) { // Single click
    if (currentView == VIEW_PLAYER) {
      if (selectedCtrl == CTRL_BACK) selectedCtrl = CTRL_MENU;
      else if (selectedCtrl == CTRL_MENU) selectedCtrl = CTRL_PREV;
      else if (selectedCtrl == CTRL_PREV) selectedCtrl = CTRL_PAUSE;
      else if (selectedCtrl == CTRL_PAUSE) selectedCtrl = CTRL_NEXT;
      else selectedCtrl = CTRL_BACK;
    }
  } else if (btnAction == 2) { // Double click
    if (currentView == VIEW_LYRICS) {
      currentView = VIEW_PLAYER;
      selectedCtrl = CTRL_PAUSE;
    } else {
      if (selectedCtrl == CTRL_MENU) currentView = VIEW_LYRICS;
      else if (selectedCtrl != CTRL_BACK) sendControlCommand(selectedCtrl);
    }
  }

  // Animation & Timer logic
  if (abs(animPosition - (float)localPosition) > 0.01) {
    animPosition += ((float)localPosition - animPosition) * lerpSpeed;
  } else {
    animPosition = (float)localPosition;
  }

  // Lyric player animation logic (Push-up transition)
  if (strcmp(currentLyric, lyricActive) != 0) {
      strncpy(outgoingLyric, currentLyric, 63);
      strncpy(currentLyric, lyricActive, 63);
      currentLyric[63] = '\0';
      lyricAnimY = 25.0f; // Increased from 15 to 25 to separate 2-line lyrics
  }
  
  if (lyricAnimY > 0.0f) {
      lyricAnimY -= 1.5f; // Fast slide up to account for larger distance
      if (lyricAnimY < 0.0f) lyricAnimY = 0.0f;
  }

  if (isPlaying && (now - lastPosUpdate >= 1000)) {
    lastPosUpdate = now;
    if (localPosition < songDuration) localPosition++;
  }

  if (titlePixelW > SCREEN_W - 10) {
    if (now - lastScrollTime >= 50) {
      lastScrollTime = now; scrollX--;
      if (scrollX < -(titlePixelW + 5)) scrollX = SCREEN_W - 15;
    }
  }

  static unsigned long lastDraw = 0;
  if (now - lastDraw >= 16) {
    lastDraw = now;
    if (receivingMedia) {
      display->fillScreen(COLOR_BG);
      display->setTextSize(1);
      display->setTextColor(COLOR_FG);
      display->setCursor(20, 80);
      display->print("MENERIMA MEDIA...");
      display->setCursor(20, 105);
      display->print(mediaFileName);

      int prog = getMediaProgress();
      int barW = 180, barX = 30, barY = 140, barH = 12;
      display->drawRect(barX, barY, barW, barH, COLOR_FG);
      int fillW = (int)((prog * barW) / 100);
      if (fillW > 0) display->fillRect(barX, barY, fillW, barH, COLOR_FG);

      display->setCursor(100, 165);
      display->printf("%d%%", prog);
    } else if (currentView == VIEW_LYRICS) {
      drawLyricsUI(display);
    } else {
      drawPlayerUI(display);
    }
    return true;
  }
  return false;
}

bool SpotifyRemoteClass::isConnected() {
  return bleConnected;
}

String SpotifyRemoteClass::getDeviceName() {
  return currentDeviceName;
}

bool SpotifyRemoteClass::isReceivingMedia() {
  return receivingMedia;
}

int SpotifyRemoteClass::getMediaProgress() {
  if (mediaTotalBytes == 0) return 0;
  return (int)((mediaReceivedBytes * 100) / mediaTotalBytes);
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

