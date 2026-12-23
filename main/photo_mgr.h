#pragma once
#include <stdbool.h>
#include "ui.h"
void photo_mgr_init(void);
esp_err_t photo_mgr_scan(void);
bool photo_mgr_next(int direction, dpf_photo_info_t *out);
int photo_mgr_count(void);
