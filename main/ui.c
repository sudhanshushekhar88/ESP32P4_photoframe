#include "ui.h"
#include "dpf_config.h"
#include "control.h"
#include "wifi_mgr.h"
#include "music_mgr.h"
#include "bsp/esp32_p4_wifi6_touch_lcd_x.h"
#include "lvgl.h"
#include "esp_log.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *TAG = "dpf_ui";
static lv_obj_t *s_image[2];
static lv_obj_t *s_backdrop[2];
static char s_image_path[2][DPF_MAX_PATH + 4];
static int s_current_image = -1;
static lv_obj_t *s_weather_panel, *s_weather_icon, *s_city_label, *s_temp_label, *s_weather_label;
static lv_obj_t *s_meta_panel, *s_photo_name, *s_photo_location, *s_photo_date, *s_status_label;
static lv_obj_t *s_power_button;
static lv_obj_t *s_music_button, *s_music_button_label, *s_wifi_button;
static lv_obj_t *s_fan_panel, *s_fan_label;
static lv_obj_t *s_message_label;
static lv_obj_t *s_wifi_setup_panel, *s_wifi_setup_status;
static lv_obj_t *s_wifi_status_panel, *s_wifi_status_label, *s_wifi_status_qr;
static void bring_overlays_front(void);

static void normalize_image_extension(char *path)
{
    char *extension = strrchr(path, '.');
    char *separator = strrchr(path, '/');
    if (!extension || (separator && extension < separator) ||
        (strcasecmp(extension, ".jpg") && strcasecmp(extension, ".jpeg") &&
         strcasecmp(extension, ".png") && strcasecmp(extension, ".qoi") &&
         strcasecmp(extension, ".sjpg") && strcasecmp(extension, ".spng"))) {
        return;
    }

    /* The decoder matches lowercase extensions; FAT filesystem lookup is case-insensitive. */
    for (; *extension; ++extension) {
        *extension = (char)tolower((unsigned char)*extension);
    }
}

