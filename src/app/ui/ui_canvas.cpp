#include "ui_canvas.h"
#include "../core/app_state.h"
#include "../input/input.h"
#include "backlight.h"
#include "lockscreen.h"
#include <Preferences.h>
#include <WiFi.h>
#include "SpotifyRemote.h"
#include <WatchGfx.h>

static uint16_t canvasColors[SCREEN_WIDTH * SCREEN_HEIGHT];

// Custom function to push the 128x64 canvas content centered onto the 240x240 screen extremely fast
void canvasDisplay() {
    uint8_t *buffer = canvas.getBuffer();
    int idx = 0;
    for (int y = 0; y < SCREEN_HEIGHT; y++) {
        for (int x = 0; x < SCREEN_WIDTH; x++) {
            bool pixel = buffer[y * (SCREEN_WIDTH / 8) + (x / 8)] & (0x80 >> (x & 7));
            canvasColors[idx++] = pixel ? GC9A01A_WHITE : GC9A01A_BLACK;
        }
    }
    display.drawRGBBitmap((240 - SCREEN_WIDTH) / 2, (240 - SCREEN_HEIGHT) / 2, canvasColors, SCREEN_WIDTH, SCREEN_HEIGHT);
}

void setContrast(uint8_t level) {
    (void)level;
    // GC9A01A does not support simple contrast via software. Do nothing.
}

