#include "proto_music.h"
#include <math.h>
#include <time.h>
#include <string.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <WatchGfx.h>
#include <Fonts/FreeSansBold24pt7b.h>
#include <Fonts/FreeSans24pt7b.h>
#include "../core/app_config.h"
#include "../core/app_state.h"
#include "../core/wifi_transfer.h"
#include "../core/serial_transfer.h"
#include "../input/input.h"
#include "../media/music_bg.h"
#include "backlight.h"
#include "lockscreen.h"
#include "SpotifyRemote.h"

namespace {

constexpr int   SCREEN_SZ   = 240;
constexpr float CX          = 120.0f;
constexpr float CY          = 120.0f;
constexpr float DEG2RAD     = 0.01745329252f;
constexpr float TWO_PI_F    = 6.28318530718f;

// Geometri panggung bulat (disesuaikan persis dengan referensi 240x240)
constexpr float STAGE_R     = 103.5f;  // Radius area ambient blur di dalam bezel gelap
constexpr float RIM_R       = 111.8f;  // Radius tengah ring progress gelombang di bezel luar
constexpr float ART_CX      = 120.0f;
constexpr float ART_CY      = 73.0f;
constexpr float ART_R       = 30.0f;   // Diameter 60 px (bulat crisp di bawah jam)

// Dome kaca gelap melengkung di bagian bawah (PREV | PLAY | NEXT)
constexpr float DOME_CX     = 120.0f;
constexpr float DOME_CY     = 246.0f;
constexpr float DOME_R      = 78.0f;   // Puncak dome di y = 168

// Posisi kontrol
constexpr float PREV_X      = 76.0f;
constexpr float PREV_Y      = 198.0f;
constexpr float PLAY_X      = 120.0f;
constexpr float PLAY_Y      = 194.0f;
constexpr float NEXT_X      = 164.0f;
constexpr float NEXT_Y      = 198.0f;
constexpr float LYRIC_BTN_X = 36.0f;   // Kiri (menggantikan ikon acak/shuffle; kanan dihapus)
constexpr float LYRIC_BTN_Y = 126.0f;

// Area teks tengah (Judul/Artis <-> Lirik)
constexpr float CLOCK_Y     = 31.0f;
constexpr float TITLE_Y     = 125.0f;
constexpr float ARTIST_Y    = 141.0f;
constexpr float TIME_Y      = 161.0f;
constexpr int16_t TEXT_CLIP_X0 = 53;
constexpr int16_t TEXT_CLIP_X1 = 187;
constexpr float TEXT_MAX_W  = 134.0f;
constexpr int16_t LYRIC_CLIP_Y0 = 106;
constexpr int16_t LYRIC_CLIP_Y1 = 154;

// Font anti-aliased WatchGfx (Unicode aktif untuk judul/artis/lirik CJK & Latin)
// Catatan: 1 ukuran font konsisten untuk seluruh lirik agar tidak berubah-ubah saat lagu berjalan!
const wg::Font FONT_CLOCK   = { &FreeSans24pt7b,      8.0f, false };
const wg::Font FONT_TITLE   = { &FreeSansBold24pt7b, 12.2f, true  };
const wg::Font FONT_TITLE_S = { &FreeSansBold24pt7b, 10.0f, true  };
const wg::Font FONT_ARTIST  = { &FreeSans24pt7b,      8.4f, true  };
const wg::Font FONT_TIME    = { &FreeSans24pt7b,      8.0f, false };
const wg::Font FONT_LYRIC   = { &FreeSansBold24pt7b,  9.6f, true  };
const wg::Font FONT_NOTE    = { &FreeSans24pt7b,      8.4f, false };

const uint16_t COL_WHITE    = wg::rgb(255, 255, 255);
const uint16_t COL_BEZEL    = wg::rgb(6, 7, 10);
const uint16_t COL_TRACK    = wg::rgb(30, 34, 42);

enum FocusId {
    F_PLAY = 0,
    F_NEXT,
    F_PREV,
    F_LYRIC,
    F_COUNT
};

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline uint8_t a8(float v) { return (uint8_t)clampf(v + 0.5f, 0.0f, 255.0f); }
inline float smoothstep(float t) { t = clampf(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }

// Strip 16 baris permanen di internal DMA SRAM -> kebal fragmentasi heap & selalu 60 FPS!
static DMA_ATTR uint16_t sProtoMusicDmaStrip[SCREEN_SZ * 16];

static void pushRoundFrame(const uint16_t* buf, uint16_t* stripSram) {
    display.startWrite();
    for (int by = 0; by < SCREEN_SZ; by += 16) {
        int bh = min(16, SCREEN_SZ - by);
        float dy = (by + bh <= 120) ? (float)(120 - (by + bh)) : (by >= 120 ? (float)(by - 120) : 0.0f);
        int half = (int)ceilf(sqrtf(max(0.0f, 120.0f * 120.0f - dy * dy))) + 1;
        int x0 = max(0, 120 - half);
        int w  = min(SCREEN_SZ, 120 + half) - x0;
        display.setAddrWindow(x0, by, w, bh);
        if (stripSram) {
            for (int r = 0; r < bh; r++) {
                memcpy(&stripSram[r * w], buf + (by + r) * SCREEN_SZ + x0, w * sizeof(uint16_t));
            }
            display.writePixels(stripSram, (uint32_t)w * bh, true, false);
        } else {
            for (int r = 0; r < bh; r++) {
                display.writePixels((uint16_t*)(buf + (by + r) * SCREEN_SZ + x0), w, true, false);
            }
        }
    }
    display.endWrite();
}

// ─── Helper Warna & Ekstraksi Palet Rim dari Album Art ───
struct RimPalette {
    uint16_t colA; // Aksen hangat / utama (emas-amber default referensi)
    uint16_t colB; // Aksen dingin / sekunder (cyan-teal default referensi)
};

static inline void rgb565ToFloat(uint16_t c, float& r, float& g, float& b) {
    r = (float)((c >> 11) & 0x1F) * (255.0f / 31.0f);
    g = (float)((c >> 5)  & 0x3F) * (255.0f / 63.0f);
    b = (float)( c        & 0x1F) * (255.0f / 31.0f);
}

static uint16_t boostVibrant565(float r, float g, float b) {
    float mx = max(r, max(g, b));
    float mn = min(r, min(g, b));
    float avg = (mx + mn) * 0.5f;
    // Naikkan saturasi dan kecerahan agar ring gelombang bersinar jelas di bezel hitam
    r = avg + (r - avg) * 1.45f;
    g = avg + (g - avg) * 1.45f;
    b = avg + (b - avg) * 1.45f;
    float peak = max(1.0f, max(r, max(g, b)));
    if (peak < 215.0f) {
        float gain = 215.0f / peak;
        r *= gain; g *= gain; b *= gain;
    }
    return wg::rgb(a8(r), a8(g), a8(b));
}

// ─── Baking Panggung Statis (Ambient Blur + Bezel + Album Art Bulat + Dome Kaca Bawah) ───
static void bakeStageBackground(uint16_t* dst, const uint16_t* artSrc, RimPalette& rimPal) {
    static const uint8_t BAYER[4][4] = {
        { 0,  8,  2, 10},
        {12,  4, 14,  6},
        { 3, 11,  1,  9},
        {15,  7, 13,  5}
    };

    // 1. Buat latar belakang soft-focus blur (detail cover tetap terbaca jelas namun halus & nyaman untuk teks)
    constexpr int G = 48; // 240 / 48 = blok 5x5 eksak (25 piksel dirata-rata penuh -> tajam, tanpa aliasing!)
    float* blurMem = nullptr;
    if (artSrc != nullptr) {
        // Alokasikan buffer blur (54 KB) di PSRAM/heap — JANGAN di stack!
        blurMem = (float*)ps_malloc(6 * G * G * sizeof(float));
        if (!blurMem) blurMem = (float*)malloc(6 * G * G * sizeof(float));
    }

    if (artSrc != nullptr && blurMem != nullptr) {
        // Downsample penuh 240x240 -> 48x48 (rata-rata semua 5x5 piksel) lalu 2-pass Gaussian blur lembut
        float* rA = blurMem + 0 * G * G;
        float* gA = blurMem + 1 * G * G;
        float* bA = blurMem + 2 * G * G;
        float* rB = blurMem + 3 * G * G;
        float* gB = blurMem + 4 * G * G;
        float* bB = blurMem + 5 * G * G;

        for (int gy = 0; gy < G; gy++) {
            for (int gx = 0; gx < G; gx++) {
                float sr = 0, sg = 0, sb = 0;
                int y0 = gy * 5;
                int x0 = gx * 5;
                for (int sy = 0; sy < 5; sy++) {
                    const uint16_t* row = &artSrc[(y0 + sy) * SCREEN_SZ + x0];
                    for (int sx = 0; sx < 5; sx++) {
                        float rr, gg, bb;
                        rgb565ToFloat(row[sx], rr, gg, bb);
                        sr += rr; sg += gg; sb += bb;
                    }
                }
                int idx = gy * G + gx;
                rA[idx] = sr * (1.0f / 25.0f);
                gA[idx] = sg * (1.0f / 25.0f);
                bA[idx] = sb * (1.0f / 25.0f);
            }
        }

        const float K[5] = { 0.0625f, 0.25f, 0.375f, 0.25f, 0.0625f };
        for (int pass = 0; pass < 2; pass++) {
            // Horizontal
            for (int y = 0; y < G; y++) {
                for (int x = 0; x < G; x++) {
                    float sr = 0, sg = 0, sb = 0;
                    for (int k = -2; k <= 2; k++) {
                        int nx = x + k;
                        if (nx < 0) nx = 0; else if (nx >= G) nx = G - 1;
                        int idx = y * G + nx;
                        float w = K[k + 2];
                        sr += rA[idx] * w; sg += gA[idx] * w; sb += bA[idx] * w;
                    }
                    int o = y * G + x;
                    rB[o] = sr; gB[o] = sg; bB[o] = sb;
                }
            }
            // Vertikal
            for (int y = 0; y < G; y++) {
                for (int x = 0; x < G; x++) {
                    float sr = 0, sg = 0, sb = 0;
                    for (int k = -2; k <= 2; k++) {
                        int ny = y + k;
                        if (ny < 0) ny = 0; else if (ny >= G) ny = G - 1;
                        int idx = ny * G + x;
                        float w = K[k + 2];
                        sr += rB[idx] * w; sg += gB[idx] * w; sb += bB[idx] * w;
                    }
                    int o = y * G + x;
                    rA[o] = sr; gA[o] = sg; bA[o] = sb;
                }
            }
        }

        // Ambil 2 warna ambient harmonis untuk outer timer ring (kuadran kiri-atas vs kanan-bawah)
        rimPal.colA = boostVibrant565(rA[13 * G + 14], gA[13 * G + 14], bA[13 * G + 14]);
        rimPal.colB = boostVibrant565(rA[33 * G + 34], gA[33 * G + 34], bA[33 * G + 34]);

        // Smoothstepped Hermite upscale + tone-map 100% kontinu (cover tetap jelas & teks tetap kontras)
        const float scale = (float)(G - 1) / (float)(SCREEN_SZ - 1);
        for (int y = 0; y < SCREEN_SZ; y++) {
            float fy = y * scale;
            int iy0 = (int)fy;
            int iy1 = min(G - 1, iy0 + 1);
            float ty = fy - (float)iy0;
            float sty = ty * ty * (3.0f - 2.0f * ty);
            float dy = (float)y - CY;
            float dy2 = dy * dy;
            uint16_t* rowOut = &dst[y * SCREEN_SZ];

            for (int x = 0; x < SCREEN_SZ; x++) {
                float dx = (float)x - CX;
                float dist = sqrtf(dx * dx + dy2);
                if (dist >= STAGE_R + 1.2f) {
                    rowOut[x] = COL_BEZEL;
                    continue;
                }
                float fx = x * scale;
                int ix0 = (int)fx;
                int ix1 = min(G - 1, ix0 + 1);
                float tx = fx - (float)ix0;
                float stx = tx * tx * (3.0f - 2.0f * tx);

                int i00 = iy0 * G + ix0, i10 = iy0 * G + ix1;
                int i01 = iy1 * G + ix0, i11 = iy1 * G + ix1;
                float w00 = (1.0f - stx) * (1.0f - sty);
                float w10 = stx * (1.0f - sty);
                float w01 = (1.0f - stx) * sty;
                float w11 = stx * sty;

                float r = rA[i00] * w00 + rA[i10] * w10 + rA[i01] * w01 + rA[i11] * w11;
                float g = gA[i00] * w00 + gA[i10] * w10 + gA[i01] * w01 + gA[i11] * w11;
                float b = bA[i00] * w00 + bA[i10] * w10 + bA[i01] * w01 + bA[i11] * w11;

                // Angkat saturasi lembut + kompresi sorotan 100% mulus (cover tetap jelas & tidak terlalu gelap)
                float lum = 0.299f * r + 0.587f * g + 0.114f * b;
                r = lum + (r - lum) * 1.12f;
                g = lum + (g - lum) * 1.12f;
                b = lum + (b - lum) * 1.12f;

                float norm = dist / STAGE_R;
                float brightKnee = smoothstep((lum - 155.0f) / 100.0f);
                float dim = (0.90f - 0.22f * (norm * norm)) * (1.0f - 0.18f * brightKnee);
                r *= dim; g *= dim; b *= dim;

                float d = BAYER[y & 3][x & 3] / 16.0f - 0.5f;
                uint16_t col = wg::rgb(a8(r + d * 6.0f), a8(g + d * 3.0f), a8(b + d * 6.0f));
                if (dist > STAGE_R - 1.0f) {
                    float edge = clampf((dist - (STAGE_R - 1.0f)) / 2.2f, 0.0f, 1.0f);
                    col = wg::blend(col, COL_BEZEL, a8(edge * 255.0f));
                }
                rowOut[x] = col;
            }
        }
        free(blurMem);
        blurMem = nullptr;
    } else {
        if (blurMem) { free(blurMem); blurMem = nullptr; }
        // Gradient atmosfer persis referensi "Luv Letter / DJ Okawari" (olive-gold + amber + cyan-teal)
        rimPal.colA = wg::rgb(226, 198, 108); // warm gold-amber
        rimPal.colB = wg::rgb(78, 214, 224);  // luminous cyan-teal

        struct AuraBlob { float x, y, sigma, k; float r, g, b; };
        const AuraBlob BLOBS[] = {
            { 120.0f,  52.0f, 58.0f, 0.82f, 142.0f, 152.0f,  86.0f }, // olive-gold atas
            {  66.0f, 134.0f, 48.0f, 0.86f, 188.0f, 128.0f,  54.0f }, // warm amber kiri-tengah
            { 178.0f, 146.0f, 56.0f, 0.88f,  46.0f, 166.0f, 168.0f }, // cyan-teal kanan
            {  48.0f, 168.0f, 44.0f, 0.72f,  68.0f, 184.0f, 188.0f }, // soft aqua kiri-bawah
            { 122.0f, 118.0f, 54.0f, 0.45f, 134.0f, 116.0f,  66.0f }, // inti hangat di balik teks
        };
        const int NB = sizeof(BLOBS) / sizeof(BLOBS[0]);
        float inv2s2[NB];
        for (int i = 0; i < NB; i++) inv2s2[i] = 1.0f / (2.0f * BLOBS[i].sigma * BLOBS[i].sigma);

        for (int y = 0; y < SCREEN_SZ; y++) {
            float dy = (float)y - CY;
            float dy2 = dy * dy;
            uint16_t* rowOut = &dst[y * SCREEN_SZ];
            for (int x = 0; x < SCREEN_SZ; x++) {
                float dx = (float)x - CX;
                float dist = sqrtf(dx * dx + dy2);
                if (dist >= STAGE_R + 1.2f) {
                    rowOut[x] = COL_BEZEL;
                    continue;
                }
                float r = 42.0f, g = 76.0f, b = 82.0f; // dasar slate-teal lembut
                for (int i = 0; i < NB; i++) {
                    float bx = (float)x - BLOBS[i].x;
                    float by = (float)y - BLOBS[i].y;
                    float w = BLOBS[i].k * expf(-(bx * bx + by * by) * inv2s2[i]);
                    r += (BLOBS[i].r - r) * w;
                    g += (BLOBS[i].g - g) * w;
                    b += (BLOBS[i].b - b) * w;
                }
                float norm = dist / STAGE_R;
                float vig = 1.0f - 0.30f * (norm * norm);
                r *= vig; g *= vig; b *= vig;

                float d = BAYER[y & 3][x & 3] / 16.0f - 0.5f;
                uint16_t col = wg::rgb(a8(r + d * 6.0f), a8(g + d * 3.0f), a8(b + d * 6.0f));
                if (dist > STAGE_R - 1.0f) {
                    float edge = clampf((dist - (STAGE_R - 1.0f)) / 2.2f, 0.0f, 1.0f);
                    col = wg::blend(col, COL_BEZEL, a8(edge * 255.0f));
                }
                rowOut[x] = col;
            }
        }
    }

    wg::Surface s{ dst, SCREEN_SZ, SCREEN_SZ, 0 };

    // 2. Garis tipis bevel kaca di tepi panggung dalam (bezel luar dibiarkan bersih untuk pola halftone)
    wg::arc(s, CX, CY, STAGE_R - 0.4f, 1.1f, 0.0f, 360.0f, COL_WHITE, 30);

    // 3. Dome kaca gelap melengkung di bagian bawah (menyatu 100% rapat ke bezel luar tanpa celah!)
    for (int y = 165; y < SCREEN_SZ; y++) {
        float sy = (float)y - CY;
        float sy2 = sy * sy;
        float dy = (float)y - DOME_CY;
        float dy2 = dy * dy;
        uint16_t* row = &dst[y * SCREEN_SZ];
        for (int x = 10; x < SCREEN_SZ - 10; x++) {
            float sx = (float)x - CX;
            float sDist = sqrtf(sx * sx + sy2);
            if (sDist >= STAGE_R + 1.2f) continue;

            float dx = (float)x - DOME_CX;
            float dDist = sqrtf(dx * dx + dy2);
            float insideCov = clampf(DOME_R - dDist + 0.5f, 0.0f, 1.0f);
            if (insideCov <= 0.0f) continue;

            // Semakin ke bawah sedikit makin pekat agar menyatu mulus ke bezel hitam luar
            float depth = clampf((DOME_R - dDist) / 48.0f, 0.0f, 1.0f);
            uint8_t darkA = a8(insideCov * (192.0f + 42.0f * depth));
            uint16_t base = wg::blend(row[x], wg::rgb(10, 12, 16), darkA);

            // Kilau tipis di bibir atas dome (mirip frosted dome di referensi)
            float rimDist = fabsf(dDist - (DOME_R - 0.7f));
            if (rimDist < 1.2f) {
                float rimCov = (1.0f - rimDist / 1.2f) * clampf((STAGE_R - 0.6f) - sDist, 0.0f, 1.0f);
                base = wg::blend(base, COL_WHITE, a8(rimCov * 62.0f));
            }
            // Garis pemisah melengkung lembut antara PREV | PLAY | NEXT
            if (insideCov > 0.8f && dDist < DOME_R - 2.0f) {
                float angDeg = atan2f(dx, -dy) / DEG2RAD; // 0 = atas dome, -/+ ke kiri/kanan
                float sep1 = fabsf(angDeg - (-19.5f));
                float sep2 = fabsf(angDeg - ( 19.5f));
                float sepMin = min(sep1, sep2);
                if (sepMin < 0.95f) {
                    float sc = (1.0f - sepMin / 0.95f) * 0.16f;
                    base = wg::blend(base, COL_WHITE, a8(sc * 255.0f));
                }
            }
            // Feathering halus menyatu sempurna ke COL_BEZEL di tepi luar panggung (0 px gap!)
            if (sDist > STAGE_R - 1.0f) {
                float edge = clampf((sDist - (STAGE_R - 1.0f)) / 2.2f, 0.0f, 1.0f);
                base = wg::blend(base, COL_BEZEL, a8(edge * 255.0f));
            }
            row[x] = base;
        }
    }

    // 4. Medallion Album Art Bulat di atas tengah (cx=120, cy=73, r=30)
    wg::fillCircle(s, ART_CX, ART_CY + 1.5f, ART_R + 2.2f, wg::rgb(0, 0, 0), 75);

    if (artSrc != nullptr) {
        int y0 = max(0, (int)floorf(ART_CY - ART_R - 1));
        int y1 = min(SCREEN_SZ - 1, (int)ceilf(ART_CY + ART_R + 1));
        int x0 = max(0, (int)floorf(ART_CX - ART_R - 1));
        int x1 = min(SCREEN_SZ - 1, (int)ceilf(ART_CX + ART_R + 1));
        const float invDiam = 1.0f / (ART_R * 2.0f);

        for (int y = y0; y <= y1; y++) {
            float dy = (float)y - ART_CY;
            uint16_t* row = &dst[y * SCREEN_SZ];
            for (int x = x0; x <= x1; x++) {
                float dx = (float)x - ART_CX;
                float dist = sqrtf(dx * dx + dy * dy);
                float cov = clampf(ART_R - dist + 0.5f, 0.0f, 1.0f);
                if (cov <= 0.0f) continue;

                // 2x2 super-sampled area downsample dari 240x240 -> 60x60 agar sangat tajam!
                float u = (dx + ART_R) * invDiam * (SCREEN_SZ - 4.0f);
                float v = (dy + ART_R) * invDiam * (SCREEN_SZ - 4.0f);
                int sx = clampf(u, 0.0f, (float)(SCREEN_SZ - 4));
                int sy = clampf(v, 0.0f, (float)(SCREEN_SZ - 4));
                float sr = 0, sg = 0, sb = 0;
                for (int ky = 0; ky < 4; ky += 2) {
                    const uint16_t* aRow = &artSrc[(sy + ky) * SCREEN_SZ];
                    for (int kx = 0; kx < 4; kx += 2) {
                        float rr, gg, bb;
                        rgb565ToFloat(aRow[sx + kx], rr, gg, bb);
                        sr += rr; sg += gg; sb += bb;
                    }
                }
                uint16_t artCol = wg::rgb(a8(sr * 0.25f), a8(sg * 0.25f), a8(sb * 0.25f));
                row[x] = (cov >= 0.99f) ? artCol : wg::blend(row[x], artCol, a8(cov * 255.0f));
            }
        }
    } else {
        // Fallback artistik (vinyl / not musik elegan dengan aura hangat + cyan) saat belum ada cover art
        wg::fillCircle(s, ART_CX, ART_CY, ART_R, wg::rgb(26, 36, 44), 255);
        wg::arc(s, ART_CX, ART_CY, 22.0f, 1.4f, 0.0f, 360.0f, wg::rgb(78, 214, 224), 70);
        wg::arc(s, ART_CX, ART_CY, 15.0f, 1.2f, 20.0f, 220.0f, wg::rgb(226, 198, 108), 115);
        // Ikon not musik anti-aliased di tengah piringan
        wg::fillCircle(s, ART_CX - 6.0f, ART_CY + 7.0f, 4.2f, COL_WHITE, 235);
        wg::fillCircle(s, ART_CX + 5.5f, ART_CY + 5.0f, 4.2f, COL_WHITE, 235);
        wg::fillRoundRect(s, ART_CX - 3.2f, ART_CY - 10.5f, 2.6f, 17.5f, 1.0f, COL_WHITE, 235);
        wg::fillRoundRect(s, ART_CX + 8.3f, ART_CY - 12.5f, 2.6f, 17.5f, 1.0f, COL_WHITE, 235);
        // Balok penghubung atas not
        wg::fillTriangle(s, ART_CX - 3.2f, ART_CY - 10.5f, ART_CX + 10.9f, ART_CY - 12.5f, ART_CX + 10.9f, ART_CY - 8.5f, COL_WHITE, 235);
        wg::fillTriangle(s, ART_CX - 3.2f, ART_CY - 10.5f, ART_CX + 10.9f, ART_CY - 8.5f,  ART_CX - 3.2f,  ART_CY - 6.5f, COL_WHITE, 235);
    }

    // Bingkai halus 1px sekeliling medallion album art
    wg::arc(s, ART_CX, ART_CY, ART_R - 0.3f, 1.1f, 0.0f, 360.0f, COL_WHITE, 82);
}

// ─── Ring Timer Halftone Statis di Bezel Luar (Persis Referensi, Tanpa Gerak!) ───
struct HalftoneDot {
    float    x;
    float    y;
    float    deg;
    uint16_t col;
    uint8_t  isMid; // 1 = baris tengah (titik lebih tegas), 0 = baris tepi halus
};

struct HalftoneRingLUT {
    static constexpr int PER_ROW = 180; // setiap 2 derajat -> rapat, presisi pola heksagonal halftone
    static constexpr int ROWS    = 3;
    static constexpr int COUNT   = PER_ROW * ROWS;
    HalftoneDot dots[COUNT];

    void rebuild(const RimPalette& pal) {
        static const float ROW_R[ROWS]   = { RIM_R - 2.6f, RIM_R, RIM_R + 2.6f };
        static const float ROW_OFF[ROWS] = { 0.0f, 1.0f, 0.0f }; // staggered seperti cetakan halftone!
        int idx = 0;
        for (int r = 0; r < ROWS; r++) {
            float radR = ROW_R[r];
            for (int i = 0; i < PER_ROW; i++) {
                float deg = (float)i * (360.0f / (float)PER_ROW) + ROW_OFF[r];
                if (deg >= 360.0f) deg -= 360.0f;
                float rad = deg * DEG2RAD;
                // Gradasi warna melingkar statis (hangat di atas/bawah, cyan-teal di kiri/kanan)
                float mixT = 0.5f - 0.5f * cosf(deg * 2.0f * DEG2RAD);
                uint16_t c = wg::blend(pal.colA, pal.colB, a8(mixT * 255.0f));
                if (r == 1) c = wg::blend(c, COL_WHITE, 38); // baris tengah sedikit lebih berkilau
                dots[idx].x     = CX + radR * sinf(rad);
                dots[idx].y     = CY - radR * cosf(rad);
                dots[idx].deg   = deg;
                dots[idx].col   = c;
                dots[idx].isMid = (r == 1) ? 1 : 0;
                idx++;
            }
        }
    }
};

// Plot titik halftone anti-aliased super cepat langsung ke frameBuf (NOL sqrtf!)
static inline void plotHalftoneDot(uint16_t* buf, float fx, float fy, uint16_t col, uint8_t alpha, bool bold) {
    int ix = (int)floorf(fx);
    int iy = (int)floorf(fy);
    if (ix < 1 || ix >= SCREEN_SZ - 2 || iy < 1 || iy >= SCREEN_SZ - 2) return;
    if (bold) {
        // Titik halftone 3x3 lembut memakai kuadrat jarak (bebas sqrtf -> 5x lebih cepat!)
        for (int dy = -1; dy <= 1; dy++) {
            uint16_t* row = &buf[(iy + dy) * SCREEN_SZ];
            float py = (float)(iy + dy) + 0.5f - fy;
            float py2 = py * py;
            for (int dx = -1; dx <= 1; dx++) {
                float px = (float)(ix + dx) + 0.5f - fx;
                float d2 = px * px + py2;
                if (d2 >= 1.3225f) continue; // 1.15^2
                float cov = 1.0f - d2 * (1.0f / 1.3225f);
                if (cov > 1.0f) cov = 1.0f;
                uint8_t a = (uint8_t)((float)alpha * cov);
                if (a > 6) row[ix + dx] = wg::blend(row[ix + dx], col, a);
            }
        }
    } else {
        // Titik halftone 2x2 halus (baris dalam & luar)
        float tx = fx - (float)ix;
        float ty = fy - (float)iy;
        uint8_t a00 = (uint8_t)((float)alpha * (1.0f - tx) * (1.0f - ty));
        uint8_t a10 = (uint8_t)((float)alpha * tx * (1.0f - ty));
        uint8_t a01 = (uint8_t)((float)alpha * (1.0f - tx) * ty);
        uint8_t a11 = (uint8_t)((float)alpha * tx * ty);
        uint16_t* r0 = &buf[iy * SCREEN_SZ + ix];
        uint16_t* r1 = &buf[(iy + 1) * SCREEN_SZ + ix];
        if (a00 > 6) r0[0] = wg::blend(r0[0], col, a00);
        if (a10 > 6) r0[1] = wg::blend(r0[1], col, a10);
        if (a01 > 6) r1[0] = wg::blend(r1[0], col, a01);
        if (a11 > 6) r1[1] = wg::blend(r1[1], col, a11);
    }
}

static void drawHalftoneProgressRing(uint16_t* buf, const HalftoneRingLUT& ring, float progress) {
    float sweepDeg = clampf(progress, 0.0f, 1.0f) * 360.0f;
    const uint16_t dimCol = wg::rgb(78, 86, 98);
    for (int i = 0; i < HalftoneRingLUT::COUNT; i++) {
        const HalftoneDot& d = ring.dots[i];
        if (d.deg <= sweepDeg && sweepDeg > 0.2f) {
            float tipFade = clampf((sweepDeg - d.deg) * 0.45f, 0.25f, 1.0f);
            uint8_t a = d.isMid ? a8(230.0f * tipFade) : a8(175.0f * tipFade);
            plotHalftoneDot(buf, d.x, d.y, d.col, a, d.isMid != 0);
        } else {
            // Track halftone sangat redup di sisa durasi lagu
            uint8_t a = d.isMid ? 44 : 26;
            plotHalftoneDot(buf, d.x, d.y, dimCol, a, false);
        }
    }
}

// ─── Opsi 2: Ring Timer Gelombang Beranimasi 60 FPS (Wave) ───
struct TrigLUT {
    static constexpr int N = 360;
    float sinT[N];
    float cosT[N];
    void init() {
        for (int i = 0; i < N; i++) {
            float rad = (float)i * DEG2RAD;
            sinT[i] = sinf(rad);
            cosT[i] = cosf(rad);
        }
    }
};

static void drawWaveProgressRing(uint16_t* buf, const TrigLUT& lut,
                                 float progress, float wavePhase,
                                 const RimPalette& pal) {
    wg::Surface s{ buf, SCREEN_SZ, SCREEN_SZ, 0 };
    wg::arc(s, CX, CY, RIM_R, 1.3f, 0.0f, 360.0f, COL_TRACK, 195);

    int maxDeg = (int)lroundf(clampf(progress, 0.0f, 1.0f) * 360.0f);
    if (maxDeg < 1) return;

    const int steps = maxDeg * 2;
    for (int i = 0; i <= steps; i++) {
        int dIdx = (i >> 1) % 360;
        float deg = (float)i * 0.5f;
        float sinA, cosA;
        if ((i & 1) == 0) {
            sinA = lut.sinT[dIdx];
            cosA = lut.cosT[dIdx];
        } else {
            int dNext = (dIdx + 1) % 360;
            sinA = (lut.sinT[dIdx] + lut.sinT[dNext]) * 0.5f;
            cosA = (lut.cosT[dIdx] + lut.cosT[dNext]) * 0.5f;
        }
        float mixT = 0.5f - 0.5f * cosf(deg * 2.0f * DEG2RAD);
        uint16_t cMain = wg::blend(pal.colA, pal.colB, a8(mixT * 255.0f));
        uint16_t cAlt  = wg::blend(cMain, COL_WHITE, 55);

        float endFade = 1.0f;
        if (i < 8) endFade = (float)i / 8.0f;
        else if (steps - i < 8 && maxDeg < 358) endFade = (float)(steps - i) / 8.0f;

        float amp = 2.35f * (0.35f + 0.65f * endFade);
        float off = sinf(deg * (42.0f * DEG2RAD) - wavePhase) * amp;
        float r1 = RIM_R + off;
        float r2 = RIM_R - off;

        plotHalftoneDot(buf, CX + r1 * sinA, CY - r1 * cosA, cAlt,  a8(225.0f * (0.4f + 0.6f * endFade)), false);
        plotHalftoneDot(buf, CX + r2 * sinA, CY - r2 * cosA, cMain, a8(170.0f * (0.4f + 0.6f * endFade)), false);
    }
}

// ─── SDF Primitives untuk Shape-Conforming Outline Glow (Glow Mengikuti Bentuk Ikon!) ───
static inline float dot2(float x, float y) { return x * x + y * y; }

static inline float sdCircle(float px, float py, float cx, float cy, float r) {
    float dx = px - cx, dy = py - cy;
    return sqrtf(dx * dx + dy * dy) - r;
}

static inline float sdRoundBox(float px, float py, float x, float y, float w, float h, float r) {
    float hx = w * 0.5f, hy = h * 0.5f;
    float qx = fabsf(px - (x + hx)) - (hx - r);
    float qy = fabsf(py - (y + hy)) - (hy - r);
    float ox = max(qx, 0.0f), oy = max(qy, 0.0f);
    return sqrtf(ox * ox + oy * oy) + min(max(qx, qy), 0.0f) - r;
}

static inline float sdTriangle(float px, float py,
                               float x0, float y0, float x1, float y1, float x2, float y2) {
    float e0x = x1 - x0, e0y = y1 - y0;
    float e1x = x2 - x1, e1y = y2 - y1;
    float e2x = x0 - x2, e2y = y0 - y2;
    float v0x = px - x0, v0y = py - y0;
    float v1x = px - x1, v1y = py - y1;
    float v2x = px - x2, v2y = py - y2;

    float t0 = clampf((v0x * e0x + v0y * e0y) / max(1e-5f, e0x * e0x + e0y * e0y), 0.0f, 1.0f);
    float t1 = clampf((v1x * e1x + v1y * e1y) / max(1e-5f, e1x * e1x + e1y * e1y), 0.0f, 1.0f);
    float t2 = clampf((v2x * e2x + v2y * e2y) / max(1e-5f, e2x * e2x + e2y * e2y), 0.0f, 1.0f);

    float pq0x = v0x - e0x * t0, pq0y = v0y - e0y * t0;
    float pq1x = v1x - e1x * t1, pq1y = v1y - e1y * t1;
    float pq2x = v2x - e2x * t2, pq2y = v2y - e2y * t2;

    float s = ((e0x * e2y - e0y * e2x) >= 0.0f) ? 1.0f : -1.0f;
    float dMin = min(dot2(pq0x, pq0y), min(dot2(pq1x, pq1y), dot2(pq2x, pq2y)));
    float sMin = min(s * (v0x * e0y - v0y * e0x),
                 min(s * (v1x * e1y - v1y * e1x),
                     s * (v2x * e2y - v2y * e2x)));
    return -sqrtf(dMin) * ((sMin >= 0.0f) ? 1.0f : -1.0f);
}

// ─── Background Kustom (Settings -> Music BG: gambar .bin/.qoi atau GIF animasi saat belum ada album art) ───
static void extractRimPaletteFromImg(const uint16_t* imgSrc, RimPalette& rimPal) {
    if (!imgSrc) {
        rimPal.colA = wg::rgb(226, 198, 108);
        rimPal.colB = wg::rgb(78, 214, 224);
        return;
    }
    float r1 = 0, g1 = 0, b1 = 0, c1 = 0;
    float r2 = 0, g2 = 0, b2 = 0, c2 = 0;
    for (int y = 44; y <= 96; y += 4) {
        const uint16_t* row = &imgSrc[y * SCREEN_SZ];
        for (int x = 44; x <= 104; x += 4) {
            float rr, gg, bb;
            rgb565ToFloat(row[x], rr, gg, bb);
            r1 += rr; g1 += gg; b1 += bb; c1 += 1.0f;
        }
    }
    for (int y = 136; y <= 188; y += 4) {
        const uint16_t* row = &imgSrc[y * SCREEN_SZ];
        for (int x = 136; x <= 196; x += 4) {
            float rr, gg, bb;
            rgb565ToFloat(row[x], rr, gg, bb);
            r2 += rr; g2 += gg; b2 += bb; c2 += 1.0f;
        }
    }
    if (c1 > 0.0f && c2 > 0.0f) {
        rimPal.colA = boostVibrant565(r1 / c1, g1 / c1, b1 / c1);
        rimPal.colB = boostVibrant565(r2 / c2, g2 / c2, b2 / c2);
    } else {
        rimPal.colA = wg::rgb(226, 198, 108);
        rimPal.colB = wg::rgb(78, 214, 224);
    }
}

// Pre-bake seluruh lapisan UI 2 (bezel, scrim tipis, dome kaca bawah, medallion kaca musik)
// menjadi 1 tabel Porter-Duff (ovCol, ovAlpha) sehingga komposisi tiap frame GIF hanya ~1.2 ms (60 FPS!).
static void bakeCustomStageOverlay(uint16_t* ovCol, uint8_t* ovAlpha, const RimPalette& rimPal) {
    float cAr, cAg, cAb, cBr, cBg, cBb;
    rgb565ToFloat(rimPal.colA, cAr, cAg, cAb);
    rgb565ToFloat(rimPal.colB, cBr, cBg, cBb);

    for (int y = 0; y < SCREEN_SZ; y++) {
        float sy  = (float)y - CY;
        float sy2 = sy * sy;
        float dyDome  = (float)y - DOME_CY;
        float dyDome2 = dyDome * dyDome;
        bool  inDomeY = (y >= 165);
        bool  inMedY  = (y >= 38 && y <= 110);

        // Scrim tipis di belakang jam atas & teks tengah agar teks selalu jelas tanpa merusak gambar/GIF
        float topScrim = 0.0f;
        if (y < 48) {
            float t = clampf(1.0f - fabsf((float)y - 26.0f) / 22.0f, 0.0f, 1.0f);
            topScrim = 0.24f * smoothstep(t);
        }
        float midScrim = 0.0f;
        if (y >= 106 && y <= 170) {
            float t = clampf(1.0f - fabsf((float)y - 138.0f) / 32.0f, 0.0f, 1.0f);
            midScrim = 0.30f * smoothstep(t);
        }

        uint16_t* rowCol = &ovCol[y * SCREEN_SZ];
        uint8_t*  rowA   = &ovAlpha[y * SCREEN_SZ];

        for (int x = 0; x < SCREEN_SZ; x++) {
            float sx    = (float)x - CX;
            float sDist = sqrtf(sx * sx + sy2);
            if (sDist >= STAGE_R + 1.2f) {
                rowCol[x] = COL_BEZEL;
                rowA[x]   = 255;
                continue;
            }

            // Akumulator Porter-Duff premultiplied (r, g, b) + sisa transparansi trans
            float r = 0.0f, g = 0.0f, b = 0.0f, trans = 1.0f;
            auto overRGB = [&](float cr, float cg, float cb, float a) {
                if (a <= 0.0005f) return;
                if (a > 1.0f) a = 1.0f;
                float inv = 1.0f - a;
                r = r * inv + cr * a;
                g = g * inv + cg * a;
                b = b * inv + cb * a;
                trans *= inv;
            };

            // 1. Vignette lembut + scrim baca teks
            float norm = sDist / STAGE_R;
            float darkBg = clampf(0.20f * (norm * norm) + topScrim + midScrim, 0.0f, 0.46f);
            overRGB(0.0f, 0.0f, 0.0f, darkBg);

            // 2. Garis bevel kaca tipis di tepi panggung dalam
            float bevelD = fabsf(sDist - (STAGE_R - 0.4f));
            if (bevelD < 1.1f) {
                overRGB(255.0f, 255.0f, 255.0f, (1.0f - bevelD / 1.1f) * (30.0f / 255.0f));
            }

            // 3. Dome kaca gelap melengkung di bagian bawah (identik 100% dengan bakeStageBackground)
            if (inDomeY && x >= 10 && x < SCREEN_SZ - 10) {
                float dxDome = (float)x - DOME_CX;
                float dDist  = sqrtf(dxDome * dxDome + dyDome2);
                float insideCov = clampf(DOME_R - dDist + 0.5f, 0.0f, 1.0f);
                if (insideCov > 0.0f) {
                    float depth = clampf((DOME_R - dDist) / 48.0f, 0.0f, 1.0f);
                    overRGB(10.0f, 12.0f, 16.0f, insideCov * (192.0f + 42.0f * depth) / 255.0f);

                    float rimDist = fabsf(dDist - (DOME_R - 0.7f));
                    if (rimDist < 1.2f) {
                        float rimCov = (1.0f - rimDist / 1.2f) * clampf((STAGE_R - 0.6f) - sDist, 0.0f, 1.0f);
                        overRGB(255.0f, 255.0f, 255.0f, rimCov * (62.0f / 255.0f));
                    }
                    if (insideCov > 0.8f && dDist < DOME_R - 2.0f) {
                        float angDeg = atan2f(dxDome, -dyDome) / DEG2RAD;
                        float sepMin = min(fabsf(angDeg - (-19.5f)), fabsf(angDeg - 19.5f));
                        if (sepMin < 0.95f) {
                            overRGB(255.0f, 255.0f, 255.0f, (1.0f - sepMin / 0.95f) * 0.16f);
                        }
                    }
                }
            }

            // 4. Medallion kaca buram + ikon not musik anti-aliased di atas tengah (cx=120, cy=73, r=30)
            if (inMedY && x >= 84 && x <= 156) {
                float px = (float)x + 0.5f;
                float py = (float)y + 0.5f;
                // Bayangan lembut di belakang medallion
                float dSh = sdCircle(px, py, ART_CX, ART_CY + 1.5f, ART_R + 2.2f);
                if (dSh < 0.8f) {
                    float shCov = clampf(0.5f - dSh, 0.0f, 1.0f);
                    overRGB(0.0f, 0.0f, 0.0f, shCov * (68.0f / 255.0f));
                }
                // Lingkaran kaca gelap semi-transparan agar background/GIF tetap tembus lembut
                float dDisc = sdCircle(px, py, ART_CX, ART_CY, ART_R);
                if (dDisc < 0.8f) {
                    float discCov = clampf(0.5f - dDisc, 0.0f, 1.0f);
                    overRGB(18.0f, 24.0f, 32.0f, discCov * (145.0f / 255.0f));

                    // Alur piringan aksen harmonis dengan warna background
                    float mdx = px - ART_CX, mdy = py - ART_CY;
                    float mDist = sqrtf(mdx * mdx + mdy * mdy);
                    float dArc1 = fabsf(mDist - 22.0f);
                    if (dArc1 < 1.1f) {
                        overRGB(cBr, cBg, cBb, (1.0f - dArc1 / 1.1f) * (88.0f / 255.0f));
                    }
                    float dArc2 = fabsf(mDist - 15.0f);
                    if (dArc2 < 1.0f) {
                        float ang = atan2f(mdx, -mdy) / DEG2RAD;
                        if (ang < 0.0f) ang += 360.0f;
                        if (ang >= 20.0f && ang <= 220.0f) {
                            overRGB(cAr, cAg, cAb, (1.0f - dArc2 / 1.0f) * (128.0f / 255.0f));
                        }
                    }

                    // Ikon not musik putih crisp (koordinat identik dengan fallback vinyl)
                    float dNote = sdCircle(px, py, ART_CX - 6.0f, ART_CY + 7.0f, 4.2f);
                    dNote = min(dNote, sdCircle(px, py, ART_CX + 5.5f, ART_CY + 5.0f, 4.2f));
                    dNote = min(dNote, sdRoundBox(px, py, ART_CX - 3.2f, ART_CY - 10.5f, 2.6f, 17.5f, 1.0f));
                    dNote = min(dNote, sdRoundBox(px, py, ART_CX + 8.3f, ART_CY - 12.5f, 2.6f, 17.5f, 1.0f));
                    dNote = min(dNote, sdTriangle(px, py, ART_CX - 3.2f, ART_CY - 10.5f, ART_CX + 10.9f, ART_CY - 12.5f, ART_CX + 10.9f, ART_CY - 8.5f));
                    dNote = min(dNote, sdTriangle(px, py, ART_CX - 3.2f, ART_CY - 10.5f, ART_CX + 10.9f, ART_CY - 8.5f,  ART_CX - 3.2f,  ART_CY - 6.5f));
                    float noteCov = clampf(0.5f - dNote, 0.0f, 1.0f);
                    if (noteCov > 0.0f) {
                        overRGB(255.0f, 255.0f, 255.0f, noteCov * (238.0f / 255.0f));
                    }
                }
                // Bingkai halus 1px sekeliling medallion
                float dRing = fabsf(sqrtf((px - ART_CX) * (px - ART_CX) + (py - ART_CY) * (py - ART_CY)) - (ART_R - 0.3f));
                if (dRing < 1.1f) {
                    overRGB(255.0f, 255.0f, 255.0f, (1.0f - dRing / 1.1f) * (82.0f / 255.0f));
                }
            }

            // 5. Feathering tepi luar panggung menyatu rapat ke COL_BEZEL (0 px gap!)
            if (sDist > STAGE_R - 1.0f) {
                float edge = clampf((sDist - (STAGE_R - 1.0f)) / 2.2f, 0.0f, 1.0f);
                overRGB(6.0f, 7.0f, 10.0f, edge);
            }

            float A = 1.0f - trans;
            if (A <= 0.002f) {
                rowA[x]   = 0;
                rowCol[x] = 0;
            } else {
                rowA[x]   = a8(A * 255.0f);
                rowCol[x] = wg::rgb(a8(r / A), a8(g / A), a8(b / A));
            }
        }
    }
}

static inline void compositeCustomStage(uint16_t* dst, const uint16_t* bgSrc,
                                        const uint16_t* ovCol, const uint8_t* ovAlpha) {
    constexpr int N = SCREEN_SZ * SCREEN_SZ;
    for (int i = 0; i < N; i++) {
        uint8_t a = ovAlpha[i];
        if (a == 255)      dst[i] = ovCol[i];
        else if (a == 0)   dst[i] = bgSrc[i];
        else               dst[i] = wg::blend(bgSrc[i], ovCol[i], a);
    }
}

// Render glow neon yang memeluk tepat kontur bentuk ikon + isi anti-aliased dari SDF yang sama!
static inline void shadeSdfIcon(uint16_t* dstPx, float d,
                                uint16_t fillCol, uint8_t fillAlpha,
                                uint16_t glowCol, float glowStrength) {
    if (glowStrength > 0.01f && d > -0.6f && d < 6.8f) {
        float distOut = max(0.0f, d);
        float bloom = expf(-distOut * 0.54f);
        float rim   = clampf(1.0f - distOut / 1.8f, 0.0f, 1.0f);
        float intensity = clampf((bloom * 0.72f + rim * 0.44f) * glowStrength, 0.0f, 1.0f);
        uint8_t ga = a8(intensity * 235.0f);
        if (ga > 4) {
            uint16_t gc = (rim > 0.25f) ? wg::blend(glowCol, COL_WHITE, a8(rim * 165.0f)) : glowCol;
            *dstPx = wg::blend(*dstPx, gc, ga);
        }
    }
    float cov = clampf(0.5f - d, 0.0f, 1.0f);
    if (cov > 0.0f) {
        uint8_t fa = a8((float)fillAlpha * cov);
        if (fa > 0) *dstPx = wg::blend(*dstPx, fillCol, fa);
    }
}

// ─── Ikon Anti-Aliased dengan Shape-Conforming Glow (Lyrics Kiri, Prev ◀◀, Play/Pause, Next ▶▶) ───
static void drawLyricsIcon(wg::Surface& s, float cx, float cy, bool active, float glow, uint16_t accentCol) {
    float effGlow = max(glow, active ? 0.62f : 0.0f);
    uint16_t glowCol = active ? accentCol : wg::blend(accentCol, COL_WHITE, 130);
    uint16_t icCol   = active ? COL_WHITE : wg::rgb(235, 240, 244);
    uint16_t noteCol = active ? accentCol : icCol;
    uint8_t  icA     = active ? 255 : a8(205.0f + 50.0f * clampf(glow, 0.0f, 1.0f));

    float pad = (effGlow > 0.01f) ? 7.5f : 1.5f;
    int x0 = max(0, (int)floorf(cx - 7.5f - pad));
    int x1 = min((int)s.w - 1, (int)ceilf(cx + 8.5f + pad));
    int y0 = max(0, (int)floorf(cy - 6.0f - pad));
    int y1 = min((int)s.h - 1, (int)ceilf(cy + 7.0f + pad));

    for (int y = y0; y <= y1; y++) {
        float py = (float)y + 0.5f;
        uint16_t* row = &s.buf[y * s.w];
        for (int x = x0; x <= x1; x++) {
            float px = (float)x + 0.5f;
            // 3 garis lirik (rata kiri)
            float dLines = sdRoundBox(px, py, cx - 6.5f, cy - 5.2f, 12.5f, 1.9f, 0.9f);
            dLines = min(dLines, sdRoundBox(px, py, cx - 6.5f, cy - 1.1f, 10.5f, 1.9f, 0.9f));
            dLines = min(dLines, sdRoundBox(px, py, cx - 6.5f, cy + 3.0f,  6.5f, 1.9f, 0.9f));

            // Mini note musik di pojok kanan bawah
            float dNote = sdCircle(px, py, cx + 3.8f, cy + 4.4f, 2.0f);
            dNote = min(dNote, sdRoundBox(px, py, cx + 5.0f, cy - 0.5f, 1.5f, 5.0f, 0.6f));
            dNote = min(dNote, sdRoundBox(px, py, cx + 5.0f, cy - 0.8f, 3.2f, 1.5f, 0.6f));

            float dAll = min(dLines, dNote);
            uint16_t fillC = (dNote < dLines) ? noteCol : icCol;
            shadeSdfIcon(&row[x], dAll, fillC, icA, glowCol, effGlow);
        }
    }
}

static void drawPrevNextIcon(wg::Surface& s, float cx, float cy, bool isNext, float scale, float glow, uint16_t glowCol) {
    float dir = isNext ? 1.0f : -1.0f;
    float w = 5.4f * scale;
    float h = 4.8f * scale;
    uint8_t a = a8(220.0f + 35.0f * clampf(glow, 0.0f, 1.0f));

    float x1 = cx - dir * 2.8f * scale;
    float x2 = cx + dir * 2.8f * scale;
    float t1a_x = x1 + dir * w * 0.55f, t1b_x = x1 - dir * w * 0.45f;
    float t2a_x = x2 + dir * w * 0.55f, t2b_x = x2 - dir * w * 0.45f;

    // Jalur cepat tanpa SDF saat tombol tidak difokus (visual 100% identik, 3x lebih ringan!)
    if (glow <= 0.01f) {
        wg::fillTriangle(s, t1a_x, cy, t1b_x, cy - h, t1b_x, cy + h, COL_WHITE, a);
        wg::fillTriangle(s, t2a_x, cy, t2b_x, cy - h, t2b_x, cy + h, COL_WHITE, a);
        return;
    }

    float pad = 7.5f;
    int bx0 = max(0, (int)floorf(cx - 7.5f * scale - pad));
    int bx1 = min((int)s.w - 1, (int)ceilf(cx + 7.5f * scale + pad));
    int by0 = max(0, (int)floorf(cy - h - pad));
    int by1 = min((int)s.h - 1, (int)ceilf(cy + h + pad));

    for (int y = by0; y <= by1; y++) {
        float py = (float)y + 0.5f;
        uint16_t* row = &s.buf[y * s.w];
        for (int x = bx0; x <= bx1; x++) {
            float px = (float)x + 0.5f;
            // Glow memeluk persis kedua segitiga ◀◀ atau ▶▶
            float d1 = sdTriangle(px, py, t1a_x, cy, t1b_x, cy - h, t1b_x, cy + h);
            float d2 = sdTriangle(px, py, t2a_x, cy, t2b_x, cy - h, t2b_x, cy + h);
            shadeSdfIcon(&row[x], min(d1, d2), COL_WHITE, a, glowCol, glow);
        }
    }
}

static void drawCenterPlayPause(wg::Surface& s, float cx, float cy, bool playing, float scale, float glow, uint16_t glowCol) {
    if (glow <= 0.01f) {
        if (playing) {
            float h = 15.0f * scale, w = 4.4f * scale, gap = 4.4f * scale;
            wg::fillRoundRect(s, cx - gap * 0.5f - w, cy - h * 0.5f, w, h, 1.4f, COL_WHITE, 255);
            wg::fillRoundRect(s, cx + gap * 0.5f,     cy - h * 0.5f, w, h, 1.4f, COL_WHITE, 255);
        } else {
            float h = 16.5f * scale, w = 14.0f * scale;
            wg::fillTriangle(s, cx - w * 0.34f, cy - h * 0.5f, cx - w * 0.34f, cy + h * 0.5f, cx + w * 0.66f, cy, COL_WHITE, 255);
        }
        return;
    }

    float pad = 8.0f;
    if (playing) {
        float h = 15.0f * scale;
        float w = 4.4f * scale;
        float gap = 4.4f * scale;
        float lx = cx - gap * 0.5f - w;
        float rx = cx + gap * 0.5f;
        float topY = cy - h * 0.5f;

        int bx0 = max(0, (int)floorf(lx - pad));
        int bx1 = min((int)s.w - 1, (int)ceilf(rx + w + pad));
        int by0 = max(0, (int)floorf(topY - pad));
        int by1 = min((int)s.h - 1, (int)ceilf(topY + h + pad));

        for (int y = by0; y <= by1; y++) {
            float py = (float)y + 0.5f;
            uint16_t* row = &s.buf[y * s.w];
            for (int x = bx0; x <= bx1; x++) {
                float px = (float)x + 0.5f;
                // Glow memeluk persis kedua batang ❚❚
                float d1 = sdRoundBox(px, py, lx, topY, w, h, 1.4f);
                float d2 = sdRoundBox(px, py, rx, topY, w, h, 1.4f);
                shadeSdfIcon(&row[x], min(d1, d2), COL_WHITE, 255, glowCol, glow);
            }
        }
    } else {
        float h = 16.5f * scale;
        float w = 14.0f * scale;
        float xL = cx - w * 0.34f;
        float xR = cx + w * 0.66f;
        float yT = cy - h * 0.5f;
        float yB = cy + h * 0.5f;

        int bx0 = max(0, (int)floorf(xL - pad));
        int bx1 = min((int)s.w - 1, (int)ceilf(xR + pad));
        int by0 = max(0, (int)floorf(yT - pad));
        int by1 = min((int)s.h - 1, (int)ceilf(yB + pad));

        for (int y = by0; y <= by1; y++) {
            float py = (float)y + 0.5f;
            uint16_t* row = &s.buf[y * s.w];
            for (int x = bx0; x <= bx1; x++) {
                float px = (float)x + 0.5f;
                // Glow memeluk persis segitiga ▶
                float d = sdTriangle(px, py, xL, yT, xL, yB, xR, cy);
                shadeSdfIcon(&row[x], d, COL_WHITE, 255, glowCol, glow);
            }
        }
    }
}

// ─── Marquee Halus 60 FPS untuk Judul / Artis Panjang ───
struct MarqueeState {
    char text[128];
    const wg::Font* font;
    float width;
    bool scrolls;
    uint32_t startMs;
};

static bool hasNonAscii(const char* s) {
    while (*s) if ((uint8_t)*s++ >= 0x80) return true;
    return false;
}

static const char* safeText(const char* s) {
    return (wg::unicodeReady() || !hasNonAscii(s)) ? s : "Salin font .ttf ke /fonts";
}

static void setupMarquee(MarqueeState& m, const char* txt, const wg::Font* f, float maxW, uint32_t nowMs) {
    strncpy(m.text, txt, sizeof(m.text) - 1);
    m.text[sizeof(m.text) - 1] = 0;
    m.font = f;
    m.width = wg::textWidth(*f, m.text);
    m.scrolls = (m.width > maxW);
    m.startMs = nowMs;
}

static void drawMarqueeLine(wg::Surface& s, const MarqueeState& m, float baselineY,
                            uint16_t color, uint8_t alpha, uint8_t shadowA,
                            uint32_t nowMs) {
    if (alpha < 3 || m.text[0] == 0) return;
    if (!m.scrolls) {
        // Pakai m.width yang sudah di-cache -> NOL textWidth() berulang di 60 FPS!
        wg::text(s, *m.font, m.text, CX - m.width * 0.5f, baselineY, color, alpha, nullptr, shadowA);
        return;
    }
    constexpr float GAP = 34.0f;
    constexpr float SPEED = 0.028f; // 28 px/detik halus
    constexpr uint32_t PAUSE_MS = 1400;
    float loopW = m.width + GAP;
    uint32_t cycle = PAUSE_MS + (uint32_t)(loopW / SPEED);
    uint32_t t = (nowMs - m.startMs) % cycle;
    float off = (t < PAUSE_MS) ? 0.0f : (float)(t - PAUSE_MS) * SPEED;

    wg::TextClip clip = { TEXT_CLIP_X0, TEXT_CLIP_X1, (int16_t)(baselineY - 18), (int16_t)(baselineY + 8), 10 };
    float x = (float)TEXT_CLIP_X0 + 4.0f - off;
    wg::textSubpixel(s, *m.font, m.text, x, baselineY, color, alpha, &clip, shadowA);
    wg::textSubpixel(s, *m.font, m.text, x + loopW, baselineY, color, alpha, &clip, shadowA);
}

// ─── Engine Tata Letak Lirik Rapi & Seimbang (1–3 Baris, Support Latin + CJK + Word Sync) ───
static constexpr int MAX_WORD_SPANS = 36;
struct WordSpan {
    uint8_t  lineIdx;
    int16_t  x0;       // pixel x awal span pada layar
    int16_t  x1;       // pixel x akhir span pada layar
    uint32_t startMs;  // ms relatif dari awal baris
    uint32_t durMs;    // durasi kata/suku kata dalam ms
};

struct NeatLyrics {
    char lines[3][128];
    float baseY[3];
    float lineW[3]; // lebar precomputed agar NOL textWidth()/SD read di dalam loop 60 FPS!
    uint16_t lineByteStart[3];
    uint16_t lineByteEnd[3];
    uint8_t count;
    bool dimmed;
    bool hasWordSync;
    uint8_t wordCount;
    WordSpan words[MAX_WORD_SPANS];
    uint32_t totalDurMs;
    const wg::Font* font;
};

static uint16_t lyricHash16(const char* s) {
    uint32_t h = 0x811C9DC5u;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 0x01000193u;
    }
    return (uint16_t)((h >> 16) ^ (h & 0xFFFFu));
}

static bool isCjkBreakable(uint32_t cp) {
    return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFF00 && cp <= 0xFFEF);
}

