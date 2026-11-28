#include "app/core/app_config.h"
#include "app/core/app_state.h"
#include "app/input/input.h"
#include "app/ui/ui_canvas.h"
#include "app/media/media_bin.h"
#include "app/media/media_gif.h"
#include "app/ui/backlight.h"
#include "app/core/wifi_transfer.h"
#include "app/ui/clock_life.h"
#include "app/ui/proto_menu.h"
#include "app/ui/proto_music.h"
#include "app/ui/settings_ui.h"
#include "app/ui/lockscreen.h"
#include "app/media/music_bg.h"
#include "app/core/serial_transfer.h"
#include "SpotifyRemote.h"
#include <WatchGfx.h>

// Stack loop() 16KB: renderer UI + FreeType butuh lebih dari default 8KB.
SET_LOOP_TASK_STACK_SIZE(16 * 1024);

// Settings: 11 item (0 Low Bright, 1 Dim After, 2 Music UI, 3 Timer Ring, 4 Music Fade,
//           5 Music BG, 6 Lock BG, 7 Lock After, 8 Dyn Color, 9 WiFi, 10 BT)
static const int SETTINGS_COUNT = SETTINGS_ITEM_COUNT;
static String bgOptions[21];          // [0] = "" (gradient), sisanya file gambar/GIF di SD
static int bgOptionCount = 0;
static int bgOptionIdx = 0;

static String lockBgOptions[21];      // [0] = "" (Black), sisanya file gambar statis non-GIF (.qoi/.bin) di SD
static int lockBgOptionCount = 0;
static int lockBgOptionIdx = 0;

static void loadBgOptions() {
    bgOptions[0] = "";
    bgOptionCount = 1 + musicBgListFiles(&bgOptions[1], 20);
    bgOptionIdx = 0;
    String cur = SpotifyRemote.getDefaultBackground();
    for (int i = 0; i < bgOptionCount; i++) {
        if (bgOptions[i] == cur) { bgOptionIdx = i; break; }
    }
}

static void loadLockBgOptions() {
    lockBgOptions[0] = "";
    lockBgOptionCount = 1 + lockscreenListBgFiles(&lockBgOptions[1], 20);
    lockBgOptionIdx = 0;
    String cur = getLockscreenBg();
    for (int i = 0; i < lockBgOptionCount; i++) {
        if (lockBgOptions[i] == cur) { lockBgOptionIdx = i; break; }
    }
}

// Kirim baris canvas ke layar. Frame penuh: hanya area lingkaran (sudut layar
// bulat tidak terlihat), dikirim per pita 16 baris.
static void pushCanvasRows(GFXcanvas16* c, int16_t y0, int16_t h) {
    uint16_t* buf = c->getBuffer();
    if (h < 240) {
        display.drawRGBBitmap(0, y0, buf + y0 * 240, 240, h);
        return;
    }
    display.startWrite();
    for (int by = 0; by < 240; by += 16) {
        int bh = min(16, 240 - by);
        float dy = (by + bh <= 120) ? (float)(120 - (by + bh)) : (by >= 120 ? (float)(by - 120) : 0.0f);
        int half = (int)ceilf(sqrtf(max(0.0f, 120.0f * 120.0f - dy * dy))) + 1;
        int x0 = max(0, 120 - half);
        int w = min(240, 120 + half) - x0;
        display.setAddrWindow(x0, by, w, bh);
        for (int r = 0; r < bh; r++) display.writePixels(buf + (by + r) * 240 + x0, w, true, false);
    }
    display.endWrite();
}

// Kirim persegi piksel ke layar (dipakai layar musik untuk frame penuh per pita).
static void pushRectToDisplay(int16_t x, int16_t y, int16_t w, int16_t h, const uint16_t* px, int16_t stride) {
    display.startWrite();
    display.setAddrWindow(x, y, w, h);
    for (int r = 0; r < h; r++) display.writePixels((uint16_t*)(px + r * stride), w, true, false);
    display.endWrite();
}

