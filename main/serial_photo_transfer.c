#include "serial_photo_transfer.h"
#include "storage_mgr.h"
#include "dpf_config.h"
#include "music_mgr.h"
#include "photo_mgr.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <strings.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *TAG = "serial_photo_rx";
#define RX_UART UART_NUM_0
#define RX_BAUD 921600
#define RX_CHUNK 4096
#define RX_MAX_FILE (16U * 1024U * 1024U)
#define ACK 0x06
#define NAK 0x15

static esp_err_t uart_read_exact(uint8_t *dst, size_t length, TickType_t total_wait)
{
    size_t offset = 0;
    TickType_t start = xTaskGetTickCount();
    while (offset < length) {
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= total_wait) return ESP_ERR_TIMEOUT;
        TickType_t remaining = total_wait - elapsed;
        int got = uart_read_bytes(RX_UART, dst + offset, length - offset, remaining);
        if (got < 0) return ESP_FAIL;
        if (got == 0) continue;
        offset += (size_t)got;
    }
    return ESP_OK;
}

static void send_byte(uint8_t value)
{
    (void)uart_write_bytes(RX_UART, (const char *)&value, 1);
    (void)uart_wait_tx_done(RX_UART, pdMS_TO_TICKS(1000));
}

static bool valid_filename(const char *name)
{
    if (!name || !name[0] || strlen(name) > 120) return false;
    if (strstr(name, "..") || strchr(name, '/') || strchr(name, '\\') ||
        strchr(name, ':') || strchr(name, '\r') || strchr(name, '\n')) return false;
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0 ||
           strcasecmp(dot, ".png") == 0 || strcasecmp(dot, ".json") == 0 ||
           strcasecmp(dot, ".wav") == 0;
}

/* Transfer frame:
 * "PFUP" | version u8 (1) | name_len u8 | size u32 LE | crc32 u32 LE | name bytes
 * Device ACKs header, each 1024-byte data chunk, and final CRC/rename result.
 * A NAK is sent on invalid header, write error, or checksum mismatch.
 */
