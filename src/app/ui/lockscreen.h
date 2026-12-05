#ifndef LOCKSCREEN_H
#define LOCKSCREEN_H

#include <Arduino.h>

// Sinkronisasi waktu & tanggal NTP (WIB UTC+7) saat boot memakai Wi-Fi terakhir
// yang tersimpan di Preferences ("sys"). Bisa dilewati kapan saja dengan menahan tombol.
void lockscreenSyncBootNtp();

// Jalankan layar Lockscreen bergaya CMF Watch Pro 2 (240x240 bulat, full anti-aliasing).
// Kontrol: 1x klik = bangunkan layar, 2x klik = swipe ke atas (unlock) me-reveal layar di bawahnya.
// revealBuf (opsional, 240x240 RGB565): jika nullptr, otomatis me-reveal Main Menu (canvas 128x64).
void runLockscreen(const uint16_t* revealBuf = nullptr);

// Daftar file gambar statis non-GIF & non-folder (.qoi / .bin) di root SD card.
int lockscreenListBgFiles(String* out, int maxCount);

// Ambil / simpan nama file background Lockscreen di Preferences ("sys" -> "lock_bg").
// String kosong "" = latar hitam OLED murni.
String getLockscreenBg();
void setLockscreenBg(const String& filename);

// Auto-lockscreen setelah idle (tanpa interaksi): 10, 15, 30 detik, atau 0 (OFF). Default 15s.
uint16_t getLockTimeoutSec();
void setLockTimeoutSec(uint16_t seconds);
void lockscreenTouchActivity();
bool lockscreenShouldAutoLock();

// Dynamic Color (warna elemen UI lockscreen otomatis mengikuti warna dominan wallpaper SD)
bool getLockDynamicColor();
void setLockDynamicColor(bool enable);

// Pilihan font untuk Lockscreen & kedua UI Musik (0 = Default FreeSans, 1 = HarmonyOS Sans)
uint8_t getUiFontStyle();
void setUiFontStyle(uint8_t style);

// Pilihan gaya Lockscreen (1 = Classic CMF, 2 = Horizon Minimalis dengan gradient waktu)
uint8_t getLockUiStyle();
void setLockUiStyle(uint8_t style);

// Pilihan sumber sinkronisasi jam saat boot (0 = BT dari HP, 1 = WiFi NTP)
uint8_t getBootSyncMode();
void setBootSyncMode(uint8_t mode);

#endif // LOCKSCREEN_H