bool performRealFormat() {
    Serial.println("[SD] Formatting SD card...");
    SD.end();
    delay(200);
    SdFat sd;
    bool res = sd.format(&Serial);
    if (!res) {
        if (sd.begin(SD_CS, SD_SCK_MHZ(16))) {
            res = sd.format(&Serial);
        }
    }
    Serial.printf("[SD] Format result: %d\n", res);
    delay(200);
    SD.begin(SD_CS, SPI, 40000000, "/sd", 10);
    return res;
}

bool connectToNewWiFi(String ssid, String pass) {
    WiFi.disconnect(true);
    delay(100);
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid.c_str(), pass.c_str());

    int retry = 0;
    while (WiFi.status() != WL_CONNECTED && retry < 20) {
        delay(500);
        Serial.print(".");
        retry++;
    }

    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("\nWiFi terhubung!");
        Preferences prefs;
        prefs.begin("sys", false);
        prefs.putBool("wifi_ready", true);
        prefs.putString("wifi_ssid", ssid);
        prefs.putString("wifi_pass", pass);
        prefs.end();
        WiFi.disconnect(true);
        delay(100);
        WiFi.mode(WIFI_OFF);
        return true;
    } else {
        Serial.println("\nGagal terhubung.");
        WiFi.disconnect(true);
        delay(100);
        WiFi.mode(WIFI_OFF);
        return false;
    }
}

void setup() {
    serialTransferBegin();  // buffer RX besar untuk transfer file via USB
    Serial.begin(115200);
    pinMode(TOUCH_PIN, INPUT);

    // LED D2 tidak digunakan
    pinMode(2, OUTPUT);
    digitalWrite(2, LOW);
    // NeoPixel dimatikan saat boot
    neopixelWrite(48, 0, 0, 0);

    // Initialize SD Card (shared SPI bus with TFT display)
    // Both CS pins HIGH before SPI init to prevent bus conflict
    pinMode(SD_CS, OUTPUT);
    digitalWrite(SD_CS, HIGH);
    pinMode(TFT_CS, OUTPUT);
    digitalWrite(TFT_CS, HIGH);

    // WiFi hanya konek saat diperlukan (Clock mode) - tidak konek saat boot
    WiFi.mode(WIFI_OFF);

    SPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI);
    display.begin(80000000); // 80MHz for Display
    setCpuFrequencyMhz(160); // Boost to 160MHz for better stability
    display.setRotation(0);
    display.fillScreen(GC9A01A_BLACK);

    // Re-init SPI bus AFTER display.begin() to restore MISO pin config
    // display.begin() may override SPI settings and drop MISO
    SPI.end();
    SPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI);

    // Mount SD Card - explicit SPI bus & safe frequency for initial handshake
    Serial.println("[SD] Attempting SD card init...");
    Serial.printf("[SD] Pins: CS=%d, SCK=%d, MISO=%d, MOSI=%d\n", SD_CS, TFT_SCLK, TFT_MISO, TFT_MOSI);

    bool sdMounted = false;
    for (int attempt = 1; attempt <= 3; attempt++) {
        Serial.printf("[SD] Mount attempt %d/3...\n", attempt);
        if (SD.begin(SD_CS, SPI, 40000000, "/sd", 10)) {
            sdMounted = true;
            break;
        }
        Serial.println("[SD] Mount failed, retrying...");
        SD.end();
        delay(1000); // Tunggu SD card stabilize
        SPI.end();
        SPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI);
        delay(200);
    }

    if (!sdMounted) {
        Serial.println("[SD] Mount FAILED after 3 attempts! Check: wiring, card format (FAT32), card inserted?");
        canvas.fillScreen(0);
        canvas.setCursor(10, 20);
        canvas.println("SD CARD ERROR!");
        canvas.setCursor(10, 35);
        canvas.println("Check wiring/card");
        canvasDisplay();
        delay(3000);
    } else {
        uint8_t cardType = SD.cardType();
        const char* typeStr = (cardType == CARD_MMC) ? "MMC" :
                              (cardType == CARD_SD)  ? "SDSC" :
                              (cardType == CARD_SDHC)? "SDHC" : "UNKNOWN";
        uint64_t cardSize = SD.cardSize() / (1024 * 1024);
        Serial.printf("[SD] Card Type: %s | Size: %lluMB\n", typeStr, cardSize);
        Serial.printf("[SD] Total: %lluMB | Used: %lluMB\n", SD.totalBytes()/(1024*1024), SD.usedBytes()/(1024*1024));
    }

    // Initialize backlight PWM AFTER SPI + SD card are fully stable
    backlightInit();

    // Initialize Always-On BLE Server
    SpotifyRemote.begin();

    listFolders();

    // Sinkronisasi waktu & tanggal NTP (WIB) saat boot memakai Wi-Fi terakhir, lalu tampilkan Lockscreen
    lockscreenSyncBootNtp();
    runLockscreen();
    // Main Menu sudah ter-reveal bersih oleh animasi swipe-up!

    Serial.println("\n=== Gunakan BOOT button: 1x Klik = NEXT, 2x Klik = ENTER | Tahan 500ms = Exit Media ===");
}

