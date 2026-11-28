#include "wifi_transfer.h"
#include <WiFi.h>
#include <WebServer.h>
#include <SD.h>
#include <FS.h>
#include <vector>
#include "app_config.h"

static WebServer server(80);
static bool wifiActive = false;
static String currentUploadFile = "";
static size_t uploadBytesReceived = 0;
static size_t uploadBytesTotal = 0;
static String transferStatusText = "Siap menerima file";
static int transferPercent = 0;

static const char* AP_SSID = "Ganci-AP";
static const char* AP_PASS = "12345678";

static void sendCorsHeaders() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.sendHeader("Access-Control-Allow-Methods", "GET,POST,OPTIONS");
    server.sendHeader("Access-Control-Allow-Headers", "*");
}

static File uploadTargetFile;

static void handleUploadChunk() {
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
        String filename = upload.filename;
        if (!filename.startsWith("/")) filename = "/" + filename;
        currentUploadFile = filename;
        uploadBytesReceived = 0;
        uploadBytesTotal = upload.totalSize;
        transferPercent = 0;
        transferStatusText = "Menerima: " + filename;
        Serial.printf("[WiFi Upload] Mulai: %s\n", filename.c_str());

        // Buat parent folder jika ada
        int lastSlash = filename.lastIndexOf('/');
        if (lastSlash > 0) {
            String dir = filename.substring(0, lastSlash);
            if (!SD.exists(dir)) SD.mkdir(dir);
        }

        if (SD.exists(filename)) SD.remove(filename);
        uploadTargetFile = SD.open(filename, FILE_WRITE);
        if (!uploadTargetFile) {
            Serial.printf("[WiFi Upload] Gagal buka %s\n", filename.c_str());
            transferStatusText = "Gagal buka file";
        }
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (uploadTargetFile) {
            uploadTargetFile.write(upload.buf, upload.currentSize);
            uploadBytesReceived += upload.currentSize;
            if (uploadBytesTotal > 0) {
                transferPercent = (int)((uploadBytesReceived * 100) / uploadBytesTotal);
            }
        }
    } else if (upload.status == UPLOAD_FILE_END) {
        if (uploadTargetFile) {
            uploadTargetFile.close();
            Serial.printf("[WiFi Upload] Selesai: %s (%u byte)\n", currentUploadFile.c_str(), uploadBytesReceived);
        }
        transferStatusText = "Selesai: " + currentUploadFile;
        transferPercent = 100;
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        if (uploadTargetFile) {
            uploadTargetFile.close();
            SD.remove(currentUploadFile);
        }
        transferStatusText = "Upload dibatalkan";
        Serial.println("[WiFi Upload] Dibatalkan");
    }
}

bool deletePathRecursive(String path) {
    path.trim();
    while (path.indexOf("%2F") != -1) path.replace("%2F", "/");
    while (path.indexOf("%2f") != -1) path.replace("%2f", "/");
    while (path.indexOf("%20") != -1) path.replace("%20", " ");

    while (path.endsWith("/") && path.length() > 1) {
        path = path.substring(0, path.length() - 1);
    }
    if (!path.startsWith("/")) {
        path = "/" + path;
    }
    if (path == "/" || path.length() <= 1) {
        Serial.println("[Delete] Root directory cannot be deleted!");
        return false;
    }

    Serial.printf("[Delete] Processing: '%s'\n", path.c_str());

    File item = SD.open(path);
    if (!item) {
        item = SD.open(path + "/");
    }

    if (!item) {
        bool r = SD.remove(path);
        if (!r) r = SD.rmdir(path);
        Serial.printf("[Delete] Direct remove '%s' result: %d\n", path.c_str(), r);
        return r;
    }

    if (!item.isDirectory()) {
        item.close();
        bool r = SD.remove(path);
        Serial.printf("[Delete] File remove '%s' result: %d\n", path.c_str(), r);
        return r;
    }

    // Direktori: kumpulkan semua nama anak lebih dulu
    std::vector<String> subFiles;
    std::vector<String> subDirs;

    File child = item.openNextFile();
    String prefixWithSlash = path + "/";
    while (child) {
        String childName = String(child.name());
        bool childIsDir = child.isDirectory();
        child.close();

        String childFullPath;
        if (childName.length() >= prefixWithSlash.length() && 
            childName.substring(0, prefixWithSlash.length()).equalsIgnoreCase(prefixWithSlash)) {
            childFullPath = childName;
        } else if (childName.startsWith("/")) {
            childFullPath = path + childName;
        } else {
            childFullPath = path + "/" + childName;
        }

        if (childIsDir) {
            subDirs.push_back(childFullPath);
        } else {
            subFiles.push_back(childFullPath);
        }

        child = item.openNextFile();
    }
    item.close(); // Tutup handle direktori agar tabel FAT tidak terkunci saat penghapusan

    for (size_t i = 0; i < subFiles.size(); i++) {
        SD.remove(subFiles[i]);
    }

    for (size_t i = 0; i < subDirs.size(); i++) {
        deletePathRecursive(subDirs[i]);
    }

    bool ok = SD.rmdir(path);
    if (!ok) {
        ok = SD.rmdir(path + "/");
    }
    Serial.printf("[Delete] rmdir '%s' result: %d\n", path.c_str(), ok);
    return ok;
}

