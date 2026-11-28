#ifndef PROTO_MENU_H
#define PROTO_MENU_H

#include <Arduino.h>

// Prototipe menu rotary dial (gaya mode dial kamera di sisi kiri layar bulat).
// Kontrol: 1x klik = putar dial ke item berikutnya, 2x klik = pilih item,
//          tahan 500ms = keluar kembali ke Main Menu.
// Mengembalikan index menu utama (0..7) yang dipilih, atau -1 jika batal/keluar.
int runProtoMenu(int initialIndex = 0);

#endif // PROTO_MENU_H
