#include "clock.h"

#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "storage.h"
#include "zw_ctrl.h"

static const char *TAG = "clock";
#define NS "sys"
#define VALID_AFTER 1700000000 /* 2023-11: anything earlier is "not synced yet" */

static char s_tz[64] = "UTC0";

static void on_sync(struct timeval *tv)
{
    static bool logged;
    if (logged) return;
    logged = true;
    time_t now = tv->tv_sec;
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
    ESP_LOGI(TAG, "time synced: %s (%s)", buf, s_tz);
}

void clock_start(void)
{
    char tz[sizeof(s_tz)];
    if (storage_get_str(NS, "tz", tz, sizeof(tz)) == ESP_OK && tz[0]) strcpy(s_tz, tz);
    setenv("TZ", s_tz, 1);
    tzset();
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    cfg.sync_cb = on_sync;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK) ESP_LOGW(TAG, "SNTP: %s", esp_err_to_name(err));
}

bool clock_valid(void) { return time(NULL) > VALID_AFTER; }

esp_err_t clock_set_tz(const char *tz)
{
    if (!tz || !*tz || strlen(tz) >= sizeof(s_tz) || !zw_tz_valid(tz)) return ESP_ERR_INVALID_ARG;
    esp_err_t err = storage_set_str(NS, "tz", tz);
    if (err != ESP_OK) return err;
    strcpy(s_tz, tz);
    setenv("TZ", s_tz, 1);
    tzset();
    ESP_LOGI(TAG, "time zone %s", s_tz);
    return ESP_OK;
}

esp_err_t clock_set_epoch(double epoch_s)
{
    if (epoch_s < VALID_AFTER || epoch_s > 4102444800.0 /* 2100 */) return ESP_ERR_INVALID_ARG;
    struct timeval tv = {.tv_sec = (time_t)epoch_s, .tv_usec = 0};
    settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "time set by client");
    return ESP_OK;
}

void clock_status_json(cJSON *o)
{
    cJSON_AddStringToObject(o, "tz", s_tz);
    cJSON_AddBoolToObject(o, "synced", clock_valid());
    if (clock_valid()) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        char buf[24];
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm);
        cJSON_AddStringToObject(o, "local", buf);
        cJSON_AddNumberToObject(o, "wday", tm.tm_wday);
    }
}