void wifiTransferStart() {
    if (wifiActive) return;
    Serial.println("[WiFi] Menyalakan SoftAP...");
    WiFi.disconnect(true);
    delay(50);
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);

    delay(100);
    Serial.print("[WiFi] AP Aktif! IP: ");
    Serial.println(WiFi.softAPIP());

    transferStatusText = "Menunggu HP...";
    transferPercent = 0;

    // Routes
    server.on("/status", HTTP_GET, []() {
        sendCorsHeaders();
        double totalMb = (double)SD.totalBytes() / (1024.0 * 1024.0);
        double usedMb  = (double)SD.usedBytes() / (1024.0 * 1024.0);
        double freeMb  = totalMb - usedMb;
        double ramTotalKb = (double)ESP.getHeapSize() / 1024.0;
        double ramFreeKb  = (double)ESP.getFreeHeap() / 1024.0;
        double tempC = temperatureRead();

        char buf[256];
        snprintf(buf, sizeof(buf),
                 "{\"fs_total_mb\":%.1f,\"fs_used_mb\":%.1f,\"fs_free_mb\":%.1f,\"ram_total_kb\":%.1f,\"ram_free_kb\":%.1f,\"temp_c\":%.1f}",
                 totalMb, usedMb, freeMb, ramTotalKb, ramFreeKb, tempC);
        server.send(200, "application/json", buf);
    });

    server.on("/list", HTTP_GET, []() {
        sendCorsHeaders();
        File root = SD.open("/");
        String output = "{\"files\":[";
        if (root) {
            File file = root.openNextFile();
            bool first = true;
            while (file) {
                if (!first) output += ",";
                first = false;
                String name = String(file.name());
                if (name.startsWith("/")) name = name.substring(1);
                output += "{\"name\":\"" + name + "\",\"size\":" + String(file.size()) + ",\"is_dir\":" + (file.isDirectory() ? "true" : "false") + "}";
                file = root.openNextFile();
            }
            root.close();
        }
        output += "]}";
        server.send(200, "application/json", output);
    });

    server.on("/upload", HTTP_POST, []() {
        sendCorsHeaders();
        server.send(200, "application/json", "{\"success\":true,\"message\":\"Upload berhasil\"}");
    }, handleUploadChunk);

    server.on("/delete", HTTP_POST, []() {
        sendCorsHeaders();
        String path = "";
        if (server.hasArg("path")) {
            path = server.arg("path");
        } else if (server.hasArg("plain")) {
            String plain = server.arg("plain");
            int pIdx = plain.indexOf("\"path\"");
            if (pIdx != -1) {
                int colon = plain.indexOf(":", pIdx);
                int quote1 = plain.indexOf("\"", colon);
                int quote2 = plain.indexOf("\"", quote1 + 1);
                if (quote1 != -1 && quote2 != -1) {
                    path = plain.substring(quote1 + 1, quote2);
                }
            } else {
                int fIdx = plain.indexOf("path=");
                if (fIdx != -1) {
                    path = plain.substring(fIdx + 5);
                    int amp = path.indexOf('&');
                    if (amp != -1) path = path.substring(0, amp);
                }
            }
        }

        bool ok = deletePathRecursive(path);

        if (ok) {
            server.send(200, "application/json", "{\"success\":true}");
        } else {
            server.send(500, "application/json", "{\"error\":\"Gagal menghapus path\"}");
        }
    });

    server.on("/stop_ap", HTTP_GET, []() {
        sendCorsHeaders();
        server.send(200, "application/json", "{\"success\":true,\"message\":\"AP berhenti\"}");
        wifiTransferStop();
    });

    server.onNotFound([]() {
        sendCorsHeaders();
        if (server.method() == HTTP_OPTIONS) {
            server.send(204);
        } else {
            server.send(404, "text/plain", "Not Found");
        }
    });

    server.begin();
    wifiActive = true;
    Serial.println("[WiFi] HTTP Server berjalan di port 80");
}

