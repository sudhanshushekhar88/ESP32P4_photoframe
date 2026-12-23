#include "weather_mgr.h"

#include "dpf_config.h"
#include "ui.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define WEATHER_STA_CONNECTED BIT0
#define WEATHER_STA_DISCONNECTED BIT1
#define WEATHER_RESPONSE_SIZE 1024
#define WEATHER_REFRESH_INTERVAL_MS DPF_WEATHER_REFRESH_MS
#define CITY_REFRESH_INTERVAL_MS DPF_CITY_REFRESH_MS

static const char *TAG = "weather_mgr";
static const char *GEOLOCATION_URL =
    "https://ipwho.is/?fields=success,city,region,latitude,longitude";
static EventGroupHandle_t s_network_events;
static bool s_sntp_initialized;

typedef struct {
    char body[WEATHER_RESPONSE_SIZE];
    size_t length;
    bool overflow;
} http_response_t;

static esp_err_t http_event_handler(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) {
        return ESP_OK;
    }

    http_response_t *response = event->user_data;
    size_t data_len = (size_t)event->data_len;
    if (!response || data_len >= sizeof(response->body) - response->length) {
        if (response) response->overflow = true;
        return ESP_FAIL;
    }

    memcpy(response->body + response->length, event->data, data_len);
    response->length += data_len;
    response->body[response->length] = '\0';
    return ESP_OK;
}

static esp_err_t http_get_json(const char *url, http_response_t *response)
{
    memset(response, 0, sizeof(*response));
    const esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .user_data = response,
        .timeout_ms = 15000,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_ERR_NO_MEM;

    esp_err_t err = esp_http_client_perform(client);
    int status_code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (response->overflow) {
        ESP_LOGE(TAG, "Response exceeded the weather response buffer");
        return ESP_ERR_INVALID_SIZE;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HTTPS request failed: %s", esp_err_to_name(err));
        return err;
    }
    if (status_code != 200) {
        ESP_LOGW(TAG, "Weather service returned HTTP %d", status_code);
        return ESP_FAIL;
    }
    if (response->length == 0) {
        ESP_LOGW(TAG, "Weather service returned an empty response");
        return ESP_FAIL;
    }
    return ESP_OK;
}

static bool ensure_system_time(void)
{
    if (!s_sntp_initialized) {
        const esp_sntp_config_t config =
            ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        esp_err_t err = esp_netif_sntp_init(&config);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Could not initialize SNTP: %s", esp_err_to_name(err));
            return false;
        }
        s_sntp_initialized = true;
    }

    esp_err_t err = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(10000));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Waiting for system time synchronization: %s",
                 esp_err_to_name(err));
        return false;
    }
    return true;
}

static bool fetch_location(char *city, size_t city_size, char *region,
                           size_t region_size, double *latitude, double *longitude)
{
    const char *urls[] = {
        GEOLOCATION_URL,
        "https://ipapi.co/json/",
    };
    for (size_t url_index = 0; url_index < sizeof(urls) / sizeof(urls[0]); ++url_index) {
        http_response_t response;
        if (http_get_json(urls[url_index], &response) != ESP_OK) continue;

        cJSON *root = cJSON_Parse(response.body);
        if (!root) {
            ESP_LOGW(TAG, "Could not parse IP geolocation response");
            continue;
        }

        cJSON *success = cJSON_GetObjectItemCaseSensitive(root, "success");
        cJSON *city_json = cJSON_GetObjectItemCaseSensitive(root, "city");
        cJSON *region_json = cJSON_GetObjectItemCaseSensitive(root, "region");
        cJSON *latitude_json = cJSON_GetObjectItemCaseSensitive(root, "latitude");
        cJSON *longitude_json = cJSON_GetObjectItemCaseSensitive(root, "longitude");
        if (cJSON_IsFalse(success) && success) {
            cJSON_Delete(root);
            continue;
        }
        bool valid = cJSON_IsString(city_json) && city_json->valuestring &&
                     city_json->valuestring[0] &&
                     cJSON_IsNumber(latitude_json) && cJSON_IsNumber(longitude_json) &&
                     latitude_json->valuedouble >= -90.0 &&
                     latitude_json->valuedouble <= 90.0 &&
                     longitude_json->valuedouble >= -180.0 &&
                     longitude_json->valuedouble <= 180.0;

        if (valid) {
            strlcpy(city, city_json->valuestring, city_size);
            if (cJSON_IsString(region_json) && region_json->valuestring) {
                strlcpy(region, region_json->valuestring, region_size);
            } else {
                region[0] = '\0';
            }
            *latitude = latitude_json->valuedouble;
            *longitude = longitude_json->valuedouble;
        } else {
            ESP_LOGW(TAG, "IP geolocation response did not contain a valid location");
        }

        cJSON_Delete(root);
        if (valid) return true;
    }
    return false;
}

