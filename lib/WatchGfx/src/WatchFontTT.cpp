// WatchFontTT — teks Unicode (Jepang, Korea, Latin beraksen, dll.) memakai
// FreeType dan font .ttf dari SD card. Setiap karakter diambil dari font
// pertama (urut nama file) yang memiliki glyph-nya.

#include "WatchFontTT.h"
#include <SD.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H

namespace wg {
namespace tt {

// ─── Font & stream dari SD ───────────────────────────────────
static const int MAX_FONTS = 3;
struct FontSlot {
  File file;
  FT_StreamRec stream;
  FT_Face face;
  float capRatio;      // tinggi huruf kapital / em
  int32_t curSize26;   // ukuran aktif (26.6) supaya tidak di-set ulang terus
};
static FontSlot gFonts[MAX_FONTS];
static int gFontCount = 0;
static FT_Library gLib = nullptr;
static char gStatus[96] = "Belum dimuat";

// Cache blok file: FreeType membaca banyak potongan kecil (loca/glyf) dari SD.
static const uint32_t BLK = 1024;
static const int NBLK = 48;
struct Block {
  int8_t font;
  uint32_t idx;
  uint16_t len;
  uint32_t lastUse;
  uint8_t* data;
};
static Block gBlk[NBLK];
static uint32_t gBlkClock = 0;

static Block* getBlock(int fi, uint32_t idx) {
  gBlkClock++;
  int slot = 0;
  for (int i = 0; i < NBLK; i++) {
    if (gBlk[i].data && gBlk[i].font == fi && gBlk[i].idx == idx) {
      gBlk[i].lastUse = gBlkClock;
      return &gBlk[i];
    }
    if (gBlk[i].lastUse < gBlk[slot].lastUse) slot = i;
  }
  Block& b = gBlk[slot];
  if (!b.data) b.data = (uint8_t*)ps_malloc(BLK);
  if (!b.data) return nullptr;
  b.font = -1;  // tidak valid sampai pembacaan berhasil
  b.lastUse = 0;
  File& f = gFonts[fi].file;
  if (!f.seek(idx * BLK)) return nullptr;
  int n = f.read(b.data, BLK);
  if (n <= 0) return nullptr;
  b.font = fi;
  b.idx = idx;
  b.len = (uint16_t)n;
  b.lastUse = gBlkClock;
  return &b;
}

static unsigned long streamRead(FT_Stream st, unsigned long offset, unsigned char* buf, unsigned long count) {
  const int fi = (int)st->descriptor.value;
  if (count == 0) return offset <= st->size ? 0 : 1;  // operasi seek: 0 = OK
  File& f = gFonts[fi].file;
  if (count >= 4 * BLK) {  // bacaan besar (tabel cmap/hmtx) langsung dari file
    if (!f.seek(offset)) return 0;
    int n = f.read(buf, count);
    return n > 0 ? (unsigned long)n : 0;
  }
  unsigned long done = 0;
  while (done < count) {
    uint32_t pos = offset + done;
    Block* b = getBlock(fi, pos / BLK);
    uint32_t bo = pos % BLK;
    if (!b || bo >= b->len) break;
    uint32_t n = min((uint32_t)(count - done), (uint32_t)(b->len - bo));
    memcpy(buf + done, b->data + bo, n);
    done += n;
  }
  return done;
}

static void streamClose(FT_Stream) {}

int loadFonts(const char* dir) {
  if (gFontCount > 0) return gFontCount;
  if (!gLib && FT_Init_FreeType(&gLib) != 0) {
    gLib = nullptr;
    snprintf(gStatus, sizeof(gStatus), "FreeType gagal init");
    Serial.println("[Font] FreeType gagal diinisialisasi");
    return 0;
  }

  // Kumpulkan file .ttf lalu urutkan berdasarkan nama (urutan fallback).
  String names[8];
  int n = 0;
  File d = SD.open(dir);
  if (!d || !d.isDirectory()) {
    snprintf(gStatus, sizeof(gStatus), "Folder %s tidak ada", dir);
    Serial.printf("[Font] Folder %s tidak ada\n", dir);
    return 0;
  }
  File e = d.openNextFile();
  while (e && n < 8) {
    if (!e.isDirectory()) {
      String nm = String(e.name());
      int slash = nm.lastIndexOf('/');
      if (slash >= 0) nm = nm.substring(slash + 1);
      String low = nm; low.toLowerCase();
      if ((low.endsWith(".ttf") || low.endsWith(".ttc")) && !nm.startsWith(".")) names[n++] = nm;
    }
    e = d.openNextFile();
  }
  d.close();
  for (int i = 1; i < n; i++) {
    for (int j = i; j > 0 && names[j] < names[j - 1]; j--) { String t = names[j]; names[j] = names[j - 1]; names[j - 1] = t; }
  }

  if (n == 0) {
    snprintf(gStatus, sizeof(gStatus), "Tidak ada .ttf di %s", dir);
    Serial.printf("[Font] Tidak ada file .ttf di %s\n", dir);
    return 0;
  }
  String base = String(dir);
  if (!base.endsWith("/")) base += "/";
  String loaded = "";
  for (int i = 0; i < n && gFontCount < MAX_FONTS; i++) {
    FontSlot& s = gFonts[gFontCount];
    String path = base + names[i];
    s.file = SD.open(path, FILE_READ);
    if (!s.file) continue;
    memset(&s.stream, 0, sizeof(s.stream));
    s.stream.size = s.file.size();
    s.stream.descriptor.value = gFontCount;
    s.stream.read = streamRead;
    s.stream.close = streamClose;

    FT_Open_Args args;
    memset(&args, 0, sizeof(args));
    args.flags = FT_OPEN_STREAM;
    args.stream = &s.stream;
    s.face = nullptr;
    FT_Error err = FT_Open_Face(gLib, &args, 0, &s.face);
    if (err != 0 || !s.face) {
      Serial.printf("[Font] Gagal membuka %s (err=%d). Pakai .ttf (outline TrueType), bukan .otf.\n", path.c_str(), err);
      snprintf(gStatus, sizeof(gStatus), "Gagal: %s (err %d)", names[i].c_str(), err);
      s.file.close();
      continue;
    }
    FT_Select_Charmap(s.face, FT_ENCODING_UNICODE);
    s.capRatio = 0.72f;
    TT_OS2* os2 = (TT_OS2*)FT_Get_Sfnt_Table(s.face, ft_sfnt_os2);
    if (os2 && os2->version >= 2 && os2->sCapHeight > 0 && s.face->units_per_EM > 0) {
      s.capRatio = (float)os2->sCapHeight / s.face->units_per_EM;
    }
    s.curSize26 = 0;
    Serial.printf("[Font] %s dimuat (%ld glyph)\n", names[i].c_str(), (long)s.face->num_glyphs);
    if (loaded.length()) loaded += ", ";
    loaded += names[i];
    gFontCount++;
  }
  if (gFontCount > 0) snprintf(gStatus, sizeof(gStatus), "%d font: %s", gFontCount, loaded.c_str());
  return gFontCount;
}

bool ready() { return gFontCount > 0; }
const char* status() { return gStatus; }

// ─── Cache glyph (direct-mapped) ─────────────────────────────
struct Glyph {
  bool used;
  uint8_t font;
  uint16_t size10;   // ukuran ppem x10
  uint32_t cp;
  uint8_t* bmp;
  int16_t w, h, left, top;
  float adv;
};
static const int GCACHE = 512;
static Glyph gGlyph[GCACHE];
static uint8_t gLut[256];
static bool gLutReady = false;

static int pickFont(uint32_t cp) {
  for (int i = 0; i < gFontCount; i++) {
    if (FT_Get_Char_Index(gFonts[i].face, cp) != 0) return i;
  }
  return -1;
}

// Fallback huruf Latin beraksen (Vietnam, Eropa, dll.) ke huruf ASCII dasar
// apabila file .ttf di SD belum memiliki glyph aksen tersebut.
static uint32_t fallbackBaseLatin(uint32_t cp) {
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

static int resolveGlyphFont(uint32_t& cp) {
  int fi = pickFont(cp);
  if (fi >= 0) return fi;
  uint32_t base = fallbackBaseLatin(cp);
  if (base != 0) {
    fi = pickFont(base);
    if (fi >= 0) {
      cp = base;
      return fi;
    }
  }
  return -1;
}

// Huruf CJK/Hangul/kana memenuhi tinggi em, jadi terlihat lebih besar dari
// huruf Latin pada ukuran yang sama -> diperkecil sedikit agar seimbang.
static inline bool isWideScript(uint32_t cp) {
  return (cp >= 0x2E80 && cp <= 0xD7AF) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFF00 && cp <= 0xFFEF);
}

static const Glyph* getGlyph(int fi, uint32_t cp, float capPx) {
  FontSlot& fs = gFonts[fi];
  const float ppem = capPx / fs.capRatio * (isWideScript(cp) ? 0.9f : 1.0f);
  const uint16_t size10 = (uint16_t)(ppem * 10.0f + 0.5f);
  const uint32_t h = (cp * 2654435761u) ^ ((uint32_t)fi * 0x9E37u) ^ ((uint32_t)size10 * 0x85EBu);
  Glyph& g = gGlyph[(h >> 7) & (GCACHE - 1)];
  if (g.used && g.font == fi && g.cp == cp && g.size10 == size10) return &g;

  if (g.bmp) { free(g.bmp); g.bmp = nullptr; }
  g.used = false;
  const int32_t size26 = (int32_t)size10 * 64 / 10;
  if (fs.curSize26 != size26) {
    if (FT_Set_Char_Size(fs.face, 0, size26, 72, 72) != 0) return nullptr;
    fs.curSize26 = size26;
  }
  FT_UInt gi = FT_Get_Char_Index(fs.face, cp);
  if (FT_Load_Glyph(fs.face, gi, FT_LOAD_RENDER | FT_LOAD_NO_HINTING) != 0) return nullptr;
  FT_GlyphSlot sl = fs.face->glyph;
  const FT_Bitmap& bm = sl->bitmap;
  g.w = bm.width;
  g.h = bm.rows;
  g.left = sl->bitmap_left;
  g.top = sl->bitmap_top;
  g.adv = sl->advance.x / 64.0f;
  if (g.w > 0 && g.h > 0 && bm.pixel_mode == FT_PIXEL_MODE_GRAY) {
    g.bmp = (uint8_t*)ps_malloc((size_t)g.w * g.h);
    if (g.bmp) {
      for (int r = 0; r < g.h; r++) memcpy(g.bmp + r * g.w, bm.buffer + r * bm.pitch, g.w);
    } else {
      g.w = g.h = 0;
    }
  } else {
    g.w = g.h = 0;
  }
  g.font = fi;
  g.cp = cp;
  g.size10 = size10;
  g.used = true;
  return &g;
}

// ─── UTF-8 ───────────────────────────────────────────────────
uint32_t nextCodepoint(const char*& p) {
  uint8_t c = (uint8_t)*p;
  if (c == 0) return 0;
  p++;
  if (c < 0x80) return c;
  int n;
  uint32_t cp;
  if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1F; }
  else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0F; }
  else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07; }
  else return 0xFFFD;
  for (int i = 0; i < n; i++) {
    if (((uint8_t)*p & 0xC0) != 0x80) return 0xFFFD;  // urutan terpotong
    cp = (cp << 6) | ((uint8_t)*p++ & 0x3F);
  }
  return cp;
}

