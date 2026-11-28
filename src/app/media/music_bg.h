#ifndef MUSIC_BG_H
#define MUSIC_BG_H

#include <Arduino.h>

// Background default layar Spotify Remote dari SD card (dipakai saat lagu
// belum punya album art). Mendukung gambar statis (.bin/.qoi) dan GIF animasi.

// Daftar file gambar/GIF di root SD (nama tanpa '/'). Mengembalikan jumlah.
int musicBgListFiles(String* out, int maxCount);

// Fungsi di bawah dipanggil oleh library SpotifyRemote.
bool musicBgOpen(const char* path, uint16_t* dst);          // muat frame pertama ke dst (240x240)
bool musicBgIsAnimated();
bool musicBgNextFrame(uint16_t* dst, unsigned long now);     // true jika frame baru ditulis
void musicBgClose();                                          // bebaskan memori decoder GIF

#endif
