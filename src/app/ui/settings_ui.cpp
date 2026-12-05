#include "settings_ui.h"
#include <math.h>
#include <WiFi.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include "../core/app_config.h"
#include "../core/app_state.h"
#include "../core/wifi_transfer.h"
#include "../core/serial_transfer.h"
#include "../input/input.h"
#include "../media/music_bg.h"
#include "backlight.h"
#include "lockscreen.h"
#include "proto_music.h"
#include "ui_canvas.h"
#include "SpotifyRemote.h"

namespace {

constexpr int SCREEN_SZ = 240;

static uint16_t* allocSramStrip() {
    uint16_t* p = (uint16_t*)heap_caps_malloc(SCREEN_SZ * 16 * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!p) p = (uint16_t*)malloc(SCREEN_SZ * 16 * sizeof(uint16_t));
    return p;
}

static void pushRoundFrame(const uint16_t* buf, uint16_t* stripSram) {
    display.startWrite();
    for (int by = 0; by < SCREEN_SZ; by += 16) {
        int bh = min(16, SCREEN_SZ - by);
        float dy = (by + bh <= 120) ? (float)(120 - (by + bh)) : (by >= 120 ? (float)(by - 120) : 0.0f);
        int half = (int)ceilf(sqrtf(max(0.0f, 120.0f * 120.0f - dy * dy))) + 1;
        int x0 = max(0, 120 - half);
        int w  = min(SCREEN_SZ, 120 + half) - x0;
        display.setAddrWindow(x0, by, w, bh);
        if (stripSram) {
            for (int r = 0; r < bh; r++) {
                memcpy(&stripSram[r * w], buf + (by + r) * SCREEN_SZ + x0, w * sizeof(uint16_t));
            }
            display.writePixels(stripSram, (uint32_t)w * bh, true, false);
        } else {
            for (int r = 0; r < bh; r++) {
                display.writePixels((uint16_t*)(buf + (by + r) * SCREEN_SZ + x0), w, true, false);
            }
        }
    }
    display.endWrite();
}

static String trimShort(String s, int maxLen) {
    return utf8TrimChars(s, maxLen);
}

static void formatSettingLine(int idx, bool editing, const String& savedWifiSsid, char* out, size_t outSz) {
    String val;
    const char* label = "";

    switch (idx) {
        case 0:
            label = "Low Bright: ";
            val = String(getLowBrightnessLevel());
            break;
        case 1: {
            label = "Dim After : ";
            uint16_t dsec = getDimTimeout();
            val = (dsec == 0) ? "OFF" : (String(dsec) + "s");
            break;
        }
        case 2:
            label = "Font      : ";
            val = (getUiFontStyle() == 1) ? "HarmonyOS" : "Default";
            break;
        case 3:
            label = "Music UI  : ";
            val = "UI " + String(getMusicUiStyle());
            break;
        case 4:
            label = "Timer Ring: ";
            val = (getMusicRingStyle() == 1) ? "Wave" : "Halftone";
            break;
        case 5:
            label = "Music Fade: ";
            val = SpotifyRemote.getAutoHide() ? "ON" : "OFF";
            break;
        case 6: {
            label = "Music BG  : ";
            String bg = SpotifyRemote.getDefaultBackground();
            if (bg.length() == 0) bg = "Gradient";
            val = trimShort(bg, 11);
            break;
        }
        case 7:
            label = "Lock UI   : ";
            val = (getLockUiStyle() == 2) ? "Horizon" : "Classic";
            break;
        case 8: {
            label = "Lock BG   : ";
            String lbg = getLockscreenBg();
            if (lbg.length() == 0) lbg = "Black";
            val = trimShort(lbg, 11);
            break;
        }
        case 9: {
            label = "Lock After: ";
            uint16_t lsec = getLockTimeoutSec();
            val = (lsec == 0) ? "OFF" : (String(lsec) + "s");
            break;
        }
        case 10:
            label = "Dyn Color : ";
            val = getLockDynamicColor() ? "ON" : "OFF";
            break;
        case 11:
            label = "Time Sync : ";
            val = (getBootSyncMode() == 0) ? "BT" : "WiFi";
            break;
        case 12: {
            label = "WiFi      : ";
            if (WiFi.status() == WL_CONNECTED) {
                val = trimShort(WiFi.SSID(), 9) + " >";
            } else if (savedWifiSsid.length() > 0) {
                val = trimShort(savedWifiSsid, 9) + " >";
            } else {
                val = "Scan >";
            }
            break;
        }
        default:
            label = "BT        : ";
            val = SpotifyRemote.isConnected() ? "Connected >" : "Not Conn >";
            break;
    }

    if (editing) {
        snprintf(out, outSz, "%s[%s]", label, val.c_str());
    } else {
        snprintf(out, outSz, "%s%s", label, val.c_str());
    }
}

// Render tampilan teks sederhana ala Main Menu menggunakan seluruh layar 240x240 bulat
static void renderTextSettings(PsramCanvas16& gfx, int selectedIdx, bool editMode, const String& savedWifiSsid) {
    gfx.fillScreen(GC9A01A_BLACK);
    gfx.setTextWrap(false);
    gfx.setTextSize(1);

    // Header di atas tengah
    const char* title = editMode ? "=== EDIT SETTING ===" : "=== SETTINGS ===";
    int tw = strlen(title) * 6;
    gfx.setTextColor(GC9A01A_WHITE);
    gfx.setCursor((SCREEN_SZ - tw) / 2, 19);
    gfx.print(title);
    gfx.drawFastHLine(46, 30, SCREEN_SZ - 92, 0x4208);

    // Semua 14 item tampil sekaligus rapi di layar 240x240 (tanpa scroll ribet!)
    constexpr int LIST_X    = 37;
    constexpr int START_Y   = 34;
    constexpr int ROW_STEP  = 11;

    char lineBuf[64];
    int maxX = SCREEN_SZ - (LIST_X - 4) - 2;
    for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
        int y = START_Y + i * ROW_STEP;
        bool sel = (i == selectedIdx);
        bool editing = sel && editMode;

        formatSettingLine(i, editing, savedWifiSsid, lineBuf, sizeof(lineBuf));

        if (sel) {
            // Bar sorotan tipis ala menu teks klasik agar posisi kursor langsung jelas
            gfx.fillRect(LIST_X - 4, y - 1, SCREEN_SZ - (LIST_X - 4) * 2, 10, GC9A01A_WHITE);
            gfx.setTextColor(GC9A01A_BLACK);
            gfx.setCursor(LIST_X, y);
            gfx.print("> ");
            drawMenuString(gfx, LIST_X + 12, y, maxX, GC9A01A_BLACK, String(lineBuf));
        } else {
            gfx.setTextColor(0xCE59); // putih lembut untuk item non-aktif
            gfx.setCursor(LIST_X, y);
            gfx.print("  ");
            drawMenuString(gfx, LIST_X + 12, y, maxX, 0xCE59, String(lineBuf));
        }
    }

