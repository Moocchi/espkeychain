#ifndef MEDIA_BIN_H
#define MEDIA_BIN_H

#include "../core/app_config.h"

void listFolders();
void showBinFile(String filename);
void playBinFrames(String selection);

// Muat gambar statis (.bin/.qoi) dari SD ke buffer 240x240 RGB565.
bool loadImageFile(const String& path, uint16_t* out);
// Bebaskan cache frame animasi di PSRAM.
void mediaReleaseCache();

#endif
