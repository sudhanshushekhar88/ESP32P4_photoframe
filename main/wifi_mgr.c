/* Fresh AP and local media portal for ESP32-P4 + ESP32-C6 Hosted SDIO. */
#include "wifi_mgr.h"

#include "sdkconfig.h"
#ifndef CONFIG_ESP_WIFI_SOFTAP_SUPPORT
#define CONFIG_ESP_WIFI_SOFTAP_SUPPORT 1
#endif
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_defaults.h"
#include "esp_private/wifi.h"
#include "esp_wifi.h"
#include "esp_wifi_netif.h"
#include "nvs.h"
#include "ui.h"
#include "storage_mgr.h"
#include "control.h"
#include "music_mgr.h"
#include "dpf_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *TAG = "wifi_new";
static const char *PORTAL_PASSWORD = "PhotoFrame_2026";
static char s_ssid[33];
static esp_netif_t *s_ap_netif;
static esp_netif_t *s_sta_netif;
static httpd_handle_t s_http;
static SemaphoreHandle_t s_file_lock;
static bool s_radio_ready;
static bool s_started;
static char s_wifi_status_text[128] = "Wi-Fi has not been configured";
static char s_saved_ssid[33];
static char s_saved_password[65];
static bool s_saved_wifi;
static bool s_connect_after_disconnect;
static unsigned s_station_retries;
#define STATION_RETRY_LIMIT 5

/* The ESP-Hosted remote Wi-Fi component does not consistently pull in the
 * ESP-NETIF default SoftAP objects. Define the public defaults here so the
 * AP gets its 192.168.4.1 address and DHCP-server flags on the P4 host. */
const esp_netif_ip_info_t _g_esp_netif_soft_ap_ip = {
    .ip = { .addr = ESP_IP4TOADDR(192, 168, 4, 1) },
    .gw = { .addr = ESP_IP4TOADDR(192, 168, 4, 1) },
    .netmask = { .addr = ESP_IP4TOADDR(255, 255, 255, 0) },
};
const esp_netif_inherent_config_t _g_esp_netif_inherent_ap_config =
    ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
const esp_netif_inherent_config_t _g_esp_netif_inherent_sta_config =
    ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();

/* Hosted Wi-Fi exports these helpers weakly. Attach the ESP-NETIF interfaces
 * explicitly so DHCP and TCP/IP run on the P4 host. */
static esp_err_t attach_interface(esp_netif_t *netif, wifi_interface_t iface)
{
    wifi_netif_driver_t driver = esp_wifi_create_if_driver(iface);
    if (!netif || !driver) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_netif_attach(netif, driver);
    if (err != ESP_OK) esp_wifi_destroy_if_driver(driver);
    return err;
}

esp_err_t esp_netif_attach_wifi_ap(esp_netif_t *netif)
{
    return attach_interface(netif, WIFI_IF_AP);
}

esp_err_t esp_netif_attach_wifi_station(esp_netif_t *netif)
{
    return attach_interface(netif, WIFI_IF_STA);
}

esp_netif_t *esp_netif_create_default_wifi_ap(void)
{
    esp_netif_config_t config = ESP_NETIF_DEFAULT_WIFI_AP();
    esp_netif_t *netif = esp_netif_new(&config);
    if (netif && esp_netif_attach_wifi_ap(netif) != ESP_OK) {
        esp_netif_destroy(netif);
        return NULL;
    }
    return netif;
}

esp_netif_t *esp_netif_create_default_wifi_sta(void)
{
    esp_netif_config_t config = ESP_NETIF_DEFAULT_WIFI_STA();
    esp_netif_t *netif = esp_netif_new(&config);
    if (netif && esp_netif_attach_wifi_station(netif) != ESP_OK) {
        esp_netif_destroy(netif);
        return NULL;
    }
    return netif;
}

static esp_err_t init_platform(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = esp_event_loop_create_default();
    return (err == ESP_OK || err == ESP_ERR_INVALID_STATE) ? ESP_OK : err;
}

esp_err_t wifi_mgr_prepare_radio(void)
{
    if (s_radio_ready) return ESP_OK;
    esp_err_t err = init_platform();
    if (err != ESP_OK) return err;

    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&config);
    if (err == ESP_OK) {
        s_radio_ready = true;
        ESP_LOGI(TAG, "Hosted radio initialized before display allocation");
    } else {
        ESP_LOGE(TAG, "Hosted radio init failed: %s", esp_err_to_name(err));
    }
    return err;
}