void renderMenuCanvas() {
    canvas.fillScreen(0); // clear virtual buffer
    canvas.setTextSize(1);
    canvas.setTextColor(1); // WHITE for monochrome canvas

    if (menuState == 0) {
        String title = "=== MAIN MENU ===";
        int16_t x1, y1; uint16_t w, h;
        canvas.getTextBounds(title, 0, 0, &x1, &y1, &w, &h);
        canvas.setCursor((SCREEN_WIDTH - w) / 2, 0);
        canvas.println(title);


        int startObj = menuIndex - 4;
        if (startObj < 0) startObj = 0;
        for (int i = startObj, j = 0; i < mainMenuCount && j < 5; i++, j++) {
            canvas.setCursor(0, (j + 1) * 10 + 5);
            if (i == menuIndex) canvas.print("> ");
            else canvas.print("  ");
            canvas.print(mainMenuList[i]);
        }
    } else if (menuState == 1) {
        if (folderCount == 0 || (folderCount == 2 && folderList[1] == "(No Media)")) {
            canvas.setCursor(0, 20);
            canvas.println("NO MEDIA FOUND!");
            canvas.println("Upload .bin/.qoi/.gif");
            canvas.setCursor(0, 50);
            canvas.println("> Back (2x Click)");
        } else {
            int startObj = menuIndex - 4;
            if (startObj < 0) startObj = 0;
            for (int i = startObj, j = 0; i < folderCount && j < 5; i++, j++) {
                canvas.setCursor(0, (j + 1) * 10 + 5);
                if (i == menuIndex) canvas.print("> ");
                else canvas.print("  ");
                String s = folderList[i];
                if (s.length() > 18) s = s.substring(0, 18);
                canvas.print(s);
            }
        }
    } else if (menuState == 2) {
        // FPS Menu
        String title2 = "=== PILIH FPS ===";
        int16_t x1, y1; uint16_t w, h;
        canvas.getTextBounds(title2, 0, 0, &x1, &y1, &w, &h);
        canvas.setCursor((SCREEN_WIDTH - w) / 2, 0);
        canvas.println(title2);
        if (selectedMediaIsGif) {
            const char* fpsOptsGif[] = {"ASLI GIF", "15 FPS", "30 FPS", "60 FPS"};
            for (int i = 0; i < 4; i++) {
                canvas.setCursor(0, (i + 1) * 12 + 8);
                if (i == menuIndex) canvas.print("> ");
                else canvas.print("  ");
                canvas.print(fpsOptsGif[i]);

                if (i == 0 && gifFpsOverride == 0) canvas.print(" *");
                if (i == 1 && gifFpsOverride == 15) canvas.print(" *");
                if (i == 2 && gifFpsOverride == 30) canvas.print(" *");
                if (i == 3 && gifFpsOverride == 60) canvas.print(" *");
            }
        } else {
            const char* fpsOpts[] = {"15 FPS", "30 FPS", "60 FPS"};
            for (int i = 0; i < 3; i++) {
                canvas.setCursor(0, (i + 1) * 12 + 8);
                if (i == menuIndex) canvas.print("> ");
                else canvas.print("  ");
                canvas.print(fpsOpts[i]);
                int thisFps = (i == 0) ? 15 : (i == 1) ? 30 : 60;
                if (thisFps == gifFps) canvas.print(" *");
            }
        }
    } else if (menuState == 3) {
        String title = "=== PILIH WIFI ===";
        int16_t x1, y1; uint16_t w, h;
        canvas.getTextBounds(title, 0, 0, &x1, &y1, &w, &h);
        canvas.setCursor((SCREEN_WIDTH - w) / 2, 0);
        canvas.println(title);

        int startObj = menuIndex - 4;
        if (startObj < 0) startObj = 0;
        for (int i = startObj, j = 0; i < wifiCount && j < 5; i++, j++) {
            canvas.setCursor(0, (j + 1) * 10 + 5);
            if (i == menuIndex) canvas.print("> ");
            else canvas.print("  ");
            String s = wifiList[i];
            if (s.length() > 18) s = s.substring(0, 18);
            canvas.print(s);
        }
    } else if (menuState == 4 || menuState == 5) {
        // Settings Menu
        String title = "=== SETTINGS ===";
        int16_t x1, y1; uint16_t w, h;
        canvas.getTextBounds(title, 0, 0, &x1, &y1, &w, &h);
        canvas.setCursor((SCREEN_WIDTH - w) / 2, 0);
        canvas.println(title);

        // 9 item, 4 baris terlihat -> daftar bergulir mengikuti kursor
        const int SETTINGS_COUNT = 9;
        int first = menuIndex - 3;
        if (first < 0) first = 0;
        if (first > SETTINGS_COUNT - 4) first = SETTINGS_COUNT - 4;
        for (int row = 0; row < 4; row++) {
            int item = first + row;
            bool sel = (item == menuIndex);
            bool editing = sel && menuState == 5;
            canvas.setCursor(0, 15 + row * 10);
            canvas.print(sel ? "> " : "  ");
            if (item == 0) {
                canvas.print("Low Bright: ");
                if (editing) canvas.print("[");
                canvas.print(getLowBrightnessLevel());
                if (editing) canvas.print("]");
            } else if (item == 1) {
                canvas.print("Dim After: ");
                if (editing) canvas.print("[");
                canvas.print(getDimTimeout());
                canvas.print("s");
                if (editing) canvas.print("]");
            } else if (item == 2) {
                canvas.print("Music Fade: ");
                if (editing) canvas.print("[");
                canvas.print(SpotifyRemote.getAutoHide() ? "ON" : "OFF");
                if (editing) canvas.print("]");
            } else if (item == 3) {
                canvas.print("Music BG: ");
                String bg = SpotifyRemote.getDefaultBackground();
                if (bg.length() == 0) bg = "Gradient";
                if (bg.length() > 7) bg = bg.substring(0, 6) + "~";
                if (editing) canvas.print("[");
                canvas.print(bg);
                if (editing) canvas.print("]");
            } else if (item == 4) {
                canvas.print("Lock BG: ");
                String lbg = getLockscreenBg();
                if (lbg.length() == 0) lbg = "Black";
                if (lbg.length() > 8) lbg = lbg.substring(0, 7) + "~";
                if (editing) canvas.print("[");
                canvas.print(lbg);
                if (editing) canvas.print("]");
            } else if (item == 5) {
                canvas.print("Lock After: ");
                uint16_t lsec = getLockTimeoutSec();
                if (editing) canvas.print("[");
                if (lsec == 0) canvas.print("OFF");
                else { canvas.print(lsec); canvas.print("s"); }
                if (editing) canvas.print("]");
            } else if (item == 6) {
                canvas.print("Dyn Color: ");
                if (editing) canvas.print("[");
                canvas.print(getLockDynamicColor() ? "ON" : "OFF");
                if (editing) canvas.print("]");
            } else if (item == 7) {
                canvas.print("WiFi: ");
                if (WiFi.status() == WL_CONNECTED) {
                    String ss = WiFi.SSID();
                    if (ss.length() > 9) ss = ss.substring(0, 9) + "..";
                    canvas.print("["); canvas.print(ss); canvas.print("]");
                } else {
                    Preferences prefs;
                    prefs.begin("sys", true);
                    String savedSSID = prefs.getString("wifi_ssid", "");
                    prefs.end();
                    if (savedSSID.length() > 0) {
                        if (savedSSID.length() > 9) savedSSID = savedSSID.substring(0, 9) + "..";
                        canvas.print("["); canvas.print(savedSSID); canvas.print("]");
                    } else {
                        canvas.print("[Not Conn]");
                    }
                }
                canvas.print(" >");
            } else if (item == 8) {
                canvas.print("BT: ");
                canvas.print(SpotifyRemote.isConnected() ? "[Connected] >" : "[Not Conn] >");
            }
        }

        canvas.setCursor(0, 55);
        if (menuState == 5) {
            canvas.println("1x:Ubah|Hold:Save");
        } else {
            canvas.println("1x:Pindah|2x:Edit");
        }
    }
}

void drawMenu() {
    renderMenuCanvas();
    canvasDisplay();
}

