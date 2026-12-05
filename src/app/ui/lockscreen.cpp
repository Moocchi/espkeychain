#include "lockscreen.h"
#include <math.h>
#include <time.h>
#include <WiFi.h>
#include <Preferences.h>
#include <WatchGfx.h>
#include <Fonts/FreeSansBold24pt7b.h>
#include <Fonts/FreeSans24pt7b.h>
#include "../core/app_config.h"
#include "../core/app_state.h"
#include "../core/wifi_transfer.h"
#include "../core/serial_transfer.h"
#include "../media/media_bin.h"
#include "../input/input.h"
#include "backlight.h"
#include "ui_canvas.h"
#include "SpotifyRemote.h"

namespace {

constexpr int   SCREEN_SZ = 240;
constexpr float CX        = 120.0f;
constexpr float CY        = 120.0f;
constexpr float DEG2RAD   = 0.01745329252f;

// Placeholder baterai & charging sementara (karena masih ditenagai USB)
constexpr int  DEMO_BATTERY_PCT = 84;   // 0..100% — siap dihubungkan ke ADC baterai nanti
constexpr bool DEMO_IS_CHARGING = true; // true = sedang charging (USB)

// Font anti-aliased WatchGfx (mirip font geometris CMF Watch Pro 2 & Horizon Minimalis)
const wg::Font FONT_TIME_BIG    = { &FreeSans24pt7b,     29.5f, false };
const wg::Font FONT_HORIZON_H   = { &FreeSans24pt7b,     27.0f, false };
const wg::Font FONT_HORIZON_M   = { &FreeSans24pt7b,     20.5f, false };
const wg::Font FONT_HORIZON_DAY = { &FreeSans24pt7b,     10.6f, false };
const wg::Font FONT_HORIZON_MON = { &FreeSans24pt7b,      9.2f, false };
const wg::Font FONT_DATE        = { &FreeSansBold24pt7b, 11.2f, false };
const wg::Font FONT_BAT      = { &FreeSansBold24pt7b,  9.5f, false };
const wg::Font FONT_PILL     = { &FreeSansBold24pt7b,  7.4f, false };
const wg::Font FONT_TEMP     = { &FreeSansBold24pt7b,  9.4f, false }; // Besar & jelas untuk suhu "42°"
const wg::Font FONT_BADGE    = { &FreeSansBold24pt7b,  6.8f, false };
const wg::Font FONT_BOOT_H   = { &FreeSansBold24pt7b, 11.5f, false };
const wg::Font FONT_BOOT_S   = { &FreeSans24pt7b,      8.2f, false };

const uint16_t COL_BLACK = wg::rgb(0, 0, 0);
const uint16_t COL_WHITE = wg::rgb(255, 255, 255);

// Palet dinamis UI Lockscreen (default CMF Watch Pro 2 atau otomatis dari wallpaper SD!)
struct LockPalette {
    uint16_t pillBg;      // Tag AM/PM & Nama Hari
    uint16_t pillInk;
    uint16_t batActive;   // Arc baterai aktif + badge kiri atas
    uint16_t batTrack;    // Track latar baterai gelap
    uint16_t batInk;
    uint16_t chgBg;       // Lingkaran indikator charging di atas tengah + ripple
    uint16_t chgIdle;
    uint16_t chgInk;
    uint16_t rightBadge;  // Badge kanan atas
    uint16_t rightInk;
};

static LockPalette defaultCmfPalette() {
    return {
        wg::rgb(206, 236, 240), // pillBg (ice-mint)
        wg::rgb(16, 22, 28),    // pillInk
        wg::rgb(255, 44, 16),   // batActive (CMF vermilion red-orange)
        wg::rgb(138, 12, 12),   // batTrack
        wg::rgb(112, 12, 8),    // batInk
        wg::rgb(255, 210, 22),  // chgBg (CMF yellow)
        wg::rgb(205, 168, 28),  // chgIdle
        wg::rgb(92, 62, 6),     // chgInk
        wg::rgb(14, 86, 255),   // rightBadge (electric blue)
        wg::rgb(8, 30, 108),    // rightInk
    };
}

// Konversi HSV (h: 0..360, s: 0..1, v: 0..1) -> RGB565
static uint16_t hsvTo565(float h, float s, float v) {
    while (h < 0.0f)    h += 360.0f;
    while (h >= 360.0f) h -= 360.0f;
    s = min(1.0f, max(0.0f, s));
    v = min(1.0f, max(0.0f, v));

    float c = v * s;
    float x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f));
    float m = v - c;
    float r = 0, g = 0, b = 0;
    if      (h <  60.0f) { r = c; g = x; b = 0; }
    else if (h < 120.0f) { r = x; g = c; b = 0; }
    else if (h < 180.0f) { r = 0; g = c; b = x; }
    else if (h < 240.0f) { r = 0; g = x; b = c; }
    else if (h < 300.0f) { r = x; g = 0; b = c; }
    else                 { r = c; g = 0; b = x; }

    return wg::rgb((uint8_t)((r + m) * 255.0f),
                   (uint8_t)((g + m) * 255.0f),
                   (uint8_t)((b + m) * 255.0f));
}

// Ekstraksi warna dominan & aksen harmonis (Material You style) langsung dari buffer wallpaper!
static LockPalette extractWallpaperPalette(const uint16_t* rawBgBuf) {
    constexpr int BINS = 18; // 20 derajat per bin hue
    float binScore[BINS] = {0};
    float binHueSum[BINS] = {0};
    float binSatSum[BINS] = {0};
    float binCnt[BINS] = {0};

    // Sample grid 6x6 di dalam lingkaran 240x240 (~1.250 piksel, <0.3 ms)
    for (int y = 12; y < SCREEN_SZ - 12; y += 6) {
        float dy = (float)y - CY;
        float dy2 = dy * dy;
        const uint16_t* row = &rawBgBuf[y * SCREEN_SZ];
        for (int x = 12; x < SCREEN_SZ - 12; x += 6) {
            float dx = (float)x - CX;
            if (dx * dx + dy2 > 114.0f * 114.0f) continue;

            uint16_t px = row[x];
            float r = (float)((px >> 11) & 0x1F) / 31.0f;
            float g = (float)((px >> 5)  & 0x3F) / 63.0f;
            float b = (float)( px        & 0x1F) / 31.0f;

            float mx = max(r, max(g, b));
            float mn = min(r, min(g, b));
            float d  = mx - mn;
            if (mx < 0.16f || d < 0.08f) continue; // Abaikan hitam/abu pudar
            float s = d / mx;
            if (s < 0.18f) continue;

            float h = 0.0f;
            if (mx == r)      h = 60.0f * fmodf((g - b) / d + 6.0f, 6.0f);
            else if (mx == g) h = 60.0f * ((b - r) / d + 2.0f);
            else              h = 60.0f * ((r - g) / d + 4.0f);

            int bin = ((int)(h / 20.0f)) % BINS;
            if (bin < 0) bin += BINS;
            float w = s * s * (0.35f + 0.65f * mx);
            binScore[bin]  += w;
            binHueSum[bin] += h * w;
            binSatSum[bin] += s * w;
            binCnt[bin]    += w;
        }
    }

    // Cari hue primer terkuat
    int best1 = -1;
    float max1 = 0.0f;
    for (int i = 0; i < BINS; i++) {
        if (binScore[i] > max1) { max1 = binScore[i]; best1 = i; }
    }
    if (best1 < 0 || max1 < 1.5f) {
        // Wallpaper hitam-putih / monokrom -> palet elegan putih-silver-biru lembut
        return {
            wg::rgb(228, 234, 242),
            wg::rgb(18, 22, 28),
            wg::rgb(235, 240, 248),
            wg::rgb(68, 76, 90),
            wg::rgb(24, 28, 36),
            wg::rgb(168, 212, 255),
            wg::rgb(120, 148, 178),
            wg::rgb(18, 36, 58),
            wg::rgb(148, 163, 184),
            wg::rgb(22, 28, 38),
        };
    }

    float hue1 = binHueSum[best1] / binCnt[best1];
    float sat1 = min(0.92f, max(0.68f, (binSatSum[best1] / binCnt[best1]) * 1.15f));

    // Cari hue sekunder yang kontras minimal 55 derajat dari hue primer
    int best2 = -1;
    float max2 = 0.0f;
    for (int i = 0; i < BINS; i++) {
        if (binScore[i] <= 0.0f) continue;
        float candH = binHueSum[i] / binCnt[i];
        float diff = fabsf(candH - hue1);
        if (diff > 180.0f) diff = 360.0f - diff;
        if (diff >= 55.0f && binScore[i] > max2) {
            max2 = binScore[i];
            best2 = i;
        }
    }
    float hue2 = (best2 >= 0 && max2 > max1 * 0.14f)
                 ? (binHueSum[best2] / binCnt[best2])
                 : fmodf(hue1 + 48.0f, 360.0f);
    float hue3 = fmodf(hue1 + 312.0f, 360.0f); // -48 derajat harmonis

    return {
        hsvTo565(hue1, 0.24f, 0.96f), // pillBg (pastel lembut senada wallpaper)
        hsvTo565(hue1, 0.50f, 0.14f), // pillInk
        hsvTo565(hue1, sat1,  0.96f), // batActive (warna utama dominan cerah)
        hsvTo565(hue1, 0.72f, 0.34f), // batTrack (versi gelap warna utama)
        hsvTo565(hue1, 0.80f, 0.20f), // batInk
        hsvTo565(hue2, 0.82f, 0.98f), // chgBg (warna sekunder harmonis)
        hsvTo565(hue2, 0.65f, 0.72f), // chgIdle
        hsvTo565(hue2, 0.78f, 0.20f), // chgInk
        hsvTo565(hue3, 0.75f, 0.92f), // rightBadge (aksen ketiga)
        hsvTo565(hue3, 0.80f, 0.20f), // rightInk
    };
}

static inline void polarCW12(float deg, float r, float& ox, float& oy) {
    float rad = deg * DEG2RAD;
    ox = CX + r * sinf(rad);
    oy = CY - r * cosf(rad);
}

// Alokasi pita 16 baris di internal DMA-capable SRAM (7,6 KB) -> 15 burst SPI/frame -> 60 FPS!
static uint16_t* allocSramStrip() {
    uint16_t* p = (uint16_t*)heap_caps_malloc(SCREEN_SZ * 16 * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!p) p = (uint16_t*)malloc(SCREEN_SZ * 16 * sizeof(uint16_t));
    return p;
}