static void log_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_START) {
        /* esp_netif_create_default_wifi_ap() normally installs this glue.
         * Hosted requires a local netif, so perform the same start sequence
         * here to register RX and bring up the AP-side DHCP server. */
        wifi_netif_driver_t driver = esp_netif_get_io_driver(s_ap_netif);
        uint8_t mac[6];
        esp_err_t start_err = esp_wifi_get_if_mac(driver, mac);
        if (start_err == ESP_OK && esp_wifi_is_if_ready_when_started(driver)) {
            start_err = esp_wifi_register_if_rxcb(driver, esp_netif_receive, s_ap_netif);
        }
        if (start_err == ESP_OK) {
            start_err = esp_wifi_internal_reg_netstack_buf_cb(
                esp_netif_netstack_buf_ref, esp_netif_netstack_buf_free);
        }
        if (start_err == ESP_OK) {
            start_err = esp_netif_set_mac(s_ap_netif, mac);
        }
        if (start_err == ESP_OK) {
            esp_netif_action_start(s_ap_netif, base, id, data);
        } else {
            ESP_LOGE(TAG, "AP netif start sequence failed: %s", esp_err_to_name(start_err));
        }
        ESP_LOGI(TAG, "AP radio started");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STOP) {
        esp_netif_action_stop(s_ap_netif, base, id, data);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *ev = data;
        ESP_LOGI(TAG, "Phone associated %02X:%02X:%02X:%02X:%02X:%02X aid=%u",
                 ev->mac[0], ev->mac[1], ev->mac[2], ev->mac[3], ev->mac[4], ev->mac[5], ev->aid);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *ev = data;
        ESP_LOGW(TAG, "Phone disassociated %02X:%02X:%02X:%02X:%02X:%02X reason=%u",
                 ev->mac[0], ev->mac[1], ev->mac[2], ev->mac[3], ev->mac[4], ev->mac[5], ev->reason);
    } else if (base == IP_EVENT && id == IP_EVENT_ASSIGNED_IP_TO_CLIENT) {
        ip_event_assigned_ip_to_client_t *ev = data;
        ESP_LOGI(TAG, "DHCP lease " IPSTR " for %02X:%02X:%02X:%02X:%02X:%02X",
                 IP2STR(&ev->ip), ev->mac[0], ev->mac[1], ev->mac[2],
                 ev->mac[3], ev->mac[4], ev->mac[5]);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        wifi_netif_driver_t driver = esp_netif_get_io_driver(s_sta_netif);
        uint8_t mac[6];
        esp_err_t start_err = esp_wifi_get_if_mac(driver, mac);
        if (start_err == ESP_OK && esp_wifi_is_if_ready_when_started(driver)) {
            start_err = esp_wifi_register_if_rxcb(driver, esp_netif_receive, s_sta_netif);
        }
        if (start_err == ESP_OK) {
            start_err = esp_wifi_internal_reg_netstack_buf_cb(
                esp_netif_netstack_buf_ref, esp_netif_netstack_buf_free);
        }
        if (start_err == ESP_OK) start_err = esp_netif_set_mac(s_sta_netif, mac);
        if (start_err == ESP_OK) esp_netif_action_start(s_sta_netif, base, id, data);
        else ESP_LOGE(TAG, "STA netif start sequence failed: %s", esp_err_to_name(start_err));
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        esp_netif_action_connected(s_sta_netif, base, id, data);
        ESP_LOGI(TAG, "Station associated with configured Wi-Fi");
        esp_netif_dhcp_status_t dhcp_status = ESP_NETIF_DHCP_STOPPED;
        esp_err_t dhcp_err = esp_netif_dhcpc_get_status(s_sta_netif, &dhcp_status);
        if (dhcp_err == ESP_OK && dhcp_status == ESP_NETIF_DHCP_STOPPED) {
            dhcp_err = esp_netif_dhcpc_start(s_sta_netif);
            ESP_LOGI(TAG, "Started station DHCP client: %s", esp_err_to_name(dhcp_err));
        } else {
            ESP_LOGI(TAG, "Station DHCP client state: %s",
                     dhcp_err == ESP_OK && dhcp_status == ESP_NETIF_DHCP_STARTED
                         ? "started" : esp_err_to_name(dhcp_err));
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *ev = data;
        esp_netif_action_disconnected(s_sta_netif, base, id, data);
        ESP_LOGW(TAG, "Station disconnected from configured Wi-Fi, reason=%u", ev->reason);
        if (s_connect_after_disconnect) {
            s_connect_after_disconnect = false;
            esp_err_t retry_err = esp_wifi_connect();
            if (retry_err == ESP_OK) {
                ESP_LOGI(TAG, "Applying saved Wi-Fi profile after disconnect completed");
                return;
            }
            ESP_LOGW(TAG, "Reconnect after profile change failed: %s", esp_err_to_name(retry_err));
        }
        if (s_saved_wifi && s_station_retries < STATION_RETRY_LIMIT) {
            ++s_station_retries;
            esp_err_t retry_err = esp_wifi_connect();
            if (retry_err == ESP_OK) {
                ESP_LOGI(TAG, "Retrying saved Wi-Fi profile (%u/%u)",
                         s_station_retries, STATION_RETRY_LIMIT);
                return;
            }
            ESP_LOGW(TAG, "Wi-Fi reconnect attempt failed to start: %s", esp_err_to_name(retry_err));
        }
        if (s_saved_wifi) {
            snprintf(s_wifi_status_text, sizeof(s_wifi_status_text),
                     "Profile for %s is saved; connection failed. Check the 2.4 GHz network and password.",
                     s_saved_ssid);
        } else {
            strlcpy(s_wifi_status_text, "Connection failed; PhotoFrame hotspot remains available",
                    sizeof(s_wifi_status_text));
        }
        ui_set_wifi_status(s_wifi_status_text);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
        esp_netif_action_stop(s_sta_netif, base, id, data);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = data;
        ESP_LOGI(TAG, "Home Wi-Fi connected; station IP=" IPSTR, IP2STR(&ev->ip_info.ip));
        s_station_retries = 0;
        strlcpy(s_wifi_status_text, "Connected to home Wi-Fi; photo hotspot remains available",
                sizeof(s_wifi_status_text));
        ui_set_wifi_status(s_wifi_status_text);
    }
}

