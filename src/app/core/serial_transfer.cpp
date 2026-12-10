#include "serial_transfer.h"
#include "app_state.h"
#include "../ui/ui_canvas.h"

static const size_t BLOCK = 4096;
static const uint32_t TIMEOUT_MS = 5000;
static char lineBuf[160];
static int lineLen = 0;
static bool uiTestRequested = false;

bool serialTransferTakeUiTest() {
    bool r = uiTestRequested;
    uiTestRequested = false;
    return r;
}

// CRC32 standar (sama dengan zlib.crc32 di PC).
static uint32_t crcTable[256];
static void crcInit() {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crcTable[i] = c;
    }
}
static uint32_t crcUpdate(uint32_t crc, const uint8_t* buf, size_t len) {
    crc = ~crc;
    while (len--) crc = crcTable[(crc ^ *buf++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

void serialTransferBegin() {
    Serial.setRxBufferSize(BLOCK * 2);  // muat satu blok penuh
    crcInit();
}

static void showStatus(const char* l1, const String& l2, int pct) {
    canvas.fillScreen(0);
    canvas.setTextSize(1);
    canvas.setTextColor(1);
    canvas.setCursor(0, 8);
    canvas.println(l1);
    canvas.setCursor(0, 22);
    canvas.println(l2.length() > 21 ? l2.substring(l2.length() - 21) : l2);
    if (pct >= 0) {
        canvas.drawRect(0, 38, 128, 8, 1);
        canvas.fillRect(0, 38, (128 * pct) / 100, 8, 1);
        canvas.setCursor(0, 52);
        canvas.printf("%d%%", pct);
    }
    canvasDisplay();
}

static void ensureParentDir(const String& path) {
    int idx = 1;
    while ((idx = path.indexOf('/', idx)) > 0) {
        String dir = path.substring(0, idx);
        if (!SD.exists(dir)) SD.mkdir(dir);
        idx++;
    }
}

static void handlePut(const String& path, size_t size) {
    ensureParentDir(path);
    if (SD.exists(path)) SD.remove(path);
    File f = SD.open(path, FILE_WRITE);
    if (!f) { Serial.println("#ERR open"); return; }

    uint8_t* buf = (uint8_t*)malloc(BLOCK);
    if (!buf) { f.close(); Serial.println("#ERR mem"); return; }

    Serial.println("#READY");
    size_t got = 0;
    uint32_t crc = 0;
    int lastPct = -1;
    bool ok = true;
    const char* errReason = "timeout";
    while (got < size) {
        size_t want = min(BLOCK, size - got);
        size_t have = 0;
        uint32_t t0 = millis();
        while (have < want) {
            int n = Serial.read(buf + have, want - have);
            if (n > 0) { have += n; t0 = millis(); }
            else if (millis() - t0 > TIMEOUT_MS) { ok = false; errReason = "timeout"; break; }
            else yield();
        }
        if (!ok) break;
        if (f.write(buf, want) != want) { ok = false; errReason = "write"; break; }
        crc = crcUpdate(crc, buf, want);
        got += want;
        Serial.println("#K");
        int pct = (int)((got * 100) / size);
        if (pct != lastPct && pct % 5 == 0) { lastPct = pct; showStatus("TERIMA FILE (USB)", path, pct); }
    }
    f.close();
    free(buf);
    if (!ok) {
        SD.remove(path);
        Serial.printf("#ERR %s\n", errReason);
        showStatus("TRANSFER GAGAL", path, -1);
        return;
    }
    Serial.printf("#DONE %u %08lx\n", (unsigned)got, (unsigned long)crc);
}

static void handleLs(const String& dir) {
    File d = SD.open(dir);
    if (d && d.isDirectory()) {
        File e = d.openNextFile();
        while (e) {
            Serial.printf("#F %s %u\n", e.name(), (unsigned)e.size());
            e = d.openNextFile();
        }
        d.close();
    }
    Serial.println("#END");
}

void serialTransferPoll() {
    while (Serial.available()) {
        char c = Serial.read();
        if (lineLen == 0 && c != '#') continue;  // abaikan data lain
        if (c == '\r') continue;
        if (c != '\n') {
            if (lineLen < (int)sizeof(lineBuf) - 1) lineBuf[lineLen++] = c;
            continue;
        }
        lineBuf[lineLen] = 0;
        String line = String(lineBuf);
        lineLen = 0;

        if (line.startsWith("#PUT ")) {
            int sp = line.lastIndexOf(' ');
            String path = line.substring(5, sp);
            size_t size = (size_t)line.substring(sp + 1).toInt();
            if (!path.startsWith("/")) path = "/" + path;
            handlePut(path, size);
            drawMenu();
        } else if (line.startsWith("#LS")) {
            String dir = line.length() > 4 ? line.substring(4) : String("/");
            handleLs(dir);
        } else if (line == "#UITEST") {
            Serial.println("#OK");
            uiTestRequested = true;
        } else if (line == "#REBOOT") {
            Serial.println("#OK");
            Serial.flush();
            delay(200);
            ESP.restart();
        }
    }
}
