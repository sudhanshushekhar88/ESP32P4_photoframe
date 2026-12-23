#include "storage_mgr.h"
#include "dpf_config.h"
#include "photo_mgr.h"
#include "control.h"
#include "bsp/esp32_p4_wifi6_touch_lcd_x.h"
#include "usb/usb_host.h"
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"
#include "driver/gpio.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "esp_vfs_fat.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <errno.h>
#include <sys/stat.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "storage_mgr";
static QueueHandle_t s_usb_queue;
static volatile bool s_usb_ready = false;
static bool s_sd_ready = false;
static msc_host_device_handle_t s_msc_device;
static msc_host_vfs_handle_t s_vfs_handle;
static sd_pwr_ctrl_handle_t s_sd_pwr_ctrl;
static void *s_sd_dma_buffer;
static size_t s_sd_dma_buffer_size;

esp_err_t storage_mgr_prepare_tf_dma(void)
{
    if (s_sd_dma_buffer) return ESP_OK;

    /* The SDMMC controller cannot DMA directly from the PSRAM-backed FAT buffers.
     * Keep one early internal buffer for all unaligned reads and writes so file
     * traffic does not depend on finding DMA SRAM after Wi-Fi has started. */
    /* One 1 KiB block is enough for the shared SDMMC DMA bounce path while
     * leaving the few KiB needed by Hosted and the TF card init on this board. */
    const size_t candidates[] = { 1024, 512 };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        s_sd_dma_buffer = heap_caps_malloc(candidates[i], MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (s_sd_dma_buffer) {
            s_sd_dma_buffer_size = heap_caps_get_allocated_size(s_sd_dma_buffer);
            ESP_LOGI(TAG, "Reserved %u-byte internal SDMMC DMA buffer (%u bytes DMA heap remain)",
                     (unsigned)s_sd_dma_buffer_size,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
            return ESP_OK;
        }
    }

    ESP_LOGE(TAG, "Could not reserve even one 512-byte SDMMC DMA block (%u bytes DMA heap free)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    return ESP_ERR_NO_MEM;
}

typedef struct {
    int connected;
    uint8_t address;
    msc_host_device_handle_t handle;
} usb_message_t;

static void msc_event_cb(const msc_host_event_t *event, void *arg)
{
    (void)arg;
    if (!s_usb_queue || !event) return;
    usb_message_t msg = {0};
    if (event->event == MSC_DEVICE_CONNECTED) {
        msg.connected = 1;
        msg.address = event->device.address;
        ESP_LOGI(TAG, "USB mass-storage device detected at address %u", msg.address);
    } else if (event->event == MSC_DEVICE_DISCONNECTED) {
        msg.connected = 0;
        msg.handle = event->device.handle;
        ESP_LOGI(TAG, "USB mass-storage disconnect event received");
    } else {
        return;
    }

    if (xQueueSend(s_usb_queue, &msg, 0) != pdTRUE) {
        ESP_LOGE(TAG, "USB event queue full; dropped %s event",
                 msg.connected ? "connect" : "disconnect");
    }
}

static void usb_worker(void *arg)
{
    (void)arg;
    for (;;) {
        usb_message_t msg;
        if (xQueueReceive(s_usb_queue, &msg, portMAX_DELAY) != pdTRUE) continue;

        if (msg.connected) {
            if (s_msc_device) continue; /* This firmware supports one USB flash drive. */
            esp_err_t err = msc_host_install_device(msg.address, &s_msc_device);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "MSC install failed: %s", esp_err_to_name(err));
                s_msc_device = NULL;
                continue;
            }

            msc_host_device_info_t device_info = {0};
            err = msc_host_get_device_info(s_msc_device, &device_info);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "USB device VID:PID %04x:%04x, %" PRIu32
                         " sectors x %" PRIu32 " bytes",
                         device_info.idVendor, device_info.idProduct,
                         device_info.sector_count, device_info.sector_size);
            } else {
                ESP_LOGW(TAG, "Could not read USB device information: %s",
                         esp_err_to_name(err));
            }

            const esp_vfs_fat_mount_config_t mount_cfg = {
                .format_if_mount_failed = false,
                .max_files = 8,
                .allocation_unit_size = 16 * 1024,
            };
            err = msc_host_vfs_register(s_msc_device, "/usb0", &mount_cfg, &s_vfs_handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "USB VFS mount failed: %s", esp_err_to_name(err));
                msc_host_uninstall_device(s_msc_device);
                s_msc_device = NULL;
                s_vfs_handle = NULL;
                continue;
            }
            s_usb_ready = true;
            ESP_LOGI(TAG, "USB mass-storage mounted at /usb0");
            control_storage_changed();
        } else {
            if (s_msc_device && (!msg.handle || msg.handle == s_msc_device)) {
                if (s_vfs_handle) msc_host_vfs_unregister(s_vfs_handle);
                msc_host_uninstall_device(s_msc_device);
                s_vfs_handle = NULL;
                s_msc_device = NULL;
                s_usb_ready = false;
                ESP_LOGW(TAG, "USB storage disconnected");
                control_storage_changed();
            }
        }
    }
}