static bool safe_filename(const char *name)
{
    if (!name || !*name || strlen(name) > 95 || strchr(name, '/') || strchr(name, '\\')) return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (!(isalnum(*p) || *p == '.' || *p == '_' || *p == '-' || *p == ' ')) return false;
    }
    return strcmp(name, ".") && strcmp(name, "..");
}

static bool allowed_media_name(const char *name, bool music)
{
    if (!safe_filename(name)) return false;
    const char *ext = strrchr(name, '.');
    if (!ext) return false;
    return music ? !strcasecmp(ext, ".wav") :
        (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg") || !strcasecmp(ext, ".png"));
}

static esp_err_t list_files(httpd_req_t *req, bool music)
{
    char root[DPF_MAX_PATH];
    bool available = music ? storage_mgr_music_upload_root(root, sizeof(root))
                           : storage_mgr_upload_root(root, sizeof(root));
    if (!available) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "TF card unavailable");
        return ESP_FAIL;
    }
    if (xSemaphoreTake(s_file_lock, pdMS_TO_TICKS(5000)) != pdTRUE) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "File manager busy");
        return ESP_FAIL;
    }
    DIR *dir = opendir(root);
    if (!dir) {
        xSemaphoreGive(s_file_lock);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot open TF folder");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send_chunk(req, "[", 1);
    bool first = true;
    struct dirent *entry;
    while (err == ESP_OK && (entry = readdir(dir)) != NULL) {
        if (!allowed_media_name(entry->d_name, music)) continue;
        char path[DPF_MAX_PATH];
        if (snprintf(path, sizeof(path), "%s/%s", root, entry->d_name) >= (int)sizeof(path)) continue;
        struct stat info;
        if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) continue;
        char item[192];
        int n = snprintf(item, sizeof(item), "%s{\"name\":\"%s\",\"size\":%llu}",
                         first ? "" : ",", entry->d_name, (unsigned long long)info.st_size);
        if (n < 0 || (size_t)n >= sizeof(item)) continue;
        err = httpd_resp_send_chunk(req, item, n);
        first = false;
    }
    closedir(dir);
    xSemaphoreGive(s_file_lock);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, "]", 1);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
    return err;
}

