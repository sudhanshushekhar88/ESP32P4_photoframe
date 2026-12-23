#include "music_mgr.h"

#include "storage_mgr.h"
#include "ui.h"
#include "bsp/esp32_p4_wifi6_touch_lcd_x.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define MUSIC_MAX_TRACKS 128
#define MUSIC_BUFFER_SIZE 4096

static const char *TAG = "music_mgr";
static char s_tracks[MUSIC_MAX_TRACKS][256];
static int s_track_count;
static int s_track_index;
static SemaphoreHandle_t s_tracks_mutex;
static esp_codec_dev_handle_t s_codec;
static volatile bool s_music_enabled;

static bool is_wav_name(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ".wav") == 0;
}

static void scan_tracks(void)
{
    if (s_tracks_mutex) xSemaphoreTake(s_tracks_mutex, portMAX_DELAY);
    s_track_count = 0;
    char root[256];
    if (!storage_mgr_music_root(root, sizeof(root))) {
        if (s_tracks_mutex) xSemaphoreGive(s_tracks_mutex);
        return;
    }

    DIR *dir = opendir(root);
    if (!dir) {
        if (s_tracks_mutex) xSemaphoreGive(s_tracks_mutex);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && s_track_count < MUSIC_MAX_TRACKS) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (!is_wav_name(entry->d_name)) continue;
        char path[256];
        int len = snprintf(path, sizeof(path), "%s/%s", root, entry->d_name);
        if (len < 0 || (size_t)len >= sizeof(path)) continue;
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            strlcpy(s_tracks[s_track_count++], path, sizeof(s_tracks[0]));
        }
    }
    closedir(dir);
    if (s_track_index >= s_track_count) s_track_index = 0;
    if (s_tracks_mutex) xSemaphoreGive(s_tracks_mutex);
}

static int track_count_snapshot(void)
{
    if (s_tracks_mutex) xSemaphoreTake(s_tracks_mutex, portMAX_DELAY);
    int count = s_track_count;
    if (s_tracks_mutex) xSemaphoreGive(s_tracks_mutex);
    return count;
}

static bool current_track_snapshot(char *path, size_t path_size)
{
    if (!path || path_size == 0) return false;
    if (s_tracks_mutex) xSemaphoreTake(s_tracks_mutex, portMAX_DELAY);
    bool available = s_track_count > 0;
    if (available) {
        if (s_track_index >= s_track_count) s_track_index = 0;
        strlcpy(path, s_tracks[s_track_index], path_size);
    }
    if (s_tracks_mutex) xSemaphoreGive(s_tracks_mutex);
    return available;
}

static void advance_track(void)
{
    if (s_tracks_mutex) xSemaphoreTake(s_tracks_mutex, portMAX_DELAY);
    if (s_track_count > 0) s_track_index = (s_track_index + 1) % s_track_count;
    if (s_tracks_mutex) xSemaphoreGive(s_tracks_mutex);
}

