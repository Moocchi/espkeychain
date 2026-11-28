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

// Font anti-aliased WatchGfx (mirip font geometris CMF Watch Pro 2)
const wg::Font FONT_TIME_BIG = { &FreeSans24pt7b,     29.5f, false };
const wg::Font FONT_DATE     = { &FreeSansBold24pt7b, 11.2f, false };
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
            float vig = 0.28f + 0.46f * (norm * norm);
            uint8_t darkAlpha = (uint8_t)min(255.0f, vig * 255.0f);
            row[x] = wg::blend(row[x], COL_BLACK, darkAlpha);
        }
    }
}

// Muat background statis dari SD (non-GIF, non-folder), ekstrak Dynamic Color (jika aktif), lalu vignet!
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

// Render Main Menu (monokrom 128x64 canvas) terpusat di buffer 240x240 RGB565
static void buildMainMenuRevealBuf(uint16_t* dst) {
    renderMenuCanvas();
    memset(dst, 0, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    const uint8_t* mono = canvas.getBuffer();
    const int ox = (SCREEN_SZ - SCREEN_WIDTH) / 2;   // 56
    const int oy = (SCREEN_SZ - SCREEN_HEIGHT) / 2;  // 88
    for (int y = 0; y < SCREEN_HEIGHT; y++) {
        uint16_t* row = &dst[(oy + y) * SCREEN_SZ + ox];
        const uint8_t* mrow = &mono[y * (SCREEN_WIDTH / 8)];
        for (int x = 0; x < SCREEN_WIDTH; x++) {
            bool on = mrow[x >> 3] & (0x80 >> (x & 7));
            row[x] = on ? COL_WHITE : COL_BLACK;
        }
    }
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
        f = root.openNextFile();
    }
    root.close();
    return n;
}

// ---------------- Boot Wi-Fi Connect & NTP Sync (WIB UTC+7) ----------------

void lockscreenSyncBootNtp() {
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

    LockPalette pal;
    prepareLockBackgroundAndPalette(bgBuf, pal);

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

    int  espTempC = (int)lroundf(temperatureRead());
    bool btConn   = SpotifyRemote.isConnected();

    // Fade-in halus 60 FPS saat masuk Lockscreen
    for (int step = 1; step <= 10; step++) {
        uint8_t a = (uint8_t)((step * 255) / 10);
        renderLockscreenFrame(frameBuf, bgBuf, pal, t, true, DEMO_BATTERY_PCT, DEMO_IS_CHARGING,
                              espTempC, btConn, 0.0f, a);
        pushRoundFrame(frameBuf, stripSram);
    }

    resetButtonHold();
    uint32_t startMs    = millis();
    uint32_t lastDrawMs = 0;
    uint32_t lastTempMs = startMs;
    int      lastSec    = t.tm_sec;
    bool     colonOn    = true;
    bool     rippleActivePrev = false;

    while (true) {
        backlightUpdate();
        serialTransferPoll();
        if (isWifiTransferActive()) wifiTransferUpdate();

        if (SpotifyRemote.isReceivingMedia()) {
            break;
        }

        int btn = readButtonState();
        if (btn == 2) {
            // 2x Klik -> Animasi Cross-Fade mulus 60 FPS membuka Menu Utama!
            uint16_t* underBuf = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
            if (underBuf) {
                if (revealBuf) {
                    memcpy(underBuf, revealBuf, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
                } else {
                    buildMainMenuRevealBuf(underBuf);
                }
                playCrossFadeUnlock(frameBuf, underBuf, stripSram);
                free(underBuf);
            }
            break;
        }

        readButtonHeld();

        uint32_t nowMs = millis();
        bool needDraw = false;

        // Update suhu ESP32 setiap 5 detik
        if (nowMs - lastTempMs >= 5000) {
            lastTempMs = nowMs;
            int newTemp = (int)lroundf(temperatureRead());
            if (newTemp != espTempC) {
                espTempC = newTemp;
                needDraw = true;
            }
        }

        // Update status koneksi Bluetooth secara live
        bool newBt = SpotifyRemote.isConnected();
        if (newBt != btConn) {
            btConn = newBt;
            needDraw = true;
        }

        readClock();
        if (t.tm_sec != lastSec) {
            lastSec = t.tm_sec;
            colonOn = (t.tm_sec % 2 == 0);
            needDraw = true;
        }
        // Animasi ripple charging 1x per 3 detik (aktif 1,25 dtk @ ~25 FPS, lalu tenang 1,75 dtk)
        float secNow = (float)(nowMs - startMs) * 0.001f;
        bool rippleActiveNow = DEMO_IS_CHARGING && (fmodf(secNow, 3.0f) < 1.25f);
        if (rippleActiveNow) {
            if (nowMs - lastDrawMs >= 40) needDraw = true;
        } else if (rippleActivePrev) {
            needDraw = true; // Render 1 frame bersih tepat saat ripple selesai memudar
        }
        rippleActivePrev = rippleActiveNow;

        if (needDraw) {
            lastDrawMs = nowMs;
            renderLockscreenFrame(frameBuf, bgBuf, pal, t, colonOn, DEMO_BATTERY_PCT, DEMO_IS_CHARGING,
                                  espTempC, btConn, secNow, 255);
            pushRoundFrame(frameBuf, stripSram);
        } else {
            delay(8);
        }
        yield();
    }

    wg::setHarmonyOverride(false);
    setCpuFrequencyMhz(prevCpuMhz);
    if (stripSram) free(stripSram);
    free(bgBuf);
    free(frameBuf);
    lockscreenTouchActivity();
}