static esp_err_t list_photos(httpd_req_t *req) { return list_files(req, false); }
static esp_err_t list_music(httpd_req_t *req) { return list_files(req, true); }

static esp_err_t portal_page(httpd_req_t *req)
{
    static const char html[] =
        "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>PhotoFrame</title><style>body{font:18px sans-serif;max-width:40rem;"
        "margin:2rem auto;padding:0 1rem}section{padding:1rem;border:1px solid #aaa;"
        "border-radius:1rem;margin:1rem 0}button,input{font:inherit;padding:.7rem;width:100%}"
        "</style><h1>PhotoFrame</h1><section><h2>Configure Wi-Fi</h2>"
        "<p>Connect the frame to your home Wi-Fi. The PhotoFrame hotspot stays available for uploads.</p>"
        "<form method=post action=/wifi><label>Network name (SSID)"
        "<input name=ssid maxlength=32 required autocomplete=off></label>"
        "<label>Password<input name=password type=password maxlength=64></label>"
        "<button type=submit>Connect Wi-Fi</button></form>"
        "<p>Leave password empty for an open network.</p><p id=wifi-status>Checking connection...</p></section>"
        "<section><h2>Add photos</h2>"
        "<p>Choose JPG, JPEG, or PNG images.</p><input id=f type=file accept='.jpg,.jpeg,.png' multiple>"
        "<button onclick=send('/upload','f','s','X-Photo-Name')>Upload photos</button><p id=s></p>"
        "</section><section><h2>Add music</h2><p>Choose PCM 16-bit WAV files.</p>"
        "<input id=m type=file accept='.wav' multiple><button onclick=send('/music-upload','m','t','X-Music-Name')>"
        "Upload music</button><p id=t></p></section><section><h2>TF card files</h2>"
        "<button onclick=refreshAll()>Refresh lists</button><h3>Photos</h3><div id=photos-list></div>"
        "<h3>Music</h3><div id=music-list></div></section><script>"
        "async function photoData(f){let u=URL.createObjectURL(f),i=new Image();i.src=u;"
        "try{await i.decode()}finally{URL.revokeObjectURL(u)}let z=Math.min(1,1280/i.naturalWidth,800/i.naturalHeight),"
        "c=document.createElement('canvas');c.width=Math.max(1,Math.round(i.naturalWidth*z));"
        "c.height=Math.max(1,Math.round(i.naturalHeight*z));c.getContext('2d').drawImage(i,0,0,c.width,c.height);"
        "let b=await new Promise(ok=>c.toBlob(ok,'image/jpeg',.9));if(!b)throw Error('Photo conversion failed');"
        "let n=f.name.replace(/\\.[^.]+$/i,'.jpg');return [n,new File([b],n,{type:'image/jpeg'})]}"
        "async function send(path,input,status,header){"
        "let files=document.getElementById(input).files,out=document.getElementById(status);"
        "if(!files.length){out.textContent='Choose files first.';return}for(let f of files){"
        "let name=f.name,data=f;if(path==='/upload'){try{[name,data]=await photoData(f)}catch(e){out.textContent=e.message;return}}"
        "out.textContent='Uploading '+name;let r=await fetch(path,{method:'POST',"
        "headers:{[header]:encodeURIComponent(name)},body:data});if(!r.ok){out.textContent=await r.text();return}}"
        "out.textContent='Upload complete.';refreshAll()}"
        "async function refresh(kind){let box=document.getElementById(kind+'-list');"
        "box.textContent='Loading...';let r=await fetch('/files/'+kind);if(!r.ok){box.textContent=await r.text();return}"
        "let files=await r.json();box.replaceChildren();if(!files.length){box.textContent='No files found.';return}"
        "for(let f of files){let row=document.createElement('div');row.style='display:flex;gap:.6rem;align-items:center;margin:.5rem 0';"
        "let label=document.createElement('span');label.style='flex:1;overflow-wrap:anywhere';"
        "label.textContent=f.name+' ('+(f.size/1024).toFixed(1)+' KB)';let b=document.createElement('button');"
        "b.textContent='Delete';b.style='width:auto';b.onclick=async()=>{if(!confirm('Delete '+f.name+' from TF card?'))return;"
        "let q=new URLSearchParams({kind:kind,name:f.name});let d=await fetch('/delete',{method:'POST',"
        "headers:{'Content-Type':'application/x-www-form-urlencoded'},body:q});if(!d.ok)alert(await d.text());"
        "refresh(kind)};row.append(label,b);box.append(row)}}"
        "function refreshAll(){refresh('photos');refresh('music')}refreshAll();"
        "async function wifiStatus(){let r=await fetch('/wifi-status');if(r.ok)"
        "document.getElementById('wifi-status').textContent=await r.text();setTimeout(wifiStatus,3000)}"
        "wifiStatus();</script>";
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    ESP_LOGI(TAG, "Portal GET %s", req->uri);
    return httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t save_upload(httpd_req_t *req, bool music)
{
    const char *header = music ? "X-Music-Name" : "X-Photo-Name";
    size_t hlen = httpd_req_get_hdr_value_len(req, header);
    if (!hlen || hlen > 287 || req->content_len == 0 || req->content_len > 64U * 1024U * 1024U) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid upload");
        return ESP_FAIL;
    }
    char encoded[288] = {0};
    if (httpd_req_get_hdr_value_str(req, header, encoded, sizeof(encoded)) != ESP_OK) return ESP_FAIL;
    char filename[96] = {0};
    size_t n = strlen(encoded);
    for (size_t i = 0, j = 0; i < n && j + 1 < sizeof(filename); ++i, ++j) {
        if (encoded[i] == '%' && i + 2 < n) {
            unsigned value;
            if (sscanf(&encoded[i + 1], "%2x", &value) != 1) return ESP_FAIL;
            filename[j] = (char)value;
            i += 2;
        } else filename[j] = encoded[i];
    }
    if (!safe_filename(filename)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid filename");
        return ESP_FAIL;
    }
    const char *ext = strrchr(filename, '.');
    if (!ext || (music ? strcasecmp(ext, ".wav") :
        (strcasecmp(ext, ".jpg") && strcasecmp(ext, ".jpeg") && strcasecmp(ext, ".png")))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unsupported file type");
        return ESP_FAIL;
    }
    char root[DPF_MAX_PATH];
    bool have_root = music ? storage_mgr_music_upload_root(root, sizeof(root))
                           : storage_mgr_upload_root(root, sizeof(root));
    if (!have_root) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "TF card unavailable");
        return ESP_FAIL;
    }
    char path[DPF_MAX_PATH];
    if (snprintf(path, sizeof(path), "%s/%s", root, filename) >= (int)sizeof(path)) return ESP_FAIL;
    if (xSemaphoreTake(s_file_lock, pdMS_TO_TICKS(5000)) != pdTRUE) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Upload busy");
        return ESP_FAIL;
    }
    FILE *file = fopen(path, "wb");
    if (!file) {
        xSemaphoreGive(s_file_lock);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot create file");
        return ESP_FAIL;
    }
    uint8_t buffer[1024];
    size_t remaining = req->content_len;
    bool ok = true;
    while (remaining) {
        size_t want = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        int got = httpd_req_recv(req, (char *)buffer, want);
        if (got <= 0 || fwrite(buffer, 1, (size_t)got, file) != (size_t)got) {
            ok = false;
            break;
        }
        remaining -= (size_t)got;
    }
    if (fclose(file) != 0) ok = false;
    if (!ok) unlink(path);
    xSemaphoreGive(s_file_lock);
    if (!ok) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Upload interrupted");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Saved %s (%u bytes)", path, (unsigned)req->content_len);
    if (music) music_mgr_media_added();
    else control_storage_changed();
    return httpd_resp_sendstr(req, "Saved");
}

