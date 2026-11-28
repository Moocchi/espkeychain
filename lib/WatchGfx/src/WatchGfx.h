#pragma once
// WatchGfx — primitive anti-aliased untuk UI ala smartwatch di framebuffer RGB565.
// Semua fungsi menggambar langsung ke buffer (mis. GFXcanvas16::getBuffer()),
// lalu buffer di-push sekali ke layar. Koordinat memakai float: piksel (x,y)
// menutupi area [x, x+1) x [y, y+1), sehingga titik tengah layar 240x240 = (120,120).

#include <Arduino.h>
#include <Adafruit_GFX.h>

namespace wg {

struct Surface {
  uint16_t* buf;
  int16_t w;
  int16_t h;
  int16_t oy;   // baris layar untuk buf[0] (0 = buffer layar penuh). Hanya
                // blendPixel & teks yang mendukung oy != 0 (dipakai buffer pita).
};

static inline uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// Campur dua warna RGB565. a = 0..255 (0 = bg, 255 = fg).
// Presisi alpha 6-bit (65 level) agar tepi anti-aliasing tidak bertangga.
static inline uint16_t blend(uint16_t bg, uint16_t fg, uint8_t a) {
  uint32_t a6 = ((uint32_t)a + 2) >> 2;  // 0..64
  if (a6 > 64) a6 = 64;
  uint32_t inv = 64 - a6;
  uint32_t rb = (((uint32_t)(fg & 0xF81F) * a6 + (uint32_t)(bg & 0xF81F) * inv) >> 6) & 0xF81F;
  uint32_t g  = (((uint32_t)(fg & 0x07E0) * a6 + (uint32_t)(bg & 0x07E0) * inv) >> 6) & 0x07E0;
  return (uint16_t)(rb | g);
}

static inline void blendPixel(Surface& s, int x, int y, uint16_t c, uint8_t a) {
  y -= s.oy;
  if ((unsigned)x >= (unsigned)s.w || (unsigned)y >= (unsigned)s.h || a == 0) return;
  uint16_t* p = &s.buf[y * s.w + x];
  *p = (a == 255) ? c : blend(*p, c, a);
}

// Gelapkan seluruh baris buffer: alpha per baris (0 = tidak berubah).
void darkenRows(uint16_t* buf, int w, int h, const uint8_t* rowAlpha);

void fillCircle(Surface& s, float cx, float cy, float r, uint16_t c, uint8_t a = 255);

// Busur dengan ujung bulat. Sudut dalam derajat, 0 = jam 12, searah jarum jam.
// sweepDeg >= 360 menggambar cincin penuh.
void arc(Surface& s, float cx, float cy, float r, float thick,
         float startDeg, float sweepDeg, uint16_t c, uint8_t a = 255);

// Bounding-box piksel sebuah busur (termasuk tebal & anti-aliasing).
void arcBounds(float cx, float cy, float r, float thick, float startDeg, float sweepDeg,
               int& x0, int& y0, int& x1, int& y1);

void fillTriangle(Surface& s, float x0, float y0, float x1, float y1,
                  float x2, float y2, uint16_t c, uint8_t a = 255);

void fillRoundRect(Surface& s, float x, float y, float w, float h, float r,
                   uint16_t c, uint8_t a = 255);

// ─── Teks anti-aliased ───────────────────────────────────────
// Glyph font Adafruit (sebaiknya ukuran 24pt) dirender lalu diperkecil dengan
// skala pecahan memakai perhitungan luas piksel yang eksak -> tepi huruf halus.
// Ukuran ditentukan lewat tinggi huruf kapital (capPx) dalam piksel layar.
// Hasil render disimpan di cache, jadi teks yang sama tidak dirender ulang.
struct Font {
  const GFXfont* gfx;
  float capPx;   // tinggi huruf 'H' yang diinginkan di layar
  bool unicode;  // true = pakai font .ttf dari SD (jika ada) -> Jepang/Korea/ā dll.
};

// Muat font .ttf dari folder SD (mis. "/fonts"). Urutan nama file = urutan
// fallback per karakter. Mengembalikan jumlah font yang berhasil dimuat.
int loadUnicodeFonts(const char* dir);
bool unicodeReady();
const char* unicodeStatus();  // mis. "2 font: NotoSansJP-Bold.ttf, ..." atau pesan error

// Potong string UTF-8 ke maksimal `maxBytes` byte tanpa memotong di tengah karakter.
int utf8Clip(const char* s, int maxBytes);

// Dekode satu karakter UTF-8 dan majukan pointer.
uint32_t utf8Next(const char*& p);

struct TextClip {
  int16_t x0, x1;   // batas horizontal (inklusif x0, eksklusif x1)
  int16_t y0, y1;   // batas vertikal
  uint8_t fade;     // lebar fade di tepi kiri/kanan (px), 0 = tanpa fade
};

// Aktifkan / nonaktifkan penggantian font Latin ke HarmonyOS Sans (untuk Lockscreen & Music UI).
// Karakter non-ASCII (Jepang, Korea, dll.) tetap memakai font .ttf dari SD card.
void setHarmonyOverride(bool enable);
bool isHarmonyOverride();

// Lebar tinta teks dalam piksel layar.
float textWidth(const Font& f, const char* str);

// x = sisi kiri tinta teks, baseline = garis dasar (keduanya dibulatkan ke piksel).
void text(Surface& s, const Font& f, const char* str, float x, float baseline,
          uint16_t c, uint8_t a = 255, const TextClip* clip = nullptr, uint8_t shadowA = 0);

// Seperti text(), tapi posisi x dihormati sampai 1/4 piksel (untuk teks
// bergerak/marquee agar geraknya mulus, bukan melompat 1 piksel).
void textSubpixel(Surface& s, const Font& f, const char* str, float x, float baseline,
                  uint16_t c, uint8_t a = 255, const TextClip* clip = nullptr, uint8_t shadowA = 0);

// Sama seperti text(), tapi x = titik tengah horizontal.
void textCentered(Surface& s, const Font& f, const char* str, float cx, float baseline,
                  uint16_t c, uint8_t a = 255, const TextClip* clip = nullptr, uint8_t shadowA = 0);

}  // namespace wg
