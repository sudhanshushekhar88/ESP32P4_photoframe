#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
esp_err_t storage_mgr_init(void);
/* Reserve the internal DMA scratch buffer before display, USB and Wi-Fi use SRAM. */
esp_err_t storage_mgr_prepare_tf_dma(void);
esp_err_t storage_mgr_mount_tf(void);
bool storage_mgr_usb_ready(void);
bool storage_mgr_sd_ready(void);
bool storage_mgr_photo_root(char *out, size_t out_size);
bool storage_mgr_upload_root(char *out, size_t out_size);
bool storage_mgr_music_root(char *out, size_t out_size);
bool storage_mgr_music_upload_root(char *out, size_t out_size);