static esp_err_t photo_upload(httpd_req_t *req) { return save_upload(req, false); }
static esp_err_t music_upload(httpd_req_t *req) { return save_upload(req, true); }

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool decode_form_field(const char *body, const char *key, char *out, size_t out_size)
{
    size_t key_len = strlen(key);
    const char *cursor = body;
    while (*cursor) {
        const char *end = strchr(cursor, '&');
        if (!end) end = cursor + strlen(cursor);
        const char *equals = memchr(cursor, '=', (size_t)(end - cursor));
        if (equals && (size_t)(equals - cursor) == key_len && !memcmp(cursor, key, key_len)) {
            size_t w = 0;
            for (const char *p = equals + 1; p < end; ++p) {
                unsigned char value = (unsigned char)*p;
                if (value == '+') value = ' ';
                else if (value == '%') {
                    if (p + 2 >= end) return false;
                    int hi = hex_value(p[1]), lo = hex_value(p[2]);
                    if (hi < 0 || lo < 0) return false;
                    value = (unsigned char)((hi << 4) | lo);
                    p += 2;
                }
                if (!value || value < 0x20 || value == 0x7f || w + 1 >= out_size) return false;
                out[w++] = (char)value;
            }
            out[w] = '\0';
            return true;
        }
        cursor = *end ? end + 1 : end;
    }
    return false;
}

