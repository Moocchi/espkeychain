#ifndef SERIAL_TRANSFER_H
#define SERIAL_TRANSFER_H

// Transfer file ke SD card lewat kabel USB (Serial), tanpa card reader / WiFi.
// Protokol baris teks (diawali '#') dari PC:
//   #PUT <path> <ukuran>   -> device: "#READY"; lalu PC kirim blok <=4096 byte,
//                              tiap blok dibalas "#K"; akhir: "#DONE <ukuran> <crc32hex>"
//   #LS <folder>           -> daftar file: "#F <nama> <ukuran>" ... "#END"
//   #REBOOT                -> restart ESP32
// Panggil serialTransferPoll() dari loop() menu utama.

void serialTransferBegin();   // panggil sebelum Serial.begin()
void serialTransferPoll();
bool serialTransferTakeUiTest();  // true sekali setelah PC mengirim #UITEST

#endif
