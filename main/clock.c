#include "clock.h"

#include <math.h>
#include <stdio.h>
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
static double s_lat = NAN, s_lon = NAN;
static volatile unsigned s_seq;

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
    char loc[48];
    double la, lo;
    if (storage_get_str(NS, "loc", loc, sizeof(loc)) == ESP_OK && sscanf(loc, "%lf,%lf", &la, &lo) == 2 &&
        fabs(la) <= 90 && fabs(lo) <= 180) {
        s_lat = la;
        s_lon = lo;
    }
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
    s_seq++;
    return ESP_OK;
}

esp_err_t clock_set_location(double lat, double lon)
{
    if (isnan(lat) && isnan(lon)) {
        esp_err_t err = storage_set_str(NS, "loc", "");
        if (err != ESP_OK) return err;
        s_lat = s_lon = NAN;
        s_seq++;
        return ESP_OK;
    }
    if (!(fabs(lat) <= 90) || !(fabs(lon) <= 180)) return ESP_ERR_INVALID_ARG;
    char loc[48];
    snprintf(loc, sizeof(loc), "%.4f,%.4f", lat, lon);
    esp_err_t err = storage_set_str(NS, "loc", loc);
    if (err != ESP_OK) return err;
    s_lat = lat;
    s_lon = lon;
    s_seq++;
    ESP_LOGI(TAG, "location set");
    return ESP_OK;
}

bool clock_location(double *lat, double *lon)
{
    if (isnan(s_lat)) return false;
    *lat = s_lat;
    *lon = s_lon;
    return true;
}

unsigned clock_seq(void) { return s_seq; }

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
    if (!isnan(s_lat)) {
        cJSON_AddNumberToObject(o, "lat", s_lat);
        cJSON_AddNumberToObject(o, "lon", s_lon);
    }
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
