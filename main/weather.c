/*
 * The weather at the hub's location (Settings → General → Location), from Open-Meteo over plain
 * HTTP (no TLS: it would cost internal RAM the hub doesn't have to spare). Fetched every 15
 * minutes, and soon after the location changes; every page shows the hub's copy.
 */
#include "weather.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "clock.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "storage.h"
#include "weather_model.h"
#include "wifi.h"
#include "zw_driver.h"

static const char *TAG = "weather";
#define NS "weather"
#define EVERY_S (15 * 60)
#define BODY_MAX 6144

static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static wx_now_t s_now;
static int64_t s_at;          /* Unix seconds of the last good answer */
static char s_err[64];
static char s_place[64];
static bool s_f = true;       /* °F / mph, else °C / km/h */
static volatile bool s_kick;  /* fetch now */

static void load(void)
{
    if (storage_get_str(NS, "place", s_place, sizeof(s_place)) != ESP_OK) s_place[0] = 0;
    char u[4] = "f";
    storage_get_str(NS, "unit", u, sizeof(u));
    s_f = u[0] != 'c';
}

/* GET http://host+path into a PSRAM buffer (caller frees); NULL with *err set */
static char *get(const char *host, const char *path, const char **err)
{
    char url[600];
    snprintf(url, sizeof(url), "http://%s%s", host, path);
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = 10000, .buffer_size = 1024, .disable_auto_redirect = true};
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    if (!h) { *err = "no memory"; return NULL; }
    char *buf = NULL;
    *err = "no answer from the weather service";
    if (esp_http_client_open(h, 0) == ESP_OK) {
        esp_http_client_fetch_headers(h);
        int st = esp_http_client_get_status_code(h);
        if (st != 200) {
            *err = st >= 400 && st < 500 ? "the weather service refused the request" : "the weather service had a problem";
        } else if ((buf = heap_caps_malloc(BODY_MAX, MALLOC_CAP_SPIRAM))) {
            int n = 0, r;
            while (n < BODY_MAX - 1 && (r = esp_http_client_read(h, buf + n, BODY_MAX - 1 - n)) > 0) n += r;
            buf[n] = 0;
            *err = NULL;
        } else {
            *err = "no memory";
        }
    }
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    return buf;
}

/* ---- the weather as a hub device (sensors for automations, history, Home Assistant) ---- */

static bool fresh(void) { return s_at && (int64_t)time(NULL) - s_at < 3 * 3600; }

static int p_count(void *ctx)
{
    double lat, lon;
    return clock_location(&lat, &lon) ? 1 : 0;
}
static int p_device(void *ctx, int i, hub_device_t *d, hub_entity_t *e, int max)
{
    if (i != 0 || !s_lock) return -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = wx_hub_device(s_place, s_f, d, e, max);
    xSemaphoreGive(s_lock);
    return n;
}
static bool p_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = wx_hub_state(&s_now, fresh(), id, st, len, attrs);
    xSemaphoreGive(s_lock);
    return ok;
}
static hub_result_t p_service(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    if (!strcmp(svc, "homeassistant.update_entity") || !strcmp(svc, "weather.update")) {
        s_kick = true;
        if (s_task) xTaskNotifyGive(s_task);
        return HUB_OK;
    }
    return HUB_ERR_NOT_SUPPORTED;
}
static const hub_provider_t s_provider = {.prefix = "weather_", .device_count = p_count, .device = p_device,
                                          .state = p_state, .service = p_service};