static void format_coordinate(int32_t value, char *output, size_t output_size)
{
    uint32_t magnitude = value < 0 ? (uint32_t)(-(int64_t)value) : (uint32_t)value;
    snprintf(output, output_size, "%s%" PRIu32 ".%06" PRIu32,
             value < 0 ? "-" : "", magnitude / 1000000, magnitude % 1000000);
}

static const char *weather_description(int code)
{
    if (code == 0) return "Clear";
    if (code == 1) return "Mostly clear";
    if (code == 2) return "Partly cloudy";
    if (code == 3) return "Overcast";
    if (code == 45 || code == 48) return "Fog";
    if (code >= 51 && code <= 55) return "Drizzle";
    if (code == 56 || code == 57) return "Freezing drizzle";
    if (code >= 61 && code <= 65) return "Rain";
    if (code == 66 || code == 67) return "Freezing rain";
    if (code >= 71 && code <= 75) return "Snow";
    if (code == 77) return "Snow grains";
    if (code >= 80 && code <= 82) return "Rain showers";
    if (code == 85 || code == 86) return "Snow showers";
    if (code == 95) return "Thunderstorm";
    if (code == 96 || code == 99) return "Thunderstorm with hail";
    return "Conditions unavailable";
}

static bool fetch_current_weather(double latitude, double longitude,
                                  float *temperature_c, int *weather_code)
{
    int32_t latitude_micro = (int32_t)(latitude * 1000000.0);
    int32_t longitude_micro = (int32_t)(longitude * 1000000.0);
    char latitude_text[20];
    char longitude_text[20];
    format_coordinate(latitude_micro, latitude_text, sizeof(latitude_text));
    format_coordinate(longitude_micro, longitude_text, sizeof(longitude_text));

    char url[256];
    int url_length = snprintf(
        url, sizeof(url),
        "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s"
        "&current=temperature_2m,weather_code&timezone=auto",
        latitude_text, longitude_text);
    if (url_length < 0 || (size_t)url_length >= sizeof(url)) {
        ESP_LOGE(TAG, "Open-Meteo URL exceeded its buffer");
        return false;
    }

    http_response_t response;
    if (http_get_json(url, &response) != ESP_OK) return false;

    cJSON *root = cJSON_Parse(response.body);
    if (!root) {
        ESP_LOGW(TAG, "Could not parse current weather response");
        return false;
    }
    cJSON *current = cJSON_GetObjectItemCaseSensitive(root, "current");
    cJSON *temperature = cJSON_GetObjectItemCaseSensitive(current, "temperature_2m");
    cJSON *code = cJSON_GetObjectItemCaseSensitive(current, "weather_code");
    bool valid = cJSON_IsNumber(temperature) && cJSON_IsNumber(code) &&
                 code->valuedouble >= 0 && code->valuedouble <= 99;
    if (valid) {
        *temperature_c = (float)temperature->valuedouble;
        *weather_code = (int)code->valuedouble;
    } else {
        ESP_LOGW(TAG, "Current weather response did not contain valid conditions");
    }
    cJSON_Delete(root);
    return valid;
}