void showSystemInfo(bool waitForKey) {
    uint64_t sdTotal = SD.totalBytes();
    uint64_t sdUsed  = SD.usedBytes();
    float totalFS_MB = sdTotal / (1024.0 * 1024.0);
    float usedFS_MB  = sdUsed / (1024.0 * 1024.0);
    float freeFS_MB  = (totalFS_MB > usedFS_MB) ? (totalFS_MB - usedFS_MB) : 0.0;
    int pctFS = (sdTotal > 0) ? (int)((usedFS_MB / totalFS_MB) * 100) : 0;

    float totalRAM_KB = ESP.getHeapSize() / 1024.0;
    float freeRAM_KB  = ESP.getFreeHeap() / 1024.0;

    float totalPSRAM_MB = ESP.getPsramSize() / (1024.0 * 1024.0);
    float freePSRAM_MB  = ESP.getFreePsram() / (1024.0 * 1024.0);

    float espTemp = temperatureRead();

    // Render tampilan bersih langsung di layar 240x240 bulat
    display.fillScreen(GC9A01A_BLACK);
    display.drawCircle(120, 120, 118, 0x3186); // Outer accent ring

    // Header badge
    display.fillRoundRect(50, 18, 140, 24, 12, 0x07FF); // Cyan pill
    display.setTextColor(0x0000); // Black text
    display.setTextSize(1);
    display.setCursor(82, 26);
    display.print("SYSTEM INFO");

    bool isGB = (totalFS_MB >= 1000.0);
    float totalVal = isGB ? (totalFS_MB / 1024.0) : totalFS_MB;
    float usedVal  = isGB ? (usedFS_MB / 1024.0)  : usedFS_MB;
    float freeVal  = isGB ? (freeFS_MB / 1024.0)  : freeFS_MB;

    // --- SD CARD STORAGE ---
    display.setTextColor(0xFFE0); // Yellow
    display.setCursor(38, 54);
    if (isGB) {
        display.print("[ SD STORAGE - GB ]");
    } else {
        display.print("[ SD STORAGE - MB ]");
    }

    display.setTextSize(1);
    if (sdTotal == 0 || SD.cardType() == CARD_NONE) {
        display.setTextColor(0xF800); // Red
        display.setCursor(38, 68);
        display.print("Status: Tidak Terdeteksi");
    } else {
        display.setTextColor(0xFFFF); // White
        display.setCursor(38, 68);
        display.printf(isGB ? "Total : %.2f GB" : "Total : %.1f MB", totalVal);
        display.setCursor(38, 80);
        display.printf(isGB ? "Used  : %.2f GB (%d%%)" : "Used  : %.1f MB (%d%%)", usedVal, pctFS);
        display.setCursor(38, 92);
        display.setTextColor(0x07E0); // Green
        display.printf(isGB ? "Free  : %.2f GB" : "Free  : %.1f MB", freeVal);

        // Progress bar storage
        display.drawRoundRect(38, 105, 164, 8, 3, 0x7BEF);
        int barW = (pctFS * 160) / 100;
        if (barW > 160) barW = 160;
        if (barW > 0) {
            uint16_t barCol = (pctFS > 90) ? 0xF800 : ((pctFS > 75) ? 0xFFE0 : 0x07E0);
            display.fillRoundRect(40, 107, barW, 4, 2, barCol);
        }
    }

    display.drawFastHLine(30, 122, 180, 0x3186);

    // --- MEMORY / RAM ---
    display.setTextColor(0x07FF); // Cyan
    display.setCursor(38, 130);
    display.print("[ RAM & PSRAM ]");

    display.setTextColor(0xFFFF);
    display.setCursor(38, 143);
    display.printf("RAM Free: %.0f / %.0f KB", freeRAM_KB, totalRAM_KB);
    display.setCursor(38, 155);
    if (totalPSRAM_MB > 0) {
        display.printf("PSRAM   : %.1f / %.1f MB", freePSRAM_MB, totalPSRAM_MB);
    } else {
        display.print("PSRAM   : Tidak Aktif");
    }

    display.drawFastHLine(30, 172, 180, 0x3186);

    // --- HARDWARE ---
    display.setTextColor(0xFD20); // Orange
    display.setCursor(38, 180);
    display.print("[ HARDWARE ]");

    display.setTextColor(0xFFFF);
    display.setCursor(38, 193);
    display.printf("Suhu Chip: %.1f C", espTemp);
    display.setCursor(38, 205);
    // Status font Unicode (Jepang/Korea/ā) dari SD
    String fontStat = wg::unicodeStatus();
    if (fontStat.length() > 26) fontStat = fontStat.substring(0, 25) + "~";
    display.setTextColor(wg::unicodeReady() ? 0x07E0 : 0xF800);
    display.print(fontStat);

    // Footer
    display.setTextColor(0x8410); // Gray
    display.setCursor(50, 222);
    display.print("Klik tombol: Kembali");

    if (waitForKey) {
        delay(250); // debounce
        while (true) {
            backlightUpdate();
            int btn = readButtonState();
            if (btn != 0 || readButtonHeld()) break;
            delay(40);
            yield();
        }
    }
}
