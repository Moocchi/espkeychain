#pragma once
// Renderer teks Unicode (FreeType + font .ttf dari SD). Dipakai internal oleh WatchGfx.
#include <Arduino.h>

namespace wg {
namespace tt {

int  loadFonts(const char* dir);     // muat .ttf di folder (urut nama = urutan fallback)
bool ready();                        // true jika minimal satu font berhasil dimuat
const char* status();                // ringkasan hasil pemuatan font (untuk diagnostik)
float measure(const char* utf8, float capPx);
bool render(const char* utf8, float capPx, uint8_t** alpha, int16_t* w, int16_t* h,
            int16_t* inkLeft, int16_t* baseline);
uint32_t nextCodepoint(const char*& p);  // dekode UTF-8, maju ke karakter berikutnya

}  // namespace tt
}  // namespace wg
