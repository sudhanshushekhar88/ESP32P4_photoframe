#pragma once

#include "esp_err.h"

esp_err_t wifi_mgr_start(void);
esp_err_t wifi_mgr_prepare_radio(void);
void wifi_mgr_show_setup(void);
