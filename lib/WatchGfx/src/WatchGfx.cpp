#include "WatchGfx.h"
#include "WatchFontTT.h"
#include "fonts/HarmonyOSSans24pt7b.h"
#include "fonts/HarmonyOSSansBold24pt7b.h"
#include <math.h>

namespace wg {

static inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
static inline uint8_t toA(uint8_t a, float cov) { return (uint8_t)(a * cov + 0.5f); }

// ─── Lingkaran penuh ─────────────────────────────────────────
void fillCircle(Surface& s, float cx, float cy, float r, uint16_t c, uint8_t a) {
  if (r <= 0 || a == 0) return;
  float ro = r + 1.0f;
  int y0 = max(0, (int)floorf(cy - ro));
  int y1 = min((int)s.h - 1, (int)ceilf(cy + ro));
  for (int y = y0; y <= y1; y++) {
    float py = y + 0.5f - cy;
    float span2 = ro * ro - py * py;
    if (span2 <= 0) continue;
    float span = sqrtf(span2);
    int x0 = max(0, (int)floorf(cx - span));
    int x1 = min((int)s.w - 1, (int)ceilf(cx + span));
    for (int x = x0; x <= x1; x++) {
      float px = x + 0.5f - cx;
      float cov = clamp01(r + 0.5f - sqrtf(px * px + py * py));
      if (cov > 0) blendPixel(s, x, y, c, toA(a, cov));
    }
  }
}

// ─── Busur / cincin dengan ujung bulat ───────────────────────
// Uji sektor memakai perkalian silang vektor (tanpa atan2 per piksel) dan
// iterasi dibatasi ke bounding-box busur -> busur pendek jauh lebih murah.
static inline float cross2(float ax, float ay, float bx, float by) { return ax * by - ay * bx; }

void arcBounds(float cx, float cy, float r, float thick, float startDeg, float sweepDeg,
               int& x0, int& y0, int& x1, int& y1) {
  const float m = thick * 0.5f + 1.5f;
  if (sweepDeg >= 360.0f) {
    x0 = (int)floorf(cx - r - m); x1 = (int)ceilf(cx + r + m);
    y0 = (int)floorf(cy - r - m); y1 = (int)ceilf(cy + r + m);
    return;
  }
  float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
  auto add = [&](float deg) {
    float rad = deg * DEG_TO_RAD;
    float px = cx + r * sinf(rad), py = cy - r * cosf(rad);
    minX = min(minX, px); maxX = max(maxX, px);
    minY = min(minY, py); maxY = max(maxY, py);
  };
  add(startDeg);
  add(startDeg + sweepDeg);
  // Titik ekstrem (atas/kanan/bawah/kiri) yang tercakup sapuan.
  float k0 = ceilf(startDeg / 90.0f) * 90.0f;
  for (float a = k0; a < startDeg + sweepDeg; a += 90.0f) add(a);
  x0 = (int)floorf(minX - m); x1 = (int)ceilf(maxX + m);
  y0 = (int)floorf(minY - m); y1 = (int)ceilf(maxY + m);
}

void arc(Surface& s, float cx, float cy, float r, float thick,
         float startDeg, float sweepDeg, uint16_t c, uint8_t a) {
  if (sweepDeg <= 0 || a == 0) return;
  const bool full = sweepDeg >= 360.0f;
  const float ht = thick * 0.5f;
  const float ro = r + ht + 1.0f;
  float ri = r - ht - 1.0f;
  if (ri < 0) ri = 0;

  const float s0 = startDeg * DEG_TO_RAD;
  const float s1 = (startDeg + sweepDeg) * DEG_TO_RAD;
  const float dsx = sinf(s0), dsy = -cosf(s0);   // arah awal (koordinat layar, y ke bawah)
  const float dex = sinf(s1), dey = -cosf(s1);   // arah akhir
  const float p0x = cx + r * dsx, p0y = cy + r * dsy;
  const float p1x = cx + r * dex, p1y = cy + r * dey;
  const bool small = sweepDeg <= 180.0f;

  int bx0, by0, bx1, by1;
  arcBounds(cx, cy, r, thick, startDeg, sweepDeg, bx0, by0, bx1, by1);
  bx0 = max(bx0, 0); by0 = max(by0, 0);
  bx1 = min(bx1, (int)s.w - 1); by1 = min(by1, (int)s.h - 1);

  for (int y = by0; y <= by1; y++) {
    const float py = y + 0.5f - cy;
    const float xo2 = ro * ro - py * py;
    if (xo2 <= 0) continue;
    const float xo = sqrtf(xo2);
    const float xi = (fabsf(py) < ri) ? sqrtf(ri * ri - py * py) : 0.0f;

    // Dua rentang (kiri & kanan lubang tengah), tanpa piksel ganda.
    int spans[2][2];
    int nSpans = 0;
    if (xi < 1.0f) {
      spans[0][0] = (int)floorf(cx - xo); spans[0][1] = (int)ceilf(cx + xo); nSpans = 1;
    } else {
      spans[0][0] = (int)floorf(cx - xo); spans[0][1] = (int)ceilf(cx - xi);
      spans[1][0] = max((int)floorf(cx + xi), spans[0][1] + 1); spans[1][1] = (int)ceilf(cx + xo);
      nSpans = 2;
    }

    for (int k = 0; k < nSpans; k++) {
      int xa = max(bx0, spans[k][0]);
      int xb = min(bx1, spans[k][1]);
      for (int x = xa; x <= xb; x++) {
        const float px = x + 0.5f - cx;
        const float d = sqrtf(px * px + py * py);
        float cov = clamp01(ht + 0.5f - fabsf(d - r));
        if (cov <= 0) continue;
        if (!full) {
          bool inside = small
              ? (cross2(dsx, dsy, px, py) >= 0 && cross2(px, py, dex, dey) >= 0)
              : !(cross2(dex, dey, px, py) > 0 && cross2(px, py, dsx, dsy) > 0);
          if (!inside) {
            // Di luar sapuan: hanya tutup bulat di kedua ujung.
            float dx0 = x + 0.5f - p0x, dy0 = y + 0.5f - p0y;
            float dx1 = x + 0.5f - p1x, dy1 = y + 0.5f - p1y;
            float dm = sqrtf(min(dx0 * dx0 + dy0 * dy0, dx1 * dx1 + dy1 * dy1));
            cov = min(cov, clamp01(ht + 0.5f - dm));
            if (cov <= 0) continue;
          }
        }
        blendPixel(s, x, y, c, toA(a, cov));
      }
    }
  }
}

// ─── Segitiga ────────────────────────────────────────────────
void fillTriangle(Surface& s, float x0, float y0, float x1, float y1,
                  float x2, float y2, uint16_t c, uint8_t a) {
  float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
  if (fabsf(area) < 1e-3f || a == 0) return;
  if (area < 0) { float t = x1; x1 = x2; x2 = t; t = y1; y1 = y2; y2 = t; }

  const float vx[3] = {x0, x1, x2}, vy[3] = {y0, y1, y2};
  float ex[3], ey[3], inv[3];
  for (int i = 0; i < 3; i++) {
    int j = (i + 1) % 3;
    ex[i] = vx[j] - vx[i];
    ey[i] = vy[j] - vy[i];
    inv[i] = 1.0f / sqrtf(ex[i] * ex[i] + ey[i] * ey[i]);
  }

  int bx0 = max(0, (int)floorf(min(x0, min(x1, x2))) - 1);
  int bx1 = min((int)s.w - 1, (int)ceilf(max(x0, max(x1, x2))) + 1);
  int by0 = max(0, (int)floorf(min(y0, min(y1, y2))) - 1);
  int by1 = min((int)s.h - 1, (int)ceilf(max(y0, max(y1, y2))) + 1);

  for (int y = by0; y <= by1; y++) {
    float py = y + 0.5f;
    for (int x = bx0; x <= bx1; x++) {
      float px = x + 0.5f;
      float dmin = 1e9f;
      for (int i = 0; i < 3; i++) {
        float d = (ex[i] * (py - vy[i]) - ey[i] * (px - vx[i])) * inv[i];
        if (d < dmin) dmin = d;
      }
      float cov = clamp01(dmin + 0.5f);
      if (cov > 0) blendPixel(s, x, y, c, toA(a, cov));
    }
  }
}

// ─── Persegi sudut bulat (SDF) ───────────────────────────────
void fillRoundRect(Surface& s, float x, float y, float w, float h, float r,
                   uint16_t c, uint8_t a) {
  if (w <= 0 || h <= 0 || a == 0) return;
  float hx = w * 0.5f, hy = h * 0.5f;
  if (r > hx) r = hx;
  if (r > hy) r = hy;
  float ccx = x + hx, ccy = y + hy;
  int bx0 = max(0, (int)floorf(x) - 1), bx1 = min((int)s.w - 1, (int)ceilf(x + w) + 1);
  int by0 = max(0, (int)floorf(y) - 1), by1 = min((int)s.h - 1, (int)ceilf(y + h) + 1);
  for (int yy = by0; yy <= by1; yy++) {
    float qy = fabsf(yy + 0.5f - ccy) - (hy - r);
    for (int xx = bx0; xx <= bx1; xx++) {
      float qx = fabsf(xx + 0.5f - ccx) - (hx - r);
      float ox = max(qx, 0.0f), oy = max(qy, 0.0f);
      float d = sqrtf(ox * ox + oy * oy) + min(max(qx, qy), 0.0f) - r;
      float cov = clamp01(0.5f - d);
      if (cov > 0) blendPixel(s, xx, yy, c, toA(a, cov));
    }
  }
}

// ─── Penggelap per baris ─────────────────────────────────────
void darkenRows(uint16_t* buf, int w, int h, const uint8_t* rowAlpha) {
  for (int y = 0; y < h; y++) {
    uint8_t a = rowAlpha[y];
    if (a == 0) continue;
    uint16_t* p = buf + y * w;
    for (int x = 0; x < w; x++) p[x] = blend(p[x], 0x0000, a);
  }
}

// ─── Teks ────────────────────────────────────────────────────
// Alur: glyph dirender 1-bit ke mask besar -> diperkecil dengan faktor S
// (pecahan) di mana setiap piksel layar = rata-rata luas area S x S di mask
// (box filter eksak) -> alpha 8-bit disimpan sebagai "sprite" di cache.
static const int16_t MASK_W = 2048;
static const int16_t MASK_H = 64;
static GFXcanvas1* gMask = nullptr;
static float* gColSum = nullptr;
static uint8_t gLut[256];
static bool gLutReady = false;

static bool ensureMask() {
  if (gMask == nullptr) gMask = new GFXcanvas1(MASK_W, MASK_H);
  if (gColSum == nullptr) gColSum = (float*)malloc(sizeof(float) * MASK_W);
  if (!gLutReady) {
    // Sedikit gamma agar huruf kecil tidak terlihat tipis/pudar.
    for (int i = 0; i < 256; i++) gLut[i] = (uint8_t)(255.0f * powf(i / 255.0f, 0.80f) + 0.5f);
    gLutReady = true;
  }
  return gMask != nullptr && gMask->getBuffer() != nullptr && gColSum != nullptr;
}

static void prepFont(const GFXfont* font) {
  gMask->setFont(font);
  gMask->setTextSize(1);
  gMask->setTextWrap(false);
  gMask->setTextColor(1);
}

// Penggantian font Latin ke HarmonyOS Sans (hanya saat aktif; CJK/non-ASCII tetap pakai .ttf SD)
static bool gHarmonyOverride = false;
static void clearSpriteCache();

void setHarmonyOverride(bool enable) {
  if (enable != gHarmonyOverride) {
    gHarmonyOverride = enable;
    clearSpriteCache();
  }
}
bool isHarmonyOverride() { return gHarmonyOverride; }

static bool strHasNonAscii(const char* s) {
  if (!s) return false;
  while (*s) {
    if ((uint8_t)*s++ >= 0x80) return true;
  }
  return false;
}

static const GFXfont* resolveGfx(const GFXfont* gfx) {
  if (!gHarmonyOverride || !gfx) return gfx;
  // Deteksi Regular vs Bold secara independen dari linkage C++ lewat lebar glyph 'I' (Regular=4, Bold=7)
  bool isBold = false;
  if ('I' >= gfx->first && 'I' <= gfx->last) {
    isBold = (gfx->glyph['I' - gfx->first].width >= 6);
  }
  return isBold ? &HarmonyOSSansBold24pt7b : &HarmonyOSSans24pt7b;
}

// Piksel mask per piksel layar.
static float fontScaleGfx(const GFXfont* gfx, float capPx) {
  float cap = 1.0f;
  if (gfx && 'H' >= gfx->first && 'H' <= gfx->last) {
    const GFXglyph* g = &gfx->glyph['H' - gfx->first];
    if (g->height > 0) cap = g->height;
  }
  return cap / capPx;
}

static float fontScale(const Font& f) {
  return fontScaleGfx(resolveGfx(f.gfx), f.capPx);
}

struct Sprite {
  bool used;
  const GFXfont* font;
  uint16_t capKey;
  uint8_t phase;      // geseran sub-piksel (0..3 = 0, 1/4, 1/2, 3/4 px)
  uint32_t hash;
  char str[128];
  uint8_t* alpha;
  int16_t w, h;
  int16_t inkLeft;   // kolom sprite tempat tinta mulai
  int16_t baseline;  // baris sprite tempat baseline
  uint32_t lastUse;
};
static const int CACHE_N = 48;
static Sprite gCache[CACHE_N];
static uint32_t gUseClock = 0;

static void clearSpriteCache() {
  for (int i = 0; i < CACHE_N; i++) {
    if (gCache[i].alpha) { free(gCache[i].alpha); gCache[i].alpha = nullptr; }
    gCache[i].used = false;
  }
}

static uint32_t strHash(const char* s) {
  uint32_t h = 2166136261u;
  while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
  return h;
}

static bool buildSprite(Sprite& sp, const Font& f, const char* str) {
  if (!ensureMask()) return false;
  const GFXfont* gfx = resolveGfx(f.gfx);
  prepFont(gfx);
  int16_t bx, by;
  uint16_t bw, bh;
  gMask->getTextBounds(str, 0, 0, &bx, &by, &bw, &bh);
  if (bw == 0 || bh == 0) return false;

  const float S = fontScaleGfx(gfx, f.capPx);
  const int P = 2;  // padding mask
  const int MW = min((int)MASK_W, (int)bw + 2 * P);
  const int MH = min((int)MASK_H, (int)bh + 2 * P);
  uint8_t* mb = gMask->getBuffer();
  const int rb = (MASK_W + 7) / 8;
  const int clearBytes = min(rb, (MW + 7) / 8 + 1);
  for (int row = 0; row < MH; row++) memset(mb + row * rb, 0, clearBytes);
  gMask->setCursor(P - bx, P - by);
  gMask->print(str);

  // Sejajarkan grid sampling supaya baseline & sisi kiri tinta jatuh tepat di
  // batas piksel layar -> posisi teks stabil saat digambar.
  const float yBase = (float)(P - by);
  const int K = (int)ceilf(yBase / S);
  const float y0 = yBase - K * S;
  const int Kx = (int)ceilf(P / S);
  const float x0 = P - Kx * S;
  const int ow = (int)ceilf((MW - x0) / S);
  const int oh = (int)ceilf((MH - y0) / S);
  if (ow <= 0 || oh <= 0) return false;

  uint8_t* out = (uint8_t*)ps_malloc((size_t)ow * oh);
  if (out == nullptr) out = (uint8_t*)malloc((size_t)ow * oh);
  if (out == nullptr) return false;
  const float invArea = 1.0f / (S * S);

  for (int j = 0; j < oh; j++) {
    const float ya = y0 + j * S, yb = ya + S;
    const int r0 = max(0, (int)floorf(ya));
    const int r1 = min(MH - 1, (int)ceilf(yb) - 1);
    memset(gColSum, 0, sizeof(float) * MW);
    bool any = false;
    for (int r = r0; r <= r1; r++) {
      float wy = min((float)(r + 1), yb) - max((float)r, ya);
      if (wy <= 0) continue;
      const uint8_t* row = mb + r * rb;
      for (int bi = 0; bi * 8 < MW; bi++) {
        uint8_t byte = row[bi];
        if (byte == 0) continue;
        any = true;
        for (int k = 0; k < 8; k++) {
          if (byte & (0x80 >> k)) {
            int x = bi * 8 + k;
            if (x < MW) gColSum[x] += wy;
          }
        }
      }
    }
    uint8_t* orow = out + j * ow;
    if (!any) { memset(orow, 0, ow); continue; }
    for (int i = 0; i < ow; i++) {
      const float xa = x0 + i * S, xb = xa + S;
      const int c0 = max(0, (int)floorf(xa));
      const int c1 = min(MW - 1, (int)ceilf(xb) - 1);
      float acc = 0;
      for (int x = c0; x <= c1; x++) {
        float cs = gColSum[x];
        if (cs == 0) continue;
        float wx = min((float)(x + 1), xb) - max((float)x, xa);
        if (wx > 0) acc += cs * wx;
      }
      float cov = acc * invArea;
      if (cov > 1.0f) cov = 1.0f;
      orow[i] = gLut[(int)(cov * 255.0f + 0.5f)];
    }
  }

  sp.alpha = out;
  sp.w = ow;
  sp.h = oh;
  sp.inkLeft = Kx;
  sp.baseline = K;
  return true;
}

static const GFXfont gUnicodeKey = {};  // penanda cache untuk sprite FreeType

// Saat HarmonyOS aktif: teks ASCII pakai HarmonyOS Sans, sedangkan Jepang/Korea/non-ASCII tetap pakai .ttf SD!
static inline bool useUnicodeFor(const Font& f, const char* str) {
  if (!f.unicode || !tt::ready()) return false;
  if (gHarmonyOverride && !strHasNonAscii(str)) return false;
  return true;
}

// Geser sprite ke kanan sebesar q/4 piksel (interpolasi linear antar kolom).
static bool shiftSprite(Sprite& sp, int q) {
  const int W = sp.w + 1;
  uint8_t* out = (uint8_t*)ps_malloc((size_t)W * sp.h);
  if (!out) out = (uint8_t*)malloc((size_t)W * sp.h);
  if (!out) return false;
  for (int j = 0; j < sp.h; j++) {
    const uint8_t* src = sp.alpha + j * sp.w;
    uint8_t* dst = out + j * W;
    int prev = 0;
    for (int i = 0; i < W; i++) {
      int cur = (i < sp.w) ? src[i] : 0;
      dst[i] = (uint8_t)((cur * (4 - q) + prev * q + 2) >> 2);
      prev = cur;
    }
  }
  free(sp.alpha);
  sp.alpha = out;
  sp.w = W;
  return true;
}

static const Sprite* getSprite(const Font& f, const char* str, uint8_t phase = 0) {
  const uint16_t capKey = (uint16_t)(f.capPx * 64.0f + 0.5f);
  const bool useTT = useUnicodeFor(f, str);
  const GFXfont* keyFont = useTT ? &gUnicodeKey : resolveGfx(f.gfx);
  const uint32_t h = strHash(str);
  gUseClock++;
  for (int i = 0; i < CACHE_N; i++) {
    Sprite& sp = gCache[i];
    if (sp.used && sp.hash == h && sp.font == keyFont && sp.capKey == capKey && sp.phase == phase && strncmp(sp.str, str, 127) == 0) {
      sp.lastUse = gUseClock;
      return &sp;
    }
  }
  // Slot kosong atau yang paling lama tidak dipakai.
  int slot = 0;
  for (int i = 0; i < CACHE_N; i++) {
    if (!gCache[i].used) { slot = i; break; }
    if (gCache[i].lastUse < gCache[slot].lastUse) slot = i;
  }
  Sprite& sp = gCache[slot];
  if (sp.alpha) { free(sp.alpha); sp.alpha = nullptr; }
  sp.used = false;
  bool built = useTT
      ? tt::render(str, f.capPx, &sp.alpha, &sp.w, &sp.h, &sp.inkLeft, &sp.baseline)
      : buildSprite(sp, f, str);
  if (!built) return nullptr;
  if (phase > 0 && !shiftSprite(sp, phase)) { free(sp.alpha); sp.alpha = nullptr; return nullptr; }
  sp.used = true;
  sp.font = keyFont;
  sp.capKey = capKey;
  sp.phase = phase;
  sp.hash = h;
  strncpy(sp.str, str, 127);
  sp.str[127] = 0;
  sp.lastUse = gUseClock;
  return &sp;
}

static void blitSprite(Surface& s, const Sprite& sp, int ox, int oy, uint16_t c, uint8_t a,
                       const TextClip* clip) {
  int cx0 = 0, cx1 = s.w, cy0 = s.oy, cy1 = s.oy + s.h;
  uint8_t fade = 0;
  if (clip) {
    cx0 = max(cx0, (int)clip->x0); cx1 = min(cx1, (int)clip->x1);
    cy0 = max(cy0, (int)clip->y0); cy1 = min(cy1, (int)clip->y1);
    fade = clip->fade;
  }
  const uint32_t a1 = (uint32_t)a + 1;
  for (int j = 0; j < sp.h; j++) {
    const int sy = oy + j;
    if (sy < cy0 || sy >= cy1) continue;
    const uint8_t* row = sp.alpha + j * sp.w;
    for (int i = 0; i < sp.w; i++) {
      const uint8_t v = row[i];
      if (v == 0) continue;
      const int sx = ox + i;
      if (sx < cx0 || sx >= cx1) continue;
      uint32_t aa = (v * a1) >> 8;
      if (fade) {
        int d = min(sx - cx0, cx1 - 1 - sx);
        if (d < fade) aa = aa * (uint32_t)(d + 1) / (fade + 1);
      }
      if (aa) blendPixel(s, sx, sy, c, (uint8_t)aa);
    }
  }
}

int loadUnicodeFonts(const char* dir) {
  int n = tt::loadFonts(dir);
  if (n == 0) {
    // Cadangan: font yang disalin langsung ke root SD.
    char first[96];
    strncpy(first, tt::status(), sizeof(first) - 1);
    first[sizeof(first) - 1] = 0;
    n = tt::loadFonts("/");
    if (n == 0) Serial.printf("[Font] Status: %s\n", first);
  }
  return n;
}
const char* unicodeStatus() { return tt::status(); }
bool unicodeReady() { return tt::ready(); }
uint32_t utf8Next(const char*& p) { return tt::nextCodepoint(p); }

int utf8Clip(const char* s, int maxBytes) {
  int len = (int)strlen(s);
  if (len <= maxBytes) return len;
  len = maxBytes;
  while (len > 0 && ((uint8_t)s[len] & 0xC0) == 0x80) len--;  // jangan potong di byte lanjutan
  return len;
}

float textWidth(const Font& f, const char* str) {
  if (str == nullptr || *str == 0) return 0;
  if (useUnicodeFor(f, str)) return tt::measure(str, f.capPx);
  if (!ensureMask()) return 0;
  const GFXfont* gfx = resolveGfx(f.gfx);
  prepFont(gfx);
  int16_t bx, by;
  uint16_t bw, bh;
  gMask->getTextBounds(str, 0, 0, &bx, &by, &bw, &bh);
  return bw / fontScaleGfx(gfx, f.capPx);
}

void text(Surface& s, const Font& f, const char* str, float x, float baseline,
          uint16_t c, uint8_t a, const TextClip* clip, uint8_t shadowA) {
  if (str == nullptr || *str == 0 || a == 0) return;
  const Sprite* sp = getSprite(f, str);
  if (sp == nullptr) return;
  const int ox = (int)lroundf(x) - sp->inkLeft;
  const int oy = (int)lroundf(baseline) - sp->baseline;
  if (shadowA) blitSprite(s, *sp, ox + 1, oy + 1, 0x0000, shadowA, clip);
  blitSprite(s, *sp, ox, oy, c, a, clip);
}

void textSubpixel(Surface& s, const Font& f, const char* str, float x, float baseline,
                  uint16_t c, uint8_t a, const TextClip* clip, uint8_t shadowA) {
  if (str == nullptr || *str == 0 || a == 0) return;
  float xi = floorf(x);
  int q = (int)lroundf((x - xi) * 4.0f);
  if (q >= 4) { xi += 1.0f; q = 0; }
  const Sprite* sp = getSprite(f, str, (uint8_t)q);
  if (sp == nullptr) return;
  const int ox = (int)xi - sp->inkLeft;
  const int oy = (int)lroundf(baseline) - sp->baseline;
  if (shadowA) blitSprite(s, *sp, ox + 1, oy + 1, 0x0000, shadowA, clip);
  blitSprite(s, *sp, ox, oy, c, a, clip);
}

void textCentered(Surface& s, const Font& f, const char* str, float cx, float baseline,
                  uint16_t c, uint8_t a, const TextClip* clip, uint8_t shadowA) {
  float w = textWidth(f, str);
  text(s, f, str, cx - w * 0.5f, baseline, c, a, clip, shadowA);
}

}  // namespace wg