static esp_err_t persist_wifi_profile(const char *ssid, const char *password)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("wifi_portal", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_str(handle, "ssid", ssid);
    if (err == ESP_OK) err = nvs_set_str(handle, "password", password);
    if (err == ESP_OK) err = nvs_commit(handle);
    if (err == ESP_OK) {
        char verify_ssid[sizeof(s_saved_ssid)] = {0};
        char verify_password[sizeof(s_saved_password)] = {0};
        size_t ssid_size = sizeof(verify_ssid);
        size_t password_size = sizeof(verify_password);
        err = nvs_get_str(handle, "ssid", verify_ssid, &ssid_size);
        if (err == ESP_OK) err = nvs_get_str(handle, "password", verify_password, &password_size);
        if (err == ESP_OK && (strcmp(verify_ssid, ssid) || strcmp(verify_password, password))) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    nvs_close(handle);
    if (err == ESP_OK) ESP_LOGI(TAG, "Saved Wi-Fi profile for '%s' to NVS", ssid);
    else ESP_LOGE(TAG, "Wi-Fi profile save/verify failed: %s", esp_err_to_name(err));
    return err;
}

static bool load_wifi_profile(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("wifi_portal", NVS_READONLY, &handle);
    if (err != ESP_OK) return false;
    size_t ssid_size = sizeof(s_saved_ssid);
    size_t password_size = sizeof(s_saved_password);
    err = nvs_get_str(handle, "ssid", s_saved_ssid, &ssid_size);
    if (err == ESP_OK) {
        err = nvs_get_str(handle, "password", s_saved_password, &password_size);
    }
    nvs_close(handle);
    s_saved_wifi = err == ESP_OK && s_saved_ssid[0] != '\0';
    if (s_saved_wifi) ESP_LOGI(TAG, "Loaded saved Wi-Fi profile for '%s' from NVS", s_saved_ssid);
    else ESP_LOGI(TAG, "No saved Wi-Fi profile in NVS");
    return s_saved_wifi;
}

static esp_err_t wifi_status(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, s_wifi_status_text);
}

static esp_err_t delete_file(httpd_req_t *req)
{
    if (!req->content_len || req->content_len > 256) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid delete request");
        return ESP_FAIL;
    }
    char body[257] = {0}, kind[16] = {0}, name[96] = {0};
    size_t received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, body + received, req->content_len - received);
        if (n <= 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Could not read delete request");
            return ESP_FAIL;
        }
        received += (size_t)n;
    }
    bool music = decode_form_field(body, "kind", kind, sizeof(kind)) && !strcmp(kind, "music");
    if ((!music && strcmp(kind, "photos")) || !decode_form_field(body, "name", name, sizeof(name)) ||
        !allowed_media_name(name, music)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid file name or folder");
        return ESP_FAIL;
    }
    char root[DPF_MAX_PATH], path[DPF_MAX_PATH];
    bool available = music ? storage_mgr_music_upload_root(root, sizeof(root))
                           : storage_mgr_upload_root(root, sizeof(root));
    if (!available) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "TF card unavailable");
        return ESP_FAIL;
    }
    if (snprintf(path, sizeof(path), "%s/%s", root, name) >= (int)sizeof(path)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "File name too long");
        return ESP_FAIL;
    }
    if (xSemaphoreTake(s_file_lock, pdMS_TO_TICKS(5000)) != pdTRUE) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "File manager busy");
        return ESP_FAIL;
    }
    int result = unlink(path);
    xSemaphoreGive(s_file_lock);
    if (result != 0) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File not found");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Deleted TF media file %s", path);
    if (music) music_mgr_media_added();
    else control_storage_changed();
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, "Deleted");
}