static bool read_le16(FILE *file, uint16_t *value)
{
    uint8_t bytes[2];
    if (fread(bytes, 1, sizeof(bytes), file) != sizeof(bytes)) return false;
    *value = (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
    return true;
}

static bool read_le32(FILE *file, uint32_t *value)
{
    uint8_t bytes[4];
    if (fread(bytes, 1, sizeof(bytes), file) != sizeof(bytes)) return false;
    *value = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
             ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
    return true;
}

static bool find_data_chunk(FILE *file, uint32_t *data_offset, uint32_t *data_size)
{
    char chunk_id[4];
    uint32_t chunk_size;
    if (fseek(file, 12, SEEK_SET) != 0) return false;
    while (fread(chunk_id, 1, 4, file) == 4 && read_le32(file, &chunk_size)) {
        long position = ftell(file);
        if (position < 0) return false;
        if (!memcmp(chunk_id, "data", 4)) {
            *data_offset = (uint32_t)position;
            *data_size = chunk_size;
            return true;
        }
        if (fseek(file, (long)chunk_size + (chunk_size & 1), SEEK_CUR) != 0) return false;
    }
    return false;
}

static bool read_wav_format(FILE *file, uint16_t *channels,
                            uint32_t *sample_rate, uint16_t *bits_per_sample)
{
    char riff[4];
    char size[4];
    char wave[4];
    if (fread(riff, 1, 4, file) != 4 || memcmp(riff, "RIFF", 4)) return false;
    if (fread(size, 1, 4, file) != 4) return false;
    if (fread(wave, 1, 4, file) != 4 || memcmp(wave, "WAVE", 4)) return false;

    for (;;) {
        char chunk_id[4];
        uint32_t chunk_size;
        if (fread(chunk_id, 1, 4, file) != 4) return false;
        if (!read_le32(file, &chunk_size)) return false;
        if (!memcmp(chunk_id, "fmt ", 4) && chunk_size >= 16) {
            uint16_t format;
            uint16_t channel_count;
            uint32_t rate;
            uint32_t byte_rate;
            uint16_t block_align;
            uint16_t bits;
            if (!read_le16(file, &format) || !read_le16(file, &channel_count) ||
                !read_le32(file, &rate) || !read_le32(file, &byte_rate) ||
                !read_le16(file, &block_align) || !read_le16(file, &bits)) return false;
            (void)byte_rate;
            (void)block_align;
            if (format != 1 || (channel_count != 1 && channel_count != 2) ||
                (bits != 16)) return false;
            *channels = channel_count;
            *sample_rate = rate;
            *bits_per_sample = bits;
            return true;
        }
        if (fseek(file, (long)chunk_size + (chunk_size & 1), SEEK_CUR) != 0) return false;
    }
}

static void music_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!s_music_enabled) {
            ui_set_playback_state(false, true);
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        scan_tracks();
        if (track_count_snapshot() == 0) {
            ui_set_playback_state(false, true);
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        if (!s_codec) s_codec = bsp_audio_codec_speaker_init();
        if (!s_codec) {
            ESP_LOGW(TAG, "ES8311 speaker codec could not initialize");
            ui_set_playback_state(false, true);
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        char track[sizeof(s_tracks[0])];
        if (!current_track_snapshot(track, sizeof(track))) continue;
        FILE *file = fopen(track, "rb");
        if (!file) {
            advance_track();
            continue;
        }

        uint16_t channels;
        uint32_t sample_rate;
        uint16_t bits;
        if (!read_wav_format(file, &channels, &sample_rate, &bits)) {
            ESP_LOGW(TAG, "Unsupported WAV track %s (use PCM 16-bit mono/stereo)", track);
            fclose(file);
            advance_track();
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        uint32_t data_offset;
        uint32_t data_size;
        if (!find_data_chunk(file, &data_offset, &data_size)) {
            fclose(file);
            advance_track();
            continue;
        }
        if (fseek(file, (long)data_offset, SEEK_SET) != 0) {
            fclose(file);
            advance_track();
            continue;
        }

        esp_codec_dev_sample_info_t format = {
            .bits_per_sample = bits,
            .channel = channels,
            .channel_mask = channels == 1 ? 1 : 3,
            .sample_rate = sample_rate,
        };
        int codec_err = esp_codec_dev_open(s_codec, &format);
        if (codec_err != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "Could not open speaker for %s: %d", track, codec_err);
            fclose(file);
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }
        codec_err = esp_codec_dev_set_out_vol(s_codec, 100);
        if (codec_err != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "Could not set speaker volume for %s: %d", track, codec_err);
            esp_codec_dev_close(s_codec);
            fclose(file);
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        ESP_LOGI(TAG, "Playing %s (%lu Hz, %u channel)", track,
                 (unsigned long)sample_rate, channels);
        ui_set_playback_state(true, true);
        uint8_t *buffer = malloc(MUSIC_BUFFER_SIZE);
        if (!buffer) {
            esp_codec_dev_close(s_codec);
            fclose(file);
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        uint32_t remaining = data_size;
        while (remaining > 0 && s_music_enabled) {
            size_t chunk = remaining < MUSIC_BUFFER_SIZE ? remaining : MUSIC_BUFFER_SIZE;
            size_t read = fread(buffer, 1, chunk, file);
            if (read == 0) break;
            /* esp_codec_dev_write() returns ESP_CODEC_DEV_OK on success, not
             * the number of bytes written. Comparing it with `read` stopped
             * every track after its first buffer. */
            int write_err = esp_codec_dev_write(s_codec, buffer, (int)read);
            if (write_err != ESP_CODEC_DEV_OK) {
                ESP_LOGE(TAG, "Speaker write failed for %s: %d", track, write_err);
                break;
            }
            remaining -= (uint32_t)read;
        }
        free(buffer);
        esp_codec_dev_close(s_codec);
        fclose(file);
        ui_set_playback_state(false, true);
        advance_track();
    }
}

esp_err_t music_mgr_start(void)
{
    if (!s_tracks_mutex) {
        s_tracks_mutex = xSemaphoreCreateMutex();
        if (!s_tracks_mutex) return ESP_ERR_NO_MEM;
    }
    scan_tracks();
    int track_count = track_count_snapshot();
    s_music_enabled = track_count > 0;
    ui_set_music_available(track_count > 0);
    ui_set_music_enabled(s_music_enabled);
    if (track_count == 0) {
        ESP_LOGI(TAG, "No WAV tracks found; add PCM 16-bit .wav files under /Music");
        ui_set_playback_state(false, true);
    }

    BaseType_t task_created = xTaskCreateWithCaps(music_task, "piframe_music",
                                                   8192, NULL, 3, NULL,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (task_created != pdPASS) {
        task_created = xTaskCreate(music_task, "piframe_music", 8192, NULL, 3, NULL);
    }
    return task_created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void music_mgr_toggle(void)
{
    if (!s_music_enabled) {
        scan_tracks();
        if (track_count_snapshot() == 0) {
            ui_set_music_available(false);
            ESP_LOGW(TAG, "No PCM 16-bit WAV tracks found; add files under /Music");
            return;
        }
        ui_set_music_available(true);
    }
    s_music_enabled = !s_music_enabled;
    ui_set_music_enabled(s_music_enabled);
    ui_set_playback_state(false, true);
}

void music_mgr_play(void)
{
    if (!s_tracks_mutex || track_count_snapshot() == 0) return;
    s_music_enabled = true;
    ui_set_music_available(true);
    ui_set_music_enabled(true);
    ui_set_playback_state(false, true);
}

void music_mgr_rescan(void)
{
    scan_tracks();
    int track_count = track_count_snapshot();
    if (track_count == 0) s_music_enabled = false;
    ui_set_music_available(track_count > 0);
    ui_set_music_enabled(s_music_enabled && track_count > 0);
    ESP_LOGI(TAG, "Rescanned music folder: %d WAV track(s)", track_count);
}

void music_mgr_media_added(void)
{
    scan_tracks();
    int track_count = track_count_snapshot();
    if (track_count > 0) {
        if (s_tracks_mutex) xSemaphoreTake(s_tracks_mutex, portMAX_DELAY);
        s_track_index = 0;
        if (s_tracks_mutex) xSemaphoreGive(s_tracks_mutex);
        s_music_enabled = true;
        ui_set_music_available(true);
        ui_set_music_enabled(true);
        ESP_LOGI(TAG, "Found %d WAV track(s); playback enabled", track_count);
    }
}
