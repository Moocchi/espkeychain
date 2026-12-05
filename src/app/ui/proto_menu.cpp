#include "proto_menu.h"
#include <math.h>
#include <time.h>
#include <WatchGfx.h>
#include <Fonts/FreeSansBold24pt7b.h>
#include <Fonts/FreeSans24pt7b.h>
#include "../core/app_config.h"
#include "../core/app_state.h"
#include "../input/input.h"
#include "backlight.h"
#include "lockscreen.h"
#include "SpotifyRemote.h"

namespace {

constexpr int   SCREEN_SZ   = 240;
constexpr float CX          = 120.0f;
constexpr float CY          = 120.0f;
constexpr float DEG2RAD     = 0.01745329252f;

// Dial geometry (kiri tengah = jam 9 = 270 deg dalam sistem WatchGfx: 0 = jam 12, searah jarum jam)
constexpr float POINTER_DEG = 270.0f;
constexpr float ARC_HALF    = 58.0f;   // Rentang arc dial kiri (212..328 deg)
constexpr float FADE_MARGIN = 18.0f;   // Gradasi fade halus di ujung atas/bawah arc
constexpr float STEP_DEG    = 36.0f;   // Jarak sudut antar node menu di arc kiri
constexpr int   TICK_SUBDIV = 6;       // 6 tick per langkah item (6 deg per tick)
constexpr float R_ITEM      = 76.0f;

// Font anti-aliased WatchGfx (pakai glyph 24pt yang sudah ada di flash -> 0 tambahan ukuran font!)
const wg::Font FONT_CLOCK   = { &FreeSansBold24pt7b, 12.5f, false };
const wg::Font FONT_TITLE   = { &FreeSansBold24pt7b, 16.5f, false };
const wg::Font FONT_NODE    = { &FreeSansBold24pt7b,  8.5f, false };
const wg::Font FONT_NODE_SM = { &FreeSansBold24pt7b,  6.8f, false };
const wg::Font FONT_TAG     = { &FreeSansBold24pt7b,  6.8f, false };
const wg::Font FONT_SUB     = { &FreeSans24pt7b,      7.2f, false };
const wg::Font FONT_GHOST   = { &FreeSansBold24pt7b,  7.0f, false };
const wg::Font FONT_HINT    = { &FreeSans24pt7b,      6.5f, false };

struct ThemePalette {
    uint16_t bg;
    uint16_t grid;
    uint16_t haloBand;
    uint16_t ring;
    uint16_t crimson;
    uint16_t crimsonHi;
    uint16_t fg;
    uint16_t muted;
    uint16_t boxBg;
    uint16_t pillBg;
    uint16_t pillFg;
    uint16_t segIdle;
    uint8_t  gridAlpha;
    uint8_t  haloAlpha;
    uint8_t  hatchAlpha;
};

// 01 / OLED DARK — LATERANO NIGHT
const ThemePalette THEME_DARK = {
    wg::rgb(9, 11, 15),     // bg (#090B0F)
    wg::rgb(24, 30, 42),    // grid
    wg::rgb(20, 25, 35),    // haloBand
    wg::rgb(38, 46, 62),    // ring
    wg::rgb(238, 38, 45),   // crimson (#EE262D)
    wg::rgb(255, 92, 98),   // crimsonHi
    wg::rgb(248, 250, 252), // fg
    wg::rgb(138, 149, 168), // muted
    wg::rgb(16, 20, 29),    // boxBg
    wg::rgb(24, 29, 41),    // pillBg
    wg::rgb(255, 255, 255), // pillFg
    wg::rgb(52, 60, 76),    // segIdle
    165, 145, 115
};

// 02 / LIGHT BLUEPRINT — ARKNIGHTS ORIGINAL
const ThemePalette THEME_LIGHT = {
    wg::rgb(244, 246, 250), // bg (#F4F6FA)
    wg::rgb(218, 226, 237), // grid
    wg::rgb(214, 222, 234), // haloBand
    wg::rgb(196, 207, 222), // ring
    wg::rgb(223, 32, 39),   // crimson (#DF2027)
    wg::rgb(255, 86, 92),   // crimsonHi
    wg::rgb(20, 24, 32),    // fg
    wg::rgb(100, 116, 139), // muted
    wg::rgb(255, 255, 255), // boxBg
    wg::rgb(22, 25, 31),    // pillBg
    wg::rgb(255, 255, 255), // pillFg
    wg::rgb(203, 213, 225), // segIdle
    185, 135, 120
};

struct ProtoItem {
    const char* code;
    const char* title;
    const char* subtitle;
    int         actionIdx; // 0..7 = menu utama Ganci, -2 = toggle theme Dark/Light
};

constexpr int ITEM_COUNT = 9;
const ProtoItem ITEMS[ITEM_COUNT] = {
    { "01", "JAM LIFE",  "WATCH FACE / WIB",    0 },
    { "02", "SYTM INFO", "STORAGE / RAM",       1 },
    { "03", "MEDIA",     "GIF & ANIMATION",     2 },
    { "04", "WIFI AP",   "WIRELESS UPLOAD",     3 },
    { "05", "SPOTIFY",   "MUSIC REMOTE / BLE",  4 },
    { "06", "SETTINGS",  "DISPLAY & WIFI",      5 },
    { "07", "FORMAT SD", "WIPE SD CARD",        6 },
    { "08", "RESET",     "REBOOT SYSTEM",       7 },
    { "09", "THEME",     "DARK / LIGHT UI",    -2 },
};

// Simpan preferensi tema selama perangkat menyala (default: 01 OLED Dark)
static bool sLightTheme = false;

// ---------------- Anti-Aliased Vector Helpers di atas wg::Surface ----------------

// Xiaolin Wu Anti-Aliased Line (1px presisi subpixel)
static void drawAALine(wg::Surface& s, float x0, float y0, float x1, float y1, uint16_t c, uint8_t alpha) {
    if (alpha == 0) return;
    bool steep = fabsf(y1 - y0) > fabsf(x1 - x0);
    if (steep) {
        float t = x0; x0 = y0; y0 = t;
        t = x1; x1 = y1; y1 = t;
    }
    if (x0 > x1) {
        float t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
    }
    float dx = x1 - x0;
    float dy = y1 - y0;
    float grad = (dx < 1e-4f) ? 1.0f : (dy / dx);

    auto plot = [&](int px, int py, float cov) {
        uint8_t a = (uint8_t)(alpha * cov);
        if (steep) wg::blendPixel(s, py, px, c, a);
        else       wg::blendPixel(s, px, py, c, a);
    };

    float xend = roundf(x0);
    float yend = y0 + grad * (xend - x0);
    float xgap = 1.0f - ((x0 + 0.5f) - floorf(x0 + 0.5f));
    int xpxl1 = (int)xend;
    int ypxl1 = (int)floorf(yend);
    float fp = yend - floorf(yend);
    plot(xpxl1, ypxl1,     (1.0f - fp) * xgap);
    plot(xpxl1, ypxl1 + 1, fp * xgap);
    float intery = yend + grad;

    xend = roundf(x1);
    yend = y1 + grad * (xend - x1);
    xgap = (x1 + 0.5f) - floorf(x1 + 0.5f);
    int xpxl2 = (int)xend;
    int ypxl2 = (int)floorf(yend);
    fp = yend - floorf(yend);
    plot(xpxl2, ypxl2,     (1.0f - fp) * xgap);
    plot(xpxl2, ypxl2 + 1, fp * xgap);

    for (int x = xpxl1 + 1; x < xpxl2; x++) {
        int iy = (int)floorf(intery);
        float f = intery - (float)iy;
        plot(x, iy,     1.0f - f);
        plot(x, iy + 1, f);
        intery += grad;
    }
}

// Garis tebal anti-aliased (memakai 2 segitiga SDF via WatchGfx -> pinggiran mulus di semua sudut!)
static void drawThickAALine(wg::Surface& s, float x0, float y0, float x1, float y1,
                            float thick, uint16_t c, uint8_t alpha) {
    if (alpha == 0 || thick <= 0.0f) return;
    if (thick <= 1.15f) {
        drawAALine(s, x0, y0, x1, y1, c, alpha);
        return;
    }
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-4f) return;
    float nx = (-dy / len) * (thick * 0.5f);
    float ny = ( dx / len) * (thick * 0.5f);
    wg::fillTriangle(s, x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, c, alpha);
    wg::fillTriangle(s, x0 + nx, y0 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c, alpha);
}

