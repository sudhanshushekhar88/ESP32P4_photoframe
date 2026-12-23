#pragma once

#include "esp_err.h"

esp_err_t music_mgr_start(void);
void music_mgr_toggle(void);
void music_mgr_play(void);
void music_mgr_rescan(void);
void music_mgr_media_added(void);