static esp_err_t configure_wifi(httpd_req_t *req)
{
    if (!req->content_len || req->content_len > 256) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi settings");
        return ESP_FAIL;
    }
    char body[257] = {0};
    size_t received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, body + received, req->content_len - received);
        if (n <= 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Could not read Wi-Fi settings");
            return ESP_FAIL;
        }
        received += (size_t)n;
    }
    char ssid[33] = {0};
    char password[65] = {0};
    if (!decode_form_field(body, "ssid", ssid, sizeof(ssid)) || !ssid[0] ||
        !decode_form_field(body, "password", password, sizeof(password))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Enter a valid network name and password");
        return ESP_FAIL;
    }
    size_t password_len = strlen(password);
    bool raw_psk = password_len == 64;
    if (raw_psk) {
        for (size_t i = 0; i < password_len; ++i) {
            if (!isxdigit((unsigned char)password[i])) raw_psk = false;
        }
    }
    if (password_len && (password_len < 8 || (password_len > 63 && !raw_psk))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "Password must be empty, 8-63 characters, or a 64-digit key");
        return ESP_FAIL;
    }
    wifi_config_t station = {0};
    strlcpy((char *)station.sta.ssid, ssid, sizeof(station.sta.ssid));
    strlcpy((char *)station.sta.password, password, sizeof(station.sta.password));
    station.sta.threshold.authmode = password_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    station.sta.pmf_cfg.capable = true;
    station.sta.pmf_cfg.required = false;
    esp_err_t err = persist_wifi_profile(ssid, password);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_STA, &station);
    if (err == ESP_OK) {
        strlcpy(s_saved_ssid, ssid, sizeof(s_saved_ssid));
        strlcpy(s_saved_password, password, sizeof(s_saved_password));
        s_saved_wifi = true;
        snprintf(s_wifi_status_text, sizeof(s_wifi_status_text), "Saved %s in this frame; connecting...", ssid);
        ui_set_wifi_status(s_wifi_status_text);
        s_station_retries = 0;
        s_connect_after_disconnect = true;
        esp_err_t disconnect_err = esp_wifi_disconnect();
        if (disconnect_err != ESP_OK && disconnect_err != ESP_ERR_WIFI_NOT_CONNECT) {
            ESP_LOGW(TAG, "Could not disconnect before applying Wi-Fi profile: %s",
                     esp_err_to_name(disconnect_err));
        }
        if (disconnect_err == ESP_OK) {
            /* The remote driver completes disconnect asynchronously. Calling
             * connect here races that completion and can return WIFI_STATE. */
            err = ESP_OK;
        } else {
            s_connect_after_disconnect = false;
            err = esp_wifi_connect();
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not start configured Wi-Fi connection: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Could not start connection; hotspot is still available");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Saved profile; connecting to configured Wi-Fi network '%s'", ssid);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    /* Return to the portal so its live status endpoint can show whether the
     * saved profile reached the home network instead of leaving a stale result
     * page on the phone. */
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/");
    return httpd_resp_sendstr(req, "Wi-Fi profile saved; returning to PhotoFrame portal.");
}

static esp_err_t start_portal(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 11;
    config.stack_size = 6144;
    esp_err_t err = httpd_start(&s_http, &config);
    if (err != ESP_OK) return err;
    const httpd_uri_t routes[] = {
        {.uri="/", .method=HTTP_GET, .handler=portal_page},
        {.uri="/hotspot-detect.html", .method=HTTP_GET, .handler=portal_page},
        {.uri="/library/test/success.html", .method=HTTP_GET, .handler=portal_page},
        {.uri="/generate_204", .method=HTTP_GET, .handler=portal_page},
        {.uri="/upload", .method=HTTP_POST, .handler=photo_upload},
        {.uri="/music-upload", .method=HTTP_POST, .handler=music_upload},
        {.uri="/wifi", .method=HTTP_POST, .handler=configure_wifi},
        {.uri="/files/photos", .method=HTTP_GET, .handler=list_photos},
        {.uri="/files/music", .method=HTTP_GET, .handler=list_music},
        {.uri="/delete", .method=HTTP_POST, .handler=delete_file},
        {.uri="/wifi-status", .method=HTTP_GET, .handler=wifi_status},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        err = httpd_register_uri_handler(s_http, &routes[i]);
        if (err != ESP_OK) {
            httpd_stop(s_http);
            s_http = NULL;
            return err;
        }
    }
    ESP_LOGI(TAG, "Fresh local portal listening on port %u", config.server_port);
    return ESP_OK;
}

