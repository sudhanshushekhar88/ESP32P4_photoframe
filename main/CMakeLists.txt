idf_component_register(
    SRCS "main.c" "ui.c" "wifi_mgr.c" "weather_mgr.c" "music_mgr.c" "lv_fs_storage.c" "storage_mgr.c" "photo_mgr.c" "control.c" "serial_photo_transfer.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_event esp_http_client esp_http_server esp_hosted esp_codec_dev esp_driver_gpio esp_driver_uart esp_driver_sdmmc esp_rom esp_netif esp_wifi esp_wifi_remote fatfs mbedtls nvs_flash
    EMBED_TXTFILES "phone_portal.html"
)
