#ifndef UI_CANVAS_H
#define UI_CANVAS_H

#include "../core/app_config.h"

// Canvas 16-bit ringan yang bisa membungkus buffer eksternal ATAU mengalokasikan
// buffer di PSRAM (bukan internal SRAM 115 KB yang rawan gagal malloc saat BT/WiFi aktif!).
class PsramCanvas16 : public Adafruit_GFX {
public:
    PsramCanvas16(int16_t w, int16_t h, uint16_t* externalBuf = nullptr)
        : Adafruit_GFX(w, h), _buf(externalBuf), _ownsBuf(externalBuf == nullptr) {
        if (_ownsBuf) {
            size_t bytes = (size_t)w * (size_t)h * sizeof(uint16_t);
            _buf = (uint16_t*)ps_malloc(bytes);
            if (!_buf) _buf = (uint16_t*)malloc(bytes);
            if (_buf) memset(_buf, 0, bytes);
        }
    }

    ~PsramCanvas16() override {
        if (_ownsBuf && _buf) {
            free(_buf);
            _buf = nullptr;
        }
    }

    uint16_t* getBuffer() const { return _buf; }

    void drawPixel(int16_t x, int16_t y, uint16_t color) override {
        if (!_buf || x < 0 || y < 0 || x >= _width || y >= _height) return;
        _buf[(size_t)y * _width + x] = color;
    }

    void fillScreen(uint16_t color) override {
        if (!_buf) return;
        size_t total = (size_t)_width * (size_t)_height;
        if (color == 0 || color == 0xFFFF) {
            memset(_buf, color & 0xFF, total * sizeof(uint16_t));
        } else {
            for (size_t i = 0; i < total; i++) _buf[i] = color;
        }
    }

    void drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t color) override {
        if (!_buf || y < 0 || y >= _height || w <= 0) return;
        if (x < 0) { w += x; x = 0; }
        if (x + w > _width) w = _width - x;
        if (w <= 0) return;
        uint16_t* row = &_buf[(size_t)y * _width + x];
        for (int16_t i = 0; i < w; i++) row[i] = color;
    }

    void drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t color) override {
        if (!_buf || x < 0 || x >= _width || h <= 0) return;
        if (y < 0) { h += y; y = 0; }
        if (y + h > _height) h = _height - y;
        if (h <= 0) return;
        for (int16_t i = 0; i < h; i++) {
            _buf[(size_t)(y + i) * _width + x] = color;
        }
    }

    void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) override {
        if (!_buf || w <= 0 || h <= 0) return;
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > _width) w = _width - x;
        if (y + h > _height) h = _height - y;
        if (w <= 0 || h <= 0) return;
        for (int16_t r = 0; r < h; r++) {
            uint16_t* row = &_buf[(size_t)(y + r) * _width + x];
            for (int16_t c = 0; c < w; c++) row[c] = color;
        }
    }

private:
    uint16_t* _buf;
    bool _ownsBuf;
};

void canvasDisplay();
void renderMenuCanvas();
void renderMenuToBuffer(uint16_t* dst240);
void drawMenu();
String utf8TrimChars(const String& s, int maxChars);
String utf8FoldToAscii(const String& s);
void drawMenuString(PsramCanvas16& gfx, int x, int y, int maxX, uint16_t color, const String& text);
void showStatusScreen(const char* title,
                      const char* line1,
                      const char* line2 = nullptr,
                      const char* line3 = nullptr,
                      const char* footerHint = nullptr);
void showSystemInfo(bool waitForKey);
void setContrast(uint8_t level);

#endif
