idf_component_register(
    SRCS "main.c" "zw_driver.c" "storage.c" "wifi.c" "web.c" "console.c" "mqtt.c" "clock.c" "selftest_mqtt.c" "backup.c" "fullbackup.c" "cam.c" "camsetup.c" "history.c" "scan.c" "kasa.c" "lan.c" "presence.c" "mesh.c" "notify.c" "diag.c" "tailscale.c" "netplug.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html" "web/home.html"
    EMBED_FILES "web/brand/logo.svg" "web/brand/favicon.svg" "web/brand/icon.svg" "web/brand/apple-touch-icon.png" "web/brand/icon-512.png"
    REQUIRES zwave_core hub cam kasa netplug presence meshlight netscan bt mqtt esp_ringbuf json nvs_flash esp_wifi wpa_supplicant esp_netif esp_event esp_http_server esp_http_client mbedtls app_update bootloader_support espcoredump spiffs spi_flash microlink
             esp_timer console app_update esp_app_format mbedtls spiffs
)
