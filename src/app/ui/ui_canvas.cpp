#include "ui_canvas.h"
#include "../core/app_state.h"
#include "../input/input.h"
#include "backlight.h"
#include "lockscreen.h"
#include <math.h>
#include <esp_heap_caps.h>
#include <Preferences.h>
#include <WiFi.h>
#include "SpotifyRemote.h"
#include <WatchGfx.h>

static uint16_t canvasColors[SCREEN_WIDTH * SCREEN_HEIGHT];

namespace {

constexpr int MENU_SCREEN_SZ = 240;

static uint16_t* sMenuStripSram = nullptr;

static uint16_t* getMenuStripSram() {
    if (!sMenuStripSram) {
        sMenuStripSram = (uint16_t*)heap_caps_malloc(
            MENU_SCREEN_SZ * 16 * sizeof(uint16_t),
            MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA
        );
        if (!sMenuStripSram) {
            sMenuStripSram = (uint16_t*)malloc(MENU_SCREEN_SZ * 16 * sizeof(uint16_t));
        }
    }
    return sMenuStripSram;
}

static void pushMenuRoundFrame(const uint16_t* buf) {
    uint16_t* stripSram = getMenuStripSram();
    display.startWrite();
    for (int by = 0; by < MENU_SCREEN_SZ; by += 16) {
        int bh = min(16, MENU_SCREEN_SZ - by);
        float dy = (by + bh <= 120) ? (float)(120 - (by + bh)) : (by >= 120 ? (float)(by - 120) : 0.0f);
        int half = (int)ceilf(sqrtf(max(0.0f, 120.0f * 120.0f - dy * dy))) + 1;
        int x0 = max(0, 120 - half);
        int w  = min(MENU_SCREEN_SZ, 120 + half) - x0;
        display.setAddrWindow(x0, by, w, bh);
        if (stripSram) {
            for (int r = 0; r < bh; r++) {
                memcpy(&stripSram[r * w], buf + (by + r) * MENU_SCREEN_SZ + x0, w * sizeof(uint16_t));
            }
            display.writePixels(stripSram, (uint32_t)w * bh, true, false);
        } else {
            for (int r = 0; r < bh; r++) {
                display.writePixels((uint16_t*)(buf + (by + r) * MENU_SCREEN_SZ + x0), w, true, false);
            }
        }
    }
    display.endWrite();
}

static bool hasNonAsciiUtf8(const String& s) {
    const char* p = s.c_str();
    while (*p) {
        if ((uint8_t)*p >= 0x80) return true;
        p++;
    }
    return false;
}

static char foldLatinCodepointToAscii(uint32_t cp) {
    switch (cp) {
        case 0x00E0: case 0x00E1: case 0x00E2: case 0x00E3: case 0x00E4: case 0x00E5:
        case 0x0101: case 0x0103: case 0x0105:
        case 0x1EA1: case 0x1EA3: case 0x1EA5: case 0x1EA7: case 0x1EA9: case 0x1EAB: case 0x1EAD:
        case 0x1EAF: case 0x1EB1: case 0x1EB3: case 0x1EB5: case 0x1EB7:
            return 'a';
        case 0x00C0: case 0x00C1: case 0x00C2: case 0x00C3: case 0x00C4: case 0x00C5:
        case 0x0100: case 0x0102: case 0x0104:
        case 0x1EA0: case 0x1EA2: case 0x1EA4: case 0x1EA6: case 0x1EA8: case 0x1EAA: case 0x1EAC:
        case 0x1EAE: case 0x1EB0: case 0x1EB2: case 0x1EB4: case 0x1EB6:
            return 'A';
        case 0x0111: case 0x00F0: return 'd';
        case 0x0110: case 0x00D0: return 'D';
        case 0x00E8: case 0x00E9: case 0x00EA: case 0x00EB: case 0x0113: case 0x0115: case 0x0117: case 0x0119:
        case 0x1EB9: case 0x1EBB: case 0x1EBD: case 0x1EBF: case 0x1EC1: case 0x1EC3: case 0x1EC5: case 0x1EC7:
            return 'e';
        case 0x00C8: case 0x00C9: case 0x00CA: case 0x00CB: case 0x0112: case 0x0114: case 0x0116: case 0x0118:
        case 0x1EB8: case 0x1EBA: case 0x1EBC: case 0x1EBE: case 0x1EC0: case 0x1EC2: case 0x1EC4: case 0x1EC6:
            return 'E';
        case 0x00EC: case 0x00ED: case 0x00EE: case 0x00EF: case 0x0129: case 0x012B: case 0x1EC9: case 0x1ECB:
            return 'i';
        case 0x00CC: case 0x00CD: case 0x00CE: case 0x00CF: case 0x0128: case 0x012A: case 0x1EC8: case 0x1ECA:
            return 'I';
        case 0x00F2: case 0x00F3: case 0x00F4: case 0x00F5: case 0x00F6: case 0x00F8:
        case 0x014D: case 0x014F: case 0x01A1:
        case 0x1ECD: case 0x1ECF: case 0x1ED1: case 0x1ED3: case 0x1ED5: case 0x1ED7: case 0x1ED9:
        case 0x1EDB: case 0x1EDD: case 0x1EDF: case 0x1EE1: case 0x1EE3:
            return 'o';
        case 0x00D2: case 0x00D3: case 0x00D4: case 0x00D5: case 0x00D6: case 0x00D8:
        case 0x014C: case 0x014E: case 0x01A0:
        case 0x1ECC: case 0x1ECE: case 0x1ED0: case 0x1ED2: case 0x1ED4: case 0x1ED6: case 0x1ED8:
        case 0x1EDA: case 0x1EDC: case 0x1EDE: case 0x1EE0: case 0x1EE2:
            return 'O';
        case 0x00F9: case 0x00FA: case 0x00FB: case 0x00FC: case 0x0169: case 0x016B: case 0x01B0:
        case 0x1EE5: case 0x1EE7: case 0x1EE9: case 0x1EEB: case 0x1EED: case 0x1EEF: case 0x1EF1:
            return 'u';
        case 0x00D9: case 0x00DA: case 0x00DB: case 0x00DC: case 0x0168: case 0x016A: case 0x01AF:
        case 0x1EE4: case 0x1EE6: case 0x1EE8: case 0x1EEA: case 0x1EEC: case 0x1EEE: case 0x1EF0:
            return 'U';
        case 0x00FD: case 0x00FF: case 0x1EF3: case 0x1EF5: case 0x1EF7: case 0x1EF9:
            return 'y';
        case 0x00DD: case 0x0178: case 0x1EF2: case 0x1EF4: case 0x1EF6: case 0x1EF8:
            return 'Y';
        case 0x00E7: return 'c';
        case 0x00C7: return 'C';
        case 0x00F1: return 'n';
        case 0x00D1: return 'N';
        default: return 0;
    }
}

static String trimMenuText(const String& s, int maxLen) {
    return utf8TrimChars(s, maxLen);
}

static void drawCenteredText(PsramCanvas16& gfx, const char* text, int y, uint16_t color) {
    if (!text || !text[0]) return;
    String str(text);
    if (hasNonAsciiUtf8(str)) {
        str = utf8FoldToAscii(str);
    }
    int tw = (int)str.length() * 6;
    gfx.setTextColor(color);
    gfx.setCursor((MENU_SCREEN_SZ - tw) / 2, y);
    gfx.print(str);
}

static void drawMenuFrameChrome(PsramCanvas16& gfx, const char* title, const char* footerHint) {
    gfx.fillScreen(GC9A01A_BLACK);
    gfx.setTextWrap(false);
    gfx.setTextSize(1);

    // Header atas identik dengan Settings UI
    drawCenteredText(gfx, title, 19, GC9A01A_WHITE);
    gfx.drawFastHLine(46, 30, MENU_SCREEN_SZ - 92, 0x4208);

    // Garis bawah & petunjuk kontrol identik dengan Settings UI
    gfx.drawFastHLine(46, 190, MENU_SCREEN_SZ - 92, 0x4208);
    if (footerHint && footerHint[0]) {
        drawCenteredText(gfx, footerHint, 197, 0x9CD3);
    }
}

static void drawMenuRow(PsramCanvas16& gfx, int listX, int y, int barH, bool selected, const String& text) {
    int barX = listX - 4;
    int barW = MENU_SCREEN_SZ - barX * 2;
    int maxX = barX + barW - 3;
    if (selected) {
        int textOffsetY = (barH - 8) / 2;
        gfx.fillRect(barX, y - textOffsetY, barW, barH, GC9A01A_WHITE);
        gfx.setTextColor(GC9A01A_BLACK);
        gfx.setCursor(listX, y);
        gfx.print("> ");
        drawMenuString(gfx, listX + 12, y, maxX, GC9A01A_BLACK, text);
    } else {
        gfx.setTextColor(0xCE59);
        gfx.setCursor(listX, y);
        gfx.print("  ");
        drawMenuString(gfx, listX + 12, y, maxX, 0xCE59, text);
    }
}

static void renderFullMenu(PsramCanvas16& gfx) {
    if (menuState == 0) {
        // MAIN MENU (9 item tampil semua sekaligus tanpa scroll, gaya Settings UI)
        drawMenuFrameChrome(gfx, "=== MAIN MENU ===", "1x:Next 2x:Open Hold:Lock");

        constexpr int LIST_X   = 36;
        constexpr int START_Y  = 43;
        constexpr int ROW_STEP = 15;
        constexpr int BAR_H    = 12;

        for (int i = 0; i < mainMenuCount; i++) {
            int y = START_Y + i * ROW_STEP;
            drawMenuRow(gfx, LIST_X, y, BAR_H, i == menuIndex, trimMenuText(mainMenuList[i], 25));
        }
    } else if (menuState == 1) {
        // MEDIA LIST (Folder & file .bin/.qoi/.gif)
        bool emptyMedia = (folderCount == 0 || (folderCount == 2 && folderList[1] == "(No Media)"));
        if (emptyMedia) {
            drawMenuFrameChrome(gfx, "=== MEDIA ===", "2x:Back | Hold:Back");
            drawCenteredText(gfx, "NO MEDIA FOUND!", 82, GC9A01A_WHITE);
            drawCenteredText(gfx, "Upload .bin / .qoi / .gif", 100, 0xCE59);
            drawMenuRow(gfx, 52, 134, 14, true, "[ Back ]");
        } else {
            char titleBuf[28];
            if (folderCount > 10) {
                snprintf(titleBuf, sizeof(titleBuf), "=== MEDIA (%d/%d) ===", menuIndex + 1, folderCount);
            } else {
                snprintf(titleBuf, sizeof(titleBuf), "=== MEDIA ===");
            }
            drawMenuFrameChrome(gfx, titleBuf, "1x:Next 2x:Play Hold:Back");

            constexpr int MAX_VIS  = 10;
            constexpr int LIST_X   = 36;
            constexpr int START_Y  = 40;
            constexpr int ROW_STEP = 14;
            constexpr int BAR_H    = 12;

            int startObj = 0;
            if (folderCount > MAX_VIS) {
                startObj = menuIndex - (MAX_VIS - 1);
                if (startObj < 0) startObj = 0;
                if (startObj > folderCount - MAX_VIS) startObj = folderCount - MAX_VIS;
            }
            int visCount = min(MAX_VIS, folderCount - startObj);
            for (int j = 0; j < visCount; j++) {
                int i = startObj + j;
                int y = START_Y + j * ROW_STEP;
                drawMenuRow(gfx, LIST_X, y, BAR_H, i == menuIndex, trimMenuText(folderList[i], 25));
            }
        }
    } else if (menuState == 2) {
        // FPS MENU
        drawMenuFrameChrome(gfx, "=== PILIH FPS ===", "1x:Next 2x:Play Hold:Back");

        if (selectedMediaParam.length() > 0) {
            String mediaName = trimMenuText(selectedMediaParam, 26);
            drawCenteredText(gfx, mediaName.c_str(), 42, 0x9CD3);
        }

        constexpr int LIST_X   = 48;
        constexpr int START_Y  = 68;
        constexpr int ROW_STEP = 20;
        constexpr int BAR_H    = 14;

        if (selectedMediaIsGif) {
            const char* fpsOptsGif[] = {"ASLI GIF", "15 FPS", "30 FPS", "60 FPS"};
            const int   fpsValsGif[] = {0, 15, 30, 60};
            for (int i = 0; i < 4; i++) {
                String label = fpsOptsGif[i];
                if (gifFpsOverride == fpsValsGif[i]) label += " *";
                drawMenuRow(gfx, LIST_X, START_Y + i * ROW_STEP, BAR_H, i == menuIndex, label);
            }
        } else {
            const char* fpsOpts[] = {"15 FPS", "30 FPS", "60 FPS"};
            const int   fpsVals[] = {15, 30, 60};
            for (int i = 0; i < 3; i++) {
                String label = fpsOpts[i];
                if (gifFps == fpsVals[i]) label += " *";
                drawMenuRow(gfx, LIST_X, START_Y + 8 + i * ROW_STEP, BAR_H, i == menuIndex, label);
            }
        }
    } else if (menuState == 3) {
        // WIFI SCAN LIST
        char titleBuf[28];
        if (wifiCount > 10) {
            snprintf(titleBuf, sizeof(titleBuf), "=== WIFI (%d/%d) ===", menuIndex + 1, wifiCount);
        } else {
            snprintf(titleBuf, sizeof(titleBuf), "=== PILIH WIFI ===");
        }
        drawMenuFrameChrome(gfx, titleBuf, "1x:Next 2x:Pilih Hold:Back");

        constexpr int MAX_VIS  = 10;
        constexpr int LIST_X   = 36;
        constexpr int START_Y  = 40;
        constexpr int ROW_STEP = 14;
        constexpr int BAR_H    = 12;

        int startObj = 0;
        if (wifiCount > MAX_VIS) {
            startObj = menuIndex - (MAX_VIS - 1);
            if (startObj < 0) startObj = 0;
            if (startObj > wifiCount - MAX_VIS) startObj = wifiCount - MAX_VIS;
        }
        int visCount = min(MAX_VIS, wifiCount - startObj);
        for (int j = 0; j < visCount; j++) {
            int i = startObj + j;
            int y = START_Y + j * ROW_STEP;
            drawMenuRow(gfx, LIST_X, y, BAR_H, i == menuIndex, trimMenuText(wifiList[i], 25));
        }
    } else {
        // Fallback aman
        drawMenuFrameChrome(gfx, "=== MAIN MENU ===", "1x:Next 2x:Open Hold:Lock");
    }
}

} // namespace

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
    // Dipertahankan untuk kompatibilitas, konten menu utama kini dirender penuh 240x240 via renderMenuToBuffer/drawMenu.
    canvas.fillScreen(0);
}