static void weather_event_handler(void *arg, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;
    if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(s_network_events, WEATHER_STA_CONNECTED);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_network_events, WEATHER_STA_CONNECTED);
        xEventGroupSetBits(s_network_events, WEATHER_STA_DISCONNECTED);
    }
}

static void weather_task(void *arg)
{
    (void)arg;
    char city[96] = {0};
    char region[96] = {0};
    double latitude = 0;
    double longitude = 0;
    bool location_valid = false;
    TickType_t last_location_update = 0;

    for (;;) {
        xEventGroupWaitBits(s_network_events, WEATHER_STA_CONNECTED,
                            pdFALSE, pdTRUE, portMAX_DELAY);

        if (!ensure_system_time()) {
            ui_set_weather("Local weather", NULL, 0, -1,
                           "Synchronizing clock", false);
            EventBits_t bits = xEventGroupWaitBits(
                s_network_events, WEATHER_STA_DISCONNECTED, pdTRUE, pdFALSE,
                pdMS_TO_TICKS(60000));
            if (bits & WEATHER_STA_DISCONNECTED) {
                ESP_LOGI(TAG, "Wi-Fi disconnected before time synchronization");
            }
            continue;
        }

        TickType_t now = xTaskGetTickCount();
        if (!location_valid ||
            now - last_location_update >= pdMS_TO_TICKS(CITY_REFRESH_INTERVAL_MS)) {
            location_valid = fetch_location(city, sizeof(city), region, sizeof(region),
                                            &latitude, &longitude);
            if (location_valid) {
                last_location_update = now;
            } else {
                ui_set_weather("Local weather", NULL, 0, -1,
                               "Location unavailable", false);
            }
        }

        if (location_valid) {
            float temperature_c = 0;
            int weather_code = -1;
            if (fetch_current_weather(latitude, longitude, &temperature_c, &weather_code)) {
                ui_set_weather(city, region, temperature_c, weather_code,
                               weather_description(weather_code), true);
            } else {
                ui_set_weather(city, region, 0, -1, "Weather unavailable", false);
            }
        }

        EventBits_t bits = xEventGroupWaitBits(
            s_network_events, WEATHER_STA_DISCONNECTED, pdTRUE, pdFALSE,
            pdMS_TO_TICKS(WEATHER_REFRESH_INTERVAL_MS));
        if (bits & WEATHER_STA_DISCONNECTED) {
            ESP_LOGI(TAG, "Wi-Fi disconnected; weather updates paused");
        }
    }
}

esp_err_t weather_mgr_start(void)
{
    s_network_events = xEventGroupCreate();
    if (!s_network_events) return ESP_ERR_NO_MEM;

    esp_err_t err = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                               weather_event_handler, NULL);
    if (err != ESP_OK) {
        vEventGroupDelete(s_network_events);
        s_network_events = NULL;
        return err;
    }
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                     weather_event_handler, NULL);
    if (err != ESP_OK) {
        esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                     weather_event_handler);
        vEventGroupDelete(s_network_events);
        s_network_events = NULL;
        return err;
    }

    BaseType_t task_created = xTaskCreateWithCaps(weather_task, "weather_refresh",
                                                   8192, NULL, 3, NULL,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (task_created != pdPASS) {
        task_created = xTaskCreate(weather_task, "weather_refresh", 8192, NULL, 3, NULL);
    }
    if (task_created != pdPASS) {
        esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                     weather_event_handler);
        esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                     weather_event_handler);
        vEventGroupDelete(s_network_events);
        s_network_events = NULL;
        return ESP_ERR_NO_MEM;
    }

    wifi_ap_record_t connected_ap;
    if (esp_wifi_sta_get_ap_info(&connected_ap) == ESP_OK) {
        esp_netif_ip_info_t ip_info = {0};
        if (esp_netif_get_ip_info(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"),
                                  &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
            ESP_LOGI(TAG, "Station already has IP; starting weather updates");
            xEventGroupSetBits(s_network_events, WEATHER_STA_CONNECTED);
        } else {
            ESP_LOGI(TAG, "Station is associated; waiting for router IP before weather requests");
        }
    }
    return ESP_OK;
}