// ─── Ukur & render ───────────────────────────────────────────
struct Bounds { float minX, maxX; int top, bottom; bool any; };

static Bounds measureRun(const char* str, float capPx) {
  Bounds b = {1e9f, -1e9f, 0, 0, false};
  float pen = 0;
  const char* p = str;
  while (*p) {
    uint32_t cp = nextCodepoint(p);
    int fi = resolveGlyphFont(cp);
    if (fi < 0) continue;  // tidak ada font yang punya karakter ini
    const Glyph* g = getGlyph(fi, cp, capPx);
    if (!g) continue;
    if (g->w > 0) {
      float x = roundf(pen) + g->left;
      b.minX = min(b.minX, x);
      b.maxX = max(b.maxX, x + g->w);
      b.top = max(b.top, (int)g->top);
      b.bottom = max(b.bottom, g->h - g->top);
      b.any = true;
    }
    pen += g->adv;
  }
  return b;
}

float measure(const char* str, float capPx) {
  if (!ready() || !str || !*str) return 0;
  Bounds b = measureRun(str, capPx);
  return b.any ? (b.maxX - b.minX) : 0;
}

bool render(const char* str, float capPx, uint8_t** alpha, int16_t* w, int16_t* h,
            int16_t* inkLeft, int16_t* baseline) {
  if (!ready() || !str || !*str) return false;
  if (!gLutReady) {
    for (int i = 0; i < 256; i++) gLut[i] = (uint8_t)(255.0f * powf(i / 255.0f, 0.85f) + 0.5f);
    gLutReady = true;
  }
  Bounds b = measureRun(str, capPx);
  if (!b.any) return false;
  const int P = 1;
  const int minX = (int)b.minX;
  const int W = (int)b.maxX - minX + 2 * P;
  const int H = b.top + b.bottom + 2 * P;
  uint8_t* out = (uint8_t*)ps_calloc((size_t)W * H, 1);
  if (!out) out = (uint8_t*)calloc((size_t)W * H, 1);
  if (!out) return false;

  float pen = 0;
  const char* p = str;
  while (*p) {
    uint32_t cp = nextCodepoint(p);
    int fi = resolveGlyphFont(cp);
    if (fi < 0) continue;
    const Glyph* g = getGlyph(fi, cp, capPx);
    if (!g) continue;
    if (g->bmp) {
      const int gx = (int)roundf(pen) + g->left - minX + P;
      const int gy = P + b.top - g->top;
      for (int r = 0; r < g->h; r++) {
        int y = gy + r;
        if (y < 0 || y >= H) continue;
        const uint8_t* src = g->bmp + r * g->w;
        uint8_t* dst = out + y * W;
        for (int c = 0; c < g->w; c++) {
          int x = gx + c;
          if (x < 0 || x >= W || src[c] == 0) continue;
          int v = dst[x] + gLut[src[c]];
          dst[x] = v > 255 ? 255 : v;
        }
      }
    }
    pen += g->adv;
  }
  *alpha = out;
  *w = W;
  *h = H;
  *inkLeft = P;
  *baseline = P + b.top;
  return true;
}

}  // namespace tt
}  // namespace wg