void wifiTransferStop() {
    if (!wifiActive) return;
    server.stop();
    WiFi.softAPdisconnect(true);
    WiFi.disconnect(true);
    delay(50);
    WiFi.mode(WIFI_OFF);
    wifiActive = false;
    Serial.println("[WiFi] SoftAP dimatikan, kembali ke mode hemat daya.");
}

bool isWifiTransferActive() {
    return wifiActive;
}

void wifiTransferUpdate() {
    if (wifiActive) {
        server.handleClient();
    }
}

String getWifiTransferSSID() {
    return String(AP_SSID);
}

String getWifiTransferIP() {
    if (!wifiActive) return "0.0.0.0";
    return WiFi.softAPIP().toString();
}

String getWifiTransferStatus() {
    return transferStatusText;
}

int getWifiTransferProgress() {
    return transferPercent;
}

void drawWifiTransferScreen(Adafruit_GFX* display) {
    display->fillScreen(0x0000); // Black

    // Lingkaran aksen atas
    display->drawCircle(120, 120, 118, 0x4208); // Dark purple ring

    // Header badge
    display->fillRoundRect(45, 25, 150, 26, 13, 0x07E0); // Green pill
    display->setTextColor(0x0000); // Black text on green
    display->setTextSize(1);
    display->setCursor(68, 34);
    display->print("WiFi TRANSFER");

    // Info SSID & Pass
    display->setTextColor(0xFFFF);
    display->setCursor(40, 70);
    display->print("SSID : ");
    display->setTextColor(0x07FF); // Cyan
    display->print(AP_SSID);

    display->setTextColor(0xFFFF);
    display->setCursor(40, 88);
    display->print("Pass : ");
    display->setTextColor(0xFFE0); // Yellow
    display->print(AP_PASS);

    display->setTextColor(0xFFFF);
    display->setCursor(40, 106);
    display->print("IP   : ");
    display->setTextColor(0x07E0); // Green
    display->print(getWifiTransferIP());

    // Separator line
    display->drawFastHLine(30, 128, 180, 0x4208);

    // Status Text
    display->setTextColor(0xFFFF);
    display->setCursor(30, 142);
    String status = transferStatusText;
    if (status.length() > 22) status = status.substring(0, 22) + "...";
    display->print(status);

    // Progress Bar
    display->drawRoundRect(30, 160, 180, 14, 5, 0x7BEF);
    if (transferPercent > 0) {
        int barW = (176 * transferPercent) / 100;
        if (barW > 176) barW = 176;
        display->fillRoundRect(32, 162, barW, 10, 3, 0x07E0); // Green fill
    }

    display->setTextColor(0x7BEF);
    display->setCursor(105, 182);
    display->printf("%d%%", transferPercent);

    // Footer instruction
    display->setTextColor(0x8410); // Gray
    display->setCursor(32, 206);
    display->print("Tahan tombol: Keluar");
}