String utf8TrimChars(const String& s, int maxChars) {
    if (maxChars <= 0) return "";
    const char* p = s.c_str();
    int totalChars = 0;
    const char* cutPos = nullptr;
    const char* pScan = p;
    while (*pScan) {
        if (totalChars == maxChars - 2) cutPos = pScan;
        wg::utf8Next(pScan);
        totalChars++;
    }
    if (totalChars <= maxChars) return s;
    if (maxChars <= 2 || !cutPos) {
        const char* q = p;
        int c = 0;
        while (*q && c < maxChars) { wg::utf8Next(q); c++; }
        return s.substring(0, (int)(q - p));
    }
    return s.substring(0, (int)(cutPos - p)) + "..";
}

String utf8FoldToAscii(const String& s) {
    String out;
    out.reserve(s.length());
    const char* p = s.c_str();
    while (*p) {
        uint32_t cp = wg::utf8Next(p);
        if (cp >= 0x20 && cp <= 0x7E) {
            out += (char)cp;
        } else {
            char base = foldLatinCodepointToAscii(cp);
            if (base != 0) out += base;
            else out += '?';
        }
    }
    return out;
}

void drawMenuString(PsramCanvas16& gfx, int x, int y, int maxX, uint16_t color, const String& text) {
    (void)maxX;
    if (text.length() == 0) return;
    gfx.setTextColor(color);
    gfx.setCursor(x, y);
    if (hasNonAsciiUtf8(text)) {
        // Selalu pakai font menu biasa (5x7 seragam) dengan konversi huruf aksen -> ASCII bersih
        gfx.print(utf8FoldToAscii(text));
    } else {
        gfx.print(text);
    }
}