static void pushRoundFrame(const uint16_t* buf, uint16_t* stripSram = nullptr) {
    uint16_t* localStrip = stripSram ? nullptr : allocSramStrip();
    uint16_t* sBuf = stripSram ? stripSram : localStrip;

    display.startWrite();
    for (int by = 0; by < SCREEN_SZ; by += 16) {
        int bh = min(16, SCREEN_SZ - by);
        float dy = (by + bh <= 120) ? (float)(120 - (by + bh)) : (by >= 120 ? (float)(by - 120) : 0.0f);
        int half = (int)ceilf(sqrtf(max(0.0f, 120.0f * 120.0f - dy * dy))) + 1;
        int x0 = max(0, 120 - half);
        int w  = min(SCREEN_SZ, 120 + half) - x0;
        display.setAddrWindow(x0, by, w, bh);
        if (sBuf) {
            for (int r = 0; r < bh; r++) {
                memcpy(&sBuf[r * w], buf + (by + r) * SCREEN_SZ + x0, w * sizeof(uint16_t));
            }
            display.writePixels(sBuf, (uint32_t)w * bh, true, false);
        } else {
            for (int r = 0; r < bh; r++) {
                display.writePixels((uint16_t*)(buf + (by + r) * SCREEN_SZ + x0), w, true, false);
            }
        }
    }
    display.endWrite();

    if (localStrip) free(localStrip);
}

// Gambar petir anti-aliased
static void drawBoltIcon(wg::Surface& s, float cx, float cy, float scale, uint16_t c, uint8_t alpha = 255) {
    wg::fillTriangle(s,
        cx + 1.2f * scale, cy - 5.6f * scale,
        cx - 3.6f * scale, cy + 0.6f * scale,
        cx + 0.6f * scale, cy + 0.6f * scale,
        c, alpha);
    wg::fillTriangle(s,
        cx - 0.6f * scale, cy - 0.6f * scale,
        cx + 3.6f * scale, cy - 0.6f * scale,
        cx - 1.2f * scale, cy + 5.6f * scale,
        c, alpha);
}

static void drawThickLine(wg::Surface& s, float x0, float y0, float x1, float y1,
                          float thick, uint16_t c, uint8_t alpha = 255) {
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-4f) return;
    float nx = (-dy / len) * (thick * 0.5f);
    float ny = ( dx / len) * (thick * 0.5f);
    wg::fillTriangle(s, x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, c, alpha);
    wg::fillTriangle(s, x0 + nx, y0 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c, alpha);
}

// Vignet hitam radial lembut + scrim agar UI lockscreen tetap terbaca tajam di atas wallpaper
static void applyBlackVignette(uint16_t* bgBuf) {
    for (int y = 0; y < SCREEN_SZ; y++) {
        float dy = (float)y - CY;
        float dy2 = dy * dy;
        uint16_t* row = &bgBuf[y * SCREEN_SZ];
        for (int x = 0; x < SCREEN_SZ; x++) {
            float dx = (float)x - CX;
            float norm = min(1.0f, sqrtf(dx * dx + dy2) / 120.0f);
            float vig = 0.18f + 0.40f * (norm * norm);
            uint8_t darkAlpha = (uint8_t)min(255.0f, vig * 255.0f);
            row[x] = wg::blend(row[x], COL_BLACK, darkAlpha);
        }
    }
}

