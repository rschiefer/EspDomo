/*
 * EspDomo: standalone Z-Wave controller.
 *
 *   ZST39 (USB CDC-ACM, Serial API) <-> ESP32-S3 USB host <-> zwave_core <-> web UI / console
 *
 * Tasks: zw_usb (connection), zw_driver (owns the controller), httpd, console REPL.
 */
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "cJSON.h"
#include "console.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt.h"
#include "tailscale.h"
#include "scan.h"
#include "wifisniff.h"
#include "weather.h"
#include "rf433.h"
#include "c6.h"
#include "clock.h"
#include "diag.h"
#include "backup.h"
#include "storage.h"
#include "web.h"
#include "wifi.h"
#include "tuya.h"
#include "zw_driver.h"
#include "cam.h"
#include "kasa.h"
#include "netplug.h"
#include "presence.h"
#include "notify.h"
#include "mesh.h"
#include "hub_provider.h"

static const char *TAG = "espdomo";
static uint32_t s_boot_id; /* random, new each boot: tells a client the hub restarted */

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_USB: return "usb";
    case ESP_RST_EXT: return "external";
    default: return "other";
    }
}

static void sys_status(void *ctx, cJSON *o)
{
    const esp_app_desc_t *app = esp_app_get_description();
    cJSON_AddStringToObject(o, "firmware", app->version);
    cJSON_AddStringToObject(o, "built", app->date);
    cJSON_AddStringToObject(o, "idf", app->idf_ver);
    cJSON_AddNumberToObject(o, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(o, "heap_internal", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "heap_internal_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "heap_psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddStringToObject(o, "reset_reason", reset_reason_str(esp_reset_reason()));
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (run) cJSON_AddStringToObject(o, "partition", run->label);
    /* for tools/remote.py: which build runs (the start of its ELF's SHA-256, as the build
     * archive names it), whether it was confirmed after an update, and a number new each boot */
    char sha[17], bid[9];
    for (int i = 0; i < 8; i++) snprintf(sha + 2 * i, 3, "%02x", app->app_elf_sha256[i]);
    cJSON_AddStringToObject(o, "elf_sha", sha);
    snprintf(bid, sizeof(bid), "%08lx", (unsigned long)s_boot_id);
    cJSON_AddStringToObject(o, "boot_id", bid);
    esp_ota_img_states_t ost;
    cJSON_AddStringToObject(o, "ota_state", !run || esp_ota_get_state_partition(run, &ost) != ESP_OK ? "flashed"
                                            : ost == ESP_OTA_IMG_PENDING_VERIFY ? "pending"
                                            : ost == ESP_OTA_IMG_VALID ? "valid" : "other");
    cJSON_AddBoolToObject(o, "stick_connected", zw_driver_connected());
    cJSON_AddNumberToObject(o, "usb_rx_dropped", zw_driver_rx_dropped());
    cJSON *w = cJSON_AddObjectToObject(o, "wifi");
    wifi_status_json(w);
    mqtt_status_json(cJSON_AddObjectToObject(o, "mqtt"));
    tailscale_status_json(cJSON_AddObjectToObject(o, "tailscale"));
    clock_status_json(cJSON_AddObjectToObject(o, "time"));
}

static void restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1000));
    ota_confirm_if_pending(); /* a reboot the user asked for must not roll back a fresh update */
    esp_restart();
}

static int json_reply(char **out, int code, const char *json)
{
    *out = strdup(json);
    return code;
}

