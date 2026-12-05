#ifndef SETTINGS_UI_H
#define SETTINGS_UI_H

// Jumlah total item di menu Settings
static constexpr int SETTINGS_ITEM_COUNT = 14;

enum SettingsExitAction {
    SETTINGS_ACT_EXIT = 0,     // Tahan tombol -> kembali ke Main Menu
    SETTINGS_ACT_WIFI = 1,     // User memilih WiFi -> scan & pilih jaringan
    SETTINGS_ACT_BT   = 2,     // User memilih Bluetooth -> tampilkan info BT
    SETTINGS_ACT_MEDIA_RECV = 3 // Transfer media BLE masuk -> keluar segera
};

// Jalankan layar Settings 60 FPS interaktif (spring physics, smooth edit mode,
// non-blocking input, cached NVS, & 16-row DMA SRAM streaming).
// startIdx: indeks awal (akan diperbarui ke indeks terakhir saat keluar).
SettingsExitAction runSettingsUi(int& startIdx);

#endif