// Persegi panjang solid + alpha blend
static void fillRectAlpha(wg::Surface& s, int x, int y, int w, int h, uint16_t c, uint8_t alpha) {
    if (alpha == 0 || w <= 0 || h <= 0) return;
    int x0 = max(0, x), y0 = max(0, y);
    int x1 = min((int)s.w, x + w), y1 = min((int)s.h, y + h);
    if (alpha == 255) {
        for (int yy = y0; yy < y1; yy++) {
            uint16_t* row = &s.buf[yy * s.w + x0];
            for (int xx = 0; xx < x1 - x0; xx++) row[xx] = c;
        }
    } else {
        for (int yy = y0; yy < y1; yy++) {
            uint16_t* row = &s.buf[yy * s.w + x0];
            for (int xx = 0; xx < x1 - x0; xx++) row[xx] = wg::blend(row[xx], c, alpha);
        }
    }
}

// Bintang 4-sisi tajam khas Laterano / Exusiai (4 segitiga SDF anti-aliased -> tajam bebas gerigi!)
static void drawLateranoStar4(wg::Surface& s, float cx, float cy, float rOut, float rIn,
                              float rotDeg, uint16_t c, uint8_t alpha) {
    if (alpha == 0 || rOut <= 0.5f) return;
    float rot = rotDeg * DEG2RAD;
    float tipsX[4], tipsY[4], midX[4], midY[4];
    for (int i = 0; i < 4; i++) {
        float aTip = rot + i * (3.14159265f * 0.5f);
        float aMid = aTip + (3.14159265f * 0.25f);
        tipsX[i] = cx + rOut * cosf(aTip);
        tipsY[i] = cy + rOut * sinf(aTip);
        midX[i]  = cx + rIn  * cosf(aMid);
        midY[i]  = cy + rIn  * sinf(aMid);
    }
    // Inti + 4 ujung runcing
    for (int i = 0; i < 4; i++) {
        int prev = (i + 3) & 3;
        wg::fillTriangle(s, cx, cy, tipsX[i], tipsY[i], midX[i], midY[i], c, alpha);
        wg::fillTriangle(s, cx, cy, midX[prev], midY[prev], tipsX[i], tipsY[i], c, alpha);
    }
}