/* Runs in the driver task (via zw_api_handle). Keep it quick. */
static int sys_request(void *ctx, const char *method, const char *path, cJSON *body, char **out)
{
    bool post = !strcmp(method, "POST");
    if (!strcmp(path, "/api/system/reboot") && post) {
        xTaskCreate(restart_task, "restart", 4096, NULL, 5, NULL);
        return json_reply(out, 200, "{\"result\":\"ok\",\"rebooting\":true}");
    }
    if (!strcmp(path, "/api/system/wifi") && post) {
        cJSON *ssid = cJSON_GetObjectItem(body, "ssid");
        cJSON *pass = cJSON_GetObjectItem(body, "password");
        if (!cJSON_IsString(ssid)) return json_reply(out, 400, "{\"error\":\"ssid required\"}");
        esp_err_t err = wifi_set_credentials(ssid->valuestring, cJSON_IsString(pass) ? pass->valuestring : "");
        if (err == ESP_ERR_INVALID_SIZE) {
            return json_reply(out, 400, "{\"error\":\"WiFi password must be 8-63 characters\"}");
        }
        if (err != ESP_OK) return json_reply(out, 400, "{\"error\":\"invalid credentials\"}");
        xTaskCreate(restart_task, "restart", 4096, NULL, 5, NULL);
        return json_reply(out, 200, "{\"result\":\"ok\",\"rebooting\":true}");
    }
    if (!strcmp(path, "/api/system/mqtt") && post) {
        cJSON *uri = cJSON_GetObjectItem(body, "uri"), *user = cJSON_GetObjectItem(body, "user");
        cJSON *pass = cJSON_GetObjectItem(body, "password"), *prefix = cJSON_GetObjectItem(body, "prefix");
        cJSON *disc = cJSON_GetObjectItem(body, "discovery"), *broker = cJSON_GetObjectItem(body, "broker");
        if (cJSON_IsBool(broker)) {
            const char *px0 = cJSON_IsString(prefix) ? prefix->valuestring : "zwave";
            const char *why0 = mqtt_config_problem(NULL, NULL, NULL, px0);
            if (why0) {
                char m[128];
                snprintf(m, sizeof(m), "{\"error\":\"%s\"}", why0);
                return json_reply(out, 400, m);
            }
            esp_err_t e0 = mqtt_broker_configure(cJSON_IsTrue(broker), px0, disc ? cJSON_IsTrue(disc) : true);
            if (e0 == ESP_ERR_INVALID_STATE)
                return json_reply(out, 409, "{\"error\":\"MQTT not available (no network at boot): reboot once WiFi works\"}");
            return e0 == ESP_OK ? json_reply(out, 200, "{\"result\":\"ok\"}") : json_reply(out, 500, "{\"error\":\"out of memory\"}");
        }
        const char *u = cJSON_IsString(uri) ? uri->valuestring : "", *us = cJSON_IsString(user) ? user->valuestring : "";
        const char *pw = cJSON_IsString(pass) ? pass->valuestring : NULL;
        const char *px = cJSON_IsString(prefix) ? prefix->valuestring : "zwave";
        const char *why = mqtt_config_problem(u, us, pw, px);
        if (why) {
            char m[128];
            snprintf(m, sizeof(m), "{\"error\":\"%s\"}", why); /* fixed texts: nothing to escape */
            return json_reply(out, 400, m);
        }
        esp_err_t err = mqtt_configure(u, us, pw, px, disc ? cJSON_IsTrue(disc) : true);
        if (err == ESP_ERR_INVALID_STATE) {
            return json_reply(out, 409, "{\"error\":\"MQTT not available (no network at boot): reboot once WiFi works\"}");
        }
        return err == ESP_OK ? json_reply(out, 200, "{\"result\":\"ok\"}")
                             : json_reply(out, 500, "{\"error\":\"out of memory\"}");
    }
    if (!strcmp(path, "/api/system/tailscale") && post) {
        const char *why = tailscale_configure(body);
        if (why) {
            cJSON *e = cJSON_CreateObject();
            cJSON_AddStringToObject(e, "error", why);
            *out = cJSON_PrintUnformatted(e);
            cJSON_Delete(e);
            return 400;
        }
        return json_reply(out, 200, "{\"result\":\"ok\"}");
    }
    if (!strcmp(path, "/api/system/time") && post) {
        cJSON *tz = cJSON_GetObjectItem(body, "tz"), *epoch = cJSON_GetObjectItem(body, "epoch");
        cJSON *lat = cJSON_GetObjectItem(body, "lat"), *lon = cJSON_GetObjectItem(body, "lon");
        if ((lat || lon) && !cJSON_IsString(tz)) {
            /* {"lat":..,"lon":..}: the location for sunrise / sunset; nulls forget it */
            esp_err_t err = cJSON_IsNull(lat) && cJSON_IsNull(lon) ? clock_set_location(NAN, NAN)
                            : cJSON_IsNumber(lat) && cJSON_IsNumber(lon)
                                ? clock_set_location(lat->valuedouble, lon->valuedouble)
                                : ESP_ERR_INVALID_ARG;
            return err == ESP_OK ? json_reply(out, 200, "{\"result\":\"ok\"}")
                   : err == ESP_ERR_INVALID_ARG
                       ? json_reply(out, 400, "{\"error\":\"lat must be -90..90 and lon -180..180\"}")
                       : json_reply(out, 500, "{\"error\":\"storage\"}");
        }
        if (cJSON_IsNumber(epoch) && !cJSON_IsString(tz)) {
            /* only when SNTP hasn't set the clock: a browser's clock is a fallback */
            if (clock_valid()) return json_reply(out, 200, "{\"result\":\"ok\",\"ignored\":true}");
            return clock_set_epoch(epoch->valuedouble) == ESP_OK ? json_reply(out, 200, "{\"result\":\"ok\"}")
                                                                 : json_reply(out, 400, "{\"error\":\"invalid epoch\"}");
        }
        esp_err_t err = clock_set_tz(cJSON_IsString(tz) ? tz->valuestring : NULL);
        return err == ESP_OK ? json_reply(out, 200, "{\"result\":\"ok\"}")
                             : json_reply(out, 400, "{\"error\":\"not a POSIX TZ string (e.g. CET-1CEST,M3.5.0,M10.5.0/3): "
                                                    "pick a preset\"}");
    }
    if (!strcmp(path, "/api/system/password") && post) {
        cJSON *pw = cJSON_GetObjectItem(body, "password");
        esp_err_t err = web_set_password(cJSON_IsString(pw) ? pw->valuestring : NULL);
        if (err == ESP_ERR_INVALID_SIZE) return json_reply(out, 400, "{\"error\":\"password too long (max 63 characters)\"}");
        return err == ESP_OK ? json_reply(out, 200, "{\"result\":\"ok\"}")
                             : json_reply(out, 500, "{\"error\":\"storage\"}");
    }
    return json_reply(out, 404, "{\"error\":\"not found\"}");
}