static void fetch(void)
{
    double lat, lon;
    if (!clock_location(&lat, &lon)) return;
    char path[512];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool f = s_f;
    xSemaphoreGive(s_lock);
    wx_forecast_path(lat, lon, f, path, sizeof(path));
    const char *err;
    char *body = get(WX_HOST, path, &err);
    wx_now_t *w = heap_caps_malloc(sizeof(*w), MALLOC_CAP_SPIRAM);
    bool ok = body && w && wx_parse_forecast(body, w);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool first = ok && !s_at;
    if (ok) {
        s_now = *w;
        s_at = (int64_t)time(NULL);
        s_err[0] = 0;
    } else {
        snprintf(s_err, sizeof(s_err), "%s", body ? "the weather service's answer wasn't understood" : err);
    }
    xSemaphoreGive(s_lock);
    if (!ok) ESP_LOGW(TAG, "%s", s_err);
    else zw_driver_provider_changed(WX_DEVICE_ID, first ? ZW_PROVIDER_DEVICE : ZW_PROVIDER_STATES);
    heap_caps_free(w);
    heap_caps_free(body);
}

/* stack in PSRAM: this task never writes flash */
static void weather_task(void *arg)
{
    (void)arg;
    unsigned seq = 0;
    int64_t next = 0;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(30 * 1000));
        int64_t now = (int64_t)time(NULL);
        bool moved = clock_seq() != seq || s_kick;
        double lat, lon;
        if (!wifi_connected() || !clock_location(&lat, &lon)) continue;
        if (esp_timer_get_time() < 90LL * 1000000) continue; /* after the startup rush (Tailscale, MQTT) */
        if (!moved && now < next) continue;
        seq = clock_seq();
        s_kick = false;
        fetch();
        next = now + (s_at && !s_err[0] ? EVERY_S : 120); /* a failure: try again sooner */
    }
}

const hub_provider_t *weather_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (s_lock) load();
    return &s_provider;
}

esp_err_t weather_start(void)
{
    if (!s_lock) weather_init();
    if (!s_lock) return ESP_ERR_NO_MEM;
    return xTaskCreatePinnedToCoreWithCaps(weather_task, "weather", 6144, NULL, 2, &s_task, tskNO_AFFINITY,
                                           MALLOC_CAP_SPIRAM) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

char *weather_json(void)
{
    if (!s_lock) return strdup("{\"configured\":false}");
    double lat, lon;
    bool have = clock_location(&lat, &lon);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *o = s_at ? wx_json(&s_now) : cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "configured", have);
    if (s_place[0]) cJSON_AddStringToObject(o, "place", s_place);
    cJSON_AddStringToObject(o, "unit", s_f ? "F" : "C");
    if (s_at) cJSON_AddNumberToObject(o, "at", (double)s_at);
    if (s_err[0]) cJSON_AddStringToObject(o, "error", s_err);
    xSemaphoreGive(s_lock);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

const char *weather_set(const char *place, const char *unit)
{
    if (place && strlen(place) >= sizeof(s_place)) return "the place name is too long";
    if (unit && strcmp(unit, "F") && strcmp(unit, "C")) return "unit is F or C";
    if (!s_lock) return "not running";
    if (place) storage_set_str(NS, "place", place);
    if (unit) storage_set_str(NS, "unit", unit[0] == 'C' ? "c" : "f");
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool unit_changed = unit && (unit[0] == 'F') != s_f;
    load();
    if (unit_changed) s_at = 0; /* the old numbers are in the other unit */
    xSemaphoreGive(s_lock);
    double la, lo;
    zw_driver_provider_changed(WX_DEVICE_ID, clock_location(&la, &lo) ? ZW_PROVIDER_DEVICE /* name or units */
                                                                      : ZW_PROVIDER_REMOVED);
    if (s_task && (unit_changed || place)) {
        s_kick = true;
        xTaskNotifyGive(s_task);
    }
    return NULL;
}

char *weather_places(const char *q, const char **err)
{
    char path[256];
    if (!wx_search_path(q, path, sizeof(path))) {
        *err = "type 2 to 60 characters of the place's name";
        return NULL;
    }
    char *body = get(WX_GEO_HOST, path, err);
    if (!body) return NULL;
    cJSON *a = wx_parse_places(body);
    heap_caps_free(body);
    if (!a) {
        *err = "the place search's answer wasn't understood";
        return NULL;
    }
    char *s = cJSON_PrintUnformatted(a);
    cJSON_Delete(a);
    return s;
}
