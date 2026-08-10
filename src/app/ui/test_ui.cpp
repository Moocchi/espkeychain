#include "test_ui.h"
#include <lvgl.h>
#include "../input/input.h"
#include "../ui/backlight.h"
#include <Arduino.h>

static lv_obj_t * test_scr;
static lv_obj_t * overlay_container;
static lv_obj_t * time_label;
static lv_obj_t * date_label;
static lv_obj_t * quote_label;
static lv_obj_t * dots_left;
static lv_obj_t * dots_right;

static bool is_overlay_visible = false;
static bool exit_test = false;

static void anim_opa_cb(void * var, int32_t v) {
    lv_obj_set_style_opa((lv_obj_t *)var, v, 0);
}

static void show_overlay(bool show) {
    if (is_overlay_visible == show) return;
    is_overlay_visible = show;
    
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, overlay_container);
    lv_anim_set_values(&a, show ? LV_OPA_0 : LV_OPA_COVER, show ? LV_OPA_COVER : LV_OPA_0);
    lv_anim_set_time(&a, 500); // 500ms fade
    lv_anim_set_exec_cb(&a, anim_opa_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

static void create_dots(lv_obj_t * parent, lv_align_t align, int16_t x_ofs) {
    lv_obj_t * dot_container = lv_obj_create(parent);
    lv_obj_set_size(dot_container, 20, 60);
    lv_obj_align(dot_container, align, x_ofs, 0);
    lv_obj_set_style_bg_opa(dot_container, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(dot_container, 0, 0);
    lv_obj_remove_flag(dot_container, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < 3; i++) {
        lv_obj_t * dot = lv_obj_create(dot_container);
        lv_obj_set_size(dot, 6, 6);
        lv_obj_set_style_radius(dot, 3, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_border_width(dot, 0, 0);
        lv_obj_align(dot, LV_ALIGN_CENTER, 0, (i - 1) * 12);
    }
}

static void create_test_ui() {
    test_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(test_scr, lv_color_hex(0x050A1F), 0); // Placeholder dark blue space background

    // Nanti background ini bisa diganti pakai:
    // lv_obj_t * img_bg = lv_img_create(test_scr);
    // lv_img_set_src(img_bg, &nama_gambar_c_array);
    // lv_obj_center(img_bg);

    // Overlay container (holds the time, date, quote, and dots)
    overlay_container = lv_obj_create(test_scr);
    lv_obj_set_size(overlay_container, 240, 240);
    lv_obj_center(overlay_container);
    lv_obj_set_style_bg_color(overlay_container, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(overlay_container, LV_OPA_40, 0); // 40% darkness overlay
    lv_obj_set_style_border_width(overlay_container, 0, 0);
    lv_obj_set_style_radius(overlay_container, 120, 0);
    lv_obj_remove_flag(overlay_container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_opa(overlay_container, LV_OPA_0, 0); // Hidden initially

    // Date Label
    date_label = lv_label_create(overlay_container);
    lv_label_set_text(date_label, "— 16 Mei, Sat —");
    lv_obj_set_style_text_color(date_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(date_label, &lv_font_montserrat_16, 0);
    lv_obj_align(date_label, LV_ALIGN_CENTER, 0, -50);

    // Time Label
    time_label = lv_label_create(overlay_container);
    lv_label_set_text(time_label, "06:30");
    lv_obj_set_style_text_color(time_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(time_label, &lv_font_montserrat_48, 0);
    lv_obj_align(time_label, LV_ALIGN_CENTER, 0, -10);

    // Quote Label
    quote_label = lv_label_create(overlay_container);
    lv_label_set_text(quote_label, "Once you ease your worried mind,\nyou can go back to me\n\n- Priestess -");
    lv_label_set_long_mode(quote_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(quote_label, 180);
    lv_obj_set_style_text_align(quote_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(quote_label, lv_color_hex(0xDDDDDD), 0);
    lv_obj_set_style_text_font(quote_label, &lv_font_montserrat_12, 0);
    lv_obj_align(quote_label, LV_ALIGN_CENTER, 0, 60);

    // Side Dots
    create_dots(overlay_container, LV_ALIGN_LEFT_MID, 5);
    create_dots(overlay_container, LV_ALIGN_RIGHT_MID, -5);
}

void runTestUI() {
    create_test_ui();
    lv_screen_load(test_scr);
    
    uint32_t last_lv_tick = millis();
    is_overlay_visible = false;
    exit_test = false;

    resetButtonHold();
    backlightWake(); // Ensure it starts awake

    while (!exit_test) {
        backlightUpdate();
        
        int btn = readButtonState();
        if (btn > 0) {
            backlightWake(); // Wakes up the screen & resets timer
        }
        
        if (readButtonHeld()) {
            exit_test = true;
        }

        // Sync overlay visibility precisely with backlight dimming state
        bool isDimmed = isBacklightDimmed();
        if (isDimmed != is_overlay_visible) {
            show_overlay(isDimmed);
        }

        uint32_t now = millis();
        lv_tick_inc(now - last_lv_tick);
        last_lv_tick = now;
        
        lv_timer_handler();
        delay(5);
    }

    if (test_scr) {
        // Load dummy screen before deleting active screen to prevent crash
        lv_obj_t * dummy = lv_obj_create(NULL);
        lv_screen_load(dummy);
        lv_obj_del(test_scr);
        test_scr = NULL;
    }
}