void loop() {
    // Transfer file ke SD lewat kabel USB (perintah #PUT/#LS/#REBOOT dari PC)
    serialTransferPoll();

    // Layani request Wi-Fi HTTP jika AP sedang aktif (misal ditrigger via BLE atau menu)
    if (isWifiTransferActive()) {
        wifiTransferUpdate();
    }

    // Auto-dim backlight & auto-lockscreen saat idle di menu
    backlightUpdate();
    if (!isWifiTransferActive() && !SpotifyRemote.isReceivingMedia() && lockscreenShouldAutoLock()) {
        runLockscreen();
        return;
    }

    // Auto-sync NTP state machine doesn't block
    static bool wasReceivingMedia = false;
    static bool protoAutoEnter = false;
    bool nextTriggered = false;
    bool enterTriggered = false;
    bool holdTriggered = readButtonHeld();

    if (protoAutoEnter) {
        protoAutoEnter = false;
        enterTriggered = true;
    }

    int btn = readButtonState();
    if (btn == 1) {
        nextTriggered = true;
    } else if (btn == 2) {
        enterTriggered = true;
    }

    // Uji performa layar musik dari PC (#UITEST via USB)
    if (serialTransferTakeUiTest()) {
        SpotifyRemote.debugBegin("Ronald (feat. Alex Terrible & Tech N9ne) — 夜に駆ける",
                                 "Falling In Reverse, Alex Terrible, Tech N9ne, YOASOBI", 18000);
        menuState = 0;
        menuIndex = 4;
        enterTriggered = true;
    }

    if (SpotifyRemote.isReceivingMedia() && !wasReceivingMedia) {
        wasReceivingMedia = true;
        menuState = 0;
        menuIndex = 3;
        enterTriggered = true; // Force enter WiFi Transfer Screen
        backlightWake();
    }
    wasReceivingMedia = SpotifyRemote.isReceivingMedia();

    if (nextTriggered) {
        if (menuState == 0) {
            menuIndex++;
            if (menuIndex >= mainMenuCount) menuIndex = 0;
        } else if (menuState == 1) {
            menuIndex++;
            if (menuIndex >= folderCount) menuIndex = 0;
        } else if (menuState == 2) {
            menuIndex++;
            int maxFpsMenu = selectedMediaIsGif ? 4 : 3;
            if (menuIndex >= maxFpsMenu) menuIndex = 0;
        } else if (menuState == 3) {
            menuIndex++;
            if (menuIndex >= wifiCount) menuIndex = 0;
        } else if (menuState == 4) {
            menuIndex++;
            if (menuIndex >= SETTINGS_COUNT) menuIndex = 0;
        } else if (menuState == 5) {
            if (menuIndex == 0) {
                uint8_t current = getLowBrightnessLevel();
                if (current == 10) current = 30;
                else if (current == 30) current = 50;
                else if (current == 50) current = 70;
                else current = 10;
                setLowBrightnessLevel(current);
            } else if (menuIndex == 1) {
                uint16_t current = getDimTimeout();
                if (current == 10) current = 30;
                else if (current == 30) current = 60;
                else if (current == 60) current = 120;
                else current = 10;
                setDimTimeout(current);
            } else if (menuIndex == 2) {
                // Music UI: 1 (Classic) <-> 2 (New Watch UI)
                setMusicUiStyle(getMusicUiStyle() == 2 ? 1 : 2);
            } else if (menuIndex == 3) {
                // Timer Ring (Music UI 2): Halftone (0) <-> Wave (1)
                setMusicRingStyle(getMusicRingStyle() == 0 ? 1 : 0);
            } else if (menuIndex == 4) {
                SpotifyRemote.setAutoHide(!SpotifyRemote.getAutoHide());
            } else if (menuIndex == 5 && bgOptionCount > 0) {
                bgOptionIdx = (bgOptionIdx + 1) % bgOptionCount;
                SpotifyRemote.setDefaultBackground(bgOptions[bgOptionIdx]);
            } else if (menuIndex == 6 && lockBgOptionCount > 0) {
                lockBgOptionIdx = (lockBgOptionIdx + 1) % lockBgOptionCount;
                setLockscreenBg(lockBgOptions[lockBgOptionIdx]);
            } else if (menuIndex == 7) {
                uint16_t cur = getLockTimeoutSec();
                if (cur == 10) cur = 15;
                else if (cur == 15) cur = 30;
                else if (cur == 30) cur = 0; // OFF
                else cur = 10;
                setLockTimeoutSec(cur);
            } else if (menuIndex == 8) {
                setLockDynamicColor(!getLockDynamicColor());
            }
        }
        drawMenu();
    }

    if (enterTriggered) {
        if (menuState == 0) {
            if (menuIndex == 0) {
                // Jam Life (Watch Face Dot-Matrix)
                runClockLife();
                display.fillScreen(GC9A01A_BLACK);
                drawMenu();
            } else if (menuIndex == 1) {
                // System Info
                showSystemInfo(true);
                display.fillScreen(GC9A01A_BLACK);
                drawMenu();
            } else if (menuIndex == 2) {
                // Play Media
                listFolders();
                menuState = 1;
                menuIndex = 0;
                drawMenu();
            } else if (menuIndex == 3) {
                // Mode Wi-Fi Transfer (Up Media via Wi-Fi)
                wifiTransferStart();
                GFXcanvas16* statusCanvas = new GFXcanvas16(240, 240);
                display.fillScreen(GC9A01A_BLACK);
                unsigned long lastDraw = 0;
                while (isWifiTransferActive()) {
                    backlightUpdate();
                    if (readButtonHeld()) {
                        wifiTransferStop();
                        break;
                    }
                    wifiTransferUpdate();
                    if (millis() - lastDraw > 120) {
                        lastDraw = millis();
                        drawWifiTransferScreen(statusCanvas);
                        display.drawRGBBitmap(0, 0, statusCanvas->getBuffer(), 240, 240);
                    }
                    yield();
                }
                delete statusCanvas;
                display.fillScreen(GC9A01A_BLACK);
                menuState = 0;
                menuIndex = 0;
                drawMenu();
            } else if (menuIndex == 4) {
                // Spotify Remote — pilih UI 1 (Classic) atau UI 2 (Watch Music UI 60 FPS) sesuai Settings!
                if (getMusicUiStyle() == 2) {
                    runProtoMusic();
                } else {
                    // UI 1: Spotify Remote Classic
                    // Tap = pindah fokus, 2x tap = eksekusi, hold = mode lirik,
                    // pilih "•••" + 2x tap = kembali ke menu.
                    GFXcanvas16* spotifyCanvas = new GFXcanvas16(240, 240);
                    display.fillScreen(GC9A01A_BLACK);
                    // CPU 240 MHz selama layar musik (animasi & fade lebih mulus), kembali saat keluar.
                    uint32_t prevCpuMhz = getCpuFrequencyMhz();
                    setCpuFrequencyMhz(240);
                    wg::setHarmonyOverride(getUiFontStyle() == 1);
                    SpotifyRemote.setPushRect(pushRectToDisplay);
                    SpotifyRemote.enterScreen();
                    while (true) {
                        backlightUpdate();
                        if (digitalRead(TOUCH_PIN) == TOUCH_ACTIVE_STATE) SpotifyRemote.notifyTouch();
                        int spotifyBtn = readButtonState();
                        if (readButtonHeld()) spotifyBtn = 3;
                        if (SpotifyRemote.update(spotifyBtn, spotifyCanvas)) {
                            // Kirim hanya baris yang berubah (marquee = pita kecil, bukan 240 baris)
                            int16_t ry[4], rh[4];
                            int nr = SpotifyRemote.getDirtyRanges(ry, rh, 4);
                            uint32_t tp = micros();
                            for (int k = 0; k < nr; k++) pushCanvasRows(spotifyCanvas, ry[k], rh[k]);
                            SpotifyRemote.debugPushTime(micros() - tp, nr == 1 && rh[0] == 240);
                        }
                        if (SpotifyRemote.exitRequested()) break;
                        yield();
                    }
                    SpotifyRemote.leaveScreen();
                    wg::setHarmonyOverride(false);
                    setCpuFrequencyMhz(prevCpuMhz);
                    delete spotifyCanvas;
                }
                display.fillScreen(GC9A01A_BLACK);
                menuState = 0;
                menuIndex = 0;
                drawMenu();
            } else if (menuIndex == 5) {
                // Settings (Full-Screen 240x240)
                int settingsIdx = 0;
                while (true) {
                    SettingsExitAction act = runSettingsUi(settingsIdx);
                    if (act == SETTINGS_ACT_WIFI) {
                        // WiFi Settings -> Scan and go to menuState 3
                        display.fillScreen(GC9A01A_BLACK);
                        canvas.fillScreen(0);
                        int16_t x1, y1; uint16_t w, h;
                        canvas.getTextBounds("Scanning WiFi...", 0, 0, &x1, &y1, &w, &h);
                        canvas.setCursor((SCREEN_WIDTH - w) / 2, 40);
                        canvas.println("Scanning WiFi...");
                        canvasDisplay();

                        WiFi.mode(WIFI_STA);
                        WiFi.scanDelete();
                        delay(100);
                        int n = WiFi.scanNetworks();
                        wifiCount = 0;
                        wifiList[wifiCount++] = "[ Back ]";
                        for (int i = 0; i < n && wifiCount < 20; ++i) {
                            wifiList[wifiCount++] = WiFi.SSID(i);
                        }
                        menuState = 3;
                        menuIndex = 0;
                        drawMenu();
                        break;
                    } else if (act == SETTINGS_ACT_BT) {
                        // BT Settings -> Show message, lalu kembali ke Settings!
                        display.fillScreen(GC9A01A_BLACK);
                        canvas.fillScreen(0);
                        canvas.setTextSize(1);
                        canvas.setTextColor(1);
                        int16_t x1, y1; uint16_t w, h;
                        canvas.getTextBounds("Open from app", 0, 0, &x1, &y1, &w, &h);
                        canvas.setCursor((SCREEN_WIDTH - w) / 2, 40);
                        canvas.println("Open from app");

                        canvas.getTextBounds("to connect to", 0, 0, &x1, &y1, &w, &h);
                        canvas.setCursor((SCREEN_WIDTH - w) / 2, 55);
                        canvas.println("to connect to");

                        canvas.getTextBounds("bluetooth", 0, 0, &x1, &y1, &w, &h);
                        canvas.setCursor((SCREEN_WIDTH - w) / 2, 70);
                        canvas.println("bluetooth");

                        canvasDisplay();
                        delay(2500);
                        continue; // Kembali langsung ke Settings di posisi Bluetooth
                    } else if (act == SETTINGS_ACT_MEDIA_RECV) {
                        display.fillScreen(GC9A01A_BLACK);
                        menuState = 0;
                        menuIndex = 5;
                        break;
                    } else {
                        display.fillScreen(GC9A01A_BLACK);
                        menuState = 0;
                        menuIndex = 5;
                        drawMenu();
                        break;
                    }
                }
            } else if (menuIndex == 6) {
                // Format SD Card
                canvas.fillScreen(0);
                canvas.setTextSize(1);
                canvas.setTextColor(1);
                canvas.setCursor(0, 5);
                canvas.println("FORMAT SD CARD?");
                canvas.setCursor(0, 20);
                canvas.println("ALL DATA WILL BE");
                canvas.setCursor(0, 30);
                canvas.println("DELETED!");
                canvas.setCursor(0, 45);
                canvas.println("2xKlik=YA 1x=BATAL");
                canvasDisplay();

                delay(300);
                bool doFormat = false;
                while (true) {
                    int confirmBtn = readButtonState();
                    if (confirmBtn == 2) { doFormat = true; break; }
                    if (confirmBtn == 1) { break; } // batal
                    yield();
                }

                if (doFormat) {
                    canvas.fillScreen(0);
                    canvas.setCursor(10, 20);
                    canvas.println("FORMATTING...");
                    canvas.setCursor(10, 35);
                    canvas.println("Please wait");
                    canvasDisplay();

                    bool ok = performRealFormat();

                    canvas.fillScreen(0);
                    if (ok) {
                        canvas.setCursor(10, 15);
                        canvas.println("FORMAT DONE!");
                        if (SD.cardType() != CARD_NONE) {
                            canvas.setCursor(10, 30);
                            canvas.println("SD Card OK!");
                        } else {
                            canvas.setCursor(10, 30);
                            canvas.println("Tekan RESET");
                            canvas.setCursor(10, 40);
                            canvas.println("untuk apply.");
                        }
                    } else {
                        canvas.setCursor(10, 28);
                        canvas.println("FORMAT FAILED!");
                    }
                    canvasDisplay();
                    delay(3000);
                }
                menuState = 0;
                menuIndex = 0;
                drawMenu();
            } else if (menuIndex == 7) {
                // Reset System
                canvas.fillScreen(0);
                canvas.setTextSize(1);
                canvas.setTextColor(1);
                int16_t x1, y1; uint16_t w, h;
                canvas.getTextBounds("Rebooting...", 0, 0, &x1, &y1, &w, &h);
                canvas.setCursor((SCREEN_WIDTH - w) / 2, 28);
                canvas.println("Rebooting...");
                canvasDisplay();
                delay(1000);

                // Clear RTC Time before rebooting so it doesn't retain corrupted time
                canvas.setCursor(0, 45);
                canvas.println("Wait...");
                canvasDisplay();
                delay(2000);
                ESP.restart();
            } else if (menuIndex == 8) {
                // Proto Menu (Rotary Dial di sisi kiri)
                int chosen = runProtoMenu(0);
                display.fillScreen(GC9A01A_BLACK);
                if (chosen >= 0 && chosen < 8) {
                    menuState = 0;
                    menuIndex = chosen;
                    protoAutoEnter = true;
                } else {
                    menuState = 0;
                    menuIndex = 8;
                    drawMenu();
                }
            }
        } else if (menuState == 2) {
            // FPS menu untuk GIF atau folder animasi frameXXXX.bin/qoi
            String selection = selectedMediaParam;
            if (selectedMediaIsGif) {
                int fpsListGif[] = {0, 15, 30, 60}; // 0 = ASLI GIF
                gifFpsOverride = fpsListGif[menuIndex];
                if (gifFpsOverride > 0) {
                    Serial.printf("GIF FPS override dipilih: %d\n", gifFpsOverride);
                } else {
                    Serial.println("GIF FPS override: ASLI GIF");
                }
                showGifFile(selection);
            } else {
                int fpsList[] = {15, 30, 60};
                gifFps = fpsList[menuIndex];
                Serial.printf("FPS dipilih: %d\n", gifFps);
                playBinFrames(selection);
            }

            // Kembali ke list folder setelah putar media selesai / di-_cancel_
            listFolders();
            menuState = 1;
            menuIndex = 0;
            drawMenu();
        } else if (menuState == 1) {
            if (folderList[menuIndex] == "[ Back ]") {
                menuState = 0;
                menuIndex = 0;
                drawMenu();
            } else if (folderList[menuIndex] != "(No Media)") {
                String selection = folderList[menuIndex];
                String selLow = selection;
                selLow.toLowerCase();

                if (selection.endsWith("/")) {
                    // Folder frameXXXX.bin/qoi -> minta FPS manual
                    selectedMediaParam = selection;
                    selectedMediaIsGif = false;
                    menuState = 2;
                    menuIndex = 1; // Default 30 FPS
                    drawMenu();
                } else if (selLow.endsWith(".gif")) {
                    // File GIF -> pilih FPS (ASLI/15/30/60)
                    selectedMediaParam = selection;
                    selectedMediaIsGif = true;
                    menuState = 2;
                    if (gifFpsOverride == 15) menuIndex = 1;
                    else if (gifFpsOverride == 30) menuIndex = 2;
                    else if (gifFpsOverride == 60) menuIndex = 3;
                    else menuIndex = 0; // ASLI GIF
                    drawMenu();
                } else {
                    // File .bin/.qoi statis
                    selectedMediaIsGif = false;
                    showBinFile(selection);
                    listFolders();
                    menuState = 1;
                    menuIndex = 0;
                    drawMenu();
                }
            } else {
                // It is "(No Media)" - Return to main menu
                menuState = 0;
                menuIndex = 0;
                drawMenu();
            }
        } else if (menuState == 3) {
            if (wifiList[menuIndex] == "[ Back ]") {
                menuState = 0;
                menuIndex = 0;
                drawMenu();
            } else {
                String ssid = wifiList[menuIndex];
                // Fungsi untuk refresh tampilan OLED password entry
                String ssidDisplay = ssid.length() > 14 ? ssid.substring(0, 13) + "..." : ssid;
                auto refreshPassScreen = [&](const String& p) {
                    canvas.fillScreen(0);
                    canvas.setTextSize(1);
                    canvas.setTextColor(1);
                    canvas.setCursor(0, 10);
                    canvas.print("SSID : "); canvas.println(ssidDisplay);
                    canvas.setCursor(0, 24);
                    canvas.print("PASS : ");
                    for (int k = 0; k < (int)p.length(); k++) canvas.print("*");
                    canvas.setCursor(0, 44);
                    canvas.println("(Serial Monitor)");
                    canvas.setCursor(0, 54);
                    canvas.println("2x Klik = Batal");
                    canvasDisplay();
                };
                String pass = "";
                refreshPassScreen(pass);

                Serial.println();
                Serial.print(">>> Password untuk '"); Serial.print(ssid); Serial.println("':");
                Serial.println("(Enter = Kirim, 2x Klik BOOT = Batal)");

                bool done = false;
                while (!done) {
                    if (readButtonState() == 2) {
                        pass = "";
                        break; // batal
                    }
                    while (Serial.available()) {
                        char c = Serial.read();
                        if (c == '\n' || c == '\r') {
                            if (pass.length() > 0) { done = true; break; }
                        } else if (c == 8 || c == 127) { // Backspace handling
                            if (pass.length() > 0) { pass.remove(pass.length() - 1); }
                            Serial.print("\b \b");
                        } else {
                            pass += c;
                            Serial.print('*'); // Echo bintang, bukan karakter aslinya
                        }
                        refreshPassScreen(pass);
                    }
                    yield();
                }
                Serial.println(); // Newline setelah bintang-bintang

                pass.trim();
                if (pass.length() > 0) {
                    canvas.fillScreen(0);
                    int16_t x1, y1; uint16_t w, h;
                    canvas.getTextBounds("Connecting...", 0, 0, &x1, &y1, &w, &h);
                    canvas.setCursor((SCREEN_WIDTH - w) / 2, 28);
                    canvas.println("Connecting...");
                    canvasDisplay();

                    bool success = connectToNewWiFi(ssid, pass);
                    canvas.fillScreen(0);
                    if (success) {
                        canvas.getTextBounds("Connected!", 0, 0, &x1, &y1, &w, &h);
                        canvas.setCursor((SCREEN_WIDTH - w) / 2, 28);
                        canvas.println("Connected!");
                    } else {
                        canvas.getTextBounds("Failed!", 0, 0, &x1, &y1, &w, &h);
                        canvas.setCursor((SCREEN_WIDTH - w) / 2, 28);
                        canvas.println("Failed!");
                    }
                    canvasDisplay();
                    delay(2000);
                }

                // Kembali ke main menu setelah selesai konek atau batal
                menuState = 0;
                menuIndex = 0;
                drawMenu();
            }
        } else if (menuState == 4) {
            if (menuIndex == 9) {
                // WiFi Settings -> Scan and go to menuState 3
                display.fillScreen(GC9A01A_BLACK);
                canvas.fillScreen(0);
                int16_t x1, y1; uint16_t w, h;
                canvas.getTextBounds("Scanning WiFi...", 0, 0, &x1, &y1, &w, &h);
                canvas.setCursor((SCREEN_WIDTH - w) / 2, 40);
                canvas.println("Scanning WiFi...");
                canvasDisplay();

                WiFi.mode(WIFI_STA);
                WiFi.scanDelete();
                delay(100);
                int n = WiFi.scanNetworks();
                wifiCount = 0;
                wifiList[wifiCount++] = "[ Back ]";
                for (int i = 0; i < n && wifiCount < 20; ++i) {
                    wifiList[wifiCount++] = WiFi.SSID(i);
                }
                menuState = 3;
                menuIndex = 0;
                drawMenu();
            } else if (menuIndex == 10) {
                // BT Settings -> Show message
                display.fillScreen(GC9A01A_BLACK);
                canvas.fillScreen(0);
                canvas.setTextSize(1);
                canvas.setTextColor(1);
                int16_t x1, y1; uint16_t w, h;
                canvas.getTextBounds("Open from app", 0, 0, &x1, &y1, &w, &h);
                canvas.setCursor((SCREEN_WIDTH - w) / 2, 40);
                canvas.println("Open from app");
                
                canvas.getTextBounds("to connect to", 0, 0, &x1, &y1, &w, &h);
                canvas.setCursor((SCREEN_WIDTH - w) / 2, 55);
                canvas.println("to connect to");

                canvas.getTextBounds("bluetooth", 0, 0, &x1, &y1, &w, &h);
                canvas.setCursor((SCREEN_WIDTH - w) / 2, 70);
                canvas.println("bluetooth");

                canvasDisplay();
                delay(3000);
                drawMenu();
            } else {
                // Edit nilai item yang dipilih
                if (menuIndex == 5) loadBgOptions();
                else if (menuIndex == 6) loadLockBgOptions();
                menuState = 5;
                drawMenu();
            }
        }
    }

    if (holdTriggered) {
        if (menuState == 0) {
            // Tahan tombol di Main Menu -> kembali ke Lockscreen
            runLockscreen();
        } else if (menuState == 4) {
            display.fillScreen(GC9A01A_BLACK);
            menuState = 0;
            menuIndex = 5; // Return to Settings item in main menu
            drawMenu();
        } else if (menuState == 5) {
            menuState = 4;
            drawMenu();
        }
    }
}