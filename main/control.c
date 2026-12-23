#include "control.h"
#include "photo_mgr.h"
#include "music_mgr.h"
#include "ui.h"
#include "dpf_config.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_heap_caps.h"
#include "bsp/esp32_p4_wifi6_touch_lcd_x.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

static const char *TAG = "piframe_slideshow";
static volatile bool s_slideshow_running = true;
static volatile bool s_powering_off = false;
#define MEDIA_RESYNC_INTERVAL_MS (10 * 60 * 1000)

static void show_photo(int direction)
{
    dpf_photo_info_t photo = {0};
    if (photo_mgr_next(direction, &photo)) {
        ui_show_photo(&photo);
        music_mgr_play();
    }
    else ui_show_message("Add photos to the TF card's Photos folder or a FAT16/FAT32 USB drive.");
}

static void slideshow_task(void *arg)
{
    (void)arg;
    TickType_t last_media_resync = xTaskGetTickCount();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(DPF_PHOTO_SLIDE_MS));
        TickType_t now = xTaskGetTickCount();
        if ((TickType_t)(now - last_media_resync) >= pdMS_TO_TICKS(MEDIA_RESYNC_INTERVAL_MS)) {
            last_media_resync = now;
            esp_err_t photo_err = photo_mgr_scan();
            music_mgr_rescan();
            ESP_LOGI(TAG, "10-minute media resync complete (photos: %s)",
                     esp_err_to_name(photo_err));
        }
        if (s_slideshow_running && !s_powering_off) show_photo(1);
    }
}

void control_start(void)
{
    photo_mgr_init();
    if (photo_mgr_scan() == ESP_OK) show_photo(1);
    else ui_show_message("Photo Frame\nAdd photos to the TF card's Photos folder or a FAT16/FAT32 USB drive.");
    BaseType_t task_created = xTaskCreateWithCaps(slideshow_task, "piframe_slideshow",
                                                   4096, NULL, 3, NULL,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (task_created != pdPASS) {
        task_created = xTaskCreate(slideshow_task, "piframe_slideshow",
                                   4096, NULL, 3, NULL);
    }
    if (task_created != pdPASS)
        ESP_LOGE(TAG, "Could not create slideshow task");
}

void control_handle_ir(uint8_t command) { (void)command; }

void control_power_off(void)
{
    if (s_powering_off) return;
    s_powering_off = true;
    s_slideshow_running = false;
    ESP_LOGI(TAG, "Power-off requested from touch UI");
    bsp_display_backlight_off();
    esp_deep_sleep_start();
}

void control_storage_changed(void)
{
    if (photo_mgr_scan() == ESP_OK && photo_mgr_count() > 0) {
        show_photo(1);
    } else {
        ui_show_message("No photos found. Add images to the TF card's Photos folder or a FAT16/FAT32 USB drive.");
    }
}
