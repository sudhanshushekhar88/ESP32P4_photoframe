#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    char path[256];
    char filename[96];
    char location[128];
    char captured[48];
} dpf_photo_info_t;

void ui_init(void);
void ui_show_photo(const dpf_photo_info_t *photo);
void ui_show_message(const char *message);
void ui_show_wifi_setup(const char *ssid, const char *password);
void ui_set_wifi_setup_status(const char *status);
void ui_show_upload_portal(const char *ssid, const char *password);
void ui_set_wifi_status(const char *status);
void ui_set_weather(const char *city, const char *region, float temperature_c,
                    int weather_code, const char *description, bool valid);
void ui_set_playback_state(bool playing, bool slideshow_running);
void ui_set_fan_state(bool running, float temperature_c, bool sensor_valid);
void ui_set_music_enabled(bool enabled);
void ui_set_music_available(bool available);