static bool is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static esp_err_t format_sdcard_once(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("storage_setup", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;

    uint8_t attempted = 0;
    /* NVS keys are limited to 15 characters; keep this state key within that limit. */
    err = nvs_get_u8(nvs, "tf_fmt_state", &attempted);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = nvs_set_u8(nvs, "tf_fmt_state", 1);
        if (err == ESP_OK) err = nvs_commit(nvs);
        if (err == ESP_OK) {
            nvs_close(nvs);
            ESP_LOGW(TAG, "Formatting the mounted TF card once; all existing files will be erased");
            err = esp_vfs_fat_sdcard_format(BSP_SD_MOUNT_POINT, bsp_sdcard);
            if (err != ESP_OK) return err;
            err = nvs_open("storage_setup", NVS_READWRITE, &nvs);
            if (err != ESP_OK) return err;
            err = nvs_set_u8(nvs, "tf_fmt_state", 2);
            if (err == ESP_OK) err = nvs_commit(nvs);
            nvs_close(nvs);
            return err;
        }
    } else if (err == ESP_OK && attempted != 0) {
        nvs_close(nvs);
        if (attempted == 2) {
            ESP_LOGI(TAG, "Skipping TF format; the card was already formatted");
            return ESP_OK;
        }
        ESP_LOGE(TAG, "A prior TF format was interrupted or failed; refusing to reformat automatically");
        return ESP_ERR_INVALID_STATE;
    }

    nvs_close(nvs);
    return err;
}

static bool ensure_photos_directory(const char *base)
{
    char photos[DPF_MAX_PATH];
    int len = snprintf(photos, sizeof(photos), "%s/Photos", base);
    if (len < 0 || (size_t)len >= sizeof(photos)) return false;
    if (is_dir(photos)) return true;
    if (mkdir(photos, 0775) == 0 || is_dir(photos)) return true;
    ESP_LOGE(TAG, "Could not create photo directory %s", photos);
    return false;
}

static esp_err_t sdmmc_host_init_if_needed(void)
{
#if CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE
    /* ESP-Hosted already initialized the shared SDMMC controller. */
    return ESP_OK;
#else
    sdmmc_host_state_t state = {0};
    esp_err_t err = sdmmc_host_get_state(&state);
    if (err != ESP_OK) return err;
    if (state.host_initialized) {
        ESP_LOGI(TAG, "Reusing SDMMC host with %d active slot(s)", state.num_of_init_slots);
        return ESP_OK;
    }
    return sdmmc_host_init();
#endif
}

static esp_err_t sdmmc_host_shared_deinit(void)
{
    /* ESP-Hosted owns the shared P4 controller and both slot lifetimes. */
    return ESP_OK;
}

static esp_err_t mount_sdcard(void)
{
    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 64 * 1024,
    };

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    host.init = sdmmc_host_init_if_needed;
    host.flags &= ~SDMMC_HOST_FLAG_DEINIT_ARG;
    host.deinit = sdmmc_host_shared_deinit;
    if (!s_sd_dma_buffer) {
        esp_err_t dma_err = storage_mgr_prepare_tf_dma();
        if (dma_err != ESP_OK) return dma_err;
    }
    host.dma_aligned_buffer = s_sd_dma_buffer;
    host.unaligned_multi_block_rw_max_chunk_size = s_sd_dma_buffer_size / 512;

    esp_err_t err;
    sd_pwr_ctrl_ldo_config_t ldo_config = {
        .ldo_chan_id = 4,
    };
    err = sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &s_sd_pwr_ctrl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not enable TF-card power: %s", esp_err_to_name(err));
        return err;
    }
    host.pwr_ctrl_handle = s_sd_pwr_ctrl;

    /* Match ESP-Hosted's P4 example: enable the SD LDO before pulsing the
     * board's TF-card power-reset GPIO. */
    const gpio_config_t tf_power_reset = {
        .pin_bit_mask = 1ULL << GPIO_NUM_45,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&tf_power_reset);
    if (err != ESP_OK) return err;
    err = gpio_set_level(GPIO_NUM_45, 1);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(100));
    err = gpio_set_level(GPIO_NUM_45, 0);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_LOGI(TAG, "TF-card power reset completed on GPIO45");

    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = 4;
    slot_config.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    err = esp_vfs_fat_sdmmc_mount(BSP_SD_MOUNT_POINT, &host, &slot_config,
                                  &mount_config, &bsp_sdcard);
    if (err != ESP_OK) {
        /* Keep the slot and its LDO alive with ESP-Hosted's controller. IDF 6.0.2
         * can leave an SDMMC ISR referencing the slot if this failed init tears it down. */
        ESP_LOGW(TAG, "Keeping shared SDMMC slot and TF LDO registered after mount failure");
    }
    return err;
}

