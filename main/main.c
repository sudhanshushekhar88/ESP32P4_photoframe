#include "ui.h"
#include "lv_fs_storage.h"
#include "storage_mgr.h"
#include "control.h"
#include "wifi_mgr.h"
#include "weather_mgr.h"
#include "music_mgr.h"
#include "serial_photo_transfer.h"
#include "bsp/esp32_p4_wifi6_touch_lcd_x.h"
#include "bsp/display.h"
#include "bsp/touch.h"
#include "esp_lv_adapter.h"
#include "esp_lv_adapter_display.h"
#include "esp_lv_adapter_input.h"
#include "esp_lv_decoder.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_err.h"
#include "nvs_flash.h"
#include <stdlib.h>

static const char *TAG = "piframe_simple";
static esp_lv_decoder_handle_t s_decoder;

static esp_err_t init_display(const bsp_display_cfg_t *cfg, lv_display_t **display)
{
    esp_err_t err = esp_lv_adapter_init(&cfg->lv_adapter_cfg);
    if (err != ESP_OK) return err;

    /* The hardware JPEG decoder needs a small internal DMA descriptor. Claim
     * it before the panel allocates its buffers and consumes the remaining
     * scarce internal DMA heap left by ESP-Hosted on the P4. */
    err = esp_lv_decoder_init(&s_decoder);
    if (err != ESP_OK) return err;

    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_io_handle_t panel_io = NULL;
    err = bsp_display_new(NULL, &panel, &panel_io);
    if (err != ESP_OK) return err;

    const esp_lv_adapter_display_config_t adapter_display_cfg = {
        .panel = panel,
        .panel_io = panel_io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_MIPI_DSI,
            .rotation = cfg->rotation,
            .hor_res = BSP_LCD_H_RES,
            .ver_res = BSP_LCD_V_RES,
            /* ESP-Hosted is initialized before app_main and reduces internal SRAM. */
            .buffer_height = 4,
            /* Leave internal DMA SRAM available for the C6 SDIO transport and
             * USB host. The board has ample PSRAM for LVGL's draw buffers. */
            .use_psram = true,
            .enable_ppa_accel = false,
            .require_double_buffer = false,
        },
        .tear_avoid_mode = cfg->tear_avoid_mode,
    };
    *display = esp_lv_adapter_register_display(&adapter_display_cfg);
    if (!*display) return ESP_ERR_NO_MEM;

    esp_lcd_touch_handle_t touch = NULL;
    err = bsp_touch_new(cfg, &touch);
    if (err != ESP_OK) return err;

    const esp_lv_adapter_touch_config_t touch_cfg =
        ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(*display, touch);
    if (!esp_lv_adapter_register_touch(&touch_cfg)) return ESP_ERR_NO_MEM;

    return esp_lv_adapter_start();
}

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

void app_main(void)
{
    ESP_LOGI(TAG, "Simple USB Photo Frame booting");

    /* Make the C6 hosted transport initialization explicit before NVS,
     * netif, or Wi-Fi setup, matching the P4+C6 starter's required ordering.
     * esp_hosted 1.4.x also has an idempotent component constructor; this
     * explicit call documents and verifies the application's startup order. */
    esp_err_t hosted_err = esp_hosted_init();
    if (hosted_err != ESP_OK) {
        ESP_LOGE(TAG, "ESP-Hosted transport initialization failed: %s",
                 esp_err_to_name(hosted_err));
    } else {
        ESP_LOGI(TAG, "ESP-Hosted transport initialized before NVS/Wi-Fi");
    }

    init_nvs();

    /* Reserve the SDMMC card's DMA scratch buffer while internal SRAM is still
     * available; display, USB and Wi-Fi each add long-lived internal allocations. */
    esp_err_t tf_dma_err = storage_mgr_prepare_tf_dma();
    if (tf_dma_err != ESP_OK) {
        ESP_LOGW(TAG, "TF DMA buffer reservation failed: %s", esp_err_to_name(tf_dma_err));
    }

    /* Initialize Hosted while internal DMA memory is still available. */
    esp_err_t radio_err = wifi_mgr_prepare_radio();
    if (radio_err != ESP_OK) {
        ESP_LOGW(TAG, "Early hosted radio setup failed; will retry after display: %s",
                 esp_err_to_name(radio_err));
    }

    bsp_display_cfg_t display_cfg = {
        .lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG(),
        .rotation = ESP_LV_ADAPTER_ROTATE_90,
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL,
        /* Native panel coordinates are 800x1280; the visible UI rotates 90°
         * to 1280x800. Match the touch transform to that landscape display. */
        .touch_flags = { .swap_xy = 1, .mirror_x = 1, .mirror_y = 0 },
    };
    lv_display_t *display = NULL;
    esp_err_t display_err = init_display(&display_cfg, &display);
    if (display_err != ESP_OK || !display) {
        ESP_LOGE(TAG, "Waveshare display initialization failed: %s",
                 esp_err_to_name(display_err));
        abort();
    }
    bsp_display_backlight_on();

    lv_fs_storage_register();
    ui_init();

    esp_err_t wifi_err = wifi_mgr_start();
    if (wifi_err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi provisioning startup: %s", esp_err_to_name(wifi_err));
        ui_set_wifi_status(wifi_err == ESP_ERR_INVALID_ARG
                               ? "C6 Wi-Fi firmware mismatch; setup needs compatible C6 firmware"
                               : "Wi-Fi setup unavailable; tap Wi-Fi Setup to retry");
    } else {
        esp_err_t weather_err = weather_mgr_start();
        if (weather_err != ESP_OK) {
            ESP_LOGW(TAG, "Weather service startup: %s", esp_err_to_name(weather_err));
            ui_set_weather("Local weather", NULL, 0, -1,
                           "Weather service unavailable", false);
        }

    }

    /* Bring up Wi-Fi before the optional USB host so SDIO can claim its DMA
     * resources first. USB startup self-skips when too little DMA RAM remains. */
    esp_err_t storage_err = storage_mgr_init();
    if (storage_err != ESP_OK) {
        ESP_LOGW(TAG, "Storage startup: %s", esp_err_to_name(storage_err));
    }

    /* Reserve the slideshow task's internal stack after Wi-Fi startup. */
    control_start();

    /* Follow Espressif's ESP-Hosted SD example: bring up Wi-Fi/Hosted before
     * mounting TF slot 0 on the controller shared with Hosted slot 1. */
    esp_err_t tf_err = storage_mgr_mount_tf();
    if (tf_err != ESP_OK) {
        ESP_LOGW(TAG, "TF-card startup: %s", esp_err_to_name(tf_err));
    } else {
        esp_err_t serial_err = serial_photo_transfer_start();
        if (serial_err != ESP_OK) {
            ESP_LOGW(TAG, "Serial photo transfer unavailable: %s", esp_err_to_name(serial_err));
        }
    }

    esp_err_t music_err = music_mgr_start();
    if (music_err != ESP_OK) {
        ESP_LOGW(TAG, "Music playback startup: %s", esp_err_to_name(music_err));
    }

    ESP_LOGI(TAG, "Ready: Wi-Fi portal http://192.168.4.1; serial photo receiver COM3 @115200");
}
