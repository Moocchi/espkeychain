#ifndef WIFI_TRANSFER_H
#define WIFI_TRANSFER_H

#include <Arduino.h>
#include <Adafruit_GFX.h>

void wifiTransferStart();
void wifiTransferStop();
bool isWifiTransferActive();
void wifiTransferUpdate();
bool deletePathRecursive(String path);

String getWifiTransferSSID();
String getWifiTransferIP();
String getWifiTransferStatus();
int getWifiTransferProgress();

void drawWifiTransferScreen(Adafruit_GFX* display);

#endif