// Bersihkan spasi berlebih / tab / newline agar perataan center selalu presisi
static void sanitizeLyric(const char* src, char* dst, int dstSz) {
    int out = 0;
    bool prevSpace = true; // lewati spasi di awal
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
    while (out > 0 && dst[out - 1] == ' ') out--; // buang spasi di akhir
    dst[out] = 0;
}

static bool nextToken(const char*& p, char* out, int outSz, bool& spaceBefore) {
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
    int n = min((int)(p - start), outSz - 1);
    n = wg::utf8Clip(start, n);
    memcpy(out, start, n);
    out[n] = 0;
    return true;
}

static void clipLineWithEllipsis(char* line, const wg::Font& font, float maxW) {
    if (wg::textWidth(font, line) <= maxW) return;
    int len = strlen(line);
    char tmp[136];
    do {
        len = wg::utf8Clip(line, len - 1);
        while (len > 0 && line[len - 1] == ' ') len--;
        snprintf(tmp, sizeof(tmp), "%.*s...", len, line);
    } while (len > 0 && wg::textWidth(font, tmp) > maxW);
    int n = wg::utf8Clip(tmp, 127);
    memcpy(line, tmp, n);
    line[n] = 0;
}

static bool wrapLines(const char* txt, const wg::Font& font, float maxW,
                      int maxLines, const float* bases, NeatLyrics& out, bool forceEllipsis) {
    out.count = 0;
    out.font = &font;
    out.dimmed = false;
    out.hasWordSync = false;
    out.wordCount = 0;
    out.totalDurMs = 0;

    char line[128] = "";
    char tok[128];
    char cand[256];
    int li = 0;
    bool sp = false;
    const char* p = txt;
    int lineByteStart = 0;
    int lineByteEnd = 0;

    while (true) {
        const char* q = p;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        int tokStart = (int)(q - txt);
        if (!nextToken(p, tok, sizeof(tok), sp)) break;
        int tokEnd = (int)(p - txt);

        snprintf(cand, sizeof(cand), "%s%s%s", line, (line[0] && sp) ? " " : "", tok);
        if (line[0] == 0 || wg::textWidth(font, cand) <= maxW) {
            if (line[0] == 0) lineByteStart = tokStart;
            lineByteEnd = tokEnd;
            int n = wg::utf8Clip(cand, 127);
            memcpy(line, cand, n);
            line[n] = 0;
        } else {
            strcpy(out.lines[li], line);
            out.baseY[li] = bases[li];
            out.lineByteStart[li] = (uint16_t)lineByteStart;
            out.lineByteEnd[li] = (uint16_t)lineByteEnd;
            li++;
            if (li >= maxLines) {
                if (!forceEllipsis) return false;
                char* last = out.lines[maxLines - 1];
                int len = strlen(last);
                char tmp[136];
                do {
                    snprintf(tmp, sizeof(tmp), "%.*s...", len, last);
                    len = wg::utf8Clip(last, len - 1);
                } while (len > 0 && wg::textWidth(font, tmp) > maxW);
                int n = wg::utf8Clip(tmp, 127);
                memcpy(last, tmp, n);
                last[n] = 0;
                out.count = maxLines;
                return true;
            }
            strcpy(line, tok);
            lineByteStart = tokStart;
            lineByteEnd = tokEnd;
        }
    }
    if (line[0]) {
        strcpy(out.lines[li], line);
        out.baseY[li] = bases[li];
        out.lineByteStart[li] = (uint16_t)lineByteStart;
        out.lineByteEnd[li] = (uint16_t)lineByteEnd;
        li++;
    }
    out.count = li;
    for (int i = 0; i < out.count; i++) {
        clipLineWithEllipsis(out.lines[i], font, maxW);
    }
    return true;
}