// Segitiga panah kecil anti-aliased (arah atas / bawah untuk label ghost menu)
static void drawMiniChevron(wg::Surface& s, float cx, float cy, bool up, uint16_t c, uint8_t alpha) {
    if (up) {
        wg::fillTriangle(s, cx, cy - 2.6f, cx - 3.2f, cy + 2.2f, cx + 3.2f, cy + 2.2f, c, alpha);
    } else {
        wg::fillTriangle(s, cx, cy + 2.6f, cx - 3.2f, cy - 2.2f, cx + 3.2f, cy - 2.2f, c, alpha);
    }
}

// Konversi sudut gaya WatchGfx (0 = jam 12, CW) ke titik layar (x, y)
static inline void polarCW12(float deg, float r, float& ox, float& oy) {
    float rad = deg * DEG2RAD;
    ox = CX + r * sinf(rad);
    oy = CY - r * cosf(rad);
}

static float arcEdgeFade(float absDistDeg) {
    if (absDistDeg >= ARC_HALF) return 0.0f;
    float fadeStart = ARC_HALF - FADE_MARGIN;
    if (absDistDeg <= fadeStart) return 1.0f;
    float t = (ARC_HALF - absDistDeg) / FADE_MARGIN;
    return t * t * (3.0f - 2.0f * t);
}

// ---------------- Pre-Render Static Arknights Backdrop (Sekali Saja!) ----------------

static void bakeBackdrop(uint16_t* bgBuf, const ThemePalette& T) {
    for (int i = 0; i < SCREEN_SZ * SCREEN_SZ; i++) bgBuf[i] = T.bg;
    wg::Surface s{ bgBuf, SCREEN_SZ, SCREEN_SZ, 0 };

    // 1. Engineering blueprint 24px grid
    for (int v = 24; v < SCREEN_SZ; v += 24) {
        fillRectAlpha(s, v, 0, 1, SCREEN_SZ, T.grid, T.gridAlpha);
        fillRectAlpha(s, 0, v, SCREEN_SZ, 1, T.grid, T.gridAlpha);
    }

    // 2. Diagonal tactical hatch marks di sudut kanan atas & kanan bawah
    for (int k = 0; k < 5; k++) {
        float off = k * 7.0f;
        drawThickAALine(s, 175.0f + off, 18.0f,  195.0f + off, 38.0f,  2.0f, T.ring, T.hatchAlpha);
        drawThickAALine(s, 175.0f + off, 202.0f, 195.0f + off, 222.0f, 2.0f, T.ring, T.hatchAlpha);
    }

    // 3. Broad subtle clock-dial halo band (referensi gambar #3)
    wg::arc(s, CX, CY, 94.0f, 16.0f, 0.0f, 360.0f, T.haloBand, T.haloAlpha);

    // 4. Concentric SDF anti-aliased reticle rings (referensi gambar #1 & #3)
    wg::arc(s, CX, CY, 111.0f, 1.0f, 0.0f, 360.0f, T.ring, 190);
    wg::arc(s, CX, CY, 102.0f, 1.0f, 0.0f, 360.0f, T.ring, 130);
    wg::arc(s, CX, CY,  86.0f, 1.0f, 0.0f, 360.0f, T.ring, 145);
    wg::arc(s, CX, CY,  68.0f, 1.0f, 0.0f, 360.0f, T.ring,  95);

    // 5. Thin 45-degree diagonal crimson hairlines
    drawAALine(s,  35.0f,  35.0f,  65.0f,  65.0f, T.crimson, 115);
    drawAALine(s, 205.0f,  35.0f, 175.0f,  65.0f, T.crimson, 115);
    drawAALine(s,  35.0f, 205.0f,  65.0f, 175.0f, T.crimson, 115);
    drawAALine(s, 205.0f, 205.0f, 175.0f, 175.0f, T.crimson, 115);

    // 6. Thick Sweeping Left Crimson Arc (220..320 deg = sisi kiri mengelilingi jam 9)
    wg::arc(s, CX, CY, 114.2f, 5.2f, 220.0f, 100.0f, T.crimson, 255);

    // 7. Asymmetrical Right-Upper/Lower Crimson Counter-Arc (52..84 deg)
    wg::arc(s, CX, CY, 114.5f, 3.8f, 54.0f, 32.0f, T.crimson, 230);

    // 8. Cardinal Crimson Ticks (Top, Bottom, Right)
    fillRectAlpha(s, 119, 4,   2, 9, T.crimson, 255);
    fillRectAlpha(s, 119, 227, 2, 9, T.crimson, 255);
    fillRectAlpha(s, 227, 119, 9, 2, T.crimson, 255);

    // 9. Bottom crimson micro accent bar
    fillRectAlpha(s, 108, 214, 24, 2, T.crimson, 255);
}

