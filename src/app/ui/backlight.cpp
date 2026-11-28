#include "backlight.h"
#include "lockscreen.h"
#include <Preferences.h>
#include <math.h>

static Preferences prefs;
uint8_t currentLowBrightness = 10;
uint16_t currentDimTimeout = 60; // in seconds

// Use LEDC channel 7 to avoid conflicts with SPI/SD card peripherals
// Channels 0-3 are commonly used internally by other ESP32 libraries
#define BL_PWM_CHANNEL  7
#define BL_PWM_FREQ     5000   // 5kHz — silent, no audible whine
#define BL_PWM_RES      8      // 8-bit resolution (0-255)

static uint32_t lastActivityTime = 0;
static bool isDimmed = false;
static uint32_t currentTimeoutMs = BL_INITIAL_TIMEOUT_MS;

static float currentFadeLevel = BL_BRIGHTNESS_FULL;
static uint8_t targetBrightness = BL_BRIGHTNESS_FULL;
static uint32_t lastFadeTime = 0;

void backlightInit() {
    // Setup LEDC PWM channel for backlight control
    ledcSetup(BL_PWM_CHANNEL, BL_PWM_FREQ, BL_PWM_RES);
    ledcAttachPin(TFT_BLK, BL_PWM_CHANNEL);

    prefs.begin("sys", false);
    currentLowBrightness = prefs.getUChar("low_bright", 10);
    currentDimTimeout = prefs.getUShort("dim_timeout", 60);

    lastActivityTime = millis();
    lastFadeTime = millis();
    isDimmed = false;
    currentTimeoutMs = (currentDimTimeout == 0) ? 0 : BL_INITIAL_TIMEOUT_MS;
    
    currentFadeLevel = BL_BRIGHTNESS_FULL;
    targetBrightness = BL_BRIGHTNESS_FULL;
    ledcWrite(BL_PWM_CHANNEL, (uint8_t)currentFadeLevel);
}

void setBrightness(uint8_t level) {
    targetBrightness = level;
    currentFadeLevel = level;
    ledcWrite(BL_PWM_CHANNEL, level);
}

void backlightWake() {
    lastActivityTime = millis();
    lockscreenTouchActivity();
    if (isDimmed) {
        isDimmed = false;
        currentTimeoutMs = (uint32_t)currentDimTimeout * 1000UL; // wake timeout based on user setting (0 = OFF)
        targetBrightness = BL_BRIGHTNESS_FULL; // Smooth wake up
    } else if (targetBrightness != BL_BRIGHTNESS_FULL) {
        // Interrupted while fading down
        targetBrightness = BL_BRIGHTNESS_FULL;
    }
}

bool isBacklightDimmed() {
    return isDimmed;
}

void backlightUpdate() {
    uint32_t now = millis();

    // Check timeout to trigger dim (0 = OFF -> layar tidak meredup otomatis)
    if (!isDimmed && currentDimTimeout > 0 && currentTimeoutMs > 0) {
        if (now - lastActivityTime >= currentTimeoutMs) {
            isDimmed = true;
            targetBrightness = currentLowBrightness;
        }
    }

    // Handle smooth fading
    if (currentFadeLevel != targetBrightness) {
        float dt = (now - lastFadeTime) / 1000.0f;
        if (dt > 0.05f) dt = 0.05f; // limit max step to 50ms to prevent jumping

        float diff = targetBrightness - currentFadeLevel;
        
        if (fabs(diff) < 0.5f) {
            currentFadeLevel = targetBrightness;
        } else {
            // Fade up lebih cepat (8.0) agar layar responsif saat disentuh,
            // Fade down lebih pelan (4.0) agar terasa relaxing.
            float speed = (diff > 0) ? 8.0f : 4.0f;
            currentFadeLevel += diff * speed * dt;
        }
        
        ledcWrite(BL_PWM_CHANNEL, (uint8_t)currentFadeLevel);
    }
    
    lastFadeTime = now;
}

uint8_t getLowBrightnessLevel() {
    return currentLowBrightness;
}

void setLowBrightnessLevel(uint8_t level) {
    currentLowBrightness = level;
    prefs.putUChar("low_bright", currentLowBrightness);
    if (isDimmed) {
        // Update target but let it fade to the new low brightness smoothly
        targetBrightness = currentLowBrightness;
    }
}

uint16_t getDimTimeout() {
    return currentDimTimeout;
}

void setDimTimeout(uint16_t seconds) {
    currentDimTimeout = seconds;
    prefs.putUShort("dim_timeout", currentDimTimeout);
    if (currentDimTimeout == 0) {
        // OFF -> pastikan layar terang penuh & tidak akan dim otomatis
        currentTimeoutMs = 0;
        isDimmed = false;
        targetBrightness = BL_BRIGHTNESS_FULL;
    } else {
        lastActivityTime = millis();
        currentTimeoutMs = (uint32_t)currentDimTimeout * 1000UL;
    }
}