#define OTA_CONFIRM_S 60

/* A new OTA image is kept only once it has been healthy (on the home network, web UI up) for
 * OTA_CONFIRM_S in a row, so a fixed image can still be uploaded to it. A crash before then
 * (stick connecting, nodes restored, first requests) reboots into the previous image, and so
 * does an image that isn't healthy within OTA_GIVE_UP_S. */
#define OTA_CONFIRM_S 60
#define OTA_GIVE_UP_S 600
static void ota_confirm_task(void *arg)
{
    int ok_for = 0;
    for (int t = 0; t < OTA_GIVE_UP_S; t++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const esp_partition_t *run = esp_ota_get_running_partition();
        esp_ota_img_states_t st;
        if (!run || esp_ota_get_state_partition(run, &st) != ESP_OK || st != ESP_OTA_IMG_PENDING_VERIFY) {
            vTaskDelete(NULL); /* confirmed meanwhile (another upload, a reboot asked for) */
            return;
        }
        ok_for = wifi_connected() ? ok_for + 1 : 0;
        if (ok_for >= OTA_CONFIRM_S) {
            esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
            if (err == ESP_OK) ESP_LOGW(TAG, "new firmware confirmed: healthy for %d s", OTA_CONFIRM_S);
            else ESP_LOGE(TAG, "could not confirm the new firmware: %s", esp_err_to_name(err));
            vTaskDelete(NULL);
            return;
        }
    }
    ESP_LOGE(TAG, "new firmware not on the network after %d s: going back to the previous one", OTA_GIVE_UP_S);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_ota_mark_app_invalid_rollback_and_reboot();
    vTaskDelete(NULL);
}

static void ota_confirm_later(bool web_ok)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (!run || esp_ota_get_state_partition(run, &st) != ESP_OK || st != ESP_OTA_IMG_PENDING_VERIFY) return;
    if (!web_ok) {
        ESP_LOGE(TAG, "new firmware: web server down, not confirming it (the next reboot rolls back)");
        return;
    }
    ESP_LOGW(TAG, "new firmware: confirming it once it has been on the network for %d s", OTA_CONFIRM_S);
    if (xTaskCreate(ota_confirm_task, "ota_ok", 3072, NULL, 2, NULL) != pdPASS) {
        esp_ota_mark_app_valid_cancel_rollback(); /* can't wait: keep it rather than roll back a good image */
    }
}