// Coba pecah 2 baris secara SEIMBANG (hindari 1 kata yatim di baris kedua!)
static bool tryBalanced2Lines(const char* txt, const wg::Font& font, float maxW,
                              const float bases[2], NeatLyrics& out) {
    // Kumpulkan semua posisi break yang valid
    int breaks[48];
    int nBreaks = 0;
    const char* p = txt;
    bool first = true;
    while (*p && nBreaks < 48) {
        if (*p == ' ') {
            if (!first) breaks[nBreaks++] = (int)(p - txt);
            while (*p == ' ') p++;
            continue;
        }
        const char* prev = p;
        uint32_t cp = wg::utf8Next(p);
        if (!first && isCjkBreakable(cp)) {
            breaks[nBreaks++] = (int)(prev - txt);
        }
        first = false;
    }

    int bestIdx = -1;
    float bestScore = 1e9f;
    char l1[128], l2[128];

    for (int i = 0; i < nBreaks; i++) {
        int b = breaks[i];
        int n1 = wg::utf8Clip(txt, min(b, 127));
        memcpy(l1, txt, n1);
        l1[n1] = 0;
        const char* s2 = txt + b;
        while (*s2 == ' ') s2++;
        if (!*s2) continue;
        int n2 = wg::utf8Clip(s2, 127);
        memcpy(l2, s2, n2);
        l2[n2] = 0;

        float w1 = wg::textWidth(font, l1);
        float w2 = wg::textWidth(font, l2);
        if (w1 <= maxW && w2 <= maxW) {
            float score = max(w1, w2) + fabsf(w1 - w2) * 0.45f;
            if (score < bestScore) {
                bestScore = score;
                bestIdx = i;
            }
        }
    }

    if (bestIdx < 0) return false;
    int b = breaks[bestIdx];
    int n1 = wg::utf8Clip(txt, min(b, 127));
    memcpy(out.lines[0], txt, n1);
    out.lines[0][n1] = 0;
    const char* s2 = txt + b;
    while (*s2 == ' ') s2++;
    int n2 = wg::utf8Clip(s2, 127);
    memcpy(out.lines[1], s2, n2);
    out.lines[1][n2] = 0;
    out.baseY[0] = bases[0];
    out.baseY[1] = bases[1];
    out.lineByteStart[0] = 0;
    out.lineByteEnd[0]   = (uint16_t)n1;
    out.lineByteStart[1] = (uint16_t)(s2 - txt);
    out.lineByteEnd[1]   = (uint16_t)((s2 - txt) + n2);
    out.count = 2;
    out.font = &font;
    out.dimmed = false;
    out.hasWordSync = false;
    out.wordCount = 0;
    out.totalDurMs = 0;
    return true;
}