// Push buffer 240x240 terpotong lingkaran ke GC9A01A secara ultra-cepat
static void pushRoundFrame(const uint16_t* buf) {
    display.startWrite();
    for (int by = 0; by < SCREEN_SZ; by += 16) {
        int bh = min(16, SCREEN_SZ - by);
        float dy = (by + bh <= 120) ? (float)(120 - (by + bh)) : (by >= 120 ? (float)(by - 120) : 0.0f);
        int half = (int)ceilf(sqrtf(max(0.0f, 120.0f * 120.0f - dy * dy))) + 1;
        int x0 = max(0, 120 - half);
        int w  = min(SCREEN_SZ, 120 + half) - x0;
        display.setAddrWindow(x0, by, w, bh);
        for (int r = 0; r < bh; r++) {
            display.writePixels((uint16_t*)(buf + (by + r) * SCREEN_SZ + x0), w, true, false);
        }
    }
    display.endWrite();
}

// ---------------- Frame Renderer Utama (60 FPS Full Anti-Aliasing) ----------------

static void renderArknightsFrame(uint16_t* frameBuf, const uint16_t* bgBuf,
                                 const ThemePalette& T,
                                 float dialPos, float switchAnim, float confirmPulse,
                                 float ambientSec, const char* clockStr, bool btConnected) {
    // 1. Copy backdrop anti-aliased instan (<0.25 ms!)
    memcpy(frameBuf, bgBuf, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    wg::Surface s{ frameBuf, SCREEN_SZ, SCREEN_SZ, 0 };

    // Ease-out cubic untuk animasi pergantian menu
    float ease = 1.0f - (1.0f - switchAnim) * (1.0f - switchAnim) * (1.0f - switchAnim);
    float flare = sinf(switchAnim * 3.14159265f); // 0 -> 1 -> 0 selama transisi

    // 2. Rotating Left Radial Dial Ticks (Xiaolin Wu AA + edge fade)
    const float tickStepDeg = STEP_DEG / (float)TICK_SUBDIV;
    int centerTick = (int)roundf(dialPos * (float)TICK_SUBDIV);
    int tickSpan   = (int)ceilf(ARC_HALF / tickStepDeg) + 1;
    for (int tk = centerTick - tickSpan; tk <= centerTick + tickSpan; tk++) {
        float deltaT = (float)tk - dialPos * (float)TICK_SUBDIV;
        // item berikutnya berada di bawah (270 - delta*step); saat dialPos naik, tick bergerak ke atas!
        float deg = POINTER_DEG - deltaT * tickStepDeg;
        float absDist = fabsf(deg - POINTER_DEG);
        if (absDist >= ARC_HALF || absDist < 2.2f) continue;

        float fade = arcEdgeFade(absDist);
        bool isMajor = ((tk % TICK_SUBDIV) == 0);
        float rIn  = isMajor ? 100.5f : 104.8f;
        float rOut = 109.5f;
        uint8_t a  = (uint8_t)((isMajor ? 185.0f : 115.0f) * fade);

        float x0, y0, x1, y1;
        polarCW12(deg, rIn,  x0, y0);
        polarCW12(deg, rOut, x1, y1);
        drawAALine(s, x0, y0, x1, y1, T.fg, a);
    }

    // 3. Fixed Center-Left Active Pointer Needle (jam 9, x=5..24, pulse saat lock-in)
    float ptrLen = 23.0f + 3.5f * flare + 4.0f * confirmPulse;
    drawThickAALine(s, 5.0f, CY, ptrLen, CY, 2.6f + 0.6f * confirmPulse, T.crimson, 255);

    // 4. Rotating Left Orbital Number Nodes (SDF anti-aliased circles + glowing halo!)
    int centerSlot = (int)roundf(dialPos);
    for (int slot = centerSlot - 2; slot <= centerSlot + 2; slot++) {
        float delta = (float)slot - dialPos;
        float deg = POINTER_DEG - delta * STEP_DEG;
        float absDist = fabsf(deg - POINTER_DEG);
        if (absDist >= ARC_HALF + 8.0f) continue;

        float fade  = arcEdgeFade(min(absDist, ARC_HALF - 0.1f));
        float focus = max(0.0f, 1.0f - fabsf(delta)); // 1.0 saat tepat di jam 9
        float nx, ny;
        polarCW12(deg, R_ITEM, nx, ny);

        int itemIdx = ((slot % ITEM_COUNT) + ITEM_COUNT) % ITEM_COUNT;
        const char* code = ITEMS[itemIdx].code;

        if (focus > 0.35f) {
            float fNorm = (focus - 0.35f) / 0.65f; // 0..1
            float haloR = 13.5f + 2.2f * fNorm + 3.5f * confirmPulse;
            uint8_t haloA = (uint8_t)(255.0f * fNorm);
            wg::arc(s, nx, ny, haloR, 1.6f, 0.0f, 360.0f, T.crimson, haloA);
            if (confirmPulse > 0.05f) {
                // Ripple ring saat 2x klik konfirmasi!
                wg::arc(s, nx, ny, haloR + 9.0f * confirmPulse, 1.2f, 0.0f, 360.0f,
                        T.crimsonHi, (uint8_t)(210.0f * (1.0f - confirmPulse)));
            }
            float coreR = 9.2f + 2.3f * fNorm + 1.0f * confirmPulse;
            uint16_t coreCol = (confirmPulse > 0.25f) ? T.crimsonHi : T.crimson;
            wg::fillCircle(s, nx, ny, coreR, coreCol, (uint8_t)(255.0f * fade));
            wg::textCentered(s, FONT_NODE, code, nx, ny + 4.0f, wg::rgb(255, 255, 255),
                             (uint8_t)(255.0f * fade));
        } else {
            uint8_t a = (uint8_t)(205.0f * fade);
            wg::fillCircle(s, nx, ny, 8.8f, T.boxBg, a);
            wg::arc(s, nx, ny, 8.8f, 1.0f, 0.0f, 360.0f, T.muted, a);
            wg::textCentered(s, FONT_NODE_SM, code, nx, ny + 3.3f, T.muted, a);
        }
    }

    // 5. Floating Anti-Aliased Laterano 4-Point Stars (twinkle + subtle spin saat ganti menu!)
    float twinkle = 0.82f + 0.18f * sinf(ambientSec * 2.6f);
    float starRot = flare * 22.0f;
    drawLateranoStar4(s, 182.0f,  54.0f, 7.2f * twinkle + 1.8f * flare, 1.6f,  starRot, T.crimson, 245);
    drawLateranoStar4(s,  60.0f, 186.0f, 5.4f * twinkle + 1.2f * flare, 1.2f, -starRot, T.crimson, 225);
    drawLateranoStar4(s, 194.0f, 174.0f, 4.4f * (1.65f - twinkle * 0.65f), 1.0f, starRot * 0.6f, T.fg, 200);

    // 6. Top Centered Clock (TANPA "GANCI //" sesuai permintaan!) + Telemetry Status
    wg::textCentered(s, FONT_CLOCK, clockStr, CX, 33.5f, T.fg, 255);
    const char* btTxt = btConnected ? "BT OK  /  ARK OS" : "BT IDLE  /  ARK OS";
    wg::textCentered(s, FONT_HINT, btTxt, CX, 46.0f, T.muted, 210);

    // Hitung item aktif & tetangga atas/bawah
    int activeSlot = (int)roundf(dialPos);
    int activeIdx  = ((activeSlot % ITEM_COUNT) + ITEM_COUNT) % ITEM_COUNT;
    int prevIdx    = ((activeSlot - 1) % ITEM_COUNT + ITEM_COUNT) % ITEM_COUNT;
    int nextIdx    = ((activeSlot + 1) % ITEM_COUNT + ITEM_COUNT) % ITEM_COUNT;
    float frac     = dialPos - (float)activeSlot; // -0.5 .. +0.5 saat melewati detent
    float textVis  = max(0.0f, 1.0f - fabsf(frac) * 2.1f);
    float slideY   = frac * 22.0f;

    // 7. Ghost Labels Prev (atas) & Next (bawah) — ikut meluncur halus bersama dialPos!
    uint8_t ghostA = (uint8_t)(165.0f * (0.45f + 0.55f * textVis));
    drawMiniChevron(s, 88.0f, 61.5f + slideY * 0.35f, true, T.muted, ghostA);
    wg::text(s, FONT_GHOST, ITEMS[prevIdx].title, 96.0f, 64.5f + slideY * 0.35f, T.muted, ghostA);

    drawMiniChevron(s, 88.0f, 174.5f + slideY * 0.35f, false, T.muted, ghostA);
    wg::text(s, FONT_GHOST, ITEMS[nextIdx].title, 96.0f, 177.5f + slideY * 0.35f, T.muted, ghostA);

    // 8. === CENTER-RIGHT SIGNATURE RED TACTICAL FOCUS BOX ===
    constexpr int BX = 76, BY = 78, BW = 140, BH = 82;
    fillRectAlpha(s, BX, BY, BW, BH, T.boxBg, 240);

    // Tactical Crimson Scan-Sweep Beam yang melintas cepat dari kiri ke kanan tiap ganti menu!
    if (switchAnim > 0.01f && switchAnim < 0.99f) {
        int scanX = BX + 4 + (int)(ease * (BW - 26));
        int scanW = 22;
        uint8_t scanA = (uint8_t)(72.0f * flare);
        fillRectAlpha(s, scanX, BY + 2, scanW, BH - 4, T.crimson, scanA);
        fillRectAlpha(s, scanX + scanW - 2, BY + 2, 2, BH - 4, T.crimsonHi, (uint8_t)(165.0f * flare));
    }

    // Konfirmasi flash ringan saat 2x klik
    if (confirmPulse > 0.02f) {
        fillRectAlpha(s, BX + 4, BY + 2, BW - 6, BH - 4, T.crimson, (uint8_t)(85.0f * confirmPulse));
    }

    // Bingkai garis merah tajam (1.5px) + batang aksen kiri (4px) + corner notch kanan bawah
    fillRectAlpha(s, BX, BY, BW, 2, T.crimson, 255);                 // Top border
    fillRectAlpha(s, BX, BY + BH - 2, BW, 2, T.crimson, 255);        // Bottom border
    fillRectAlpha(s, BX + BW - 2, BY, 2, BH, T.crimson, 255);        // Right border
    fillRectAlpha(s, BX, BY, 4, BH, T.crimson, 255);                 // Thick left bar
    fillRectAlpha(s, BX + BW - 8, BY + BH - 8, 8, 8, T.crimson, 255);// Corner notch

    // Overlapping Top Operator Pill ("MODE // 01" + kotak merah di sebelah kanan)
    fillRectAlpha(s, 86, 71, 74, 14, T.pillBg, 255);
    uint16_t sqCol = (flare > 0.35f) ? T.crimsonHi : T.crimson;
    fillRectAlpha(s, 162, 71, 14, 14, sqCol, 255);
    char modeTag[16];
    snprintf(modeTag, sizeof(modeTag), "MODE // %s", ITEMS[activeIdx].code);
    wg::text(s, FONT_TAG, modeTag, 91.0f, 81.2f, T.pillFg, 255);

    // Clipped Kinetic Title + Subtitle di dalam kotak merah
    wg::TextClip boxClip = { BX + 6, BX + BW - 4, BY + 10, BY + BH - 12, 0 };
    uint8_t titleA = (uint8_t)(255.0f * textVis);
    const char* activeTitle = ITEMS[activeIdx].title;
    const char* activeSub   = (activeIdx == ITEM_COUNT - 1)
                              ? (sLightTheme ? "ACTIVE: LIGHT MODE" : "ACTIVE: OLED DARK")
                              : ITEMS[activeIdx].subtitle;

    wg::text(s, FONT_TITLE, activeTitle, 88.0f, 114.0f + slideY, T.fg, titleA, &boxClip);

    // Garis aksen merah yang menyapu melebar dari 6px -> 38px tiap menu terkunci!
    int ruleW = (int)roundf(6.0f + 32.0f * ease * textVis + 14.0f * confirmPulse);
    if (ruleW > 0) {
        fillRectAlpha(s, 88, 122, ruleW, 2, T.crimson, 255);
    }

    wg::text(s, FONT_SUB, activeSub, 88.0f, 137.0f + slideY * 0.7f, T.muted,
             (uint8_t)(230.0f * textVis), &boxClip);

    // 9. Smooth Gliding Segment Bar (9 segmen di bagian bawah kotak merah)
    constexpr int SEG_X0 = 88, SEG_Y = 149, SEG_W = 9, SEG_GAP = 12;
    for (int i = 0; i < ITEM_COUNT; i++) {
        fillRectAlpha(s, SEG_X0 + i * SEG_GAP, SEG_Y, SEG_W, 3, T.segIdle, 185);
    }
    // Highlight aktif meluncur halus mengikuti posisi fraksional dialPos!
    float wrapPos = fmodf(dialPos, (float)ITEM_COUNT);
    if (wrapPos < 0.0f) wrapPos += (float)ITEM_COUNT;
    int segX = SEG_X0 + (int)roundf(wrapPos * (float)SEG_GAP);
    if (segX > SEG_X0 + (ITEM_COUNT - 1) * SEG_GAP) segX = SEG_X0 + (ITEM_COUNT - 1) * SEG_GAP;
    fillRectAlpha(s, segX, SEG_Y, SEG_W + 1, 3, T.crimson, 255);

    // 10. Bottom Micro-Hint Footer
    wg::textCentered(s, FONT_HINT, "1x NEXT   /   2x OPEN", CX, 206.5f, T.muted, 205);
}

static void formatLiveClock(char* out, size_t len, bool showColon) {
    struct tm t;
    time_t now = time(nullptr);
    localtime_r(&now, &t);
    if (t.tm_year > (2020 - 1900)) {
        snprintf(out, len, showColon ? "%02d:%02d" : "%02d %02d", t.tm_hour, t.tm_min);
    } else {
        snprintf(out, len, showColon ? "--:--" : "-- --");
    }
}

} // namespace