void renderMenuToBuffer(uint16_t* dst240) {
    if (!dst240) return;
    // Render langsung ke buffer dst240 (0 byte alokasi ekstra -> tidak pernah gagal / layar hitam!)
    PsramCanvas16 gfx(MENU_SCREEN_SZ, MENU_SCREEN_SZ, dst240);
    renderFullMenu(gfx);
}

void drawMenu() {
    PsramCanvas16 gfx(MENU_SCREEN_SZ, MENU_SCREEN_SZ);
    if (!gfx.getBuffer()) return;
    renderFullMenu(gfx);
    pushMenuRoundFrame(gfx.getBuffer());
}

void showStatusScreen(const char* title,
                      const char* line1,
                      const char* line2,
                      const char* line3,
                      const char* footerHint) {
    PsramCanvas16 gfx(MENU_SCREEN_SZ, MENU_SCREEN_SZ);
    if (!gfx.getBuffer()) return;

    char headerBuf[32];
    snprintf(headerBuf, sizeof(headerBuf), "=== %s ===", (title && title[0]) ? title : "INFO");
    drawMenuFrameChrome(gfx, headerBuf, footerHint);

    // Hitung jumlah baris aktif agar terpusat rapi secara vertikal di tengah layar (y ~ 110)
    const char* lines[3] = { line1, line2, line3 };
    int count = 0;
    for (int i = 0; i < 3; i++) {
        if (lines[i] && lines[i][0]) count++;
    }
    int startY = (count == 1) ? 106 : (count == 2) ? 94 : 84;
    int drawn = 0;
    for (int i = 0; i < 3; i++) {
        if (!lines[i] || !lines[i][0]) continue;
        uint16_t col = (drawn == 0) ? GC9A01A_WHITE : 0xCE59;
        String clipped = trimMenuText(String(lines[i]), 28);
        drawCenteredText(gfx, clipped.c_str(), startY + drawn * 20, col);
        drawn++;
    }

    pushMenuRoundFrame(gfx.getBuffer());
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