static void cacheLyricWidths(NeatLyrics& L) {
    for (int i = 0; i < L.count; i++) {
        L.lineW[i] = wg::textWidth(*L.font, L.lines[i]);
    }
}

static bool isLatinWordByte(uint8_t b) {
    return (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') ||
           (b >= '0' && b <= '9') || b == '\'' || b == '-';
}

// Pasang timing kata-per-kata ke NeatLyrics yang sudah di-layout.
// Return: 1 = hash cocok & word-sync aktif, 0 = payload kosong (clear), -1 = hash beda (paket baris lain)
static int applyWordTimings(const char* cleanTxt, const char* payload, NeatLyrics& L, int32_t& outElapsedMs) {
    if (!payload || payload[0] == 0) {
        L.hasWordSync = false;
        L.wordCount = 0;
        L.totalDurMs = 0;
        return 0;
    }
    if (L.dimmed || L.count == 0 || !cleanTxt || cleanTxt[0] == 0) return -1;
    if (strcmp(safeText(cleanTxt), cleanTxt) != 0) return -1;

    unsigned int ver = 0, hashHex = 0;
    long elapsed = 0;
    int consumed = 0;
    if (sscanf(payload, "%u|%x|%ld|%n", &ver, &hashHex, &elapsed, &consumed) < 3 || ver != 1 || consumed <= 0) {
        return -1;
    }
    if ((uint16_t)hashHex != lyricHash16(cleanTxt)) return -1;

    L.wordCount = 0;
    L.totalDurMs = 0;
    const char* p = payload + consumed;
    char pref[128], tok[128];
    int prevCe = -1;
    int prevLine = -1;

    while (*p && L.wordCount < MAX_WORD_SPANS) {
        unsigned int sb = 0, eb = 0;
        unsigned long relStart = 0, dur = 0;
        int n = 0;
        if (sscanf(p, "%u,%u,%lu,%lu%n", &sb, &eb, &relStart, &dur, &n) < 4 || n <= 0) break;
        p += n;
        if (*p == ';') p++;
        if (eb <= sb) continue;
        if (dur < 40) dur = 40;

        for (int li = 0; li < L.count && L.wordCount < MAX_WORD_SPANS; li++) {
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

            float lineX = CX - L.lineW[li] * 0.5f;
            float x1f = lineX + wg::textWidth(*L.font, pref);
            float x0f = (locS == 0) ? lineX : (x1f - wg::textWidth(*L.font, tok));

            // Gabungkan sub-suku kata Latin yang menempel tanpa spasi (mis. "e" + "nough" -> "enough")
            // agar tiap kata naik utuh dari bawah ke atas secara rapi!
            bool mergePrev = (L.wordCount > 0 && prevLine == li && cs == prevCe && cs > 0 &&
                              isLatinWordByte((uint8_t)cleanTxt[cs - 1]) &&
                              isLatinWordByte((uint8_t)cleanTxt[cs]));
            if (mergePrev) {
                WordSpan& prev = L.words[L.wordCount - 1];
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

            WordSpan& ws = L.words[L.wordCount++];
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

static void buildNeatLyrics(const char* raw, char* outClean, int outCleanSz, NeatLyrics& out) {
    out.count = 0;
    out.dimmed = false;
    out.hasWordSync = false;
    out.wordCount = 0;
    out.totalDurMs = 0;
    out.font = &FONT_LYRIC;

    sanitizeLyric(raw ? raw : "", outClean, outCleanSz);

    const char* status = nullptr;
    if (outClean[0] == 0) status = "Menunggu lirik...";
    else if (strcmp(outClean, "...") == 0) status = "Mencari lirik...";
    else if (strcmp(outClean, "Lyric Not Found") == 0 || strcmp(outClean, "No lyrics") == 0) status = "Lirik tidak tersedia";
    else if (strncmp(outClean, "No Internet", 11) == 0) status = "Tidak ada internet";

    if (status) {
        out.count = 1;
        out.dimmed = true;
        out.font = &FONT_NOTE;
        strncpy(out.lines[0], status, 127);
        out.lines[0][127] = 0;
        out.baseY[0] = 132.5f;
        out.lineByteStart[0] = 0;
        out.lineByteEnd[0] = (uint16_t)strlen(out.lines[0]);
        cacheLyricWidths(out);
        return;
    }

    const char* txt = safeText(outClean);
    const float maxW = TEXT_MAX_W;

    // Gunakan SATU ukuran font konsisten (FONT_LYRIC) agar ukuran tidak berubah-ubah & selalu center!
    // 1. Coba 1 baris rapi
    if (wg::textWidth(FONT_LYRIC, txt) <= maxW) {
        out.count = 1;
        out.font = &FONT_LYRIC;
        strncpy(out.lines[0], txt, 127);
        out.lines[0][127] = 0;
        out.baseY[0] = 132.5f;
        out.lineByteStart[0] = 0;
        out.lineByteEnd[0] = (uint16_t)strlen(out.lines[0]);
        cacheLyricWidths(out);
        return;
    }

    // 2. Coba 2 baris SEIMBANG (50/50 agar rapi & center sempurna)
    static const float b2[2] = { 124.5f, 139.5f };
    if (tryBalanced2Lines(txt, FONT_LYRIC, maxW, b2, out)) { cacheLyricWidths(out); return; }

    // 3. Fallback 2 baris wrap standar
    if (wrapLines(txt, FONT_LYRIC, maxW, 2, b2, out, false)) { cacheLyricWidths(out); return; }

    // 4. 3 baris rapi dengan font yang sama (tetap konsisten & terpusat vertikal)
    static const float b3[3] = { 118.5f, 132.0f, 145.5f };
    wrapLines(txt, FONT_LYRIC, maxW, 3, b3, out, true);
    cacheLyricWidths(out);
}

static void drawNeatLyrics(wg::Surface& s, const NeatLyrics& L, float dy, float alpha, float elapsedMs) {
    if (L.count == 0 || alpha <= 0.01f) return;
    if (!L.hasWordSync || L.wordCount == 0) {
        wg::TextClip clip = { TEXT_CLIP_X0 - 4, TEXT_CLIP_X1 + 4, LYRIC_CLIP_Y0, LYRIC_CLIP_Y1, 0 };
        uint8_t a  = a8(alpha * (L.dimmed ? 185.0f : 255.0f));
        uint8_t sh = a8((float)a * 0.45f);
        for (int i = 0; i < L.count; i++) {
            wg::textSubpixel(s, *L.font, L.lines[i], CX - L.lineW[i] * 0.5f, L.baseY[i] + dy, COL_WHITE, a, &clip, sh);
        }
        return;
    }

    // Mode Word-by-Word Kinetic Pop-Up: setiap kata muncul naik halus dari bawah ke atas tepat sesuai vokal!
    const int16_t xMin = TEXT_CLIP_X0 - 4;
    const int16_t xMax = TEXT_CLIP_X1 + 4;
    for (int i = 0; i < L.count; i++) {
        float lineX = CX - L.lineW[i] * 0.5f;
        float baseY = L.baseY[i] + dy;

        int firstK = -1, lastK = -1;
        for (int k = 0; k < L.wordCount; k++) {
            if (L.words[k].lineIdx == i) {
                if (firstK < 0) firstK = k;
                lastK = k;
            }
        }

        if (firstK < 0) {
            if (elapsedMs >= (float)L.totalDurMs) {
                wg::TextClip clip = { xMin, xMax, LYRIC_CLIP_Y0, LYRIC_CLIP_Y1, 0 };
                uint8_t a  = a8(alpha * 255.0f);
                uint8_t sh = a8((float)a * 0.45f);
                wg::textSubpixel(s, *L.font, L.lines[i], lineX, baseY, COL_WHITE, a, &clip, sh);
            }
            continue;
        }

        // Batas lantai vertikal per baris agar kata muncul lembut dari bawah tanpa menabrak baris lain
        int16_t lineY0 = (int16_t)max((int)LYRIC_CLIP_Y0, (int)floorf(baseY - 15.0f));
        int16_t lineY1 = (int16_t)min((int)LYRIC_CLIP_Y1, (int)ceilf(baseY + 5.5f));
        if (lineY1 <= lineY0) continue;

        // Gabungkan kata-kata yang sudah selesai naik (p >= 1.0) dalam 1 blit cepat!
        int16_t settledX0 = 0, settledX1 = 0;
        bool hasSettled = false;
        auto flushSettled = [&]() {
            if (!hasSettled || settledX1 <= settledX0) { hasSettled = false; return; }
            wg::TextClip clip = { settledX0, settledX1, lineY0, lineY1, 0 };
            uint8_t a  = a8(alpha * 255.0f);
            uint8_t sh = a8((float)a * 0.45f);
            wg::textSubpixel(s, *L.font, L.lines[i], lineX, baseY, COL_WHITE, a, &clip, sh);
            hasSettled = false;
        };

        for (int k = firstK; k <= lastK; k++) {
            const WordSpan& w = L.words[k];
            // Mulai glide naik ~55ms lebih awal agar terasa lembut & tetap pas di ketukan vokal
            float startRise = (float)w.startMs - 55.0f;
            if (elapsedMs < startRise) {
                flushSettled();
                continue; // kata belum waktunya -> sembunyi penuh (tanpa bayangan redup!)
            }

            int16_t cx0 = (k == firstK) ? xMin : (int16_t)(((int)L.words[k - 1].x1 + (int)w.x0) / 2);
            int16_t cx1 = (k == lastK)  ? xMax : (int16_t)(((int)w.x1 + (int)L.words[k + 1].x0) / 2);
            cx0 = (int16_t)constrain((int)cx0, (int)xMin, (int)xMax);
            cx1 = (int16_t)constrain((int)cx1, (int)cx0,  (int)xMax);
            if (cx1 <= cx0) continue;

            float animDur = clampf((float)w.durMs * 1.15f, 320.0f, 440.0f);
            float p = clampf((elapsedMs - startRise) / animDur, 0.0f, 1.0f);

            if (p >= 1.0f) {
                if (!hasSettled) {
                    settledX0 = cx0;
                    settledX1 = cx1;
                    hasSettled = true;
                } else {
                    settledX1 = cx1;
                }
            } else {
                flushSettled();
                float u = 1.0f - p;
                float e = 1.0f - u * u * u; // ease-out cubic lembut
                float wDy = 10.0f * (1.0f - e); // meluncur halus 10 px dari bawah ke baseline
                float aCurve = smoothstep(clampf(p * 1.18f, 0.0f, 1.0f));
                uint8_t a  = a8(alpha * aCurve * 255.0f);
                uint8_t sh = a8((float)a * 0.45f);
                wg::TextClip clip = { cx0, cx1, lineY0, lineY1, 0 };
                wg::textSubpixel(s, *L.font, L.lines[i], lineX, baseY + wDy, COL_WHITE, a, &clip, sh);
            }
        }
        flushSettled();
    }
}

// Simpan semua struct besar di heap/PSRAM agar pemakaian stack loopTask tetap sangat kecil (< 1 KB)!
struct ProtoMusicState {
    HalftoneRingLUT ring;
    TrigLUT lut;
    SpotifyRemoteClass::TrackSnapshot snap;
    char cachedTitle[128];
    char cachedArtist[128];
    char cachedLyric[128];
    char cachedLyricClean[128];
    uint32_t seenWordsVer;
    float wordClockMs;
    MarqueeState mTitle;
    MarqueeState mArtist;
    NeatLyrics lyrCur;
    NeatLyrics lyrOld;
};

} // namespace

// ─── Preferensi NVS untuk Music UI (1/2) & Ring Timer (Halftone/Wave) ───
static bool    sMusicUiLoaded   = false;
static uint8_t sMusicUiStyle    = 2; // 1 = Classic, 2 = New Watch UI
static bool    sMusicRingLoaded = false;
static uint8_t sMusicRingStyle  = 0; // 0 = Halftone, 1 = Wave (animasi 60 FPS)

uint8_t getMusicUiStyle() {
    if (!sMusicUiLoaded) {
        Preferences prefs;
        prefs.begin("sys", true);
        uint8_t v = prefs.getUChar("music_ui", 2);
        prefs.end();
        sMusicUiStyle = (v == 1) ? 1 : 2;
        sMusicUiLoaded = true;
    }
    return sMusicUiStyle;
}

void setMusicUiStyle(uint8_t style) {
    sMusicUiStyle = (style == 1) ? 1 : 2;
    sMusicUiLoaded = true;
    Preferences prefs;
    prefs.begin("sys", false);
    prefs.putUChar("music_ui", sMusicUiStyle);
    prefs.end();
}

uint8_t getMusicRingStyle() {
    if (!sMusicRingLoaded) {
        Preferences prefs;
        prefs.begin("sys", true);
        uint8_t v = prefs.getUChar("music_ring", 0);
        prefs.end();
        sMusicRingStyle = (v == 1) ? 1 : 0;
        sMusicRingLoaded = true;
    }
    return sMusicRingStyle;
}

void setMusicRingStyle(uint8_t style) {
    sMusicRingStyle = (style == 1) ? 1 : 0;
    sMusicRingLoaded = true;
    Preferences prefs;
    prefs.begin("sys", false);
    prefs.putUChar("music_ring", sMusicRingStyle);
    prefs.end();
}

void runProtoMusic() {
    uint16_t* frameBuf   = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    uint16_t* stageBuf   = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    uint16_t* stageOld   = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
    uint16_t* stripSram  = sProtoMusicDmaStrip; // 100% guaranteed internal DMA SRAM (anti-fragmentasi!)
    ProtoMusicState* st  = (ProtoMusicState*)ps_malloc(sizeof(ProtoMusicState));
    if (!st) st = (ProtoMusicState*)malloc(sizeof(ProtoMusicState));
    if (!frameBuf || !stageBuf || !stageOld || !st) {
        if (frameBuf)  free(frameBuf);
        if (stageBuf)  free(stageBuf);
        if (stageOld)  free(stageOld);
        if (st)        free(st);
        return;
    }
    memset(st, 0, sizeof(ProtoMusicState));
    st->lut.init();
    st->mTitle.font  = &FONT_TITLE;
    st->mArtist.font = &FONT_ARTIST;
    st->cachedLyric[0] = '\x01'; // paksa build pertama

    const bool useWaveRing = (getMusicRingStyle() == 1);

    uint32_t prevCpuMhz = getCpuFrequencyMhz();
    setCpuFrequencyMhz(240);
    wg::setHarmonyOverride(getUiFontStyle() == 1);

    // Status & animasi 60 FPS
    RimPalette rimPal = { wg::rgb(226, 198, 108), wg::rgb(78, 214, 224) };
    uint32_t seenArtVer = 0;
    bool stageFading = false;
    uint32_t stageFadeStartMs = 0;
    constexpr uint32_t STAGE_FADE_MS = 450;

    // Background kustom dari Settings -> Music BG (.bin/.qoi/.gif) saat belum ada album art masuk
    uint16_t* customBgBuf = nullptr;
    uint16_t* customOvCol = nullptr;
    uint8_t*  customOvA   = nullptr;
    bool customBgAnimated = false;

    auto freeCustomBg = [&]() {
        if (customBgAnimated) {
            musicBgClose();
            customBgAnimated = false;
        }
        if (customBgBuf) { free(customBgBuf); customBgBuf = nullptr; }
        if (customOvCol) { free(customOvCol); customOvCol = nullptr; }
        if (customOvA)   { free(customOvA);   customOvA   = nullptr; }
    };

    // Siapkan panggung awal: album art live jika sudah ada; jika belum -> Music BG pilihan di Settings (atau Gradient)
    auto loadSettingsMusicBg = [&]() {
        freeCustomBg();
        bool loadedCustom = false;
        String bgPath = SpotifyRemote.getDefaultBackground();
        if (bgPath.length() > 0) {
            customBgBuf = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
            if (customBgBuf && musicBgOpen(bgPath.c_str(), customBgBuf)) {
                customBgAnimated = musicBgIsAnimated();
                extractRimPaletteFromImg(customBgBuf, rimPal);
                customOvCol = (uint16_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
                customOvA   = (uint8_t*)ps_malloc(SCREEN_SZ * SCREEN_SZ * sizeof(uint8_t));
                if (customOvCol && customOvA) {
                    bakeCustomStageOverlay(customOvCol, customOvA, rimPal);
                    compositeCustomStage(stageBuf, customBgBuf, customOvCol, customOvA);
                    loadedCustom = true;
                    if (!customBgAnimated) {
                        // Gambar statis (.bin/.qoi): sudah di-bake ke stageBuf, bebaskan buffer sementara
                        freeCustomBg();
                    }
                }
            }
            if (!loadedCustom) {
                freeCustomBg();
            }
        }
        if (!loadedCustom) {
            bakeStageBackground(stageBuf, nullptr, rimPal);
        }
    };

    const uint16_t* initArt = SpotifyRemote.getAlbumArtBuffer();
    seenArtVer = SpotifyRemote.getAlbumArtVersion();
    bool showingArt = (initArt != nullptr);
    if (showingArt) {
        bakeStageBackground(stageBuf, initArt, rimPal);
    } else {
        loadSettingsMusicBg();
    }
    st->ring.rebuild(rimPal);

    int focus = F_PLAY;
    float focusAmt[F_COUNT] = { 1.0f, 0.0f, 0.0f, 0.0f };
    int flashItem = -1;
    uint32_t flashUntilMs = 0;
    constexpr uint32_t FLASH_MS = 220;

    bool lyricMode = false;
    float lyricBlend = 0.0f; // 0 = Judul+Artis, 1 = Lirik
    bool cachedBleConn = false;

    uint32_t lyricAnimStartMs = 0;
    constexpr uint32_t LYRIC_ANIM_MS = 440;

    float wavePhase = 0.0f;
    float waveSpeed = 0.0f;
    float smoothPosSec = 0.0f;
    bool  posInited = false;

    // Cache teks jam & timer agar tidak panggil textWidth() 60x/detik
    int   lastClkMin = -1;
    char  clkBuf[8]  = "--:--";
    float clkW       = wg::textWidth(FONT_CLOCK, clkBuf);
    uint32_t lastTimeP = 0xFFFFFFFFu, lastTimeD = 0xFFFFFFFFu;
    char  timeBuf[20] = "0:00/0:00";
    float timeW       = wg::textWidth(FONT_TIME, timeBuf);
    bool  lastPlaying = false;
    int   lastHalftoneStep = -1;
    bool  forceDraw   = true;

    // Fade-in masuk layar Proto Musik (halus 60 FPS)
    uint32_t enterMs = millis();
    uint32_t prevFrameUs = micros();
    resetButtonHold();

    constexpr uint32_t FRAME_US = 16667UL; // target 60 FPS

    while (true) {
        uint32_t frameStartUs = micros();
        uint32_t nowMs = millis();
        float dt = clampf((float)(frameStartUs - prevFrameUs) * 1e-6f, 0.001f, 0.06f);
        prevFrameUs = frameStartUs;

        backlightUpdate();
        serialTransferPoll();
        if (isWifiTransferActive()) wifiTransferUpdate();
        if (SpotifyRemote.isTransferRequested()) break;

        // 1. Input 1 tombol (1x = pindah fokus, 2x = eksekusi / toggle lirik, Tahan = keluar)
        if (readButtonHeld()) {
            break;
        }
        int btn = readButtonState();
        if (btn == 1) {
            lockscreenTouchActivity();
            focus = (focus + 1) % F_COUNT;
        } else if (btn == 2) {
            lockscreenTouchActivity();
            flashItem = focus;
            flashUntilMs = nowMs + FLASH_MS;
            if (focus == F_PLAY) {
                SpotifyRemote.sendPlayPause();
            } else if (focus == F_NEXT) {
                SpotifyRemote.sendNext();
            } else if (focus == F_PREV) {
                SpotifyRemote.sendPrev();
            } else if (focus == F_LYRIC) {
                lyricMode = !lyricMode;
            }
        }

        // 2. Ambil snapshot live dari Spotify BLE
        SpotifyRemote.getTrackSnapshot(st->snap);

        // Cek apakah album art baru masuk via BLE -> crossfade background & medallion + update warna halftone
        // atau jika BT terputus >= 5 detik -> crossfade kembali ke background sesuai Settings!
        uint32_t curArtVer = SpotifyRemote.getAlbumArtVersion();
        const uint16_t* curArtBuf = SpotifyRemote.getAlbumArtBuffer();
        if (curArtBuf != nullptr && curArtVer != seenArtVer) {
            seenArtVer = curArtVer;
            showingArt = true;
            freeCustomBg(); // Hentikan GIF/background kustom begitu album art lagu masuk
            memcpy(stageOld, stageBuf, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
            bakeStageBackground(stageBuf, curArtBuf, rimPal);
            st->ring.rebuild(rimPal);
            stageFading = true;
            stageFadeStartMs = nowMs;
            forceDraw = true;
        } else if (showingArt && curArtBuf == nullptr) {
            // BT terputus >= 5 detik -> crossfade mulus kembali ke Music BG pilihan di Settings
            showingArt = false;
            seenArtVer = curArtVer;
            memcpy(stageOld, stageBuf, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
            loadSettingsMusicBg();
            st->ring.rebuild(rimPal);
            stageFading = true;
            stageFadeStartMs = nowMs;
            forceDraw = true;
        } else if (customBgAnimated && customBgBuf && customOvCol && customOvA) {
            // Update frame GIF kustom (~1.2 ms komposisi -> tetap 60 FPS!)
            if (musicBgNextFrame(customBgBuf, nowMs)) {
                compositeCustomStage(stageBuf, customBgBuf, customOvCol, customOvA);
                forceDraw = true;
            }
        }

        // Update cache Judul & Artis
        if (strcmp(st->snap.title, st->cachedTitle) != 0) {
            strncpy(st->cachedTitle, st->snap.title, sizeof(st->cachedTitle) - 1);
            st->cachedTitle[sizeof(st->cachedTitle) - 1] = 0;
            const char* tShow = (st->cachedTitle[0] != 0) ? safeText(st->cachedTitle) : "No Track";
            const wg::Font* tf = (wg::textWidth(FONT_TITLE, tShow) <= TEXT_MAX_W) ? &FONT_TITLE : &FONT_TITLE_S;
            setupMarquee(st->mTitle, tShow, tf, TEXT_MAX_W, nowMs);
            forceDraw = true;
        }
        if (strcmp(st->snap.artist, st->cachedArtist) != 0 || st->snap.bleConnected != cachedBleConn) {
            strncpy(st->cachedArtist, st->snap.artist, sizeof(st->cachedArtist) - 1);
            st->cachedArtist[sizeof(st->cachedArtist) - 1] = 0;
            cachedBleConn = st->snap.bleConnected;
            const char* aShow = st->snap.bleConnected
                ? ((st->cachedArtist[0] != 0) ? safeText(st->cachedArtist) : "Unknown Artist")
                : "Bluetooth belum terhubung";
            setupMarquee(st->mArtist, aShow, &FONT_ARTIST, TEXT_MAX_W + 4.0f, nowMs);
            forceDraw = true;
        }

        // Update cache Lirik dengan animasi slide-up + sinkronisasi word-by-word 60 FPS
        if (st->snap.isPlaying && st->lyrCur.hasWordSync) {
            st->wordClockMs += dt * 1000.0f;
        }
        if (strcmp(st->snap.lyricActive, st->cachedLyric) != 0) {
            strncpy(st->cachedLyric, st->snap.lyricActive, sizeof(st->cachedLyric) - 1);
            st->cachedLyric[sizeof(st->cachedLyric) - 1] = 0;
            st->lyrOld = st->lyrCur;
            buildNeatLyrics(st->cachedLyric, st->cachedLyricClean, sizeof(st->cachedLyricClean), st->lyrCur);
            int32_t el = 0;
            if (applyWordTimings(st->cachedLyricClean, st->snap.lyricWords, st->lyrCur, el) == 1) {
                int32_t rawAge = (int32_t)(nowMs - st->snap.lyricWordsRecvMs);
                uint32_t age = (st->snap.isPlaying && rawAge > 0) ? min((uint32_t)rawAge, 2000u) : 0u;
                st->wordClockMs = (float)el + (float)age;
                st->seenWordsVer = st->snap.lyricWordsVersion;
            } else {
                st->wordClockMs = 0.0f;
            }
            lyricAnimStartMs = nowMs;
            forceDraw = true;
        } else if (st->snap.lyricWordsVersion != st->seenWordsVer) {
            st->seenWordsVer = st->snap.lyricWordsVersion;
            int32_t el = 0;
            int rc = applyWordTimings(st->cachedLyricClean, st->snap.lyricWords, st->lyrCur, el);
            if (rc == 1) {
                int32_t rawAge = (int32_t)(nowMs - st->snap.lyricWordsRecvMs);
                uint32_t age = (st->snap.isPlaying && rawAge > 0) ? min((uint32_t)rawAge, 2000u) : 0u;
                st->wordClockMs = (float)el + (float)age;
                forceDraw = true;
            } else if (rc == 0) {
                forceDraw = true;
            }
        }

        // Hitung posisi playback halus 60 FPS
        float targetPos = (float)st->snap.positionSec;
        if (st->snap.isPlaying && st->snap.lastPosUpdateMs > 0) {
            targetPos += (float)(nowMs - st->snap.lastPosUpdateMs) * 0.001f;
        }
        if (st->snap.durationSec > 0 && targetPos > (float)st->snap.durationSec) {
            targetPos = (float)st->snap.durationSec;
        }
        if (!posInited || fabsf(targetPos - smoothPosSec) > 2.5f) {
            smoothPosSec = targetPos;
            posInited = true;
        } else {
            smoothPosSec += (targetPos - smoothPosSec) * clampf(dt * 12.0f, 0.0f, 1.0f);
        }
        float progress = (st->snap.durationSec > 0) ? clampf(smoothPosSec / (float)st->snap.durationSec, 0.0f, 1.0f) : 0.0f;

        // 3. Interpolasi animasi 60 FPS (fokus, transisi lirik, & gelombang ring jika mode Wave)
        bool animating = (nowMs - enterMs < 200) || stageFading || (nowMs < flashUntilMs);
        float lerpFast = clampf(dt * 14.0f, 0.0f, 1.0f);
        for (int i = 0; i < F_COUNT; i++) {
            float tgt = (i == focus) ? 1.0f : 0.0f;
            float diff = tgt - focusAmt[i];
            if (fabsf(diff) > 0.004f) {
                focusAmt[i] += diff * lerpFast;
                animating = true;
            } else {
                focusAmt[i] = tgt;
            }
        }
        float lyrTarget = lyricMode ? 1.0f : 0.0f;
        if (fabsf(lyricBlend - lyrTarget) > 0.004f) {
            lyricBlend += (lyrTarget - lyricBlend) * clampf(dt * 11.0f, 0.0f, 1.0f);
            animating = true;
        } else {
            lyricBlend = lyrTarget;
        }
        if (lyricBlend > 0.01f && (nowMs - lyricAnimStartMs) <= LYRIC_ANIM_MS + 20) animating = true;
        if (lyricBlend > 0.01f && st->lyrCur.hasWordSync && st->snap.isPlaying &&
            st->wordClockMs <= (float)st->lyrCur.totalDurMs + 140.0f) {
            animating = true;
        }
        if (lyricBlend < 0.99f && (st->mTitle.scrolls || st->mArtist.scrolls)) animating = true;

        if (useWaveRing) {
            float targetWaveSpd = st->snap.isPlaying ? 3.2f : 0.0f;
            waveSpeed += (targetWaveSpd - waveSpeed) * clampf(dt * 5.0f, 0.0f, 1.0f);
            if (waveSpeed > 0.01f) {
                wavePhase = fmodf(wavePhase + waveSpeed * dt, TWO_PI_F);
                animating = true;
            }
        }

        // Cek perubahan status jam / waktu lagu / play-pause / progress halftone
        time_t nowSec = time(nullptr);
        struct tm tNow;
        localtime_r(&nowSec, &tNow);
        int curMinKey = (tNow.tm_year > (2020 - 1900)) ? (tNow.tm_hour * 60 + tNow.tm_min) : -2;
        if (curMinKey != lastClkMin) {
            lastClkMin = curMinKey;
            if (curMinKey >= 0) snprintf(clkBuf, sizeof(clkBuf), "%02d:%02d", tNow.tm_hour, tNow.tm_min);
            else strcpy(clkBuf, "--:--");
            clkW = wg::textWidth(FONT_CLOCK, clkBuf);
            forceDraw = true;
        }

        uint32_t pSec = (uint32_t)(smoothPosSec + 0.5f);
        uint32_t dSec = st->snap.durationSec;
        if (pSec != lastTimeP || dSec != lastTimeD) {
            lastTimeP = pSec;
            lastTimeD = dSec;
            snprintf(timeBuf, sizeof(timeBuf), "%lu:%02lu/%lu:%02lu",
                     (unsigned long)(pSec / 60), (unsigned long)(pSec % 60),
                     (unsigned long)(dSec / 60), (unsigned long)(dSec % 60));
            timeW = wg::textWidth(FONT_TIME, timeBuf);
            forceDraw = true;
        }
        if (st->snap.isPlaying != lastPlaying) {
            lastPlaying = st->snap.isPlaying;
            forceDraw = true;
        }
        int curHalfStep = (int)lroundf(progress * 360.0f);
        if (curHalfStep != lastHalftoneStep) {
            lastHalftoneStep = curHalfStep;
            forceDraw = true;
        }
        if (btn != 0) forceDraw = true;

        // Jika benar-benar diam (tidak ada animasi & tidak ada perubahan), hemat SPI bus agar BLE/SD lancar!
        if (!animating && !forceDraw) {
            delay(6);
            yield();
            continue;
        }
        forceDraw = false;

        // 4. Komposisi panggung dasar -> frameBuf
        if (stageFading) {
            float ft = clampf((float)(nowMs - stageFadeStartMs) / (float)STAGE_FADE_MS, 0.0f, 1.0f);
            uint8_t fa = a8(smoothstep(ft) * 255.0f);
            for (int i = 0; i < SCREEN_SZ * SCREEN_SZ; i++) {
                frameBuf[i] = wg::blend(stageOld[i], stageBuf[i], fa);
            }
            if (ft >= 1.0f) stageFading = false;
        } else {
            memcpy(frameBuf, stageBuf, SCREEN_SZ * SCREEN_SZ * sizeof(uint16_t));
        }

        // 5. Gambar Ring Timer di bezel luar sesuai pilihan di Settings (Halftone / Wave 60 FPS)
        if (useWaveRing) {
            drawWaveProgressRing(frameBuf, st->lut, progress, wavePhase, rimPal);
        } else {
            drawHalftoneProgressRing(frameBuf, st->ring, progress);
        }

        wg::Surface s{ frameBuf, SCREEN_SZ, SCREEN_SZ, 0 };

        // 6. Jam live di atas tengah (HH:MM) — pakai clkW yang sudah di-cache
        wg::text(s, FONT_CLOCK, clkBuf, CX - clkW * 0.5f, CLOCK_Y, wg::rgb(245, 245, 240), 235, nullptr, 100);

        // Helper flash glow saat tombol dieksekusi
        auto glowOf = [&](int id) -> float {
            float g = focusAmt[id];
            if (id == flashItem && nowMs < flashUntilMs) {
                g += 1.15f * ((float)(flashUntilMs - nowMs) / (float)FLASH_MS);
            }
            return g;
        };

        // 7. Ikon Lirik di KIRI (pengganti shuffle; kanan dihapus total)
        drawLyricsIcon(s, LYRIC_BTN_X, LYRIC_BTN_Y, lyricMode, glowOf(F_LYRIC), rimPal.colB);

        // 8. Area Tengah: Judul + Artis (hilang mulus saat Show Lirik!) <-> Teks Lirik Rapi
        float titleAlpha = 1.0f - smoothstep(lyricBlend);
        if (titleAlpha > 0.01f) {
            float slideY = -6.0f * smoothstep(lyricBlend);
            uint8_t ta = a8(titleAlpha * 255.0f);
            uint8_t aa = a8(titleAlpha * 222.0f);
            drawMarqueeLine(s, st->mTitle,  TITLE_Y  + slideY, COL_WHITE, ta, a8(ta * 0.45f), nowMs);
            drawMarqueeLine(s, st->mArtist, ARTIST_Y + slideY, wg::rgb(242, 244, 246), aa, a8(aa * 0.42f), nowMs);
        }

        float lyrVis = smoothstep(lyricBlend);
        if (lyrVis > 0.01f) {
            float lt = clampf((float)(nowMs - lyricAnimStartMs) / (float)LYRIC_ANIM_MS, 0.0f, 1.0f);
            float lu = 1.0f - lt;
            float le = 1.0f - lu * lu * lu * lu; // ease-out quart: meluncur halus tanpa hentakan
            float lFade = smoothstep(lt);
            float enterSlide = 6.0f * (1.0f - lyrVis);
            if (lt < 1.0f && st->lyrOld.count > 0) {
                // Baris lama menghilang sedikit lebih cepat saat mode word-sync agar ruang bersih untuk kata baru
                float oldFade = st->lyrCur.hasWordSync ? smoothstep(clampf(lt * 1.65f, 0.0f, 1.0f)) : lFade;
                if (oldFade < 0.995f) {
                    drawNeatLyrics(s, st->lyrOld, -12.0f * le + enterSlide, lyrVis * (1.0f - oldFade),
                                   (float)st->lyrOld.totalDurMs + 1000.0f);
                }
            }
            if (st->lyrCur.hasWordSync) {
                // Tiap kata sudah punya animasi naik lembut sendiri dari bawah ke atas!
                drawNeatLyrics(s, st->lyrCur, enterSlide, lyrVis, st->wordClockMs);
            } else {
                drawNeatLyrics(s, st->lyrCur, 12.0f * (1.0f - le) + enterSlide, lyrVis * lFade, st->wordClockMs);
            }
        }

        // 9. Waktu lagu (m:ss/m:ss) di atas dome kaca — pakai timeW yang sudah di-cache
        wg::text(s, FONT_TIME, timeBuf, CX - timeW * 0.5f, TIME_Y, wg::rgb(246, 248, 248), 232, nullptr, 95);

        // 10. 3 Tombol Kontrol di dalam Dome Kaca Bawah (◀◀  |  ▶/❚❚  |  ▶▶) dengan Outline Glow
        float gPrev = glowOf(F_PREV);
        float gPlay = glowOf(F_PLAY);
        float gNext = glowOf(F_NEXT);
        uint16_t glowTint = wg::blend(rimPal.colB, COL_WHITE, 120);
        drawPrevNextIcon(s, PREV_X, PREV_Y, false, 1.0f + 0.10f * clampf(gPrev, 0.0f, 1.2f), gPrev, glowTint);
        drawCenterPlayPause(s, PLAY_X, PLAY_Y, st->snap.isPlaying, 1.0f + 0.10f * clampf(gPlay, 0.0f, 1.2f), gPlay, glowTint);
        drawPrevNextIcon(s, NEXT_X, NEXT_Y, true,  1.0f + 0.10f * clampf(gNext, 0.0f, 1.2f), gNext, glowTint);

        // Fade-in mulus 180 ms saat pertama masuk layar
        if (nowMs - enterMs < 180) {
            float eIn = smoothstep((float)(nowMs - enterMs) / 180.0f);
            uint8_t darkA = a8((1.0f - eIn) * 255.0f);
            if (darkA > 3) {
                for (int i = 0; i < SCREEN_SZ * SCREEN_SZ; i++) {
                    frameBuf[i] = wg::blend(frameBuf[i], 0x0000, darkA);
                }
            }
        }

        // 11. Push frame penuh via 15 burst DMA SRAM (60 FPS!)
        pushRoundFrame(frameBuf, stripSram);

        uint32_t spentUs = micros() - frameStartUs;
        if (spentUs < FRAME_US) {
            delayMicroseconds(FRAME_US - spentUs);
        }
        yield();
    }

    freeCustomBg();
    wg::setHarmonyOverride(false);
    setCpuFrequencyMhz(prevCpuMhz);
    free(st);
    free(stageOld);
    free(stageBuf);
    free(frameBuf);
    lockscreenTouchActivity();
}
