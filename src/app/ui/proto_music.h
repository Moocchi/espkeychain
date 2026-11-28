#ifndef PROTO_MUSIC_H
#define PROTO_MUSIC_H

#include <Arduino.h>

// Jalankan layar Music UI 2 (60 FPS Smartwatch UI dengan ambient blur,
// outer halftone / animated wave timer ring, circular album art, dome kaca bawah, & mode lirik).
// Kontrol: 1x Klik = pindah fokus (PLAY -> NEXT -> PREV -> LIRIK),
//          2x Klik = eksekusi / toggle lirik, Tahan = kembali ke Main Menu.
void runProtoMusic();

// Pengaturan tampilan Spotify Remote (tersimpan di NVS "sys"):
// style: 1 = UI 1 (Spotify Classic), 2 = UI 2 (New Watch Music UI)
uint8_t getMusicUiStyle();
void setMusicUiStyle(uint8_t style);

// Pengaturan ring timer luar pada Music UI 2 (tersimpan di NVS "sys"):
// style: 0 = Halftone (statis seperti referensi), 1 = Wave (animasi gelombang 60 FPS)
uint8_t getMusicRingStyle();
void setMusicRingStyle(uint8_t style);

#endif