esp_err_t wifi_mgr_start(void)
{
    if (s_started) return ESP_OK;
    esp_err_t err = wifi_mgr_prepare_radio();
    if (err != ESP_OK) return err;
    s_ap_netif = esp_netif_create_default_wifi_ap();
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (!s_ap_netif || !s_sta_netif) return ESP_ERR_NO_MEM;
    s_file_lock = xSemaphoreCreateMutex();
    if (!s_file_lock) return ESP_ERR_NO_MEM;
    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, log_wifi_event, NULL);
    if (err == ESP_OK) err = esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT,
                                                        log_wifi_event, NULL);
    if (err == ESP_OK) err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        log_wifi_event, NULL);
    if (err != ESP_OK) return err;

    uint8_t mac[6];
    err = esp_efuse_mac_get_default(mac);
    if (err != ESP_OK) return err;
    snprintf(s_ssid, sizeof(s_ssid), "PhotoFrame-%02X%02X", mac[4], mac[5]);

    wifi_config_t ap = {0};
    strlcpy((char *)ap.ap.ssid, s_ssid, sizeof(ap.ap.ssid));
    strlcpy((char *)ap.ap.password, PORTAL_PASSWORD, sizeof(ap.ap.password));
    ap.ap.ssid_len = strlen(s_ssid);
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.pmf_cfg.required = false;

    bool reconnect_saved = load_wifi_profile();
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err == ESP_OK && reconnect_saved) {
        wifi_config_t station = {0};
        strlcpy((char *)station.sta.ssid, s_saved_ssid, sizeof(station.sta.ssid));
        strlcpy((char *)station.sta.password, s_saved_password, sizeof(station.sta.password));
        station.sta.threshold.authmode = s_saved_password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        station.sta.pmf_cfg.capable = true;
        station.sta.pmf_cfg.required = false;
        err = esp_wifi_set_config(WIFI_IF_STA, &station);
    }
    if (err == ESP_OK) err = esp_wifi_start();
    if (err != ESP_OK) return err;

    esp_netif_dhcp_status_t dhcp_status;
    err = esp_netif_dhcps_get_status(s_ap_netif, &dhcp_status);
    if (err != ESP_OK) return err;
    esp_netif_ip_info_t ip = {0};
    err = esp_netif_get_ip_info(s_ap_netif, &ip);
    if (err != ESP_OK) return err;
    ESP_LOGI(TAG, "AP=%s ip=" IPSTR " gateway=" IPSTR " DHCP=%s",
             s_ssid, IP2STR(&ip.ip), IP2STR(&ip.gw),
             dhcp_status == ESP_NETIF_DHCP_STARTED ? "started" : "stopped");
    err = start_portal();
    if (err != ESP_OK) return err;
    s_started = true;
    ui_show_wifi_setup(s_ssid, PORTAL_PASSWORD);
    ESP_LOGI(TAG, "Ready: join %s, password %s, open http://192.168.4.1", s_ssid, PORTAL_PASSWORD);
    if (reconnect_saved) {
        snprintf(s_wifi_status_text, sizeof(s_wifi_status_text), "Connecting to saved network %s...", s_saved_ssid);
        esp_err_t connect_err = esp_wifi_connect();
        if (connect_err != ESP_OK) {
            ESP_LOGW(TAG, "Saved Wi-Fi reconnect could not start: %s", esp_err_to_name(connect_err));
            strlcpy(s_wifi_status_text, "Could not start saved Wi-Fi connection; hotspot remains available",
                    sizeof(s_wifi_status_text));
        }
    }
    return ESP_OK;
}

void wifi_mgr_show_setup(void)
{
    if (!s_started) {
        esp_err_t err = wifi_mgr_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi setup failed: %s", esp_err_to_name(err));
            ui_set_wifi_status("Wi-Fi setup unavailable; restart and retry");
        }
    } else {
        ui_show_wifi_setup(s_ssid, PORTAL_PASSWORD);
        /* A reopened panel must reflect the saved profile/connection state,
         * not the panel constructor's initial waiting-for-credentials text. */
        ui_set_wifi_status(s_wifi_status_text);
    }
}
