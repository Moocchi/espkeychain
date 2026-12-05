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
static size_t uploadExpectedSize = 0;
static bool uploadWriteFailed = false;
static bool uploadVerifiedOk = false;

static void handleUploadChunk() {
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
        String filename = upload.filename;
        if (server.hasArg("path") && server.arg("path").length() > 0) {
            filename = server.arg("path");
        }
        filename.trim();
        if (!filename.startsWith("/")) filename = "/" + filename;
        currentUploadFile = filename;
        uploadBytesReceived = 0;
        uploadExpectedSize = server.hasArg("size") ? (size_t)server.arg("size").toInt() : 0;
        uploadBytesTotal = (uploadExpectedSize > 0) ? uploadExpectedSize : upload.totalSize;
        uploadWriteFailed = false;
        uploadVerifiedOk = false;
        transferPercent = 0;
        transferStatusText = "Menerima: " + filename;
        Serial.printf("[WiFi Upload] Mulai: %s (expect=%u)\n", filename.c_str(), (unsigned)uploadExpectedSize);

        // Buat parent folder jika ada
        int lastSlash = filename.lastIndexOf('/');
        if (lastSlash > 0) {
            String dir = filename.substring(0, lastSlash);
            if (!SD.exists(dir)) SD.mkdir(dir);
        }

        if (uploadTargetFile) uploadTargetFile.close();
        if (SD.exists(filename)) SD.remove(filename);
        uploadTargetFile = SD.open(filename, FILE_WRITE);
        if (!uploadTargetFile) {
            uploadWriteFailed = true;
            Serial.printf("[WiFi Upload] Gagal buka %s\n", filename.c_str());
            transferStatusText = "Gagal buka file";
        }
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (uploadTargetFile && !uploadWriteFailed && upload.currentSize > 0) {
            size_t off = 0;
            while (off < upload.currentSize) {
                size_t n = uploadTargetFile.write(upload.buf + off, upload.currentSize - off);
                if (n == 0) {
                    uploadWriteFailed = true;
                    Serial.printf("[WiFi Upload] Short/failed write at %u!\n", (unsigned)uploadBytesReceived);
                    break;
                }
                off += n;
            }
            uploadBytesReceived += off;
            if (uploadBytesTotal > 0) {
                transferPercent = (int)min((size_t)100, (uploadBytesReceived * 100) / uploadBytesTotal);
            }
        }
    } else if (upload.status == UPLOAD_FILE_END) {
        if (uploadTargetFile) {
            uploadTargetFile.flush();
            uploadTargetFile.close();
        }
        size_t actualOnDisk = 0;
        if (!uploadWriteFailed) {
            File chk = SD.open(currentUploadFile, FILE_READ);
            if (chk) {
                actualOnDisk = chk.size();
                chk.close();
            }
        }
        bool sizeMatch = (uploadExpectedSize == 0 || actualOnDisk == uploadExpectedSize) &&
                         (actualOnDisk == uploadBytesReceived) &&
                         (actualOnDisk > 0);
        if (!uploadWriteFailed && sizeMatch) {
            uploadVerifiedOk = true;
            transferStatusText = "Selesai: " + currentUploadFile;
            transferPercent = 100;
            Serial.printf("[WiFi Upload] Verified OK: %s (%u byte)\n", currentUploadFile.c_str(), (unsigned)actualOnDisk);
        } else {
            uploadVerifiedOk = false;
            if (SD.exists(currentUploadFile)) SD.remove(currentUploadFile);
            transferStatusText = "Upload corrupt/gagal";
            transferPercent = 0;
            Serial.printf("[WiFi Upload] CORRUPT/MISMATCH: %s (recv=%u disk=%u expect=%u err=%d)\n",
                          currentUploadFile.c_str(), (unsigned)uploadBytesReceived,
                          (unsigned)actualOnDisk, (unsigned)uploadExpectedSize, uploadWriteFailed ? 1 : 0);
        }
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        if (uploadTargetFile) {
            uploadTargetFile.close();
        }
        if (currentUploadFile.length() > 0 && SD.exists(currentUploadFile)) {
            SD.remove(currentUploadFile);
        }
        uploadVerifiedOk = false;
        transferStatusText = "Upload dibatalkan";
        transferPercent = 0;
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

    server.on("/file", HTTP_GET, []() {
        sendCorsHeaders();
        server.sendHeader("Access-Control-Expose-Headers", "X-Resolved-File");

        if (!server.hasArg("path")) {
            server.send(400, "text/plain", "Missing path");
            return;
        }

        String path = server.arg("path");
        path.trim();
        if (path.indexOf("..") != -1) {
            server.send(403, "text/plain", "Forbidden");
            return;
        }
        while (path.endsWith("/") && path.length() > 1) {
            path = path.substring(0, path.length() - 1);
        }
        if (!path.startsWith("/")) path = "/" + path;

        File target = SD.open(path, "r");
        if (!target) {
            server.send(404, "text/plain", "Not Found");
            return;
        }

        String resolvedName = path;
        if (target.isDirectory()) {
            // Folder animasi: ambil file media pertama (.qoi/.bin/.gif) secara alfabetis sebagai thumbnail
            String bestFullPath = "";
            String bestBaseName = "";
            String prefixWithSlash = path + "/";
            File child = target.openNextFile();
            while (child) {
                bool isDir = child.isDirectory();
                String cname = String(child.name());
                child.close();
                if (!isDir) {
                    String fullChild;
                    if (cname.length() >= prefixWithSlash.length() &&
                        cname.substring(0, prefixWithSlash.length()).equalsIgnoreCase(prefixWithSlash)) {
                        fullChild = cname;
                    } else if (cname.startsWith("/")) {
                        fullChild = path + cname;
                    } else {
                        fullChild = path + "/" + cname;
                    }
                    int slash = fullChild.lastIndexOf('/');
                    String base = (slash >= 0) ? fullChild.substring(slash + 1) : fullChild;
                    String low = base;
                    low.toLowerCase();
                    if (low.endsWith(".qoi") || low.endsWith(".bin") || low.endsWith(".gif")) {
                        if (bestBaseName.length() == 0 || low < bestBaseName) {
                            bestBaseName = low;
                            bestFullPath = fullChild;
                        }
                    }
                }
                child = target.openNextFile();
            }
            target.close();

            if (bestFullPath.length() == 0) {
                server.send(404, "text/plain", "No media in folder");
                return;
            }
            target = SD.open(bestFullPath, "r");
            if (!target) {
                server.send(404, "text/plain", "Open child failed");
                return;
            }
            resolvedName = bestFullPath;
        }

        int slash = resolvedName.lastIndexOf('/');
        String baseOnly = (slash >= 0) ? resolvedName.substring(slash + 1) : resolvedName;
        server.sendHeader("X-Resolved-File", baseOnly);
        server.streamFile(target, "application/octet-stream");
        target.close();
    });

    server.on("/upload", HTTP_POST, []() {
        sendCorsHeaders();
        char resp[160];
        if (uploadVerifiedOk) {
            snprintf(resp, sizeof(resp), "{\"success\":true,\"bytes\":%u}", (unsigned)uploadBytesReceived);
            server.send(200, "application/json", resp);
        } else {
            snprintf(resp, sizeof(resp), "{\"success\":false,\"error\":\"size_mismatch\",\"bytes\":%u}", (unsigned)uploadBytesReceived);
            server.send(500, "application/json", resp);
        }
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
