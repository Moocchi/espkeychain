#include "music_bg.h"
#include "media_bin.h"
#include "../core/app_config.h"

// ─── Decoder GIF khusus background (terpisah dari pemutar media) ───
static AnimatedGIF bgGif;
static bool     gifOpen = false;
static uint8_t* gifData = nullptr;    // seluruh file GIF di PSRAM
static uint8_t* gifFrameBuf = nullptr; // [indeks canvas][RGB565 canvas] (mode COOKED)
static int      gifW = 0, gifH = 0;
static unsigned long nextFrameAt = 0;

static void* psAlloc(uint32_t size) { return ps_malloc(size); }
static void  psFree(void* p) { if (p) free(p); }

int musicBgListFiles(String* out, int maxCount) {
    int n = 0;
    File root = SD.open("/");
    if (!root) return 0;
    File f = root.openNextFile();
    while (f && n < maxCount) {
        if (!f.isDirectory()) {
            String name = String(f.name());
            if (name.startsWith("/")) name = name.substring(1);
            String low = name; low.toLowerCase();
            if (low.endsWith(".gif") || low.endsWith(".qoi") || low.endsWith(".bin")) out[n++] = name;
        }
        f = root.openNextFile();
    }
    root.close();
    return n;
}

// Salin canvas GIF (RGB565) ke buffer 240x240: tengah, crop jika lebih besar.
static void copyGifCanvas(uint16_t* dst) {
    const uint16_t* src = (const uint16_t*)(gifFrameBuf + (size_t)gifW * gifH);
    const int sx0 = gifW > 240 ? (gifW - 240) / 2 : 0;
    const int sy0 = gifH > 240 ? (gifH - 240) / 2 : 0;
    const int dx0 = gifW < 240 ? (240 - gifW) / 2 : 0;
    const int dy0 = gifH < 240 ? (240 - gifH) / 2 : 0;
    const int cw = min(gifW, 240), ch = min(gifH, 240);
    if (cw < 240 || ch < 240) memset(dst, 0, 240 * 240 * 2);
    for (int y = 0; y < ch; y++) {
        memcpy(dst + (dy0 + y) * 240 + dx0, src + (size_t)(sy0 + y) * gifW + sx0, cw * 2);
    }
}

static bool decodeNextGifFrame(uint16_t* dst, unsigned long now) {
    int delayMs = 0;
    if (!bgGif.playFrame(false, &delayMs, NULL)) {
        // Frame terakhir / error -> ulang dari awal.
        bgGif.reset();
        if (!bgGif.playFrame(false, &delayMs, NULL)) return false;
    }
    copyGifCanvas(dst);
    if (delayMs < 20) delayMs = 20;    // batasi ~50 fps
    nextFrameAt = now + delayMs;
    return true;
}

void musicBgClose() {
    if (gifOpen) {
        bgGif.close();
        bgGif.freeTurboBuf(psFree);
        gifOpen = false;
    }
    if (gifFrameBuf) { free(gifFrameBuf); gifFrameBuf = nullptr; }
    if (gifData) { free(gifData); gifData = nullptr; }
}

bool musicBgOpen(const char* path, uint16_t* dst) {
    musicBgClose();
    if (path == nullptr || path[0] == 0 || dst == nullptr) return false;

    String p = path[0] == '/' ? String(path) : "/" + String(path);
    String low = p; low.toLowerCase();
    if (!low.endsWith(".gif")) {
        bool ok = loadImageFile(p, dst);
        Serial.printf("[MusicBG] Gambar %s: %s\n", p.c_str(), ok ? "OK" : "GAGAL");
        return ok;
    }

    // GIF: muat seluruh file ke PSRAM supaya decode tiap frame tidak membaca SD.
    File f = SD.open(p, FILE_READ);
    if (!f) return false;
    size_t size = f.size();
    if (size == 0) { f.close(); return false; }

    mediaReleaseCache();  // kosongkan cache animasi media agar PSRAM cukup
    gifData = (uint8_t*)ps_malloc(size);
    if (!gifData) { f.close(); Serial.println("[MusicBG] PSRAM tidak cukup untuk GIF"); return false; }
    size_t got = 0;
    while (got < size) {
        int n = f.read(gifData + got, min((size_t)8192, size - got));
        if (n <= 0) break;
        got += n;
    }
    f.close();
    if (got != size) { musicBgClose(); return false; }

    bgGif.begin(GIF_PALETTE_RGB565_LE);
    bgGif.allocTurboBuf(psAlloc);
    if (!bgGif.open(gifData, (int)size, NULL)) {
        Serial.printf("[MusicBG] GIF gagal dibuka (err=%d)\n", bgGif.getLastError());
        bgGif.freeTurboBuf(psFree);
        musicBgClose();
        return false;
    }
    gifOpen = true;
    gifW = bgGif.getCanvasWidth();
    gifH = bgGif.getCanvasHeight();
    gifFrameBuf = (uint8_t*)ps_malloc((size_t)gifW * gifH * 3);
    if (!gifFrameBuf) { musicBgClose(); return false; }
    memset(gifFrameBuf, 0, (size_t)gifW * gifH * 3);
    bgGif.setFrameBuf(gifFrameBuf);
    bgGif.setDrawType(GIF_DRAW_COOKED);

    if (!decodeNextGifFrame(dst, millis())) { musicBgClose(); return false; }
    Serial.printf("[MusicBG] GIF %s (%dx%d) aktif\n", p.c_str(), gifW, gifH);
    return true;
}

bool musicBgIsAnimated() {
    return gifOpen;
}

bool musicBgNextFrame(uint16_t* dst, unsigned long now) {
    if (!gifOpen || (long)(now - nextFrameAt) < 0) return false;
    return decodeNextGifFrame(dst, now);
}
