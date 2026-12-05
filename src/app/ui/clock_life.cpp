#include "clock_life.h"
#include "SpotifyRemote.h"
#include <WiFi.h>
#include <time.h>
#include <Preferences.h>
#include "../core/app_config.h"
#include "../core/app_state.h"
#include "../input/input.h"
#include "backlight.h"

// ---------- GLYPH & DOT MATRIX FONT ----------
static const char* GCHARS = "0123456789ABCDEFGHIJLMNOPRSTUVWY%: ";
static const uint8_t GLYPH[][7] = {
 {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E},{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, // 0 1
 {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F},{0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E}, // 2 3
 {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02},{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, // 4 5
 {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E},{0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, // 6 7
 {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E},{0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, // 8 9
 {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11},{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, // A B
 {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},{0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, // C D
 {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, // E F
 {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F},{0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, // G H
 {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E},{0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, // I J
 {0x10,0x10,0x10,0x10,0x10,0x10,0x1F},{0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, // L M
 {0x11,0x19,0x15,0x13,0x11,0x11,0x11},{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, // N O
 {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, // P R
 {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E},{0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, // S T
 {0x11,0x11,0x11,0x11,0x11,0x11,0x0E},{0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, // U V
 {0x11,0x11,0x11,0x15,0x15,0x15,0x0A},{0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, // W Y
 {0x19,0x1A,0x02,0x04,0x08,0x0B,0x13},{0x00,0x04,0x04,0x00,0x04,0x04,0x00}, // % :
 {0,0,0,0,0,0,0}                                                            // space
};

// Layout constants for 240x240 circular GC9A01 display
static const int DATE_Y   = 76;
static const int TIME_Y   = 118;
static const int COLON_X  = 117;

// Anti-aliased colors for ring track and dots
static const uint16_t COLOR_RING_DIM_CORE = 0x2104; // Dim track core
static const uint16_t COLOR_RING_DIM_EDGE = 0x1082; // Dim track smooth edge
static const uint16_t COLOR_RING_LIT_CORE = 0xFFFF; // Pure white active core
static const uint16_t COLOR_RING_LIT_EDGE = 0x7BEF; // Anti-aliased soft white edge

// 5x5 sub-pixel Gaussian kernel for smooth anti-aliased round dots
static const uint8_t DOT_KERNEL_5x5[5][5] = {
    {   0,  45, 160,  45,   0 },
    {  45, 255, 255, 255,  45 },
    { 160, 255, 255, 255, 160 },
    {  45, 255, 255, 255,  45 },
    {   0,  45, 160,  45,   0 }
};

static void drawSmoothDot(int cx, int cy, bool on) {
    if (!on) {
        display.fillRect(cx - 2, cy - 2, 5, 5, GC9A01A_BLACK);
        return;
    }
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            uint8_t a = DOT_KERNEL_5x5[dy + 2][dx + 2];
            if (a > 0) {
                uint8_t r = a >> 3;
                uint8_t g = a >> 2;
                uint8_t b = a >> 3;
                uint16_t col = (r << 11) | (g << 5) | b;
                display.drawPixel(cx + dx, cy + dy, col);
            }
        }
    }
}

// Small text: 2x2 px dots, pitch 2 (advance 12px), centered on cx
static void smallTextC(const char* s, int cx, int y, uint16_t color = GC9A01A_WHITE) {
    int n = strlen(s);
    int x0 = cx - (n * 12 - 2) / 2;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        const char* p = strchr(GCHARS, c);
        if (!p) continue;
        const uint8_t* g = GLYPH[p - GCHARS];
        for (int r = 0; r < 7; r++) {
            for (int k = 0; k < 5; k++) {
                if (g[r] & (0x10 >> k)) {
                    display.fillRect(x0 + i * 12 + k * 2, y + r * 2, 2, 2, color);
                }
            }
        }
    }
}

// Big time digits rendered with smooth anti-aliased dots
static void drawDigit(char c, int x) {
    const char* p = strchr(GCHARS, c);
    if (!p) return;
    const uint8_t* g = GLYPH[p - GCHARS];
    for (int r = 0; r < 7; r++) {
        for (int k = 0; k < 5; k++) {
            if (g[r] & (0x10 >> k)) {
                drawSmoothDot(x + k * 6 + 2, TIME_Y + r * 6 + 2, true);
            }
        }
    }
}

static void drawColon(bool on) {
    drawSmoothDot(COLON_X + 2, TIME_Y + 2 + 12, on);
    drawSmoothDot(COLON_X + 2, TIME_Y + 2 + 24, on);
}

static void bigTime(int h, int m) {
    display.fillRect(40, TIME_Y - 3, 72, 48, GC9A01A_BLACK);   // left digits (HH)
    display.fillRect(125, TIME_Y - 3, 76, 48, GC9A01A_BLACK);  // right digits (MM)
    drawDigit('0' + h / 10, 45);
    drawDigit('0' + h % 10, 81);
    drawDigit('0' + m / 10, 129);
    drawDigit('0' + m % 10, 165);
}

// Ring: 4px continuous line with anti-aliasing (radii 113..117)
static void drawRingSec(int sec, bool lit) {
    float a0 = sec * 6.0f;
    float a1 = a0 + 6.3f; // Slight overlap hides seams
    uint16_t coreCol = lit ? COLOR_RING_LIT_CORE : COLOR_RING_DIM_CORE;
    uint16_t edgeCol = lit ? COLOR_RING_LIT_EDGE : COLOR_RING_DIM_EDGE;

    for (float a = a0; a <= a1; a += 0.25f) {
        float rad = a * (3.14159265f / 180.0f);
        float s = sinf(rad);
        float c = cosf(rad);

        // Radius 113: inner smooth edge
        int16_t x = (int16_t)(120.5f + 113 * s);
        int16_t y = (int16_t)(120.5f - 113 * c);
        display.drawPixel(x, y, edgeCol);

        // Radius 114..116: solid core line
        for (int r = 114; r <= 116; r++) {
            x = (int16_t)(120.5f + r * s);
            y = (int16_t)(120.5f - r * c);
            display.drawPixel(x, y, coreCol);
        }

        // Radius 117: outer smooth edge
        x = (int16_t)(120.5f + 117 * s);
        y = (int16_t)(120.5f - 117 * c);
        display.drawPixel(x, y, edgeCol);
    }
}

// Bersihkan area sekeliling ring agar bebas artefak / pixel sisa
static void ringClearCorridor() {
    display.drawCircle(120, 120, 112, GC9A01A_BLACK);
    display.drawCircle(120, 120, 118, GC9A01A_BLACK);
}

static void ringTrack() {
    ringClearCorridor();
    for (int s = 0; s < 60; s++) {
        drawRingSec(s, false);
    }
}

static void drawDate(const tm& t) {
    static const char* D[] = {"SUN","MON","TUE","WED","THU","FRI","SAT"};
    static const char* M[] = {"JAN","FEB","MAR","APR","MAY","JUN","JUL","AUG","SEP","OCT","NOV","DEC"};
    char b[12];
    display.fillRect(50, DATE_Y - 4, 140, 38, GC9A01A_BLACK);
    int wday = t.tm_wday % 7;
    int mon  = t.tm_mon % 12;
    smallTextC(D[wday], 120, DATE_Y);
    snprintf(b, sizeof(b), "%s %d", M[mon], t.tm_mday);
    smallTextC(b, 120, DATE_Y + 17);
}

// ---------- FLICKER-FREE CONNECTING SCREEN ----------

// Gambar frame statis sekali saja (tidak akan berkedip)
static void drawSyncFrame() {
    display.fillScreen(GC9A01A_BLACK);
    display.drawCircle(120, 120, 118, 0x3186); // Outer accent ring

    // Header badge
    const int badgeW = 140;
    const int badgeH = 26;
    const int badgeX = (240 - badgeW) / 2; // 50
    const int badgeY = 32;
    display.fillRoundRect(badgeX, badgeY, badgeW, badgeH, 13, 0x07FF); // Cyan pill

    // Tulisan "JAM LIFE" dipusatkan secara matematis horizontal & vertikal
    display.setTextColor(0x0000); // Teks hitam di dalam pill cyan
    display.setTextSize(1);
    int16_t x1, y1; uint16_t tw, th;
    display.getTextBounds("JAM LIFE", 0, 0, &x1, &y1, &tw, &th);
    display.setCursor((240 - tw) / 2, badgeY + (badgeH - th) / 2 + th - 1);
    display.print("JAM LIFE");

    // Petunjuk navigasi di footer
    display.setTextColor(0x8410); // Abu-abu lembut
    display.getTextBounds("Tahan: Batal / Exit", 0, 0, &x1, &y1, &tw, &th);
    display.setCursor((240 - tw) / 2, 195);
    display.print("Tahan: Batal / Exit");
}

// Update hanya area tengah agar animasi halus tanpa flicker
static void updateSyncStatus(const char* line1, const char* line2, int dotCount = 0) {
    // Bersihkan hanya area teks tengah
    display.fillRect(20, 80, 200, 95, GC9A01A_BLACK);

    int16_t x1, y1; uint16_t tw, th;
    display.setTextSize(1);

    // Line 1: Status utama (Putih, center)
    if (line1 && strlen(line1) > 0) {
        display.setTextColor(0xFFFF);
        display.getTextBounds(line1, 0, 0, &x1, &y1, &tw, &th);
        display.setCursor((240 - tw) / 2, 98);
        display.print(line1);
    }

    // Line 2: Keterangan / SSID (Kuning, center)
    if (line2 && strlen(line2) > 0) {
        display.setTextColor(0xFFE0);
        display.getTextBounds(line2, 0, 0, &x1, &y1, &tw, &th);
        display.setCursor((240 - tw) / 2, 122);
        display.print(line2);
    }

    // Indikator titik loading hijau anti-aliased
    if (dotCount > 0) {
        int dotSpacing = 16;
        int startX = 120 - ((dotCount - 1) * dotSpacing) / 2;
        for (int i = 0; i < dotCount; i++) {
            int cx = startX + i * dotSpacing;
            int cy = 152;
            display.fillCircle(cx, cy, 3, 0x07E0); // Core hijau terang
            display.drawCircle(cx, cy, 4, 0x03E0); // Halo hijau lembut (anti-aliasing)
        }
    }
}

static void syncWifiNtp() {
    drawSyncFrame();

    Preferences prefs;
    prefs.begin("sys", true);
    String ssid = prefs.getString("wifi_ssid", "");
    String pass = prefs.getString("wifi_pass", "");
    prefs.end();

    if (ssid.length() == 0) {
        updateSyncStatus("WiFi Belum Diatur", "Menu Settings > WiFi", 0);
        delay(1500);
        return;
    }

    WiFi.disconnect(true);
    delay(50);
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid.c_str(), pass.c_str());

    int dots = 1;
    bool connected = false;
    unsigned long startAttempt = millis();

    while (millis() - startAttempt < 12000) { // Max 12 detik
        backlightUpdate();
        if (readButtonHeld()) {
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            return;
        }

        if (WiFi.status() == WL_CONNECTED) {
            connected = true;
            break;
        }

        String ssidDisplay = "SSID: " + ssid;
        if (ssidDisplay.length() > 22) ssidDisplay = ssidDisplay.substring(0, 20) + "..";
        updateSyncStatus("Connecting WiFi...", ssidDisplay.c_str(), dots);
        dots = (dots % 4) + 1;

        delay(350);
    }

    if (connected) {
        updateSyncStatus("WiFi Terhubung!", "Sync NTP (WIB)...", 3);

        // GMT Offset WIB: UTC+7 = 7 * 3600 = 25200 detik. Daylight offset: 0.
        configTime(7 * 3600, 0, "id.pool.ntp.org", "pool.ntp.org", "time.google.com");

        tm t;
        bool timeSynced = false;
        unsigned long ntpStart = millis();
        while (millis() - ntpStart < 6000) {
            backlightUpdate();
            if (readButtonHeld()) break;
            if (getLocalTime(&t, 300)) {
                if (t.tm_year > (2020 - 1900)) {
                    timeSynced = true;
                    break;
                }
            }
            delay(200);
        }

        if (timeSynced) {
            char timeBuf[32];
            snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d WIB (OK)", t.tm_hour, t.tm_min);
            updateSyncStatus("Waktu Tersinkron!", timeBuf, 4);
            delay(800);
        } else {
            updateSyncStatus("NTP Timeout", "Waktu RTC digunakan", 0);
            delay(1000);
        }

        // Matikan WiFi setelah sync agar hemat daya baterai
        WiFi.disconnect(true);
        delay(50);
        WiFi.mode(WIFI_OFF);
    } else {
        updateSyncStatus("WiFi Gagal Konek", "Waktu RTC digunakan", 0);
        WiFi.disconnect(true);
        delay(50);
        WiFi.mode(WIFI_OFF);
        delay(1200);
    }
}

void runClockLife() {
    syncWifiNtp();

    display.fillScreen(GC9A01A_BLACK);

    tm t;
    if (!getLocalTime(&t, 500)) {
        memset(&t, 0, sizeof(t));
        t.tm_year = 2026 - 1900;
        t.tm_mon  = 0;
        t.tm_mday = 1;
        t.tm_wday = 4;
    }

    drawDate(t);
    bigTime(t.tm_hour, t.tm_min);
    drawColon(t.tm_sec % 2 == 0);

    ringTrack();
    for (int s = 0; s <= t.tm_sec; s++) {
        drawRingSec(s, true);
    }

    int lastSec = t.tm_sec;
    int lastMin = t.tm_min;
    int lastDay = t.tm_mday;

    while (true) {
        backlightUpdate();
        if (SpotifyRemote.isTransferRequested()) {
            break;
        }
        if (readButtonHeld()) {
            break; // Tahan tombol untuk keluar ke Menu
        }
        int btn = readButtonState();
        if (btn == 2) {
            break; // Double click juga keluar
        }

        tm nowTm;
        if (getLocalTime(&nowTm, 50)) {
            if (nowTm.tm_sec != lastSec) {
                if (nowTm.tm_sec < lastSec || lastSec < 0) {
                    // Pergantian menit: bersihkan seluruh ring track secara menyeluruh
                    ringTrack();
                    for (int s = 0; s <= nowTm.tm_sec; s++) {
                        drawRingSec(s, true);
                    }
                } else {
                    // Tumbuh detik demi detik tanpa jeda
                    for (int s = lastSec + 1; s <= nowTm.tm_sec; s++) {
                        drawRingSec(s, true);
                    }
                }
                drawColon(nowTm.tm_sec % 2 == 0);
                lastSec = nowTm.tm_sec;
            }
            if (nowTm.tm_min != lastMin) {
                bigTime(nowTm.tm_hour, nowTm.tm_min);
                lastMin = nowTm.tm_min;
            }
            if (nowTm.tm_mday != lastDay) {
                drawDate(nowTm);
                lastDay = nowTm.tm_mday;
            }
        }
        delay(35);
        yield();
    }
}