esp_err_t storage_mgr_init(void)
{
    /* ESP-Hosted reserves internal DMA RAM for the C6 transport. The BSP's
     * USB host start path asserts if its driver cannot allocate that memory,
     * which would reboot the whole frame before Wi-Fi provisioning starts.
     * USB is an optional slideshow source; preserve the remaining DMA heap
     * for Wi-Fi and TF uploads when the board is under this pressure. */
    size_t dma_free = heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (dma_free < 48 * 1024) {
        ESP_LOGW(TAG, "Skipping optional USB host: only %u bytes of internal DMA RAM remain",
                 (unsigned)dma_free);
        return ESP_ERR_NO_MEM;
    }

    s_usb_queue = xQueueCreate(6, sizeof(usb_message_t));
    if (!s_usb_queue) return ESP_ERR_NO_MEM;
    if (xTaskCreate(usb_worker, "dpf_usb_worker", 4096, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    /* Keep attach and enumeration details visible for OTG troubleshooting. */
    esp_log_level_set("USBH", ESP_LOG_DEBUG);
    esp_log_level_set("USB HOST", ESP_LOG_DEBUG);
    esp_log_level_set("USB_MSC", ESP_LOG_DEBUG);
    esp_log_level_set("ENUM", ESP_LOG_DEBUG);
    esp_log_level_set("EXT_PORT", ESP_LOG_DEBUG);
    esp_log_level_set("HUB", ESP_LOG_DEBUG);

    /* BSP starts the USB Host Library event pump. USB-C OTG needs a USB-C OTG-to-A adapter. */
    esp_err_t err = bsp_usb_host_start(BSP_USB_HOST_POWER_MODE_USB_DEV, false);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB host start failed: %s", esp_err_to_name(err));
        return err;
    }

    const msc_host_driver_config_t msc_cfg = {
        .create_backround_task = true,
        .task_priority = 5,
        .stack_size = 4096,
        .callback = msc_event_cb,
    };
    err = msc_host_install(&msc_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MSC host driver install failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "USB host ready; insert a FAT16/FAT32 flash drive");
    return ESP_OK;
}

esp_err_t storage_mgr_mount_tf(void)
{
    esp_err_t sd_err = mount_sdcard();
    if (sd_err == ESP_OK) {
        sd_err = format_sdcard_once();
        if (sd_err == ESP_OK) {
            s_sd_ready = ensure_photos_directory(BSP_SD_MOUNT_POINT);
            if (s_sd_ready) {
                ESP_LOGI(TAG, "microSD ready at %s/Photos", BSP_SD_MOUNT_POINT);
                control_storage_changed();
            }
        } else {
            ESP_LOGE(TAG, "One-time TF-card format failed: %s", esp_err_to_name(sd_err));
        }
    } else {
        ESP_LOGW(TAG, "microSD not mounted: %s", esp_err_to_name(sd_err));
    }
    return sd_err;
}

bool storage_mgr_usb_ready(void) { return s_usb_ready; }
bool storage_mgr_sd_ready(void) { return s_sd_ready; }

bool storage_mgr_photo_root(char *out, size_t out_size)
{
    if (!out || out_size == 0) return false;
    const char *bases[] = { BSP_SD_MOUNT_POINT, "/usb0" };
    const bool ready[] = { s_sd_ready, s_usb_ready };
    for (int i = 0; i < 2; ++i) {
        if (!ready[i]) continue;
        if (is_dir(bases[i])) { strlcpy(out, bases[i], out_size); return true; }
    }
    return false;
}

bool storage_mgr_upload_root(char *out, size_t out_size)
{
    if (!out || out_size == 0) return false;
    if (!s_sd_ready || !is_dir(BSP_SD_MOUNT_POINT) ||
        !ensure_photos_directory(BSP_SD_MOUNT_POINT)) return false;
    int len = snprintf(out, out_size, "%s/Photos", BSP_SD_MOUNT_POINT);
    return len >= 0 && (size_t)len < out_size;
}

bool storage_mgr_music_root(char *out, size_t out_size)
{
    if (!out || out_size == 0) return false;
    /* Prefer TF Music because Wi-Fi and serial uploads are written there.
     * A plugged-in USB drive must not shadow those tracks with an empty
     * /usb0/Music directory. */
    const char *bases[] = { BSP_SD_MOUNT_POINT, "/usb0" };
    const bool ready[] = { s_sd_ready, s_usb_ready };
    for (int i = 0; i < 2; ++i) {
        if (!ready[i]) continue;
        char p[DPF_MAX_PATH];
        snprintf(p, sizeof(p), "%s/Music", bases[i]);
        if (is_dir(p)) { strlcpy(out, p, out_size); return true; }
    }
    return false;
}

bool storage_mgr_music_upload_root(char *out, size_t out_size)
{
    if (!out || out_size == 0 || !s_sd_ready) return false;
    int len = snprintf(out, out_size, "%s/Music", BSP_SD_MOUNT_POINT);
    if (len < 0 || (size_t)len >= out_size) return false;
    if (mkdir(out, 0775) != 0 && errno != EEXIST) return false;
    return is_dir(out);
}