// Muat background statis dari SD (khusus .qoi / .bin, non-GIF & non-folder), ekstrak Dynamic Color (jika aktif), lalu vignet!
static void prepareLockBackgroundAndPalette(uint16_t* bgBuf, LockPalette& pal) {
    pal = defaultCmfPalette();
    String bgName = getLockscreenBg();
    if (bgName.length() > 0) {
        String low = bgName;
        low.toLowerCase();
        if (!low.endsWith(".gif") && (low.endsWith(".qoi") || low.endsWith(".bin"))) {
            String fullPath = bgName.startsWith("/") ? bgName : ("/" + bgName);
            if (SD.exists(fullPath) && loadImageFile(fullPath, bgBuf)) {
                if (getLockDynamicColor()) {
                    pal = extractWallpaperPalette(bgBuf);
                }
                applyBlackVignette(bgBuf);
                return;
            }
        }
    }
    memset(bgBuf, 0, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
}

// Gambar logo Bluetooth anti-aliased (+ garis "/" jika tidak terhubung)
static void drawBluetoothIcon(wg::Surface& s, float cx, float cy, bool connected,
                              uint16_t badgeCol, uint16_t inkCol, uint8_t alpha) {
    uint8_t iconA = connected ? alpha : (uint8_t)(((uint32_t)alpha * 155) / 255);
    const float t = 1.45f;
    // Batang vertikal tengah
    drawThickLine(s, cx, cy - 6.6f, cx, cy + 6.6f, t, inkCol, iconA);
    // Sayap kanan atas + diagonal ke kiri bawah
    drawThickLine(s, cx, cy - 6.6f, cx + 4.3f, cy - 3.2f, t, inkCol, iconA);
    drawThickLine(s, cx + 4.3f, cy - 3.2f, cx - 3.6f, cy + 3.0f, t, inkCol, iconA);
    // Sayap kanan bawah + diagonal ke kiri atas
    drawThickLine(s, cx, cy + 6.6f, cx + 4.3f, cy + 3.2f, t, inkCol, iconA);
    drawThickLine(s, cx + 4.3f, cy + 3.2f, cx - 3.6f, cy - 3.0f, t, inkCol, iconA);

    if (!connected) {
        // Garis "/" menimpa logo Bluetooth (dengan outline warna badge tipis agar kontras tajam)
        drawThickLine(s, cx - 6.6f, cy + 6.6f, cx + 6.6f, cy - 6.6f, 3.2f, badgeCol, alpha);
        drawThickLine(s, cx - 6.4f, cy + 6.4f, cx + 6.4f, cy - 6.4f, 1.7f, inkCol,   alpha);
    }
}

// ---------------- Render Frame Utama Lockscreen (Layout Rapi + Ripple Charging) ----------------

static void renderLockscreenFrame(uint16_t* frameBuf, const uint16_t* bgBuf,
                                  const LockPalette& P,
                                  const struct tm& t, bool colonOn,
                                  int batteryPct, bool isCharging,
                                  int espTempC, bool btConnected,
                                  float animSec, uint8_t fadeAlpha) {
    memcpy(frameBuf, bgBuf, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    wg::Surface s{ frameBuf, SCREEN_SZ, SCREEN_SZ, 0 };

    auto scaleA = [&](uint8_t a) -> uint8_t {
        return (uint8_t)(((uint32_t)a * fadeAlpha) / 255);
    };

    // ─── 1. BARIS BADGE ATAS (SIMETRIS: Kiri Suhu ESP32 — TENGAH CHARGING + RIPPLE — Kanan Bluetooth) ───
    const float R_TOP = 84.0f;

    // 1a. Badge Kiri Atas (~328 deg, radius 14.5px) -> Suhu ESP32 (angka besar + logo derajat "°", tanpa "C")
    {
        float bx, by;
        polarCW12(328.0f, R_TOP, bx, by);
        wg::fillCircle(s, bx, by, 14.5f, P.batActive, scaleA(255));

        char numBuf[8];
        snprintf(numBuf, sizeof(numBuf), "%d", constrain(espTempC, -9, 99));
        float numW = wg::textWidth(FONT_TEMP, numBuf);
        const float degDiam = 3.6f;
        const float gap = 1.0f;
        float totW = numW + gap + degDiam;
        float startX = bx - totW * 0.5f;
        float baseY  = by + 4.3f;

        wg::textSubpixel(s, FONT_TEMP, numBuf, startX, baseY, P.batInk, scaleA(242));
        // Logo derajat "°" anti-aliased di kanan atas angka
        float degCx = startX + numW + gap + degDiam * 0.5f;
        float degCy = by - 2.9f;
        wg::arc(s, degCx, degCy, 1.65f, 1.1f, 0.0f, 360.0f, P.batInk, scaleA(240));
    }

    // 1b. Badge Kanan Atas (~32 deg, radius 14.5px) -> Indikator Bluetooth (BT / BT dicoret "/")
    {
        float bx, by;
        polarCW12(32.0f, R_TOP, bx, by);
        uint16_t btBg  = btConnected ? P.rightBadge : wg::blend(P.rightBadge, wg::rgb(26, 32, 44), 105);
        uint16_t btInk = btConnected ? COL_WHITE    : wg::blend(P.rightInk, COL_WHITE, 145);
        wg::fillCircle(s, bx, by, 14.5f, btBg, scaleA(255));
        drawBluetoothIcon(s, bx, by, btConnected, btBg, btInk, scaleA(245));
    }

    // 1c. INDIKATOR CHARGING DI ATAS TENGAH (0 deg / jam 12) + ANIMASI RIPPLE MENGEMBANG!
    {
        float cxChg = CX;
        float cyChg = CY - R_TOP; // y = 36
        const float rChg = 16.0f;

        if (isCharging) {
            // 1 gelombang ripple halus & proporsional setiap 3 detik (ekspansi +8 px dari tepi ikon)
            float cycleT = fmodf(animSec, 3.0f);
            constexpr float RIPPLE_DUR = 1.25f;
            if (cycleT < RIPPLE_DUR) {
                float phase = cycleT / RIPPLE_DUR;
                // Ease-out cubic agar ekspansi gelombang melambat alami saat memudar
                float inv = 1.0f - phase;
                float e = 1.0f - inv * inv * inv;
                float ripR = rChg + 0.8f + e * 7.7f;    // 16,8 -> 24,5 px (sweet spot, tidak tabrakan badge samping)
                float ripThick = 2.0f - 1.1f * phase;   // 2,0 -> 0,9 px halus
                float aCurve = (phase < 0.14f) ? (phase / 0.14f) : (1.0f - (phase - 0.14f) / 0.86f);
                uint8_t ripA = scaleA((uint8_t)(aCurve * aCurve * 210.0f));
                if (ripA > 3) {
                    wg::arc(s, cxChg, cyChg, ripR, ripThick, 0.0f, 360.0f, P.chgBg, ripA);
                }
            }
        }

        uint16_t cCol = isCharging ? P.chgBg : P.chgIdle;
        wg::fillCircle(s, cxChg, cyChg, rChg, cCol, scaleA(255));

        if (isCharging) {
            drawBoltIcon(s, cxChg, cyChg, 1.15f, P.chgInk, scaleA(245));
        } else {
            drawThickLine(s, cxChg - 5.5f, cyChg, cxChg - 1.5f, cyChg, 2.0f, P.chgInk, scaleA(205));
            drawThickLine(s, cxChg + 1.5f, cyChg, cxChg + 5.5f, cyChg, 2.0f, P.chgInk, scaleA(205));
        }
    }

    // ─── 2. ARC BATERAI BESAR KANAN-BAWAH (Mengikuti Tema / Dynamic Color!) ───
    const float ARC_R     = 88.5f;
    const float ARC_THICK = 23.0f;
    const float ARC_START = 68.0f;
    const float ARC_SPAN  = 134.0f;
    const float ARC_END   = ARC_START + ARC_SPAN; // 202 deg

    int pct = constrain(batteryPct, 0, 100);
    wg::arc(s, CX, CY, ARC_R, ARC_THICK, ARC_START, ARC_SPAN, P.batTrack, scaleA(245));

    if (pct > 0) {
        float fillSpan = ARC_SPAN * ((float)pct / 100.0f);
        if (fillSpan < 2.0f) fillSpan = 2.0f;
        float fillStart = ARC_END - fillSpan;
        wg::arc(s, CX, CY, ARC_R, ARC_THICK, fillStart, fillSpan, P.batActive, scaleA(255));
    }

    // Ikon petir kecil di ujung bawah arc baterai
    {
        float lx, ly;
        polarCW12(196.0f, ARC_R, lx, ly);
        drawBoltIcon(s, lx, ly, 1.0f, P.batInk, scaleA(230));
    }

    // ─── 3. BLOK WAKTU, AM/PM, HARI, & TANGGAL (RAPI & SPASI SIMETRIS!) ───
    static const char* DAYS[7] = {
        "SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY"
    };

    bool isPm = (t.tm_hour >= 12);
    const char* ampmStr = isPm ? "PM" : "AM";
    const char* dayStr  = DAYS[t.tm_wday % 7];

    // 3a. Hitung dimensi Jam 24-Jam lebih dulu dengan presisi sub-piksel agar semua elemen sejajar 0 px!
    char hhBuf[4], mmBuf[4];
    snprintf(hhBuf, sizeof(hhBuf), "%02d", t.tm_hour);
    snprintf(mmBuf, sizeof(mmBuf), "%02d", t.tm_min);

    const float timeY   = 136.0f;
    const float colonX  = 84.0f;  // Pusat horizontal titik dua
    const float dotR    = 2.5f;   // Jari-jari titik dua
    const float symGap  = 6.5f;   // Jarak IDENTIK 6,5 px di kiri & kanan titik dua (hhRight=75, mmX=93 eksak!)

    float hhW = wg::textWidth(FONT_TIME_BIG, hhBuf);
    float mmW = wg::textWidth(FONT_TIME_BIG, mmBuf);
    float hhX = (colonX - dotR - symGap) - hhW;
    float mmX = (colonX + dotR + symGap); // 93.0f (integer eksak -> nol drift pembulatan)
    float timeRight = mmX + mmW;

    // 3b. Baris Pill AM/PM (rata kiri jam) & Nama Hari (rata kanan eksak dengan tepi kanan jam)
    const float ampmW = 24.0f;
    float dayW = wg::textWidth(FONT_PILL, dayStr) + 10.0f;
    if (dayW > 86.0f) dayW = 86.0f;
    float dayX = timeRight - dayW;
    float ampmX = min(hhX, dayX - ampmW - 4.0f);
    if (ampmX < 24.0f) ampmX = 24.0f;
    if (dayX < ampmX + ampmW + 3.0f) dayX = ampmX + ampmW + 3.0f;

    wg::fillRoundRect(s, ampmX, 82.0f, ampmW, 15.0f, 3.0f, P.pillBg, scaleA(245));
    wg::textCentered(s, FONT_PILL, ampmStr, ampmX + ampmW * 0.5f, 93.0f, P.pillInk, scaleA(255));

    wg::fillRoundRect(s, dayX, 82.0f, dayW, 15.0f, 3.0f, P.pillBg, scaleA(245));
    wg::textCentered(s, FONT_PILL, dayStr, dayX + dayW * 0.5f, 93.0f, P.pillInk, scaleA(255));

    // 3c. Jam 24-Jam ("xx : xx") dengan sub-pixel rendering agar margin kiri & kanan presisi
    wg::textSubpixel(s, FONT_TIME_BIG, hhBuf, hhX, timeY, COL_WHITE, scaleA(255), nullptr, scaleA(120));

    uint8_t colA = colonOn ? 255 : 105;
    wg::fillCircle(s, colonX, 117.5f, dotR, COL_WHITE, scaleA(colA));
    wg::fillCircle(s, colonX, 130.0f, dotR, COL_WHITE, scaleA(colA));

    wg::textSubpixel(s, FONT_TIME_BIG, mmBuf, mmX, timeY, COL_WHITE, scaleA(255), nullptr, scaleA(120));

    // 3d. Baris bawah: Persen Baterai (rata kiri jam) & Tanggal DD/MM (rata kanan sub-piksel sejajar jam)
    char batTxt[8];
    snprintf(batTxt, sizeof(batTxt), "%d%%", pct);
    float batX = max(24.0f, hhX);
    wg::textSubpixel(s, FONT_BAT, batTxt, batX, 158.0f, P.batActive, scaleA(240), nullptr, scaleA(110));

    char dateBuf[12];
    snprintf(dateBuf, sizeof(dateBuf), "%02d/%02d", t.tm_mday, t.tm_mon + 1);
    float dateW = wg::textWidth(FONT_DATE, dateBuf);
    float dateX = timeRight - dateW;
    wg::textSubpixel(s, FONT_DATE, dateBuf, dateX, 159.0f, COL_WHITE, scaleA(245), nullptr, scaleA(110));
}

// ─── LOCKSCREEN BARU (HORIZON MINIMALIS + GRADIENT WAKTU KONTINU 24 JAM) ───
static inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
// Quintic smootherstep (C2 kontinu -> nol Mach band pada gradient!)
static inline float smoother01(float t) {
    t = clamp01(t);
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

struct HorizonGlowTheme {
    float coreR, coreG, coreB; // Putih terang di tepi bawah
    float midR,  midG,  midB;  // Warna utama waktu (biru / kuning-oranye / oranye / ungu)
    float deepR, deepG, deepB; // Transisi gelap menuju OLED hitam murni
};

static HorizonGlowTheme lerpHorizonTheme(const HorizonGlowTheme& a, const HorizonGlowTheme& b, float t) {
    float k = smoother01(t);
    return {
        a.coreR + (b.coreR - a.coreR) * k,
        a.coreG + (b.coreG - a.coreG) * k,
        a.coreB + (b.coreB - a.coreB) * k,
        a.midR  + (b.midR  - a.midR)  * k,
        a.midG  + (b.midG  - a.midG)  * k,
        a.midB  + (b.midB  - a.midB)  * k,
        a.deepR + (b.deepR - a.deepR) * k,
        a.deepG + (b.deepG - a.deepG) * k,
        a.deepB + (b.deepB - a.deepB) * k
    };
}

// Evaluasi tema gradient langsung antar-warna sepanjang 24 jam (tanpa singgah ke putih pudar!):
// Malam (Putih->Ungu) -> Pagi (Putih->Biru) -> Siang (Putih->Kuning-Oranye) -> Sore (Putih->Oranye) -> Malam (Putih->Ungu)
static HorizonGlowTheme evalHorizonThemeForHour(float hourF) {
    while (hourF < 0.0f)   hourF += 24.0f;
    while (hourF >= 24.0f) hourF -= 24.0f;

    static const HorizonGlowTheme TH_MALAM = { 250.0f, 246.0f, 255.0f,  112.0f,  86.0f, 250.0f,   32.0f,  18.0f, 118.0f };
    static const HorizonGlowTheme TH_PAGI  = { 252.0f, 254.0f, 255.0f,   48.0f, 154.0f, 255.0f,   10.0f,  42.0f, 128.0f };
    static const HorizonGlowTheme TH_SIANG = { 255.0f, 254.0f, 244.0f,  255.0f, 194.0f,  42.0f,  132.0f,  68.0f,   6.0f };
    static const HorizonGlowTheme TH_SORE  = { 255.0f, 250.0f, 244.0f,  255.0f, 108.0f,  22.0f,  122.0f,  32.0f,   4.0f };
    static const HorizonGlowTheme TH_SENJA = { 255.0f, 244.0f, 250.0f,  212.0f,  68.0f, 156.0f,   86.0f,  22.0f,  92.0f };

    struct Stop { float h; const HorizonGlowTheme* th; };
    static const Stop STOPS[] = {
        {  0.0f, &TH_MALAM }, // 00:00 Malam (Putih -> Ungu)
        {  4.4f, &TH_MALAM }, // 04:24 Akhir Malam
        {  5.6f, &TH_PAGI  }, // 05:36 Langsung masuk Pagi (Ungu -> Biru)
        { 10.4f, &TH_PAGI  }, // 10:24 Akhir Pagi
        { 11.6f, &TH_SIANG }, // 11:36 Langsung masuk Siang (Biru -> Kuning agak Oranye, tanpa putih!)
        { 14.4f, &TH_SIANG }, // 14:24 Akhir Siang
        { 15.6f, &TH_SORE  }, // 15:36 Langsung masuk Sore (Kuning-Oranye -> Oranye)
        { 18.2f, &TH_SORE  }, // 18:12 Akhir Sore
        { 18.8f, &TH_SENJA }, // 18:48 Senja kaya warna (Oranye -> Magenta -> Ungu)
        { 19.5f, &TH_MALAM }, // 19:30 Malam (Putih -> Ungu)
        { 24.0f, &TH_MALAM }, // 24:00 Kembali ke 00:00
    };
    constexpr int N = sizeof(STOPS) / sizeof(STOPS[0]);
    for (int i = 0; i < N - 1; i++) {
        if (hourF <= STOPS[i + 1].h) {
            float span = STOPS[i + 1].h - STOPS[i].h;
            float t = (span > 1e-4f) ? ((hourF - STOPS[i].h) / span) : 0.0f;
            return lerpHorizonTheme(*STOPS[i].th, *STOPS[i + 1].th, t);
        }
    }
    return TH_MALAM;
}

// Precompute peta jarak u (0..255) sekali di PSRAM dengan rentang cahaya lembut lebih luas
static void buildHorizonUMap(uint8_t* uMap) {
    for (int y = 0; y < SCREEN_SZ; y++) {
        uint8_t* row = &uMap[y * SCREEN_SZ];
        float gy = (float)y - 254.0f;
        float gy2 = gy * gy;
        for (int x = 0; x < SCREEN_SZ; x++) {
            float gx = ((float)x - CX) * 0.66f;
            float dist = sqrtf(gx * gx + gy2);
            float u = clamp01((dist - 4.0f) / 172.0f);
            row[x] = (u >= 0.996f) ? 255 : (uint8_t)(u * 254.0f + 0.5f);
        }
    }
}

// Bake latar belakang hitam OLED + kubah cahaya optik kontinu (Gaussian C-infinity -> super blend!)
// + true per-channel 4x4 Bayer dithering sebelum kuantisasi ke RGB565 (nol banding!)
static void bakeHorizonBgFast(uint16_t* dst, const uint8_t* uMap, float hourF) {
    // Dither 5-bit (-4..+3) untuk Red & Blue, dan 6-bit (-2..+1) untuk Green
    static const int8_t BAYER_RB[4][4] = {
        { -4,  0, -3,  1 },
        {  2, -2,  3, -1 },
        { -2,  2, -3,  1 },
        {  3, -1,  2, -2 }
    };
    static const int8_t BAYER_G[4][4] = {
        { -2,  0, -1,  1 },
        {  1, -1,  1,  0 },
        { -1,  1, -2,  0 },
        {  1,  0,  1, -1 }
    };

    const HorizonGlowTheme th = evalHorizonThemeForHour(hourF);
    uint8_t lutR[256], lutG[256], lutB[256];
    for (int i = 0; i < 255; i++) {
        float u = (float)i / 254.0f;
        float u2 = u * u;
        // 3 kurva Gaussian optik kontinu tanpa patahan sudut -> gradasi meluluhkan warna ke hitam OLED!
        float whiteCore = expf(-u2 * 26.0f);
        float mainGlow  = expf(-u2 * 4.5f);
        float deepTail  = expf(-u2 * 1.85f);
        float edgeZero  = 1.0f - smoother01((u - 0.78f) / 0.22f);

        float r = (th.deepR * deepTail * 0.58f + th.midR * mainGlow + (th.coreR - th.midR) * whiteCore) * edgeZero;
        float g = (th.deepG * deepTail * 0.58f + th.midG * mainGlow + (th.coreG - th.midG) * whiteCore) * edgeZero;
        float b = (th.deepB * deepTail * 0.58f + th.midB * mainGlow + (th.coreB - th.midB) * whiteCore) * edgeZero;

        lutR[i] = (uint8_t)max(0, min(255, (int)(r + 0.5f)));
        lutG[i] = (uint8_t)max(0, min(255, (int)(g + 0.5f)));
        lutB[i] = (uint8_t)max(0, min(255, (int)(b + 0.5f)));
    }
    lutR[255] = lutG[255] = lutB[255] = 0;

    for (int y = 0; y < SCREEN_SZ; y++) {
        uint16_t* row = &dst[y * SCREEN_SZ];
        const uint8_t* uRow = &uMap[y * SCREEN_SZ];
        const int8_t* dRB = BAYER_RB[y & 3];
        const int8_t* dG  = BAYER_G [y & 3];
        for (int x = 0; x < SCREEN_SZ; x++) {
            uint8_t u = uRow[x];
            if (u == 255) {
                row[x] = COL_BLACK;
            } else {
                int bx = x & 3;
                int r = (int)lutR[u] + (int)dRB[bx];
                int g = (int)lutG[u] + (int)dG[bx];
                int b = (int)lutB[u] + (int)dRB[bx];
                if (r < 0) r = 0; else if (r > 255) r = 255;
                if (g < 0) g = 0; else if (g > 255) g = 255;
                if (b < 0) b = 0; else if (b > 255) b = 255;
                row[x] = wg::rgb((uint8_t)r, (uint8_t)g, (uint8_t)b);
            }
        }
    }
}

// Faktor kemunculan bintang malam (0.0 siang, fade-in mulus 18:15..19:30, penuh malam, fade-out 04:15..05:30)
static float evalNightStarVis(float hourF) {
    while (hourF < 0.0f)   hourF += 24.0f;
    while (hourF >= 24.0f) hourF -= 24.0f;
    if (hourF >= 19.5f || hourF <= 4.25f) return 1.0f;
    if (hourF > 18.25f && hourF < 19.5f)  return smoother01((hourF - 18.25f) / 1.25f);
    if (hourF > 4.25f  && hourF < 5.5f)   return 1.0f - smoother01((hourF - 4.25f) / 1.25f);
    return 0.0f;
}

// Gambar bintang-bintang mungil berkelap-kelip halus di langit hitam malam (tidak bertabrakan dengan teks/garis)
static void drawNightTwinkleStars(wg::Surface& s, float nightVis, float animSec, uint8_t masterAlpha) {
    if (nightVis <= 0.01f || masterAlpha < 4) return;

    struct NightStar {
        float x, y;
        float r;      // radius titik inti (0.7 .. 1.15 px)
        float speed;  // kecepatan kedip alami (rad/s)
        float phase;  // fase acak agar tidak berkedip serempak
        uint8_t tint; // 0 = putih mutiara, 1 = biru es lembut, 2 = lavender lembut
        bool sparkle; // true = kilau plus mungil saat puncak terang
    };
    static const NightStar STARS[] = {
        // Langit kiri-atas (3 bintang seimbang di atas tanggal)
        {  78.0f,  35.0f, 1.10f, 0.72f, 0.4f, 1, true  },
        {  50.0f,  52.0f, 0.80f, 0.98f, 2.3f, 0, false },
        {  98.0f,  46.0f, 0.76f, 0.62f, 4.5f, 2, false },
        // Langit kanan-atas (3 bintang seimbang di atas angka jam)
        { 156.0f,  35.0f, 1.12f, 0.66f, 1.8f, 0, true  },
        { 184.0f,  52.0f, 0.82f, 1.05f, 3.9f, 1, false },
        { 138.0f,  48.0f, 0.75f, 0.80f, 5.2f, 2, false },
        // Sisi kanan jauh & kiri bawah (4 bintang pelengkap yang renggang & tenang)
        { 202.0f,  86.0f, 1.02f, 0.86f, 4.8f, 1, true  },
        {  46.0f, 144.0f, 0.82f, 0.92f, 1.4f, 2, false },
        {  74.0f, 158.0f, 1.04f, 0.58f, 3.1f, 1, true  },
        { 200.0f, 142.0f, 0.78f, 1.12f, 0.9f, 0, false },
    };

    const uint16_t TINTS[3] = {
        wg::rgb(252, 250, 244), // warm pearl-white
        wg::rgb(212, 232, 255), // cool ice-white
        wg::rgb(228, 214, 255), // pale lavender-white
    };

    const float baseScale = nightVis * ((float)masterAlpha / 255.0f);
    for (const auto& st : STARS) {
        float w = 0.5f + 0.5f * sinf(animSec * st.speed + st.phase);
        // Kurva kedip tajam namun lembut (bernapas & berkilau alami)
        float tw = 0.16f + 0.84f * (w * w);
        uint16_t col = TINTS[st.tint];

        uint8_t coreA = (uint8_t)min(255.0f, tw * baseScale * 242.0f);
        uint8_t glowA = (uint8_t)min(255.0f, tw * baseScale * 68.0f);
        if (glowA > 4) {
            wg::fillCircle(s, st.x, st.y, st.r + 1.45f, col, glowA);
        }
        if (coreA > 6) {
            wg::fillCircle(s, st.x, st.y, st.r, col, coreA);
        }

        // Kilau 4-arah tipis mungil hanya saat bintang utama mencapai puncak kedip
        if (st.sparkle && w > 0.55f) {
            float sp = (w - 0.55f) / 0.45f;
            uint8_t spA = (uint8_t)min(255.0f, sp * sp * baseScale * 175.0f);
            if (spA > 8) {
                int ix = (int)lroundf(st.x);
                int iy = (int)lroundf(st.y);
                for (int d = 1; d <= 3; d++) {
                    uint8_t da = (uint8_t)((spA * (4 - d)) / 4);
                    if (ix - d >= 0)        s.buf[iy * s.w + (ix - d)] = wg::blend(s.buf[iy * s.w + (ix - d)], col, da);
                    if (ix + d < s.w)       s.buf[iy * s.w + (ix + d)] = wg::blend(s.buf[iy * s.w + (ix + d)], col, da);
                    if (iy - d >= 0)        s.buf[(iy - d) * s.w + ix] = wg::blend(s.buf[(iy - d) * s.w + ix], col, da);
                    if (iy + d < s.h)       s.buf[(iy + d) * s.w + ix] = wg::blend(s.buf[(iy + d) * s.w + ix], col, da);
                }
            }
        }
    }
}

// Parameter siklus bintang jatuh malam (muncul berkala di langit gelap Horizon)
constexpr float SHOOTING_CYCLE_SEC  = 6.8f;
constexpr float SHOOTING_FIRST_SEC  = 1.2f; // kemunculan pertama ~1.2 dtk setelah masuk Horizon
constexpr float SHOOTING_STREAK_DUR = 1.10f;
constexpr float SHOOTING_TOTAL_DUR  = 1.75f; // termasuk blink bintang di ujung saat hampir hilang

static bool isShootingStarActive(float animSec) {
    float shifted = animSec - SHOOTING_FIRST_SEC;
    if (shifted < 0.0f) return false;
    float localT = fmodf(shifted, SHOOTING_CYCLE_SEC);
    return localT <= SHOOTING_TOTAL_DUR;
}

// Bintang jatuh dengan garis anti-aliased fade dari ujung ke ujung + bintang 4-arah ngeblink di ujung akhir!
static void drawNightShootingStar(wg::Surface& s, float nightVis, float animSec, uint8_t masterAlpha) {
    if (nightVis <= 0.05f || masterAlpha < 6) return;

    float shifted = animSec - SHOOTING_FIRST_SEC;
    if (shifted < 0.0f) return;

    int cycleIdx = (int)(shifted / SHOOTING_CYCLE_SEC);
    float localT = shifted - (float)cycleIdx * SHOOTING_CYCLE_SEC;
    if (localT < 0.0f || localT > SHOOTING_TOTAL_DUR) return;

    struct MeteorPath {
        float x0, y0;
        float x1, y1;
        uint8_t tint; // 0 = ice-white, 1 = lavender-white
    };
    static const MeteorPath PATHS[] = {
        { 196.0f,  34.0f, 134.0f,  68.0f, 0 }, // kanan-atas meluncur ke kiri-bawah
        { 104.0f,  26.0f,  44.0f,  64.0f, 1 }, // kiri-atas meluncur miring
        { 138.0f,  24.0f, 198.0f,  62.0f, 0 }, // tengah-atas ke kanan
        {  44.0f, 134.0f,  98.0f, 166.0f, 1 }, // sudut kiri-bawah langit gelap
    };
    constexpr int NUM_PATHS = sizeof(PATHS) / sizeof(PATHS[0]);
    const MeteorPath& mp = PATHS[cycleIdx % NUM_PATHS];

    const float baseScale = nightVis * ((float)masterAlpha / 255.0f);
    const uint16_t coreCol = wg::rgb(252, 253, 255);
    const uint16_t glowCol = (mp.tint == 0) ? wg::rgb(176, 208, 255) : wg::rgb(214, 186, 255);

    const float dx = mp.x1 - mp.x0;
    const float dy = mp.y1 - mp.y0;
    const float pathLen = sqrtf(dx * dx + dy * dy);
    if (pathLen < 1.0f) return;
    const float ux = dx / pathLen;
    const float uy = dy / pathLen;

    // ─── Fase 1: Garis meteor anti-aliased yang fade halus dari ujung ke ujung ───
    if (localT < SHOOTING_STREAK_DUR) {
        float u = localT / SHOOTING_STREAK_DUR; // 0..1
        // Ease-out alami: meluncur cepat lalu melambat lembut menjelang titik akhir
        float inv = 1.0f - u;
        float pHead = 1.0f - inv * inv * (1.0f - 0.25f * u);
        // Panjang ekor mengembang di tengah lintasan lalu menyusut ke ujung saat mau hilang
        float tailSpan = 0.48f * sinf(u * 3.14159265f);
        float pTail = max(0.0f, pHead - tailSpan);

        float segLen = (pHead - pTail) * pathLen;
        if (segLen > 1.0f) {
            float sx0 = mp.x0 + dx * pTail;
            float sy0 = mp.y0 + dy * pTail;
            float sx1 = mp.x0 + dx * pHead;
            float sy1 = mp.y0 + dy * pHead;

            // Envelope kemunculan & kepudaran keseluruhan garis
            float env = sinf(u * 3.14159265f);
            env = powf(clamp01(env), 0.72f);

            int bx0 = max(0, (int)floorf(min(sx0, sx1) - 3.0f));
            int bx1 = min(s.w - 1, (int)ceilf(max(sx0, sx1) + 3.0f));
            int by0 = max(0, (int)floorf(min(sy0, sy1) - 3.0f));
            int by1 = min(s.h - 1, (int)ceilf(max(sy0, sy1) + 3.0f));

            for (int py = by0; py <= by1; py++) {
                float fy = (float)py + 0.5f - sy0;
                uint16_t* row = &s.buf[py * s.w];
                for (int px = bx0; px <= bx1; px++) {
                    float fx = (float)px + 0.5f - sx0;
                    float proj = fx * ux + fy * uy;
                    if (proj < -1.8f || proj > segLen + 1.8f) continue;

                    float tSeg = clamp01(proj / segLen); // 0 = ujung ekor belakang, 1 = ujung depan
                    float pxNear = clamp01(proj / segLen) * segLen;
                    float ex = fx - ux * pxNear;
                    float ey = fy - uy * pxNear;
                    float dist = sqrtf(ex * ex + ey * ey);
                    if (dist >= 2.6f) continue;

                    // Fade dari ujung ke ujung: 0 di ekor (tSeg=0) -> puncak terang ~0.72 -> 0 halus di ujung depan (tSeg=1)
                    float endFade = sinf(tSeg * 3.14159265f);
                    float headBias = 0.55f + 0.45f * tSeg;
                    float longitudinal = powf(clamp01(endFade), 0.78f) * headBias;

                    // Lebar garis meruncing di kedua ujung
                    float coreRad = 0.35f + 0.55f * endFade;
                    float glowRad = 1.15f + 1.25f * endFade;

                    float coreCov = clamp01((coreRad + 0.55f - dist) / 0.85f);
                    float glowCov = clamp01((glowRad - dist) / glowRad);

                    uint8_t glowA = (uint8_t)min(255.0f, glowCov * glowCov * longitudinal * env * baseScale * 145.0f);
                    if (glowA > 3) {
                        row[px] = wg::blend(row[px], glowCol, glowA);
                    }
                    uint8_t coreA = (uint8_t)min(255.0f, coreCov * longitudinal * env * baseScale * 248.0f);
                    if (coreA > 3) {
                        row[px] = wg::blend(row[px], coreCol, coreA);
                    }
                }
            }
        }
    }

    // ─── Fase 2: Saat sudah mau hilang, di ujung akhir muncul bintang ngeblink! ───
    constexpr float BLINK_START = 0.76f;
    constexpr float BLINK_DUR   = SHOOTING_TOTAL_DUR - BLINK_START; // ~0.99 detik
    if (localT >= BLINK_START && localT <= SHOOTING_TOTAL_DUR) {
        float bt = (localT - BLINK_START) / BLINK_DUR; // 0..1
        // Muncul cepat lalu meredup lembut sambil kedip 2x (sparkle blink!)
        float env = (bt < 0.22f) ? smoother01(bt / 0.22f) : (1.0f - smoother01((bt - 0.22f) / 0.78f));
        float pulse = 0.58f + 0.42f * fabsf(sinf(bt * 3.14159265f * 2.5f));
        float blink = clamp01(env * pulse);

        if (blink > 0.02f) {
            float bx = mp.x1;
            float by = mp.y1;

            // Halo lembut bintang
            uint8_t haloA = (uint8_t)min(255.0f, blink * baseScale * 115.0f);
            if (haloA > 4) {
                wg::fillCircle(s, bx, by, 2.2f + 2.6f * blink, glowCol, haloA);
            }

            // Inti bintang putih terang
            uint8_t coreA = (uint8_t)min(255.0f, blink * baseScale * 255.0f);
            if (coreA > 6) {
                wg::fillCircle(s, bx, by, 0.95f + 0.75f * blink, coreCol, coreA);
            }

            // Sinar 4-arah tajam (kilau bintang ngeblink yang mengembang & menguncup)
            float rayLen = 2.0f + 5.2f * blink;
            int ix = (int)lroundf(bx);
            int iy = (int)lroundf(by);
            int maxD = (int)ceilf(rayLen);
            for (int d = 1; d <= maxD; d++) {
                float frac = 1.0f - ((float)d / (rayLen + 0.5f));
                if (frac <= 0.0f) continue;
                uint8_t ra = (uint8_t)min(255.0f, frac * frac * blink * baseScale * 235.0f);
                if (ra <= 4) continue;
                if (ix - d >= 0 && iy >= 0 && iy < s.h)  s.buf[iy * s.w + (ix - d)] = wg::blend(s.buf[iy * s.w + (ix - d)], coreCol, ra);
                if (ix + d < s.w && iy >= 0 && iy < s.h) s.buf[iy * s.w + (ix + d)] = wg::blend(s.buf[iy * s.w + (ix + d)], coreCol, ra);
                if (iy - d >= 0 && ix >= 0 && ix < s.w)  s.buf[(iy - d) * s.w + ix] = wg::blend(s.buf[(iy - d) * s.w + ix], coreCol, ra);
                if (iy + d < s.h && ix >= 0 && ix < s.w) s.buf[(iy + d) * s.w + ix] = wg::blend(s.buf[(iy + d) * s.w + ix], coreCol, ra);
            }

            // Kilau diagonal 45 derajat mungil saat puncak blink
            if (blink > 0.35f) {
                float diagScale = (blink - 0.35f) / 0.65f;
                for (int d = 1; d <= 2; d++) {
                    uint8_t da = (uint8_t)min(255.0f, diagScale * (d == 1 ? 140.0f : 60.0f) * baseScale);
                    if (da <= 4) continue;
                    const int ox[4] = { -d,  d, -d,  d };
                    const int oy[4] = { -d, -d,  d,  d };
                    for (int k = 0; k < 4; k++) {
                        int px = ix + ox[k], py = iy + oy[k];
                        if (px >= 0 && px < s.w && py >= 0 && py < s.h) {
                            s.buf[py * s.w + px] = wg::blend(s.buf[py * s.w + px], glowCol, da);
                        }
                    }
                }
            }
        }
    }
}

static void renderHorizonLockFrame(uint16_t* frameBuf, const uint16_t* bgBuf,
                                   const struct tm& t, bool btConnected,
                                   float hourF, float animSec, uint8_t masterAlpha) {
    if (masterAlpha >= 254) {
        memcpy(frameBuf, bgBuf, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    } else if (masterAlpha == 0) {
        memset(frameBuf, 0, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    } else {
        for (int i = 0; i < SCREEN_SZ * SCREEN_SZ; i++) {
            frameBuf[i] = (bgBuf[i] == 0) ? 0 : wg::blend(0, bgBuf[i], masterAlpha);
        }
    }

    wg::Surface s{ frameBuf, SCREEN_SZ, SCREEN_SZ, 0 };
    auto scaleA = [&](uint8_t a) -> uint8_t {
        return (uint8_t)(((uint16_t)a * masterAlpha) / 255);
    };

    // 0. Bintang-bintang kecil blink-blink + bintang jatuh saat malam hari (muncul halus mulai 18:15, hilang saat fajar)
    float nightVis = evalNightStarVis(hourF);
    drawNightTwinkleStars(s, nightVis, animSec, masterAlpha);
    drawNightShootingStar(s, nightVis, animSec, masterAlpha);

    // 1. Titik cahaya mungil di jam 12 (indikator halus koneksi Bluetooth)
    {
        float dx12 = CX;
        float dy12 = 14.5f;
        uint16_t dotGlow = btConnected ? wg::rgb(130, 178, 255) : wg::rgb(120, 126, 138);
        uint16_t dotCore = btConnected ? wg::rgb(232, 242, 255) : wg::rgb(175, 180, 192);
        wg::fillCircle(s, dx12, dy12, 3.8f, dotGlow, scaleA(btConnected ? 95 : 42));
        wg::fillCircle(s, dx12, dy12, 1.75f, dotCore, scaleA(btConnected ? 235 : 155));
    }

    // 3. Crosshair 4-arah + persimpangan bintang cekung di pusat (120, 120) — 100% SAMBUNG TANPA CELAH!
    {
        constexpr float HW  = 0.65f;  // setengah tebal garis utama (~1.3 px crisp)
        constexpr float R_F = 11.5f;  // radius lengkungan cekung bintang di titik temu tengah
        constexpr float LIM = HW + R_F; // 12.15 px dari pusat

        // Batas kotak bintang eksak (107..132) sehingga x=106 langsung nyambung ke x=107 dan x=132 langsung ke x=133!
        constexpr int x0 = 107;
        constexpr int x1 = 132;
        constexpr int y0 = 107;
        constexpr int y1 = 132;
        uint8_t rayA = scaleA(236);

        // 3a. Persimpangan bintang cekung di pusat (107..132, TANPA skip tepi -> 0 px celah!)
        for (int y = y0; y <= y1; y++) {
            float dy = (float)y + 0.5f - CY;
            float ady = fabsf(dy);
            uint16_t* row = &frameBuf[y * SCREEN_SZ];
            for (int x = x0; x <= x1; x++) {
                float dx = (float)x + 0.5f - CX;
                float adx = fabsf(dx);

                float d = min(adx - HW, ady - HW);
                if (adx <= LIM && ady <= LIM) {
                    float fx = adx - LIM;
                    float fy = ady - LIM;
                    float dFillet = R_F - sqrtf(fx * fx + fy * fy);
                    d = min(d, dFillet);
                }
                float cov = clamp01(0.5f - d);
                if (cov > 0.0f) {
                    uint8_t pa = (uint8_t)(cov * (float)rayA + 0.5f);
                    if (pa > 0) row[x] = wg::blend(row[x], COL_WHITE, pa);
                }
            }
        }

        // 3b. Sinar Kanan (133..204) — langsung menyambung persis dari x1=132 hingga index bar jam 3
        for (int x = x1 + 1; x <= 204; x++) {
            for (int y = 118; y <= 122; y++) {
                float dist = fabsf(((float)y + 0.5f) - CY) - HW;
                float cov = clamp01(0.5f - dist);
                if (cov > 0.0f) {
                    uint8_t pa = (uint8_t)(cov * (float)rayA + 0.5f);
                    if (pa > 0) frameBuf[y * SCREEN_SZ + x] = wg::blend(frameBuf[y * SCREEN_SZ + x], COL_WHITE, pa);
                }
            }
        }

        // 3c. Sinar Bawah (133..207) — langsung menyambung persis dari y1=132 hingga tepat sebelum tick jam 6
        for (int y = y1 + 1; y <= 207; y++) {
            for (int x = 118; x <= 122; x++) {
                float dist = fabsf(((float)x + 0.5f) - CX) - HW;
                float cov = clamp01(0.5f - dist);
                if (cov > 0.0f) {
                    uint8_t pa = (uint8_t)(cov * (float)rayA + 0.5f);
                    if (pa > 0) frameBuf[y * SCREEN_SZ + x] = wg::blend(frameBuf[y * SCREEN_SZ + x], COL_WHITE, pa);
                }
            }
        }

        // 3d. Sinar Atas (24..106) — menyambung mulus dengan HW & alpha identik di y0-1 lalu memudar halus ke atas
        for (int y = 24; y < y0; y++) {
            float prog = clamp01((float)(y - 24) / (float)(y0 - 1 - 24)); // 0 di atas -> 1.0 tepat di sambungan bintang
            float fade = 0.07f + 0.93f * (prog * prog);
            float hw   = 0.48f + (HW - 0.48f) * prog;
            uint8_t a  = scaleA((uint8_t)(fade * 236.0f + 0.5f));
            for (int x = 118; x <= 122; x++) {
                float dist = fabsf(((float)x + 0.5f) - CX) - hw;
                float cov = clamp01(0.5f - dist);
                if (cov > 0.0f) {
                    uint8_t pa = (uint8_t)(cov * (float)a + 0.5f);
                    if (pa > 0) frameBuf[y * SCREEN_SZ + x] = wg::blend(frameBuf[y * SCREEN_SZ + x], COL_WHITE, pa);
                }
            }
        }

        // 3e. Sinar Kiri (18..106) — menyambung mulus dengan HW & alpha identik di x0-1 lalu memudar halus ke kiri
        for (int x = 18; x < x0; x++) {
            float prog = clamp01((float)(x - 18) / (float)(x0 - 1 - 18)); // 0 di kiri -> 1.0 tepat di sambungan bintang
            float fade = 0.07f + 0.93f * (prog * prog);
            float hw   = 0.48f + (HW - 0.48f) * prog;
            uint8_t a  = scaleA((uint8_t)(fade * 236.0f + 0.5f));
            for (int y = 118; y <= 122; y++) {
                float dist = fabsf(((float)y + 0.5f) - CY) - hw;
                float cov = clamp01(0.5f - dist);
                if (cov > 0.0f) {
                    uint8_t pa = (uint8_t)(cov * (float)a + 0.5f);
                    if (pa > 0) frameBuf[y * SCREEN_SZ + x] = wg::blend(frameBuf[y * SCREEN_SZ + x], COL_WHITE, pa);
                }
            }
        }
    }

    // 4. Index bar putih tebal di jam 3 & tick vertikal kecil di jam 6 (persis foto referensi!)
    wg::fillRoundRect(s, 202.0f, CY - 2.3f, 20.0f, 4.6f, 2.2f, COL_WHITE, scaleA(255));
    wg::fillRoundRect(s, CX - 1.3f, 213.0f, 2.6f, 10.5f, 1.3f, COL_WHITE, scaleA(248));

    // 5. Tanggal di Kiri Angka Jam (Kuadran Kiri-Atas, Rata Kiri Rapi: "DD, DDD" & "Month" di bawahnya)
    {
        static const char* DAY3[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
        static const char* MON_FULL[12] = {
            "January", "February", "March", "April", "May", "June",
            "July", "August", "September", "October", "November", "December"
        };
        static const char* MON3[12] = {
            "Jan", "Feb", "Mar", "Apr", "May", "Jun",
            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
        };
        int wday = (t.tm_wday >= 0 && t.tm_wday < 7) ? t.tm_wday : 0;
        int mon  = (t.tm_mon  >= 0 && t.tm_mon  < 12) ? t.tm_mon  : 0;
        int mday = (t.tm_mday >= 1 && t.tm_mday <= 31) ? t.tm_mday : 1;

        char dayLine[16];
        snprintf(dayLine, sizeof(dayLine), "%02d, %s", mday, DAY3[wday]);
        const char* monLine = MON_FULL[mon];
        // Jika nama bulan panjang melampaui batas sebelum garis tengah, otomatis pakai 3 huruf agar tidak pernah nabrak
        if (wg::textWidth(FONT_HORIZON_MON, monLine) > 65.0f) {
            monLine = MON3[mon];
        }

        constexpr float LEFT_X = 38.0f; // Rata kiri rapi, sejajar secara vertikal dengan blok Jam di kanan
        wg::textSubpixel(s, FONT_HORIZON_DAY, dayLine, LEFT_X,  86.0f, COL_WHITE, scaleA(238), nullptr, scaleA(65));
        wg::textSubpixel(s, FONT_HORIZON_MON, monLine, LEFT_X, 102.0f, wg::rgb(214, 220, 232), scaleA(198), nullptr, scaleA(60));
    }

    // 6. Angka Jam (kuadran kanan-atas) & Menit (kuadran kanan-bawah) — minimalis elegan!
    char hhBuf[4], mmBuf[4];
    snprintf(hhBuf, sizeof(hhBuf), "%d",   t.tm_hour);
    snprintf(mmBuf, sizeof(mmBuf), "%02d", t.tm_min);

    wg::textSubpixel(s, FONT_HORIZON_H, hhBuf, 138.0f, 102.0f, COL_WHITE, scaleA(252), nullptr, scaleA(65));
    wg::textSubpixel(s, FONT_HORIZON_M, mmBuf, 138.0f, 154.0f, COL_WHITE, scaleA(245), nullptr, scaleA(70));
}

// Render layar indikator sinkronisasi Wi-Fi + NTP saat boot (anti-aliased, flicker-free)
static void renderBootSyncScreen(uint16_t* frameBuf, const char* title, const char* subtitle,
                                 float spinDeg, bool showArc) {
    memset(frameBuf, 0, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    wg::Surface s{ frameBuf, SCREEN_SZ, SCREEN_SZ, 0 };

    const LockPalette P = defaultCmfPalette();
    wg::arc(s, CX, CY, 112.0f, 2.0f, 0.0f, 360.0f, wg::rgb(28, 34, 46), 255);
    if (showArc) {
        wg::arc(s, CX, CY, 112.0f, 4.0f, spinDeg, 78.0f, P.batActive, 255);
    }

    wg::fillRoundRect(s, 72.0f, 62.0f, 96.0f, 18.0f, 9.0f, P.pillBg, 255);
    wg::textCentered(s, FONT_PILL, "SYNC TIME", CX, 74.5f, P.pillInk, 255);

    wg::textCentered(s, FONT_BOOT_H, title, CX, 118.0f, COL_WHITE, 255);
    if (subtitle && subtitle[0]) {
        wg::textCentered(s, FONT_BOOT_S, subtitle, CX, 140.0f, wg::rgb(156, 168, 186), 255);
    }

    wg::textCentered(s, FONT_PILL, "TAHAN: LEWATI", CX, 188.0f, wg::rgb(96, 106, 124), 210);
    pushRoundFrame(frameBuf);
}

// Render Main Menu / submenu aktif penuh 240x240 RGB565 (identik dengan Settings UI)
static void buildMainMenuRevealBuf(uint16_t* dst) {
    renderMenuToBuffer(dst);
}

// Animasi Cross-Fade mulus 60 FPS saat unlock (Lockscreen -> Menu Utama via DMA strip SRAM!)
static void playCrossFadeUnlock(const uint16_t* lockBuf, const uint16_t* underBuf, uint16_t* stripSram) {
    if (!stripSram) {
        pushRoundFrame(underBuf);
        return;
    }

    constexpr uint32_t DURATION_US = 240000UL; // 240 ms (~15 frame mulus di 60 FPS)
    constexpr uint32_t FRAME_US    = 16667UL;
    uint32_t tStart = micros();
    int lastAlpha = -1;

    while (true) {
        uint32_t frameStart = micros();
        uint32_t elapsed = frameStart - tStart;
        float t = (elapsed >= DURATION_US) ? 1.0f : ((float)elapsed / (float)DURATION_US);
        // Smoothstep ease
        float e = t * t * (3.0f - 2.0f * t);
        uint8_t a = (uint8_t)roundf(e * 255.0f);

        if ((int)a != lastAlpha) {
            lastAlpha = a;
            display.startWrite();
            for (int by = 0; by < SCREEN_SZ; by += 16) {
                int bh = min(16, SCREEN_SZ - by);
                float dy = (by + bh <= 120) ? (float)(120 - (by + bh)) : (by >= 120 ? (float)(by - 120) : 0.0f);
                int half = (int)ceilf(sqrtf(max(0.0f, 120.0f * 120.0f - dy * dy))) + 1;
                int x0 = max(0, 120 - half);
                int w  = min(SCREEN_SZ, 120 + half) - x0;

                for (int r = 0; r < bh; r++) {
                    int y = by + r;
                    uint16_t* dst = &stripSram[r * w];
                    const uint16_t* lRow = &lockBuf[y * SCREEN_SZ + x0];
                    const uint16_t* uRow = &underBuf[y * SCREEN_SZ + x0];
                    if (a == 255) {
                        memcpy(dst, uRow, w * sizeof(uint16_t));
                    } else if (a == 0) {
                        memcpy(dst, lRow, w * sizeof(uint16_t));
                    } else {
                        for (int i = 0; i < w; i++) {
                            dst[i] = wg::blend(lRow[i], uRow[i], a);
                        }
                    }
                }
                display.setAddrWindow(x0, by, w, bh);
                display.writePixels(stripSram, (uint32_t)w * bh, true, false);
            }
            display.endWrite();
        }

        if (t >= 1.0f) break;
        uint32_t spent = micros() - frameStart;
        if (spent < FRAME_US) delayMicroseconds(FRAME_US - spent);
        yield();
    }

    pushRoundFrame(underBuf, stripSram);
}

} // namespace

// ---------------- Public Preferences & SD File List Helpers ----------------

static bool     sLockTimeoutLoaded = false;
static uint16_t sLockTimeoutSec    = 15; // default 15s (opsi: 10, 15, 30, 0=OFF)
static uint32_t sLastActivityMs    = 0;

static bool     sDynColorLoaded    = false;
static bool     sDynColorEnabled   = true; // default ON

static bool     sUiFontLoaded      = false;
static uint8_t  sUiFontStyle       = 1;    // 0 = Default (FreeSans), 1 = HarmonyOS Sans

static bool     sLockUiLoaded      = false;
static uint8_t  sLockUiStyle       = 2;    // 1 = Classic CMF, 2 = Horizon Minimalis (default)

static bool     sBootSyncLoaded    = false;
static uint8_t  sBootSyncMode      = 0;    // 0 = BT (default, langsung dari HP!), 1 = WiFi NTP

uint16_t getLockTimeoutSec() {
    if (!sLockTimeoutLoaded) {
        Preferences prefs;
        prefs.begin("sys", true);
        uint16_t v = prefs.getUShort("lock_sec", 15);
        prefs.end();
        if (v != 0 && v != 10 && v != 15 && v != 30) v = 15;
        sLockTimeoutSec = v;
        sLockTimeoutLoaded = true;
    }
    return sLockTimeoutSec;
}

void setLockTimeoutSec(uint16_t seconds) {
    if (seconds != 0 && seconds != 10 && seconds != 15 && seconds != 30) seconds = 15;
    sLockTimeoutSec = seconds;
    sLockTimeoutLoaded = true;
    Preferences prefs;
    prefs.begin("sys", false);
    prefs.putUShort("lock_sec", sLockTimeoutSec);
    prefs.end();
    sLastActivityMs = millis();
}

bool getLockDynamicColor() {
    if (!sDynColorLoaded) {
        Preferences prefs;
        prefs.begin("sys", true);
        sDynColorEnabled = prefs.getBool("dyn_color", true);
        prefs.end();
        sDynColorLoaded = true;
    }
    return sDynColorEnabled;
}

void setLockDynamicColor(bool enable) {
    sDynColorEnabled = enable;
    sDynColorLoaded = true;
    Preferences prefs;
    prefs.begin("sys", false);
    prefs.putBool("dyn_color", sDynColorEnabled);
    prefs.end();
}

uint8_t getUiFontStyle() {
    if (!sUiFontLoaded) {
        Preferences prefs;
        prefs.begin("sys", true);
        uint8_t v = prefs.getUChar("ui_font", 1);
        prefs.end();
        sUiFontStyle = (v == 0) ? 0 : 1;
        sUiFontLoaded = true;
    }
    return sUiFontStyle;
}

void setUiFontStyle(uint8_t style) {
    sUiFontStyle = (style == 0) ? 0 : 1;
    sUiFontLoaded = true;
    Preferences prefs;
    prefs.begin("sys", false);
    prefs.putUChar("ui_font", sUiFontStyle);
    prefs.end();
}

uint8_t getLockUiStyle() {
    if (!sLockUiLoaded) {
        Preferences prefs;
        prefs.begin("sys", true);
        uint8_t v = prefs.getUChar("lock_ui", 2);
        prefs.end();
        sLockUiStyle = (v == 1) ? 1 : 2;
        sLockUiLoaded = true;
    }
    return sLockUiStyle;
}

void setLockUiStyle(uint8_t style) {
    sLockUiStyle = (style == 1) ? 1 : 2;
    sLockUiLoaded = true;
    Preferences prefs;
    prefs.begin("sys", false);
    prefs.putUChar("lock_ui", sLockUiStyle);
    prefs.end();
}

uint8_t getBootSyncMode() {
    if (!sBootSyncLoaded) {
        Preferences prefs;
        prefs.begin("sys", true);
        uint8_t v = prefs.getUChar("time_sync", 0); // default 0 = BT
        prefs.end();
        sBootSyncMode = (v == 1) ? 1 : 0;
        sBootSyncLoaded = true;
    }
    return sBootSyncMode;
}

void setBootSyncMode(uint8_t mode) {
    sBootSyncMode = (mode == 1) ? 1 : 0;
    sBootSyncLoaded = true;
    Preferences prefs;
    prefs.begin("sys", false);
    prefs.putUChar("time_sync", sBootSyncMode);
    prefs.end();
}

void lockscreenTouchActivity() {
    sLastActivityMs = millis();
}

bool lockscreenShouldAutoLock() {
    uint16_t sec = getLockTimeoutSec();
    if (sec == 0) return false;
    if (sLastActivityMs == 0) {
        sLastActivityMs = millis();
        return false;
    }
    return (millis() - sLastActivityMs) >= ((uint32_t)sec * 1000UL);
}

String getLockscreenBg() {
    Preferences prefs;
    prefs.begin("sys", true);
    String val = prefs.getString("lock_bg", "");
    prefs.end();
    return val;
}

void setLockscreenBg(const String& filename) {
    Preferences prefs;
    prefs.begin("sys", false);
    prefs.putString("lock_bg", filename);
    prefs.end();
}

int lockscreenListBgFiles(String* out, int maxCount) {
    int n = 0;
    File root = SD.open("/");
    if (!root) return 0;
    File f = root.openNextFile();
    while (f && n < maxCount) {
        if (!f.isDirectory()) {
            String name = String(f.name());
            if (name.startsWith("/")) name = name.substring(1);
            String low = name;
            low.toLowerCase();
            if (!low.endsWith(".gif") && (low.endsWith(".qoi") || low.endsWith(".bin"))) {
                out[n++] = name;
            }
        }
        f.close();
        f = root.openNextFile();
    }
    root.close();
    return n;
}

// ---------------- Boot Time Sync: BT (dari HP via BLE) atau WiFi NTP ----------------

void lockscreenSyncBootNtp() {
    // Set default zona waktu WIB (UTC+7) sejak awal
    setenv("TZ", "UTC-07:00", 1);
    tzset();

    // Mode 0: Sync via Bluetooth (BLE) langsung dari Aplikasi Ganci di HP (tanpa Wi-Fi/hotspot!)
    if (getBootSyncMode() == 0) {
        uint16_t* frameBuf = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
        if (!frameBuf) return;

        uint32_t prevCpuMhz = getCpuFrequencyMhz();
        setCpuFrequencyMhz(240);
        wg::setHarmonyOverride(getUiFontStyle() == 1);

        Serial.println("[BootSync] Mode BT: menunggu sinkronisasi jam via BLE dari HP...");
        bool synced  = SpotifyRemote.isTimeSyncedByBle();
        bool skipped = false;
        float spinDeg = 0.0f;
        uint32_t t0 = millis();

        resetButtonHold();
        while (!synced && (millis() - t0 < 8000)) {
            backlightUpdate();
            serialTransferPoll();
            if (readButtonHeld()) { skipped = true; break; }
            if (SpotifyRemote.isTimeSyncedByBle()) { synced = true; break; }
            const char* sub = SpotifyRemote.isConnected() ? "BT Terhubung..." : "Menunggu HP...";
            renderBootSyncScreen(frameBuf, "Syncing BT", sub, spinDeg, true);
            spinDeg = fmodf(spinDeg + 18.0f, 360.0f);
            delay(45);
            yield();
        }

        if (synced) {
            time_t nowSec = time(nullptr);
            struct tm t;
            localtime_r(&nowSec, &t);
            char okBuf[24];
            snprintf(okBuf, sizeof(okBuf), "%02d:%02d  %02d/%02d/%04d",
                     t.tm_hour, t.tm_min, t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
            Serial.printf("[BootSync] Tersinkron via BT: %s\n", okBuf);
            renderBootSyncScreen(frameBuf, "BT Time Synced", okBuf, 0.0f, false);
            delay(500);
        } else if (!skipped) {
            Serial.println("[BootSync] BT belum terhubung, lanjut ke Lockscreen (auto-sync saat connect).");
            renderBootSyncScreen(frameBuf, "BT Standby", "Auto-sync saat connect", 0.0f, false);
            delay(550);
        }

        wg::setHarmonyOverride(false);
        setCpuFrequencyMhz(prevCpuMhz);
        free(frameBuf);
        return;
    }

    // Mode 1: Sync via Wi-Fi NTP (seperti sebelumnya)
    Preferences prefs;
    prefs.begin("sys", true);
    String ssid = prefs.getString("wifi_ssid", "");
    String pass = prefs.getString("wifi_pass", "");
    prefs.end();

    if (ssid.length() == 0) {
        Serial.println("[BootNTP] Tidak ada Wi-Fi tersimpan, lewati sync NTP.");
        return;
    }

    uint16_t* frameBuf = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    if (!frameBuf) return;

    uint32_t prevCpuMhz = getCpuFrequencyMhz();
    setCpuFrequencyMhz(240);
    wg::setHarmonyOverride(getUiFontStyle() == 1);

    Serial.printf("[BootNTP] Menghubungkan ke Wi-Fi terakhir: %s\n", ssid.c_str());
    WiFi.disconnect(true);
    delay(40);
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid.c_str(), pass.c_str());

    String shortSsid = ssid;
    if (shortSsid.length() > 18) shortSsid = shortSsid.substring(0, 16) + "..";

    bool connected = false;
    bool skipped   = false;
    float spinDeg  = 0.0f;
    uint32_t t0    = millis();

    resetButtonHold();
    while (millis() - t0 < 8000) {
        backlightUpdate();
        serialTransferPoll();
        if (readButtonHeld()) { skipped = true; break; }
        if (WiFi.status() == WL_CONNECTED) { connected = true; break; }
        renderBootSyncScreen(frameBuf, "Connecting WiFi", shortSsid.c_str(), spinDeg, true);
        spinDeg = fmodf(spinDeg + 18.0f, 360.0f);
        delay(45);
        yield();
    }

    if (connected && !skipped) {
        Serial.println("[BootNTP] Wi-Fi terhubung! Sync NTP WIB (UTC+7)...");
        configTime(7 * 3600, 0, "id.pool.ntp.org", "pool.ntp.org", "time.google.com");

        struct tm t;
        bool synced = false;
        uint32_t ntp0 = millis();
        while (millis() - ntp0 < 5000) {
            backlightUpdate();
            serialTransferPoll();
            if (readButtonHeld()) { skipped = true; break; }
            if (getLocalTime(&t, 120) && t.tm_year > (2020 - 1900)) {
                synced = true;
                break;
            }
            renderBootSyncScreen(frameBuf, "Syncing NTP", "WIB (UTC+7)", spinDeg, true);
            spinDeg = fmodf(spinDeg + 22.0f, 360.0f);
            delay(40);
            yield();
        }

        if (synced) {
            char okBuf[24];
            snprintf(okBuf, sizeof(okBuf), "%02d:%02d  %02d/%02d/%04d",
                     t.tm_hour, t.tm_min, t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
            Serial.printf("[BootNTP] Tersinkron: %s\n", okBuf);
            renderBootSyncScreen(frameBuf, "Time Synced", okBuf, 0.0f, false);
            delay(550);
        } else if (!skipped) {
            Serial.println("[BootNTP] NTP timeout.");
            renderBootSyncScreen(frameBuf, "NTP Timeout", "Menggunakan RTC", 0.0f, false);
            delay(650);
        }
    } else if (!skipped) {
        Serial.println("[BootNTP] Wi-Fi gagal terhubung saat boot.");
        renderBootSyncScreen(frameBuf, "WiFi Offline", "Lanjut ke Lockscreen", 0.0f, false);
        delay(650);
    }

    WiFi.disconnect(true);
    delay(40);
    WiFi.mode(WIFI_OFF);

    wg::setHarmonyOverride(false);
    setCpuFrequencyMhz(prevCpuMhz);
    free(frameBuf);
}

// ---------------- Loop Utama Lockscreen ----------------

void runLockscreen(const uint16_t* revealBuf) {
    uint16_t* frameBuf  = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    uint16_t* bgBuf     = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    uint16_t* stripSram = allocSramStrip();
    if (!frameBuf || !bgBuf) {
        if (frameBuf)  free(frameBuf);
        if (bgBuf)     free(bgBuf);
        if (stripSram) free(stripSram);
        return;
    }

    uint32_t prevCpuMhz = getCpuFrequencyMhz();
    setCpuFrequencyMhz(240);
    wg::setHarmonyOverride(getUiFontStyle() == 1);

    const bool useHorizonUi = (getLockUiStyle() == 2);
    uint8_t* horizonUMap = nullptr;
    if (useHorizonUi) {
        horizonUMap = (uint8_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ);
        if (horizonUMap) buildHorizonUMap(horizonUMap);
    }

    struct tm t;
    auto readClock = [&]() {
        time_t now = time(nullptr);
        localtime_r(&now, &t);
        if (t.tm_year <= (2020 - 1900)) {
            memset(&t, 0, sizeof(t));
            t.tm_hour = 0;
            t.tm_min  = 0;
            t.tm_mon  = 0;
            t.tm_mday = 1;
            t.tm_wday = 4;
        }
    };
    readClock();

    LockPalette pal = defaultCmfPalette();
    int lastHorizonMinKey = t.tm_hour * 60 + t.tm_min;
    if (useHorizonUi && horizonUMap) {
        bakeHorizonBgFast(bgBuf, horizonUMap, (float)t.tm_hour + (float)t.tm_min / 60.0f);
    } else {
        prepareLockBackgroundAndPalette(bgBuf, pal);
    }

    int  espTempC = (int)lroundf(temperatureRead());
    bool btConn   = SpotifyRemote.isConnected();

    // Fade-in halus 60 FPS saat masuk Lockscreen
    float initHourF = (float)t.tm_hour + (float)t.tm_min / 60.0f;
    for (int step = 1; step <= 10; step++) {
        uint8_t a = (uint8_t)((step * 255) / 10);
        if (useHorizonUi && horizonUMap) {
            renderHorizonLockFrame(frameBuf, bgBuf, t, btConn, initHourF, 0.0f, a);
        } else {
            renderLockscreenFrame(frameBuf, bgBuf, pal, t, true, DEMO_BATTERY_PCT, DEMO_IS_CHARGING,
                                  espTempC, btConn, 0.0f, a);
        }
        pushRoundFrame(frameBuf, stripSram);
    }

    resetButtonHold();
    uint32_t startMs    = millis();
    uint32_t lastDrawMs = 0;
    uint32_t lastTempMs = startMs;
    int      lastSec    = t.tm_sec;
    uint32_t lastBleTimeVer = SpotifyRemote.getBleTimeSyncVersion();
    bool     colonOn    = true;
    bool     rippleActivePrev = false;

    // Simulasi LOOP 24 jam (00:00 -> 23:59 -> 00:00 terus berulang) di Lockscreen Horizon:
    // Tahan tombol (Hold) untuk mulai/stop, atau 1x klik untuk kembali ke jam asli!
    bool     simActive  = false;
    uint32_t simStartMs = 0;
    constexpr uint32_t SIM_DUR_MS = 24000UL; // 24 detik per putaran (1 detik = 1 jam, terus ngeloop!)

    while (true) {
        backlightUpdate();
        serialTransferPoll();
        if (isWifiTransferActive()) wifiTransferUpdate();

        if (SpotifyRemote.isTransferRequested()) {
            break;
        }

        int btn = readButtonState();
        if (btn == 2) {
            // 2x Klik -> Animasi Cross-Fade mulus 60 FPS membuka layar di bawahnya!
            uint16_t* underBuf = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
            if (underBuf) {
                if (revealBuf) {
                    memcpy(underBuf, revealBuf, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
                } else {
                    buildMainMenuRevealBuf(underBuf);
                }
                playCrossFadeUnlock(frameBuf, underBuf, stripSram);
                free(underBuf);
            } else if (!revealBuf) {
                drawMenu();
            }
            break;
        }

        bool held = readButtonHeld();
        uint32_t nowMs = millis();
        bool needDraw = false;

        if (useHorizonUi && horizonUMap) {
            if (held) {
                // Tahan tombol -> toggle simulasi penuh 00:00 -> 00:00 (24 jam)
                simActive = !simActive;
                if (simActive) {
                    simStartMs = nowMs;
                    backlightWake();
                } else {
                    readClock();
                    lastHorizonMinKey = t.tm_hour * 60 + t.tm_min;
                    bakeHorizonBgFast(bgBuf, horizonUMap, (float)t.tm_hour + (float)t.tm_min / 60.0f);
                }
                needDraw = true;
            } else if (btn == 1 && simActive && (nowMs - simStartMs > 400)) {
                // 1x klik saat simulasi -> hentikan simulasi & balik ke jam asli
                simActive = false;
                readClock();
                lastHorizonMinKey = t.tm_hour * 60 + t.tm_min;
                bakeHorizonBgFast(bgBuf, horizonUMap, (float)t.tm_hour + (float)t.tm_min / 60.0f);
                needDraw = true;
            }
        }

        // Update suhu ESP32 setiap 5 detik (khusus mode Classic CMF)
        if (!useHorizonUi && nowMs - lastTempMs >= 5000) {
            lastTempMs = nowMs;
            int newTemp = (int)lroundf(temperatureRead());
            if (newTemp != espTempC) {
                espTempC = newTemp;
                needDraw = true;
            }
        }

        // Update status koneksi Bluetooth & cek jika jam baru disinkron via BLE di background
        bool newBt = SpotifyRemote.isConnected();
        if (newBt != btConn) {
            btConn = newBt;
            needDraw = true;
        }
        uint32_t curBleTimeVer = SpotifyRemote.getBleTimeSyncVersion();
        if (curBleTimeVer != lastBleTimeVer) {
            lastBleTimeVer = curBleTimeVer;
            lastHorizonMinKey = -1; // paksa re-bake gradient Horizon sesuai jam HP terbaru!
            needDraw = true;
        }

        struct tm dispT = t;
        float dispHourF = (float)t.tm_hour + (float)t.tm_min / 60.0f;
        if (useHorizonUi && horizonUMap && simActive) {
            // Jaga layar tetap terang selama simulasi berjalan
            backlightWake();
            if (nowMs - lastDrawMs >= 25) {
                // Loop terus 00:00 -> 23:59 -> 00:00 (~40 FPS mulus, 1 detik = 1 jam)
                uint32_t el = (nowMs - simStartMs) % SIM_DUR_MS;
                dispHourF = ((float)el / (float)SIM_DUR_MS) * 24.0f;
                int totalSec = (int)(dispHourF * 3600.0f);
                dispT.tm_hour = (totalSec / 3600) % 24;
                dispT.tm_min  = (totalSec / 60) % 60;
                dispT.tm_sec  = totalSec % 60;
                bakeHorizonBgFast(bgBuf, horizonUMap, dispHourF);
                needDraw = true;
            }
        } else {
            readClock();
            dispT = t;
            dispHourF = (float)t.tm_hour + (float)t.tm_min / 60.0f;
            if (useHorizonUi && horizonUMap) {
                int minKey = t.tm_hour * 60 + t.tm_min;
                if (minKey != lastHorizonMinKey) {
                    lastHorizonMinKey = minKey;
                    bakeHorizonBgFast(bgBuf, horizonUMap, dispHourF);
                    needDraw = true;
                }
                // Animasi bintang malam blink-blink (~25 FPS) & bintang jatuh (~45 FPS mulus saat meluncur!)
                if (evalNightStarVis(dispHourF) > 0.01f) {
                    float curSec = (float)(nowMs - startMs) * 0.001f;
                    uint32_t frameGap = isShootingStarActive(curSec) ? 22UL : 40UL;
                    if (nowMs - lastDrawMs >= frameGap) {
                        needDraw = true;
                    }
                }
            }
            if (t.tm_sec != lastSec) {
                lastSec = t.tm_sec;
                colonOn = (t.tm_sec % 2 == 0);
                needDraw = true;
            }
        }

        float secNow = (float)(nowMs - startMs) * 0.001f;
        if (!useHorizonUi) {
            // Animasi ripple charging 1x per 3 detik (aktif 1,25 dtk @ ~25 FPS, lalu tenang 1,75 dtk)
            bool rippleActiveNow = DEMO_IS_CHARGING && (fmodf(secNow, 3.0f) < 1.25f);
            if (rippleActiveNow) {
                if (nowMs - lastDrawMs >= 40) needDraw = true;
            } else if (rippleActivePrev) {
                needDraw = true; // Render 1 frame bersih tepat saat ripple selesai memudar
            }
            rippleActivePrev = rippleActiveNow;
        }

        if (needDraw) {
            lastDrawMs = nowMs;
            if (useHorizonUi && horizonUMap) {
                renderHorizonLockFrame(frameBuf, bgBuf, dispT, btConn, dispHourF, secNow, 255);
            } else {
                renderLockscreenFrame(frameBuf, bgBuf, pal, dispT, colonOn, DEMO_BATTERY_PCT, DEMO_IS_CHARGING,
                                      espTempC, btConn, secNow, 255);
            }
            pushRoundFrame(frameBuf, stripSram);
        } else {
            delay(8);
        }
        yield();
    }

    wg::setHarmonyOverride(false);
    setCpuFrequencyMhz(prevCpuMhz);
    if (horizonUMap) free(horizonUMap);
    if (stripSram) free(stripSram);
    free(bgBuf);
    free(frameBuf);
    lockscreenTouchActivity();
}