static bool receive_one_file(const char *root)
{
    uint8_t window[4] = {0};
    /* Scan for magic so UART console text before a host frame is harmless. */
    for (;;) {
        uint8_t byte;
        if (uart_read_exact(&byte, 1, pdMS_TO_TICKS(30000)) != ESP_OK) return false;
        window[0] = window[1]; window[1] = window[2]; window[2] = window[3]; window[3] = byte;
        if (window[0] == 'P' && window[1] == 'F' && window[2] == 'U' && window[3] == 'P') {
            break;
        }
    }

    uint8_t version = 0, name_len = 0, numeric[8];
    if (uart_read_exact(&version, 1, pdMS_TO_TICKS(5000)) != ESP_OK ||
        uart_read_exact(&name_len, 1, pdMS_TO_TICKS(5000)) != ESP_OK ||
        uart_read_exact(numeric, sizeof(numeric), pdMS_TO_TICKS(5000)) != ESP_OK) {
        send_byte(NAK); return false;
    }
    uint32_t file_size = (uint32_t)numeric[0] | ((uint32_t)numeric[1] << 8) |
                         ((uint32_t)numeric[2] << 16) | ((uint32_t)numeric[3] << 24);
    uint32_t expected_crc = (uint32_t)numeric[4] | ((uint32_t)numeric[5] << 8) |
                            ((uint32_t)numeric[6] << 16) | ((uint32_t)numeric[7] << 24);
    char filename[122] = {0};
    if (version != 1 || name_len == 0 || name_len > 120 || file_size == 0 ||
        file_size > RX_MAX_FILE ||
        uart_read_exact((uint8_t *)filename, name_len, pdMS_TO_TICKS(5000)) != ESP_OK) {
        send_byte(NAK); ESP_LOGW(TAG, "Rejected transfer header (v=%u nameLen=%u size=%" PRIu32 ")",
                                 version, name_len, file_size); return false;
    }
    filename[name_len] = '\0';
    if (!valid_filename(filename)) {
        send_byte(NAK); ESP_LOGW(TAG, "Rejected filename: %s", filename); return false;
    }

    char dest_root[DPF_MAX_PATH];
    const char *dot = strrchr(filename, '.');
    bool audio = dot && strcasecmp(dot, ".wav") == 0;
    if (audio) {
        if (!storage_mgr_music_upload_root(dest_root, sizeof(dest_root))) {
            send_byte(NAK); ESP_LOGE(TAG, "Cannot create TF Music directory"); return false;
        }
    } else {
        strlcpy(dest_root, root, sizeof(dest_root));
    }
    char final_path[DPF_MAX_PATH], temp_path[DPF_MAX_PATH];
    int n1 = snprintf(final_path, sizeof(final_path), "%s/%s", dest_root, filename);
    int n2 = snprintf(temp_path, sizeof(temp_path), "%s/.serial_upload.tmp", dest_root);
    if (n1 < 0 || (size_t)n1 >= sizeof(final_path) || n2 < 0 ||
        (size_t)n2 >= sizeof(temp_path)) { send_byte(NAK); return false; }

    FILE *out = fopen(temp_path, "wb");
    if (!out) { send_byte(NAK); ESP_LOGE(TAG, "Cannot open temporary output"); return false; }
    send_byte(ACK);
    uint8_t buffer[RX_CHUNK];
    uint32_t remaining = file_size;
    uint32_t crc = 0;
    bool ok = true;
    while (remaining > 0) {
        size_t chunk = remaining > RX_CHUNK ? RX_CHUNK : remaining;
        if (uart_read_exact(buffer, chunk, pdMS_TO_TICKS(15000)) != ESP_OK) {
            ok = false; break;
        }
        if (fwrite(buffer, 1, chunk, out) != chunk) { ok = false; break; }
        crc = esp_rom_crc32_le(crc, buffer, (uint32_t)chunk);
        remaining -= (uint32_t)chunk;
        send_byte(ACK);
    }
    if (fclose(out) != 0) ok = false;
    if (!ok || crc != expected_crc) {
        unlink(temp_path);
        send_byte(NAK);
        ESP_LOGE(TAG, "Transfer failed for %s (received=%" PRIu32 "/%" PRIu32 " CRC=%08" PRIx32 " expected=%08" PRIx32 ")",
                 filename, file_size - remaining, file_size, crc, expected_crc);
        return false;
    }

    /* Replace only the same named file after a complete, CRC-verified upload. */
    (void)unlink(final_path);
    if (rename(temp_path, final_path) != 0) {
        unlink(temp_path); send_byte(NAK);
        ESP_LOGE(TAG, "Rename to %s failed", final_path); return false;
    }
    send_byte(ACK);
    ESP_LOGI(TAG, "Serial upload complete: %s (%" PRIu32 " bytes, CRC %08" PRIx32 ")",
             final_path, file_size, crc);
    /* Audio additions only need the track scanner. Avoid rescanning every
     * photo before the UART receiver can accept the next track header. */
    if (audio) {
        music_mgr_media_added();
    } else if (!dot || strcasecmp(dot, ".json")) {
        /* Keep the UART receiver ready for the next file. The slideshow task
         * will display newly indexed photos on its next scheduled advance. */
        (void)photo_mgr_scan();
    }
    return true;
}

static void serial_rx_task(void *arg)
{
    (void)arg;
    char root[DPF_MAX_PATH];
    if (!storage_mgr_upload_root(root, sizeof(root))) {
        ESP_LOGE(TAG, "TF upload root unavailable; receiver task stopping");
        vTaskDelete(NULL); return;
    }
    ESP_LOGI(TAG, "Serial media receiver ready on UART0 at %d baud; photos %s; WAV files /sdcard/Music",
             RX_BAUD, root);
    for (;;) {
        (void)receive_one_file(root);
    }
}

esp_err_t serial_photo_transfer_start(void)
{
    if (!storage_mgr_sd_ready()) return ESP_ERR_INVALID_STATE;
    const uart_config_t config = {
        .baud_rate = RX_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(RX_UART, 16384, 0, 0, NULL, 0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = uart_param_config(RX_UART, &config);
    if (err != ESP_OK) return err;
    /* UART0 is the USB-UART bridge used by COM3. UART console output may remain
     * visible; the host receiver scans for ACK bytes while the device scans PFUP. */
    if (xTaskCreate(serial_rx_task, "serial_photo_rx", 8192, NULL, 5, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}