int runProtoMenu(int initialIndex) {
    if (initialIndex < 0 || initialIndex >= ITEM_COUNT) initialIndex = 0;

    // Alokasi 2 framebuffer 240x240 RGB565 di PSRAM (masing-masing ~115 KB)
    uint16_t* frameBuf = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    uint16_t* bgBuf    = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    if (!frameBuf || !bgBuf) {
        if (frameBuf) free(frameBuf);
        if (bgBuf)    free(bgBuf);
        return -1;
    }

    uint32_t prevCpuMhz = getCpuFrequencyMhz();
    setCpuFrequencyMhz(240); // 240 MHz untuk animasi spring & anti-aliasing 60 FPS mulus

    const ThemePalette* curTheme = sLightTheme ? &THEME_LIGHT : &THEME_DARK;
    bakeBackdrop(bgBuf, *curTheme);

    // Animasi masuk meluncur dari item sebelumnya ke item awal
    float targetPos  = (float)initialIndex;
    float dialPos    = targetPos - 1.15f;
    float vel        = 0.0f;
    float switchAnim = 0.0f; // 0.0 -> 1.0 animasi scan & underline saat pergantian menu
    bool  dirty      = true;
    int   chosen     = -1;

    char clockBuf[8] = "23:26";
    uint32_t lastClockMs = 0;
    bool colonOn = true;
    bool lastBt = SpotifyRemote.isConnected();
    formatLiveClock(clockBuf, sizeof(clockBuf), true);

    resetButtonHold();
    uint32_t startMs = millis();
    uint32_t lastUs  = micros();

    while (true) {
        backlightUpdate();
        if (SpotifyRemote.isTransferRequested()) {
            chosen = -1;
            break;
        }

        if (lockscreenShouldAutoLock()) {
            // Oper frameBuf agar swipe-up unlock langsung me-reveal Proto Menu di bawahnya!
            runLockscreen(frameBuf);
            curTheme = sLightTheme ? &THEME_LIGHT : &THEME_DARK;
            bakeBackdrop(bgBuf, *curTheme);
            resetButtonHold();
            lastUs = micros();
            dirty = false; // Sudah ter-reveal bersih di layar!
            continue;
        }

        if (readButtonHeld()) {
            chosen = -1;
            break;
        }

        int btn = readButtonState();
        if (btn == 1) {
            targetPos += 1.0f;
            switchAnim = 0.0f; // Picu animasi scan-sweep, flare bintang, & ekspansi rule merah!
            dirty = true;
        } else if (btn == 2) {
            int activeSlot = (int)roundf(targetPos);
            int idx = ((activeSlot % ITEM_COUNT) + ITEM_COUNT) % ITEM_COUNT;

            if (ITEMS[idx].actionIdx == -2) {
                // Slot 09: Toggle tema 01 OLED Dark <-> 02 Light Blueprint secara live dengan animasi wipe!
                sLightTheme = !sLightTheme;
                curTheme = sLightTheme ? &THEME_LIGHT : &THEME_DARK;

                uint16_t* oldFrame = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
                if (oldFrame) memcpy(oldFrame, frameBuf, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));

                bakeBackdrop(bgBuf, *curTheme);
                switchAnim = 0.0f;
                float secNow = (float)(millis() - startMs) * 0.001f;
                renderArknightsFrame(frameBuf, bgBuf, *curTheme, targetPos, 1.0f, 0.0f, secNow, clockBuf, lastBt);

                if (oldFrame) {
                    // Wipe transisi horizontal menyapu kiri -> kanan dengan garis laser merah!
                    uint16_t* wipeBuf = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
                    if (wipeBuf) {
                        for (int step = 1; step <= 10; step++) {
                            float p = (float)step / 10.0f;
                            float pe = 1.0f - (1.0f - p) * (1.0f - p);
                            int splitX = (int)(pe * SCREEN_SZ);
                            for (int y = 0; y < SCREEN_SZ; y++) {
                                uint16_t* dstRow = &wipeBuf[y * SCREEN_SZ];
                                const uint16_t* newRow = &frameBuf[y * SCREEN_SZ];
                                const uint16_t* oldRow = &oldFrame[y * SCREEN_SZ];
                                if (splitX > 0) memcpy(dstRow, newRow, splitX * sizeof(uint16_t));
                                if (splitX < SCREEN_SZ) memcpy(dstRow + splitX, oldRow + splitX, (SCREEN_SZ - splitX) * sizeof(uint16_t));
                                if (splitX >= 2 && splitX < SCREEN_SZ - 1) {
                                    dstRow[splitX - 2] = curTheme->crimson;
                                    dstRow[splitX - 1] = curTheme->crimsonHi;
                                }
                            }
                            pushRoundFrame(wipeBuf);
                            delay(12);
                        }
                        free(wipeBuf);
                    }
                    free(oldFrame);
                }
                switchAnim = 0.2f;
                dirty = true;
            } else {
                // Animasi lock-on konfirmasi sebelum membuka menu yang dipilih
                chosen = ITEMS[idx].actionIdx;
                float secNow = (float)(millis() - startMs) * 0.001f;
                for (int f = 1; f <= 8; f++) {
                    float p = sinf((float)f / 8.0f * 3.14159265f);
                    renderArknightsFrame(frameBuf, bgBuf, *curTheme, targetPos, 1.0f, p, secNow, clockBuf, lastBt);
                    pushRoundFrame(frameBuf);
                    delay(16);
                }
                break;
            }
        }

        uint32_t nowMs = millis();
        uint32_t nowUs = micros();
        float dt = (float)(nowUs - lastUs) * 1e-6f;
        lastUs = nowUs;
        if (dt > 0.05f)  dt = 0.05f;
        if (dt < 0.001f) dt = 0.001f;

        // Update jam & status BT tiap 500ms
        if (nowMs - lastClockMs >= 500) {
            lastClockMs = nowMs;
            colonOn = !colonOn;
            lastBt = SpotifyRemote.isConnected();
            formatLiveClock(clockBuf, sizeof(clockBuf), colonOn);
            dirty = true;
        }

        // Fisika pegas presisi untuk putaran dial kiri
        float err = targetPos - dialPos;
        if (fabsf(err) > 0.0012f || fabsf(vel) > 0.004f) {
            constexpr float STIFFNESS = 230.0f;
            constexpr float DAMPING   = 23.5f;
            vel += (err * STIFFNESS - vel * DAMPING) * dt;
            dialPos += vel * dt;
            dirty = true;
        } else if (dialPos != targetPos) {
            dialPos = targetPos;
            vel = 0.0f;
            dirty = true;
        }

        // Progres animasi scan-sweep, underline, dan flare bintang (durasi ~340ms)
        if (switchAnim < 1.0f) {
            switchAnim = min(1.0f, switchAnim + dt * 2.95f);
            dirty = true;
        }

        // Animasi twinkle halus bintang setiap ~70ms saat idle agar layar terasa hidup
        static uint32_t lastAmbientMs = 0;
        if (!dirty && (nowMs - lastAmbientMs >= 75)) {
            lastAmbientMs = nowMs;
            dirty = true;
        }

        if (dirty) {
            float secNow = (float)(nowMs - startMs) * 0.001f;
            renderArknightsFrame(frameBuf, bgBuf, *curTheme, dialPos, switchAnim, 0.0f, secNow, clockBuf, lastBt);
            pushRoundFrame(frameBuf);
            dirty = false;
        } else {
            delay(8);
        }
        yield();
    }

    setCpuFrequencyMhz(prevCpuMhz);
    free(bgBuf);
    free(frameBuf);
    return chosen;
}