static void style_panel(lv_obj_t *obj)
{
    lv_obj_remove_style_all(obj);
    /* Translucent surfaces keep the photograph visible beneath the UI. */
    lv_obj_set_style_bg_color(obj, lv_color_hex(0xDCEBFA), 0);
    lv_obj_set_style_bg_opa(obj, 48, 0);
    lv_obj_set_style_radius(obj, 18, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(obj, 90, 0);
    lv_obj_set_style_shadow_color(obj, lv_color_hex(0x07111F), 0);
    lv_obj_set_style_shadow_opa(obj, 55, 0);
    lv_obj_set_style_shadow_width(obj, 12, 0);
    lv_obj_set_style_shadow_ofs_y(obj, 3, 0);
    lv_obj_set_style_pad_all(obj, 12, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

static void style_glass_button(lv_obj_t *button, uint32_t tint)
{
    lv_obj_set_style_bg_color(button, lv_color_hex(tint), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(button, 88, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(button, lv_color_hex(0xFFFFFF), LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, 112, LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_radius(button, 20, LV_PART_MAIN);
    lv_obj_set_style_border_width(button, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(button, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_border_opa(button, 125, LV_PART_MAIN);
    lv_obj_set_style_shadow_color(button, lv_color_hex(0x07111F), LV_PART_MAIN);
    lv_obj_set_style_shadow_opa(button, 72, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(button, 14, LV_PART_MAIN);
    lv_obj_set_style_shadow_ofs_y(button, 4, LV_PART_MAIN);
}

static void style_label(lv_obj_t *label, uint32_t color, int font_size)
{
    const lv_font_t *font = &lv_font_montserrat_16;
    if (font_size >= 26) font = &lv_font_montserrat_26;
    else if (font_size >= 24) font = &lv_font_montserrat_24;
    else if (font_size >= 18) font = &lv_font_montserrat_18;
    else if (font_size <= 12) font = &lv_font_montserrat_12;
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_opa(label, LV_OPA_COVER, 0);
}

static lv_obj_t *shape(lv_obj_t *parent, int x, int y, int w, int h,
                       uint32_t color, int radius)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

static void weather_icon_draw(int code)
{
    if (!s_weather_icon) return;
    lv_obj_clean(s_weather_icon);
    if (code < 0) return;
    bool sunny = (code <= 1);
    bool partly = (code == 2);
    bool fog = (code == 45 || code == 48);
    bool rain = (code >= 51 && code <= 67) || (code >= 80 && code <= 82) || code >= 95;
    bool snow = (code >= 71 && code <= 77) || (code >= 85 && code <= 86);

    if (sunny || partly) {
        shape(s_weather_icon, 16, 8, 20, 20, 0xFFC85A, 10);
        shape(s_weather_icon, 23, 0, 6, 6, 0xFFC85A, 3);
        shape(s_weather_icon, 23, 30, 6, 6, 0xFFC85A, 3);
        shape(s_weather_icon, 7, 15, 6, 6, 0xFFC85A, 3);
        shape(s_weather_icon, 39, 15, 6, 6, 0xFFC85A, 3);
    }
    if (!sunny || partly) {
        uint32_t cloud = 0xE5EDF5;
        shape(s_weather_icon, 7, 24, 42, 13, cloud, 7);
        shape(s_weather_icon, 12, 16, 20, 20, cloud, 10);
        shape(s_weather_icon, 25, 12, 22, 24, cloud, 11);
    }
    if (rain) {
        shape(s_weather_icon, 15, 34, 3, 9, 0x60B8FF, 2);
        shape(s_weather_icon, 27, 34, 3, 9, 0x60B8FF, 2);
        shape(s_weather_icon, 39, 34, 3, 9, 0x60B8FF, 2);
    }
    if (snow) {
        shape(s_weather_icon, 15, 35, 5, 5, 0xB8E7FF, 3);
        shape(s_weather_icon, 29, 35, 5, 5, 0xB8E7FF, 3);
        shape(s_weather_icon, 40, 35, 5, 5, 0xB8E7FF, 3);
    }
    if (fog) {
        shape(s_weather_icon, 5, 16, 43, 3, 0xC3CCD5, 2);
        shape(s_weather_icon, 10, 25, 38, 3, 0xC3CCD5, 2);
        shape(s_weather_icon, 2, 34, 39, 3, 0xC3CCD5, 2);
    }
}

static void opa_anim_cb(void *obj, int32_t value)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)value, 0);
}

static void bring_overlays_front(void)
{
    if (s_fan_panel) lv_obj_move_to_index(s_fan_panel, -1);
    if (s_weather_panel) lv_obj_move_to_index(s_weather_panel, -1);
    if (s_meta_panel) lv_obj_move_to_index(s_meta_panel, -1);
    if (s_wifi_status_panel) lv_obj_move_to_index(s_wifi_status_panel, -1);
    if (s_wifi_setup_panel) lv_obj_move_to_index(s_wifi_setup_panel, -1);
    /* Keep the power control reachable above the full-screen Wi-Fi setup panel. */
    if (s_power_button) lv_obj_move_to_index(s_power_button, -1);
}

static void power_button_event_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) control_power_off();
}

static void music_button_event_cb(lv_event_t *event)
{
    (void)event;
    music_mgr_toggle();
}

static void wifi_button_event_cb(lv_event_t *event)
{
    (void)event;
    wifi_mgr_show_setup();
}

static void wifi_close_event_cb(lv_event_t *event)
{
    (void)event;
    bsp_display_lock(portMAX_DELAY);
    /* Avoid deleting the button's parent while LVGL is dispatching CLICKED. */
    if (s_wifi_setup_panel) lv_obj_add_flag(s_wifi_setup_panel, LV_OBJ_FLAG_HIDDEN);
    if (s_wifi_status_panel) lv_obj_add_flag(s_wifi_status_panel, LV_OBJ_FLAG_HIDDEN);
    bsp_display_unlock();
    ESP_LOGI(TAG, "Closed Wi-Fi setup panel");
}

void ui_init(void)
{
    bsp_display_lock(portMAX_DELAY);
    lv_obj_t *screen = lv_screen_active();
    int width = lv_obj_get_width(screen);
    int height = lv_obj_get_height(screen);
    if (width < height) { int t = width; width = height; height = t; }
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

    for (int i = 0; i < 2; ++i) {
        s_backdrop[i] = lv_image_create(screen);
        lv_obj_set_size(s_backdrop[i], width, height);
        lv_obj_align(s_backdrop[i], LV_ALIGN_CENTER, 0, 0);
        lv_image_set_inner_align(s_backdrop[i], LV_IMAGE_ALIGN_COVER);
        lv_obj_set_style_image_recolor(s_backdrop[i], lv_color_hex(0x17212C), 0);
        lv_obj_set_style_image_recolor_opa(s_backdrop[i], LV_OPA_30, 0);
        lv_obj_set_style_blur_quality(s_backdrop[i], LV_BLUR_QUALITY_SPEED, LV_PART_MAIN);
        lv_obj_set_style_blur_radius(s_backdrop[i], 0, LV_PART_MAIN);
        lv_obj_set_style_opa(s_backdrop[i], LV_OPA_TRANSP, 0);

        s_image[i] = lv_image_create(screen);
        lv_obj_set_size(s_image[i], width, height);
        lv_obj_align(s_image[i], LV_ALIGN_CENTER, 0, 0);
        lv_image_set_inner_align(s_image[i], LV_IMAGE_ALIGN_COVER);
        lv_obj_set_style_bg_color(s_image[i], lv_color_black(), 0);
        /* The sharp image must not paint a black full-screen rectangle over
         * the separate cover image used to fill portrait side bands. */
        lv_obj_set_style_bg_opa(s_image[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_opa(s_image[i], i == 0 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }

    s_fan_panel = lv_obj_create(screen);
    style_panel(s_fan_panel);
    lv_obj_set_size(s_fan_panel, 180, 42);
    lv_obj_align(s_fan_panel, LV_ALIGN_TOP_LEFT, 18, 18);
    s_fan_label = lv_label_create(s_fan_panel);
    lv_label_set_text(s_fan_label, "FAN  --");
    style_label(s_fan_label, 0xE5EDF5, 16);
    lv_obj_align(s_fan_label, LV_ALIGN_CENTER, 0, 0);

    s_weather_panel = lv_obj_create(screen);
    style_panel(s_weather_panel);
    lv_obj_set_size(s_weather_panel, 300, 100);
    lv_obj_align(s_weather_panel, LV_ALIGN_TOP_RIGHT, -18, 18);
    s_weather_icon = lv_obj_create(s_weather_panel);
    lv_obj_remove_style_all(s_weather_icon);
    lv_obj_set_size(s_weather_icon, 54, 48);
    lv_obj_align(s_weather_icon, LV_ALIGN_LEFT_MID, 0, 0);
    s_city_label = lv_label_create(s_weather_panel);
    style_label(s_city_label, 0xF7FAFC, 18);
    lv_obj_set_width(s_city_label, 210);
    lv_label_set_long_mode(s_city_label, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_city_label, "Local weather");
    lv_obj_align(s_city_label, LV_ALIGN_TOP_LEFT, 68, 0);
    s_temp_label = lv_label_create(s_weather_panel);
    style_label(s_temp_label, 0xFFFFFF, 26);
    lv_label_set_text(s_temp_label, "--°C");
    lv_obj_align(s_temp_label, LV_ALIGN_TOP_LEFT, 68, 25);
    s_weather_label = lv_label_create(s_weather_panel);
    style_label(s_weather_label, 0xB8C4D0, 14);
    lv_label_set_text(s_weather_label, "Waiting for Wi-Fi");
    lv_obj_align(s_weather_label, LV_ALIGN_TOP_LEFT, 68, 62);
    weather_icon_draw(-1);

    s_meta_panel = lv_obj_create(screen);
    style_panel(s_meta_panel);
    lv_obj_set_size(s_meta_panel, 520, 116);
    lv_obj_align(s_meta_panel, LV_ALIGN_BOTTOM_LEFT, 18, -18);
    s_photo_name = lv_label_create(s_meta_panel);
    style_label(s_photo_name, 0xFFFFFF, 16);
    lv_obj_set_width(s_photo_name, 490);
    lv_label_set_long_mode(s_photo_name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_photo_name, LV_ALIGN_TOP_LEFT, 0, 0);
    s_photo_location = lv_label_create(s_meta_panel);
    style_label(s_photo_location, 0xD8E0E8, 14);
    lv_obj_set_width(s_photo_location, 490);
    lv_label_set_long_mode(s_photo_location, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_photo_location, LV_ALIGN_TOP_LEFT, 0, 30);
    s_photo_date = lv_label_create(s_meta_panel);
    style_label(s_photo_date, 0xB8C4D0, 12);
    lv_obj_set_width(s_photo_date, 490);
    lv_obj_align(s_photo_date, LV_ALIGN_TOP_LEFT, 0, 56);
    s_status_label = lv_label_create(s_meta_panel);
    style_label(s_status_label, 0xA8D7FF, 12);
    lv_obj_align(s_status_label, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_label_set_text(s_status_label, "SLIDESHOW  •  MUSIC READY");

    s_wifi_status_panel = lv_obj_create(screen);
    style_panel(s_wifi_status_panel);
    lv_obj_set_size(s_wifi_status_panel, 580, 68);
    lv_obj_align(s_wifi_status_panel, LV_ALIGN_TOP_MID, 0, 18);
    s_wifi_status_label = lv_label_create(s_wifi_status_panel);
    style_label(s_wifi_status_label, 0xE5EDF5, 14);
    lv_obj_set_width(s_wifi_status_label, 550);
    lv_label_set_long_mode(s_wifi_status_label, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_center(s_wifi_status_label);
    lv_obj_add_flag(s_wifi_status_panel, LV_OBJ_FLAG_HIDDEN);

    s_wifi_button = lv_button_create(screen);
    style_glass_button(s_wifi_button, 0x8BBFE8);
    lv_obj_set_size(s_wifi_button, 164, 52);
    lv_obj_align(s_wifi_button, LV_ALIGN_TOP_LEFT, 210, 18);
    lv_obj_add_event_cb(s_wifi_button, wifi_button_event_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *wifi_label = lv_label_create(s_wifi_button);
    lv_label_set_text(wifi_label, "WI-FI SETUP");
    style_label(wifi_label, 0xFFFFFF, 14);
    lv_obj_center(wifi_label);

    s_music_button = lv_button_create(screen);
    style_glass_button(s_music_button, 0x47627A);
    lv_obj_set_size(s_music_button, 148, 64);
    lv_obj_align(s_music_button, LV_ALIGN_BOTTOM_RIGHT, -180, -18);
    lv_obj_add_event_cb(s_music_button, music_button_event_cb, LV_EVENT_CLICKED, NULL);
    s_music_button_label = lv_label_create(s_music_button);
    lv_label_set_text(s_music_button_label, "MUSIC OFF");
    style_label(s_music_button_label, 0xFFFFFF, 16);
    lv_obj_center(s_music_button_label);

    s_power_button = lv_button_create(screen);
    style_glass_button(s_power_button, 0xB83B4B);
    lv_obj_set_size(s_power_button, 148, 64);
    lv_obj_align(s_power_button, LV_ALIGN_BOTTOM_RIGHT, -18, -18);
    lv_obj_set_style_bg_color(s_power_button, lv_color_hex(0xB83B4B), 0);
    lv_obj_set_style_bg_color(s_power_button, lv_color_hex(0xD95668), LV_STATE_PRESSED);
    lv_obj_set_style_radius(s_power_button, 14, 0);
    lv_obj_set_style_border_width(s_power_button, 1, 0);
    lv_obj_set_style_border_color(s_power_button, lv_color_hex(0xFF9AA6), 0);
    lv_obj_add_event_cb(s_power_button, power_button_event_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *power_label = lv_label_create(s_power_button);
    lv_label_set_text(power_label, "POWER OFF");
    style_label(power_label, 0xFFFFFF, 16);
    lv_obj_center(power_label);

    bring_overlays_front();
    bsp_display_unlock();
    ESP_LOGI(TAG, "UI ready: %dx%d logical pixels", width, height);
}

void ui_show_wifi_setup(const char *ssid, const char *password)
{
    bsp_display_lock(portMAX_DELAY);
    lv_obj_t *screen = lv_screen_active();
    if (s_wifi_setup_panel) {
        lv_obj_delete(s_wifi_setup_panel);
        s_wifi_setup_panel = NULL;
    }

    s_wifi_setup_panel = lv_obj_create(screen);
    lv_obj_remove_style_all(s_wifi_setup_panel);
    lv_obj_set_size(s_wifi_setup_panel, 920, 590);
    lv_obj_center(s_wifi_setup_panel);
    lv_obj_set_style_bg_color(s_wifi_setup_panel, lv_color_hex(0x101820), 0);
    lv_obj_set_style_bg_opa(s_wifi_setup_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_wifi_setup_panel, 24, 0);
    lv_obj_set_style_border_width(s_wifi_setup_panel, 1, 0);
    lv_obj_set_style_border_color(s_wifi_setup_panel, lv_color_hex(0x526171), 0);
    lv_obj_clear_flag(s_wifi_setup_panel, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(s_wifi_setup_panel);
    style_label(title, 0xFFFFFF, 26);
    lv_label_set_text(title, "Connect this photo frame to Wi-Fi");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 24);

    lv_obj_t *close_button = lv_button_create(s_wifi_setup_panel);
    lv_obj_set_size(close_button, 112, 44);
    lv_obj_align(close_button, LV_ALIGN_TOP_RIGHT, -16, 14);
    /* Close on touch-down so a slow redraw or missed release cannot leave the
     * setup panel apparently unresponsive. */
    lv_obj_add_event_cb(close_button, wifi_close_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_t *close_label = lv_label_create(close_button);
    lv_label_set_text(close_label, "CLOSE");
    lv_obj_center(close_label);

    lv_obj_t *qr = lv_qrcode_create(s_wifi_setup_panel);
    lv_qrcode_set_size(qr, 280);
    lv_qrcode_set_dark_color(qr, lv_color_hex(0x081018));
    lv_qrcode_set_light_color(qr, lv_color_white());
    lv_obj_align(qr, LV_ALIGN_TOP_LEFT, 42, 94);

    char qr_data[128];
    snprintf(qr_data, sizeof(qr_data), "WIFI:T:WPA;S:%s;P:%s;;",
             ssid ? ssid : "", password ? password : "");
    lv_result_t qr_result = lv_qrcode_update(qr, qr_data, strlen(qr_data));
    if (qr_result != LV_RESULT_OK) {
        ESP_LOGE(TAG, "Could not encode Wi-Fi setup QR code");
    }

    lv_obj_t *credentials = lv_label_create(s_wifi_setup_panel);
    style_label(credentials, 0xD8E0E8, 14);
    lv_obj_set_width(credentials, 310);
    lv_label_set_long_mode(credentials, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text_fmt(credentials, "Setup network: %s\nPassword: %s",
                          ssid ? ssid : "", password ? password : "");
    lv_obj_align(credentials, LV_ALIGN_TOP_LEFT, 40, 390);

    lv_obj_t *instructions = lv_label_create(s_wifi_setup_panel);
    style_label(instructions, 0xE5EDF5, 18);
    lv_obj_set_width(instructions, 500);
    lv_label_set_long_mode(instructions, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(instructions,
                      "1. Scan the QR code to join the PhotoFrame network.\n"
                      "2. Open http://192.168.4.1 in a browser.\n"
                      "3. Upload media, or enter a 2.4 GHz home Wi-Fi network.\n"
                      "The hotspot stays on for later photo uploads.");
    lv_obj_align(instructions, LV_ALIGN_TOP_LEFT, 390, 112);

    s_wifi_setup_status = lv_label_create(s_wifi_setup_panel);
    style_label(s_wifi_setup_status, 0xA8D7FF, 16);
    lv_obj_set_width(s_wifi_setup_status, 480);
    lv_label_set_long_mode(s_wifi_setup_status, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(s_wifi_setup_status, "Waiting for Wi-Fi credentials.");
    lv_obj_align(s_wifi_setup_status, LV_ALIGN_TOP_LEFT, 390, 330);

    lv_obj_t *note = lv_label_create(s_wifi_setup_panel);
    style_label(note, 0xB8C4D0, 14);
    lv_obj_set_width(note, 480);
    lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(note, "Upload JPG, JPEG, PNG photos and PCM 16-bit WAV music from a phone or laptop.");
    lv_obj_align(note, LV_ALIGN_TOP_LEFT, 390, 425);

    lv_obj_add_flag(s_wifi_status_panel, LV_OBJ_FLAG_HIDDEN);
    bring_overlays_front();
    bsp_display_unlock();
}

void ui_set_wifi_setup_status(const char *status)
{
    if (!status || !s_wifi_setup_status) return;
    bsp_display_lock(portMAX_DELAY);
    if (s_wifi_setup_status) lv_label_set_text(s_wifi_setup_status, status);
    bsp_display_unlock();
}

void ui_show_upload_portal(const char *ssid, const char *password)
{
    bsp_display_lock(portMAX_DELAY);
    if (s_wifi_setup_panel) {
        lv_obj_delete(s_wifi_setup_panel);
        s_wifi_setup_panel = NULL;
        s_wifi_setup_status = NULL;
    }
    if (s_wifi_status_panel) {
        lv_obj_set_size(s_wifi_status_panel, 660, 196);
        if (!s_wifi_status_qr) {
            s_wifi_status_qr = lv_qrcode_create(s_wifi_status_panel);
            lv_qrcode_set_size(s_wifi_status_qr, 160);
            lv_qrcode_set_dark_color(s_wifi_status_qr, lv_color_hex(0x081018));
            lv_qrcode_set_light_color(s_wifi_status_qr, lv_color_white());
            lv_obj_align(s_wifi_status_qr, LV_ALIGN_LEFT_MID, 12, 0);
        }
        char qr_data[128];
        snprintf(qr_data, sizeof(qr_data), "WIFI:T:WPA;S:%s;P:%s;;",
                 ssid ? ssid : "", password ? password : "");
        if (lv_qrcode_update(s_wifi_status_qr, qr_data, strlen(qr_data)) != LV_RESULT_OK) {
            ESP_LOGE(TAG, "Could not encode upload Wi-Fi QR code");
        }
        lv_obj_set_width(s_wifi_status_label, 455);
        lv_obj_align(s_wifi_status_label, LV_ALIGN_LEFT_MID, 184, 0);
        lv_label_set_text_fmt(s_wifi_status_label,
                              "Scan to join %s\nPassword: %s\nOpen http://192.168.4.1 to upload photos and WAV music",
                              ssid ? ssid : "", password ? password : "");
        lv_obj_clear_flag(s_wifi_status_panel, LV_OBJ_FLAG_HIDDEN);
    }
    bring_overlays_front();
    bsp_display_unlock();
}

void ui_set_wifi_status(const char *status)
{
    if (!status) return;
    bsp_display_lock(portMAX_DELAY);
    /* Keep connection events inside the setup panel while it is open. The
     * floating status banner otherwise covers the Close button on that panel. */
    if (s_wifi_setup_panel &&
        !lv_obj_has_flag(s_wifi_setup_panel, LV_OBJ_FLAG_HIDDEN) &&
        s_wifi_setup_status) {
        lv_label_set_text(s_wifi_setup_status, status);
    } else if (s_wifi_status_label && s_wifi_status_panel) {
        lv_label_set_text(s_wifi_status_label, status);
        lv_obj_clear_flag(s_wifi_status_panel, LV_OBJ_FLAG_HIDDEN);
        bring_overlays_front();
    }
    bsp_display_unlock();
}

void ui_show_photo(const dpf_photo_info_t *photo)
{
    if (!photo || !photo->path[0]) return;
    bsp_display_lock(portMAX_DELAY);
    struct stat source_stat;
    if (stat(photo->path, &source_stat) != 0 || !S_ISREG(source_stat.st_mode)) {
        ESP_LOGW("dpf_ui", "Photo source is missing: %s", photo->path);
        bsp_display_unlock();
        ui_show_message("Photo is unavailable. Re-upload it through the portal.");
        return;
    }
    int target = (s_current_image == 0) ? 1 : 0;
    lv_obj_t *next = s_image[target];
    lv_obj_t *old = (s_current_image >= 0) ? s_image[s_current_image] : NULL;

    lv_anim_delete(next, NULL);
    snprintf(s_image_path[target], sizeof(s_image_path[target]), "S:%s", photo->path);
    normalize_image_extension(s_image_path[target]);
    ESP_LOGI("dpf_ui", "Displaying photo %s", photo->path);

    lv_image_header_t image_info = {0};
    bool portrait = lv_image_decoder_get_info(s_image_path[target], &image_info) == LV_RESULT_OK &&
                    image_info.h > image_info.w;
    lv_image_set_src(s_backdrop[target], s_image_path[target]);
    /* The portrait stays sharp on top; its cover copy gets a modest software
     * blur so the side bands are visibly soft without the heavy backdrop
     * filter that was slowing touch and panel updates. */
    lv_obj_set_style_image_recolor(s_backdrop[target], lv_color_hex(0x26313B), 0);
    lv_obj_set_style_image_recolor_opa(s_backdrop[target], portrait ? LV_OPA_30 : LV_OPA_TRANSP, 0);
    lv_obj_set_style_opa(s_backdrop[target], portrait ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_blur_quality(s_backdrop[target], LV_BLUR_QUALITY_SPEED, LV_PART_MAIN);
    lv_obj_set_style_blur_radius(s_backdrop[target], portrait ? 8 : 0, LV_PART_MAIN);
    lv_obj_set_style_blur_backdrop(next, false, LV_PART_MAIN);
    lv_obj_set_style_blur_radius(next, 0, LV_PART_MAIN);
    lv_image_set_inner_align(next, portrait ? LV_IMAGE_ALIGN_CONTAIN : LV_IMAGE_ALIGN_COVER);
    lv_image_set_src(next, s_image_path[target]);
    lv_obj_set_style_opa(next, LV_OPA_TRANSP, 0);
    /* Reorder the pair so an unused black image widget cannot cover the
     * backdrop when the first slide lands in slot zero. */
    lv_obj_move_to_index(s_backdrop[target], -1);
    lv_obj_move_to_index(next, -1);
    bring_overlays_front();

    lv_anim_t fade_in;
    lv_anim_init(&fade_in);
    lv_anim_set_var(&fade_in, next);
    lv_anim_set_values(&fade_in, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_duration(&fade_in, 650);
    lv_anim_set_exec_cb(&fade_in, opa_anim_cb);
    lv_anim_start(&fade_in);

    if (old) {
        lv_anim_delete(old, NULL);
        lv_anim_t fade_out;
        lv_anim_init(&fade_out);
        lv_anim_set_var(&fade_out, old);
        lv_anim_set_values(&fade_out, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_duration(&fade_out, 650);
        lv_anim_set_exec_cb(&fade_out, opa_anim_cb);
        lv_anim_start(&fade_out);

        lv_obj_t *old_backdrop = s_backdrop[s_current_image];
        lv_anim_delete(old_backdrop, NULL);
        lv_anim_t backdrop_fade_out;
        lv_anim_init(&backdrop_fade_out);
        lv_anim_set_var(&backdrop_fade_out, old_backdrop);
        lv_anim_set_values(&backdrop_fade_out,
                           lv_obj_get_style_opa(old_backdrop, 0), LV_OPA_TRANSP);
        lv_anim_set_duration(&backdrop_fade_out, 650);
        lv_anim_set_exec_cb(&backdrop_fade_out, opa_anim_cb);
        lv_anim_start(&backdrop_fade_out);
    }
    s_current_image = target;

    if (s_message_label) { lv_obj_delete(s_message_label); s_message_label = NULL; }
    lv_label_set_text_fmt(s_photo_name, "%s", photo->filename);
    lv_label_set_text_fmt(s_photo_location, "Location: %s", photo->location);
    lv_label_set_text_fmt(s_photo_date, "Captured: %s", photo->captured);
    bsp_display_unlock();
}

void ui_show_message(const char *message)
{
    bsp_display_lock(portMAX_DELAY);
    lv_obj_t *screen = lv_screen_active();
    if (!s_message_label) s_message_label = lv_label_create(screen);
    lv_obj_set_style_text_color(s_message_label, lv_color_white(), 0);
    lv_obj_set_style_text_align(s_message_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_message_label, message ? message : "No media");
    lv_obj_set_width(s_message_label, 600);
    lv_label_set_long_mode(s_message_label, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(s_message_label, LV_ALIGN_CENTER, 0, 0);
    bring_overlays_front();
    bsp_display_unlock();
}

void ui_set_weather(const char *city, const char *region, float temperature_c,
                    int weather_code, const char *description, bool valid)
{
    bsp_display_lock(portMAX_DELAY);
    char place[128];
    const char *city_name = city && city[0] ? city : "Local weather";
    if (region && region[0]) snprintf(place, sizeof(place), "%s, %s", city_name, region);
    else strlcpy(place, city_name, sizeof(place));
    lv_label_set_text(s_city_label, place);
    if (valid) lv_label_set_text_fmt(s_temp_label, "%.1f°C", temperature_c);
    else lv_label_set_text(s_temp_label, "--°C");
    lv_label_set_text(s_weather_label, description ? description : "Weather unavailable");
    weather_icon_draw(weather_code);
    bring_overlays_front();
    bsp_display_unlock();
}

void ui_set_playback_state(bool playing, bool slideshow_running)
{
    bsp_display_lock(portMAX_DELAY);
    lv_label_set_text_fmt(s_status_label, "%s  •  MUSIC %s",
                          slideshow_running ? "SLIDESHOW PLAY" : "SLIDESHOW PAUSE",
                          playing ? "PLAYING" : "PAUSED");
    bsp_display_unlock();
}

void ui_set_fan_state(bool running, float temperature_c, bool sensor_valid)
{
    bsp_display_lock(portMAX_DELAY);
    if (sensor_valid) lv_label_set_text_fmt(s_fan_label, "FAN %s  %.1f°C", running ? "ON" : "OFF", temperature_c);
    else lv_label_set_text(s_fan_label, "FAN SAFE ON");
    bsp_display_unlock();
}

void ui_set_music_enabled(bool enabled)
{
    if (!s_music_button_label) return;
    bsp_display_lock(portMAX_DELAY);
    lv_label_set_text(s_music_button_label, enabled ? "MUSIC ON" : "MUSIC OFF");
    bsp_display_unlock();
}

void ui_set_music_available(bool available)
{
    if (!s_music_button_label) return;
    bsp_display_lock(portMAX_DELAY);
    lv_label_set_text(s_music_button_label, available ? "MUSIC OFF" : "NO WAV FILES");
    bsp_display_unlock();
}