/* JSON (API replies, settings, scan results) in PSRAM: internal RAM is kept for Wi-Fi,
 * Bluetooth and task stacks */
static void *json_malloc(size_t n) { return heap_caps_malloc_prefer(n, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT); }

void app_main(void)
{
    cJSON_Hooks json_hooks = {.malloc_fn = json_malloc, .free_fn = free};
    cJSON_InitHooks(&json_hooks);
    diag_init(); /* log lines from here on are kept for the System page */
    s_boot_id = esp_random();
    const esp_app_desc_t *app = esp_app_get_description();
    ESP_LOGI(TAG, "EspDomo %s (%s %s), reset: %s", app->version, app->date, app->time,
             reset_reason_str(esp_reset_reason()));

    /* Quiet chatty IDF components; our own tags (zw, net, web, storage) stay at INFO. */
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("wifi_init", ESP_LOG_WARN);
    esp_log_level_set("phy_init", ESP_LOG_WARN);
    esp_log_level_set("esp_netif_lwip", ESP_LOG_WARN);
    esp_log_level_set("mdns_mem", ESP_LOG_WARN);
    /* an unreachable broker would log 3 errors every retry; mqtt.c logs one warning instead */
    esp_log_level_set("esp-tls", ESP_LOG_NONE);
    esp_log_level_set("transport_base", ESP_LOG_NONE);
    esp_log_level_set("mqtt_client", ESP_LOG_NONE);
    esp_log_level_set("HTTP_CLIENT", ESP_LOG_NONE); /* an offline camera: cam.c logs it once */

    ESP_ERROR_CHECK(storage_init());
    if (backup_start() != ESP_OK) ESP_LOGE(TAG, "backup storage failed to start");
    if (notify_init() != ESP_OK) ESP_LOGE(TAG, "notifications failed to start");

    /* other providers next to Z-Wave */
    static const hub_provider_t *providers[8];
    providers[0] = cam_init();
    providers[1] = kasa_init();
    providers[2] = presence_init();
    providers[3] = mesh_init();
    providers[4] = netplug_init();
    providers[5] = tuya_init();
    providers[6] = weather_init();
    providers[7] = rf433_init();
    zw_driver_set_providers(providers, 8);

    const zw_driver_app_hooks_t hooks = {.sys_status = sys_status, .sys_request = sys_request};
    ESP_ERROR_CHECK(zw_driver_start(&hooks));

    bool web_ok = false;
    esp_err_t err = wifi_start();
    if (err == ESP_OK) {
        clock_start();
        err = mqtt_start();
        if (err != ESP_OK) ESP_LOGE(TAG, "mqtt failed: %s", esp_err_to_name(err));
        if (cam_start() != ESP_OK) ESP_LOGE(TAG, "cameras failed to start");
        if (kasa_start() != ESP_OK) ESP_LOGE(TAG, "plugs failed to start");
        if (netplug_start() != ESP_OK) ESP_LOGE(TAG, "Tasmota / Shelly devices failed to start");
        if (tuya_start() != ESP_OK) ESP_LOGE(TAG, "Tuya devices failed to start");
        if (presence_start() != ESP_OK) ESP_LOGE(TAG, "presence failed to start");
        if (mesh_start() != ESP_OK) ESP_LOGE(TAG, "mesh lights failed to start");
        if (tailscale_start() != ESP_OK) ESP_LOGE(TAG, "tailscale failed to start");
        if (hubscan_auto_start() != ESP_OK) ESP_LOGE(TAG, "automatic device discovery failed to start");
        if (wifisniff_start() != ESP_OK) ESP_LOGE(TAG, "Wi-Fi listening failed to start");
        if (weather_start() != ESP_OK) ESP_LOGE(TAG, "weather failed to start");
        c6_start();
        esp_err_t rf = rf433_start();
        if (rf != ESP_OK && rf != ESP_ERR_NOT_FOUND) ESP_LOGE(TAG, "433 MHz radio failed to start");
        err = web_start();
        if (err != ESP_OK) ESP_LOGE(TAG, "web server failed: %s", esp_err_to_name(err));
        web_ok = err == ESP_OK;
    } else {
        ESP_LOGE(TAG, "wifi failed: %s", esp_err_to_name(err));
    }

    ota_confirm_later(web_ok); /* rollback protection after OTA */

    ESP_ERROR_CHECK(console_start());
}