    // Garis tipis & petunjuk kontrol di bawah
    gfx.drawFastHLine(46, 190, SCREEN_SZ - 92, 0x4208);
    const char* hint = editMode ? "1x:Ubah | Hold:Save" : "1x:Next 2x:Edit Hold:Back";
    int hw = strlen(hint) * 6;
    gfx.setTextColor(0x9CD3);
    gfx.setCursor((SCREEN_SZ - hw) / 2, 197);
    gfx.print(hint);
}

} // namespace

SettingsExitAction runSettingsUi(int& startIdx) {
    PsramCanvas16* gfx = new PsramCanvas16(SCREEN_SZ, SCREEN_SZ);
    uint16_t* stripSram = allocSramStrip();
    if (!gfx || !gfx->getBuffer()) {
        if (gfx) delete gfx;
        if (stripSram) free(stripSram);
        return SETTINGS_ACT_EXIT;
    }

    Preferences prefs;
    prefs.begin("sys", true);
    String savedWifiSsid = prefs.getString("wifi_ssid", "");
    prefs.end();

    String musicBgOpts[21];
    int musicBgCount = 0, musicBgIdx = 0;
    String lockBgOpts[21];
    int lockBgCount = 0, lockBgIdx = 0;

    auto loadMusicBgs = [&]() {
        musicBgOpts[0] = "";
        musicBgCount = 1 + musicBgListFiles(&musicBgOpts[1], 20);
        musicBgIdx = 0;
        String cur = SpotifyRemote.getDefaultBackground();
        for (int i = 0; i < musicBgCount; i++) {
            if (musicBgOpts[i] == cur) { musicBgIdx = i; break; }
        }
    };
    auto loadLockBgs = [&]() {
        lockBgOpts[0] = "";
        lockBgCount = 1 + lockscreenListBgFiles(&lockBgOpts[1], 20);
        lockBgIdx = 0;
        String cur = getLockscreenBg();
        for (int i = 0; i < lockBgCount; i++) {
            if (lockBgOpts[i] == cur) { lockBgIdx = i; break; }
        }
    };

    int selectedIdx = constrain(startIdx, 0, SETTINGS_ITEM_COUNT - 1);
    bool editMode   = false;
    bool needDraw   = true;
    bool lastBt     = SpotifyRemote.isConnected();

    SettingsExitAction result = SETTINGS_ACT_EXIT;
    resetButtonHold();
    lockscreenTouchActivity();

    while (true) {
        backlightUpdate();
        serialTransferPoll();
        if (isWifiTransferActive()) wifiTransferUpdate();
        if (SpotifyRemote.isTransferRequested()) {
            result = SETTINGS_ACT_MEDIA_RECV;
            break;
        }
        if (!isWifiTransferActive() && lockscreenShouldAutoLock()) {
            if (needDraw) {
                renderTextSettings(*gfx, selectedIdx, editMode, savedWifiSsid);
                needDraw = false;
            }
            // Berikan buffer Settings ke Lockscreen agar cross-fade unlock langsung membuka Settings (tanpa blink Main Menu!)
            runLockscreen(gfx->getBuffer());
            resetButtonHold();
            continue;
        }

        bool curBt = SpotifyRemote.isConnected();
        if (curBt != lastBt) {
            lastBt = curBt;
            needDraw = true;
        }

        bool held = readButtonHeld();
        int  btn  = readButtonState();

        if (held) {
            lockscreenTouchActivity();
            if (editMode) {
                editMode = false;
                needDraw = true;
            } else {
                result = SETTINGS_ACT_EXIT;
                break;
            }
        } else if (btn == 1) {
            lockscreenTouchActivity();
            if (!editMode) {
                selectedIdx = (selectedIdx + 1) % SETTINGS_ITEM_COUNT;
            } else {
                if (selectedIdx == 0) {
                    uint8_t cur = getLowBrightnessLevel();
                    cur = (cur == 10) ? 30 : (cur == 30) ? 50 : (cur == 50) ? 70 : 10;
                    setLowBrightnessLevel(cur);
                } else if (selectedIdx == 1) {
                    uint16_t cur = getDimTimeout();
                    cur = (cur == 10) ? 30 : (cur == 30) ? 60 : (cur == 60) ? 120 : (cur == 120) ? 0 : 10;
                    setDimTimeout(cur);
                } else if (selectedIdx == 2) {
                    setUiFontStyle(getUiFontStyle() == 1 ? 0 : 1);
                } else if (selectedIdx == 3) {
                    setMusicUiStyle(getMusicUiStyle() == 2 ? 1 : 2);
                } else if (selectedIdx == 4) {
                    setMusicRingStyle(getMusicRingStyle() == 0 ? 1 : 0);
                } else if (selectedIdx == 5) {
                    SpotifyRemote.setAutoHide(!SpotifyRemote.getAutoHide());
                } else if (selectedIdx == 6 && musicBgCount > 0) {
                    musicBgIdx = (musicBgIdx + 1) % musicBgCount;
                    SpotifyRemote.setDefaultBackground(musicBgOpts[musicBgIdx]);
                } else if (selectedIdx == 7) {
                    setLockUiStyle(getLockUiStyle() == 2 ? 1 : 2);
                } else if (selectedIdx == 8 && lockBgCount > 0) {
                    lockBgIdx = (lockBgIdx + 1) % lockBgCount;
                    setLockscreenBg(lockBgOpts[lockBgIdx]);
                } else if (selectedIdx == 9) {
                    uint16_t cur = getLockTimeoutSec();
                    cur = (cur == 10) ? 15 : (cur == 15) ? 30 : (cur == 30) ? 0 : 10;
                    setLockTimeoutSec(cur);
                } else if (selectedIdx == 10) {
                    setLockDynamicColor(!getLockDynamicColor());
                } else if (selectedIdx == 11) {
                    setBootSyncMode(getBootSyncMode() == 0 ? 1 : 0);
                }
            }
            needDraw = true;
        } else if (btn == 2) {
            lockscreenTouchActivity();
            if (!editMode) {
                if (selectedIdx == 12) {
                    result = SETTINGS_ACT_WIFI;
                    break;
                } else if (selectedIdx == 13) {
                    result = SETTINGS_ACT_BT;
                    break;
                } else {
                    if (selectedIdx == 6) loadMusicBgs();
                    else if (selectedIdx == 8) loadLockBgs();
                    editMode = true;
                    needDraw = true;
                }
            } else {
                editMode = false;
                needDraw = true;
            }
        }

        if (needDraw) {
            renderTextSettings(*gfx, selectedIdx, editMode, savedWifiSsid);
            pushRoundFrame(gfx->getBuffer(), stripSram);
            needDraw = false;
        } else {
            delay(5);
        }
        yield();
    }

    startIdx = selectedIdx;
    if (stripSram) free(stripSram);
    delete gfx;
    lockscreenTouchActivity();
    return result;
}
