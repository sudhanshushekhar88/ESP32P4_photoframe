#include "photo_mgr.h"
#include "storage_mgr.h"
#include "dpf_config.h"
#include "esp_log.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *TAG = "photo_mgr";
static char s_paths[DPF_MAX_PHOTOS][DPF_MAX_PATH];
static int s_count = 0;
static int s_index = -1;
static SemaphoreHandle_t s_lock;

static bool has_image_extension(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return !strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") ||
           !strcasecmp(dot, ".png") || !strcasecmp(dot, ".qoi") ||
           !strcasecmp(dot, ".sjpg") || !strcasecmp(dot, ".spng");
}

static int path_compare(const void *a, const void *b)
{
    return strcasecmp((const char *)a, (const char *)b);
}

static void scan_directory(const char *dir_path, int depth)
{
    if (depth < 0 || s_count >= DPF_MAX_PHOTOS) return;
    DIR *dir = opendir(dir_path);
    if (!dir) return;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && s_count < DPF_MAX_PHOTOS) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char path[DPF_MAX_PATH];
        int n = snprintf(path, sizeof(path), "%s/%s", dir_path, entry->d_name);
        if (n < 0 || n >= sizeof(path)) continue;

        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth > 0 && strcasecmp(entry->d_name, "Originals") != 0 &&
                strcasecmp(entry->d_name, "System Volume Information") != 0 &&
                strcasecmp(entry->d_name, "$RECYCLE.BIN") != 0) {
                scan_directory(path, depth - 1);
            }
        } else if (S_ISREG(st.st_mode) && has_image_extension(entry->d_name)) {
            FILE *probe = fopen(path, "rb");
            if (probe) {
                unsigned char magic[12] = {0};
                size_t magic_size = fread(magic, 1, sizeof(magic), probe);
                fclose(probe);
                if (magic_size >= 3 && magic[0] == 0xFF &&
                    magic[1] == 0xD8 && magic[2] == 0xFF) {
                    ESP_LOGI(TAG, "JPEG candidate %s (%ld bytes)",
                             path, (long)st.st_size);
                } else if (magic_size >= 8 && magic[0] == 0x89 &&
                           magic[1] == 'P' && magic[2] == 'N' &&
                           magic[3] == 'G') {
                    ESP_LOGI(TAG, "PNG candidate %s (%ld bytes)",
                             path, (long)st.st_size);
                } else {
                    ESP_LOGW(TAG, "Skipping unsupported or renamed image %s (%ld bytes)",
                             path, (long)st.st_size);
                    continue;
                }
            }
            strlcpy(s_paths[s_count++], path, DPF_MAX_PATH);
        }
    }
    closedir(dir);
}

void photo_mgr_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
}

esp_err_t photo_mgr_scan(void)
{
    if (!s_lock) photo_mgr_init();
    if (!s_lock) return ESP_ERR_NO_MEM;

    char root[DPF_MAX_PATH] = "";
    if (!storage_mgr_photo_root(root, sizeof(root))) {
        if (s_lock) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_count = 0;
            s_index = -1;
            xSemaphoreGive(s_lock);
        }
        return ESP_ERR_NOT_FOUND;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_count = 0;
    s_index = -1;
    scan_directory(root, 4);
    qsort(s_paths, s_count, DPF_MAX_PATH, path_compare);
    int count = s_count;
    xSemaphoreGive(s_lock);

    ESP_LOGI(TAG, "Indexed %d photos under %s", count, root);
    return count ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static void read_metadata(const char *photo_path, dpf_photo_info_t *out)
{
    const char *name = strrchr(photo_path, '/');
    strlcpy(out->filename, name ? name + 1 : photo_path, sizeof(out->filename));
    strlcpy(out->location, "Location not in sidecar metadata", sizeof(out->location));
    strlcpy(out->captured, "Date not available", sizeof(out->captured));

    char meta_path[DPF_MAX_PATH];
    strlcpy(meta_path, photo_path, sizeof(meta_path));
    char *dot = strrchr(meta_path, '.');
    if (!dot) return;
    size_t base_len = (size_t)(dot - meta_path);
    if (base_len + sizeof(".json") > sizeof(meta_path)) return;
    memcpy(dot, ".json", sizeof(".json"));

    FILE *f = fopen(meta_path, "rb");
    if (!f) return;
    char *json = malloc(2048);
    if (!json) { fclose(f); return; }
    size_t bytes = fread(json, 1, 2047, f);
    fclose(f);
    json[bytes] = '\0';

    cJSON *root = cJSON_Parse(json);
    free(json);
    if (!root) return;
    cJSON *location = cJSON_GetObjectItemCaseSensitive(root, "location");
    cJSON *captured = cJSON_GetObjectItemCaseSensitive(root, "date_taken");
    if (cJSON_IsString(location) && location->valuestring && location->valuestring[0])
        strlcpy(out->location, location->valuestring, sizeof(out->location));
    else {
        cJSON *lat = cJSON_GetObjectItemCaseSensitive(root, "latitude");
        cJSON *lon = cJSON_GetObjectItemCaseSensitive(root, "longitude");
        if (cJSON_IsNumber(lat) && cJSON_IsNumber(lon))
            snprintf(out->location, sizeof(out->location), "GPS %.4f, %.4f", lat->valuedouble, lon->valuedouble);
    }
    if (cJSON_IsString(captured) && captured->valuestring && captured->valuestring[0])
        strlcpy(out->captured, captured->valuestring, sizeof(out->captured));
    cJSON_Delete(root);
}

bool photo_mgr_next(int direction, dpf_photo_info_t *out)
{
    if (!out) return false;
    if (!s_lock) photo_mgr_init();
    if (!s_lock) return false;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool needs_scan = s_count == 0;
    xSemaphoreGive(s_lock);
    if (needs_scan) photo_mgr_scan();

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_count <= 0) { xSemaphoreGive(s_lock); return false; }
    if (s_index < 0) s_index = 0;
    else {
        s_index += direction >= 0 ? 1 : -1;
        if (s_index >= s_count) s_index = 0;
        if (s_index < 0) s_index = s_count - 1;
    }
    strlcpy(out->path, s_paths[s_index], sizeof(out->path));
    xSemaphoreGive(s_lock);
    read_metadata(out->path, out);
    return true;
}

int photo_mgr_count(void)
{
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int count = s_count;
    xSemaphoreGive(s_lock);
    return count;
}
