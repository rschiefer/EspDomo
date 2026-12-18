idf_component_register(
    SRCS "main.c" "zw_driver.c" "storage.c" "wifi.c" "web.c" "console.c" "mqtt.c" "clock.c" "selftest_mqtt.c" "backup.c" "fullbackup.c" "cam.c" "camsetup.c" "history.c" "stats.c" "scan.c" "kasa.c" "lan.c" "presence.c" "mesh.c" "notify.c" "diag.c" "tailscale.c" "netplug.c" "tuya.c" "wifisniff.c" "weather.c" "rfprobe.c" "rf433.c" "rf_govee.c" "rf_davis.c" "rf_share.c" "rf_mc.c" "rf_ft0203.c" "usbinfo.c" "c6.c"
    INCLUDE_DIRS "."
    EMBED_FILES "web/brand/logo.svg" "web/brand/favicon.svg" "web/brand/icon.svg" "web/brand/apple-touch-icon.png" "web/brand/icon-512.png"
    REQUIRES esp_driver_gpio zwave_core hub cam kasa netplug tuya presence meshlight netscan bt mqtt esp_ringbuf json nvs_flash esp_wifi wpa_supplicant esp_netif esp_event esp_http_server esp_http_client mbedtls app_update bootloader_support espcoredump spiffs spi_flash microlink mosquitto weather
             esp_timer console app_update esp_app_format mbedtls spiffs
)

# The pages go out gzip'd (about a quarter of the size): compressed at build time
foreach(page index home)
    set(gz "${CMAKE_CURRENT_BINARY_DIR}/${page}.html.gz")
    add_custom_command(OUTPUT "${gz}"
        COMMAND ${python} "${CMAKE_CURRENT_SOURCE_DIR}/gzip_page.py" "${CMAKE_CURRENT_SOURCE_DIR}/web/${page}.html" "${gz}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/web/${page}.html" "${CMAKE_CURRENT_SOURCE_DIR}/gzip_page.py"
        VERBATIM)
    add_custom_target(${page}_gz DEPENDS "${gz}")
    target_add_binary_data(${COMPONENT_LIB} "${gz}" BINARY DEPENDS ${page}_gz)
endforeach()

# The QR scanner (jsQR + ours): one gzip'd script, loaded only when someone taps "Scan"
set(qr_src "${CMAKE_CURRENT_SOURCE_DIR}/web/vendor/jsQR.js" "${CMAKE_CURRENT_SOURCE_DIR}/web/qrscan.js")
set(qr_gz "${CMAKE_CURRENT_BINARY_DIR}/qr.js.gz")
add_custom_command(OUTPUT "${qr_gz}"
    COMMAND ${python} "${CMAKE_CURRENT_SOURCE_DIR}/gzip_page.py" ${qr_src} "${qr_gz}"
    DEPENDS ${qr_src} "${CMAKE_CURRENT_SOURCE_DIR}/gzip_page.py"
    VERBATIM)
add_custom_target(qr_gz DEPENDS "${qr_gz}")
target_add_binary_data(${COMPONENT_LIB} "${qr_gz}" BINARY DEPENDS qr_gz)
