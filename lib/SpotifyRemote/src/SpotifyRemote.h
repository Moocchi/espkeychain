#pragma once

#include <Arduino.h>
#include <Adafruit_GFX.h>

class SpotifyRemoteClass {
public:
    // Fungsi kirim persegi ke layar: px = piksel kiri-atas, stride = jarak antar baris (piksel).
    typedef void (*PushRectFn)(int16_t x, int16_t y, int16_t w, int16_t h, const uint16_t* px, int16_t stride);

    // Jika diset, frame penuh (fade, ganti background) dikirim langsung per pita
    // oleh update() dan update() mengembalikan false untuk frame itu.
    void setPushRect(PushRectFn fn);
    // Initialize BLE Server
    void begin();

    // Stop BLE Server and free memory
    void end();

    // Panggil sekali tiap kali masuk layar Spotify (reset fokus & paksa redraw).
    void enterScreen();

    // Panggil terus di loop layar Spotify. Mengembalikan true jika canvas
    // baru digambar ulang dan baris getDirtyRows() perlu di-push ke display.
    // btnAction: 0 = none, 1 = tap (pindah fokus), 2 = double tap (eksekusi),
    //            3 = hold (toggle mode lirik)
    bool update(int btnAction, GFXcanvas16* canvas);

    // Baris yang berubah pada frame terakhir (selalu selebar layar). Push hanya
    // baris ini ke display: buf + y0*240, tinggi h.
    void getDirtyRows(int16_t& y0, int16_t& h);

    // Pita-pita baris yang berubah (bisa lebih dari satu, mis. judul di atas + lirik
    // di bawah). Mengembalikan jumlah pita; kirim masing-masing ke display.
    int getDirtyRanges(int16_t* y0, int16_t* h, int maxCount);
    void debugPushTime(uint32_t us, bool full);  // statistik uji performa

    // Uji performa: isi judul/artis contoh, cetak fps ke Serial tiap detik,
    // lalu keluar otomatis setelah durationMs.
    void debugBegin(const char* title, const char* artist, uint32_t durationMs);

    // true sekali setelah user memilih "•••" (keluar ke menu).
    bool exitRequested();

    // Panggil saat keluar dari layar Spotify (membebaskan memori GIF background).
    void leaveScreen();

    // Panggil selama sensor sentuh ditekan (langsung memunculkan UI yang tersembunyi).
    void notifyTouch();

    // Pengaturan layar musik (tersimpan di NVS)
    bool getAutoHide();                         // UI memudar setelah 10 dtk idle
    void setAutoHide(bool on);
    String getDefaultBackground();              // "" = gradient, selain itu nama file di SD
    void setDefaultBackground(const String& path);

    // Snapshot data lagu & lirik live untuk layar Proto Musik
    struct TrackSnapshot {
        char     title[128];
        char     artist[128];
        char     lyricPrev[128];
        char     lyricActive[128];
        char     lyricNext[128];
        char     lyricWords[384];
        uint32_t lyricWordsRecvMs;
        uint32_t lyricWordsVersion;
        uint32_t durationSec;
        uint32_t positionSec;
        uint32_t lastPosUpdateMs;
        bool     isPlaying;
        bool     bleConnected;
    };
    void getTrackSnapshot(TrackSnapshot& out);
    const uint16_t* getAlbumArtBuffer();
    uint32_t getAlbumArtVersion();
    void sendPrev();
    void sendPlayPause();
    void sendNext();

    // BLE Status & Info
    bool isConnected();
    bool isTimeSyncedByBle();
    uint32_t getBleTimeSyncVersion();
    String getDeviceName();
    bool isReceivingMedia();
    bool isTransferRequested();
    bool takeWifiApRequest();
    bool takeWifiStopRequest();
    void processBleMediaTransfer();
    int getMediaProgress();

    // Draw BLE status / receiving screens
    void drawBleStatusScreen(Adafruit_GFX* display);
    void drawBleReceivingScreen(Adafruit_GFX* display);
};

extern SpotifyRemoteClass SpotifyRemote;
