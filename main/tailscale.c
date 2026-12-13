/*
 * Tailscale (tailscale.h). MicroLink does the work: its tasks keep their stacks in PSRAM except
 * the one that writes flash (see components/microlink/ESPDOMO.md), so the hub's internal RAM,
 * the scarce kind, pays about 8 KB for it.
 *
 * Settings in NVS "ts": on ("1" or ""), key (auth key; "" = log in with a link instead), name.
 * Starting and stopping can take seconds, so a short-lived worker task does them: the API only
 * saves the settings and wakes it.
 */
#include "tailscale.h"

#include <ctype.h>
#include <stdatomic.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "microlink.h"
#include "storage.h"

static const char *TAG = "tailscale";
#define NS "ts"
#define DEFAULT_NAME "espdomo"
#define TS_KEY_MAX 128
#define TS_NAME_MAX 64

static SemaphoreHandle_t s_lock; /* guards s_ml against the worker swapping it */
static microlink_t *s_ml;
static atomic_bool s_worker_running, s_again, s_logout;
static char s_error[96]; /* last start problem, "" = none (under s_lock) */

static const char *state_word(microlink_state_t s)
{
    switch (s) {
    case ML_STATE_IDLE: return "idle";
    case ML_STATE_WIFI_WAIT: return "waiting for WiFi";
    case ML_STATE_CONNECTING: return "connecting";
    case ML_STATE_REGISTERING: return "registering";
    case ML_STATE_CONNECTED: return "connected";
    case ML_STATE_RECONNECTING: return "reconnecting";
    case ML_STATE_ERROR: return "error";
    case ML_STATE_AUTH_FAILED: return "auth key refused";
    case ML_STATE_NEEDS_LOGIN: return "needs login";
    }
    return "unknown";
}

static bool enabled(void)
{
    char on[4] = "";
    storage_get_str(NS, "on", on, sizeof(on));
    return on[0] == '1';
}

static void set_error(const char *msg)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_error, sizeof(s_error), "%s", msg);
    xSemaphoreGive(s_lock);
}

static void on_state(microlink_t *ml, microlink_state_t st, void *arg)
{
    (void)arg;
    if (st == ML_STATE_CONNECTED) {
        char ip[16];
        microlink_ip_to_str(microlink_get_vpn_ip(ml), ip);
        ESP_LOGI(TAG, "connected as %s", ip);
    } else if (st == ML_STATE_AUTH_FAILED || st == ML_STATE_NEEDS_LOGIN || st == ML_STATE_ERROR) {
        ESP_LOGW(TAG, "%s", state_word(st));
    }
}

/* stop what runs, then start again if turned on (runs in the worker) */
static void apply(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    microlink_t *old = s_ml;
    s_ml = NULL;
    xSemaphoreGive(s_lock);
    if (old) {
        ESP_LOGI(TAG, "stopping");
        microlink_destroy(old);
    }
    if (atomic_exchange(&s_logout, false)) {
        /* forget this device's keys: the next start is a new machine on the tailnet */
        microlink_factory_reset();
        ESP_LOGI(TAG, "logged out");
    }
    set_error("");
    if (!enabled()) return;

    /* its tasks need ~8 KB internal (wg_mgr's stack) plus sockets and lwIP buffers: keep a margin */
    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (free_int < 40 * 1024 || big < 12 * 1024) {
        char m[96];
        snprintf(m, sizeof(m), "not enough memory to start (%u KB internal free)", (unsigned)(free_int / 1024));
        ESP_LOGE(TAG, "%s", m);
        set_error(m);
        return;
    }
    static char key[TS_KEY_MAX], name[TS_NAME_MAX];
    if (storage_get_str(NS, "key", key, sizeof(key)) != ESP_OK) key[0] = 0;
    if (storage_get_str(NS, "name", name, sizeof(name)) != ESP_OK || !name[0]) {
        snprintf(name, sizeof(name), DEFAULT_NAME);
    }
    microlink_config_t cfg = {
        .auth_key = key[0] ? key : NULL, /* none: the control plane answers with a login link */
        .device_name = name,
        .enable_derp = true,
        .enable_stun = true,
        .enable_disco = true,
        .max_peers = 8,
    };
    microlink_t *ml = microlink_init(&cfg); /* copies cfg; writes keys to NVS on first use */
    if (!ml) {
        set_error("could not start (out of memory?)");
        return;
    }
    microlink_set_state_callback(ml, on_state, NULL);
    if (microlink_start(ml) != ESP_OK) {
        microlink_destroy(ml);
        set_error("could not start its tasks (out of memory?)");
        return;
    }
    ESP_LOGI(TAG, "starting as \"%s\"", name);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_ml = ml;
    xSemaphoreGive(s_lock);
}

static void worker_task(void *arg)
{
    (void)arg;
    do {
        atomic_store(&s_again, false);
        apply();
    } while (atomic_load(&s_again));
    atomic_store(&s_worker_running, false);
    /* a request that came after the loop's last check */
    if (atomic_load(&s_again) && !atomic_exchange(&s_worker_running, true)) {
        if (xTaskCreate(worker_task, "ts_apply", 4096, NULL, 3, NULL) != pdPASS) atomic_store(&s_worker_running, false);
    }
    vTaskDelete(NULL);
}

/* internal stack: microlink_init and factory_reset write NVS */
static esp_err_t kick(void)
{
    atomic_store(&s_again, true);
    if (atomic_exchange(&s_worker_running, true)) return ESP_OK; /* the running one picks it up */
    if (xTaskCreate(worker_task, "ts_apply", 4096, NULL, 3, NULL) != pdPASS) {
        atomic_store(&s_worker_running, false);
        set_error("could not start (out of memory)");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t tailscale_start(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    esp_log_level_set("ml_coord", ESP_LOG_WARN); /* chatty at INFO */
    esp_log_level_set("ml_wg_mgr", ESP_LOG_ERROR); /* "DISCO PONG ... ignoring" every 15 s */
    return enabled() ? kick() : ESP_OK;
}

void tailscale_status_json(cJSON *o)
{
    char name[TS_NAME_MAX] = "", key[TS_KEY_MAX] = "";
    if (storage_get_str(NS, "name", name, sizeof(name)) != ESP_OK || !name[0]) snprintf(name, sizeof(name), DEFAULT_NAME);
    bool has_key = storage_get_str(NS, "key", key, sizeof(key)) == ESP_OK && key[0];
    memset(key, 0, sizeof(key));
    cJSON_AddBoolToObject(o, "enabled", enabled());
    cJSON_AddStringToObject(o, "name", name);
    cJSON_AddBoolToObject(o, "has_key", has_key);
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_error[0]) cJSON_AddStringToObject(o, "error", s_error);
    if (!s_ml) {
        cJSON_AddStringToObject(o, "state", atomic_load(&s_worker_running) ? "starting" : "off");
        xSemaphoreGive(s_lock);
        return;
    }
    microlink_state_t st = microlink_get_state(s_ml);
    cJSON_AddStringToObject(o, "state", state_word(st));
    uint32_t ip = microlink_get_vpn_ip(s_ml);
    if (ip) {
        char s[16];
        microlink_ip_to_str(ip, s);
        cJSON_AddStringToObject(o, "ip", s);
    }
    if (st == ML_STATE_NEEDS_LOGIN) {
        static char url[MICROLINK_AUTH_URL_MAX];
        if (microlink_get_auth_url(s_ml, url, sizeof(url)) == ESP_OK) cJSON_AddStringToObject(o, "login_url", url);
    }
    cJSON *arr = cJSON_AddArrayToObject(o, "peers");
    int n = microlink_get_peer_count(s_ml);
    for (int i = 0; i < n && i < 32; i++) {
        microlink_peer_info_t p;
        if (microlink_get_peer_info(s_ml, i, &p) != ESP_OK) continue;
        char s[16];
        microlink_ip_to_str(p.vpn_ip, s);
        cJSON *x = cJSON_CreateObject();
        /* "phone.tail1234.ts.net." -> "phone" */
        char host[64];
        snprintf(host, sizeof(host), "%s", p.hostname);
        char *dot = strchr(host, '.');
        if (dot) *dot = 0;
        cJSON_AddStringToObject(x, "name", host);
        cJSON_AddStringToObject(x, "ip", s);
        cJSON_AddBoolToObject(x, "online", p.online);
        cJSON_AddBoolToObject(x, "direct", p.direct_path);
        cJSON_AddItemToArray(arr, x);
    }
    xSemaphoreGive(s_lock);
}

static bool valid_name(const char *s)
{
    size_t n = strlen(s);
    if (!n || n >= TS_NAME_MAX || s[0] == '-' || s[n - 1] == '-') return false;
    for (const char *p = s; *p; p++) {
        if (!islower((unsigned char)*p) && !isdigit((unsigned char)*p) && *p != '-') return false;
    }
    return true;
}

const char *tailscale_configure(const cJSON *body)
{
    if (!s_lock) return "Tailscale needs WiFi: reboot once WiFi works";
    const cJSON *on = cJSON_GetObjectItem(body, "enabled"), *key = cJSON_GetObjectItem(body, "auth_key");
    const cJSON *name = cJSON_GetObjectItem(body, "name"), *logout = cJSON_GetObjectItem(body, "logout");
    if (on && !cJSON_IsBool(on)) return "enabled must be true or false";
    if (key && !cJSON_IsString(key)) return "auth_key must be text";
    if (name && !cJSON_IsString(name)) return "name must be text";
    if (cJSON_IsString(key) && key->valuestring[0] &&
        (strncmp(key->valuestring, "tskey-", 6) || strlen(key->valuestring) >= TS_KEY_MAX)) {
        return "that is not a Tailscale auth key (they start with tskey-)";
    }
    if (cJSON_IsString(name) && name->valuestring[0] && !valid_name(name->valuestring)) {
        return "name: lowercase letters, digits and - only";
    }
    if (cJSON_IsString(key) && storage_set_str(NS, "key", key->valuestring) != ESP_OK) return "could not save";
    if (cJSON_IsString(name) && storage_set_str(NS, "name", name->valuestring) != ESP_OK) return "could not save";
    if (cJSON_IsTrue(logout)) {
        storage_set_str(NS, "key", ""); /* a used one-off key would fail anyway */
        storage_set_str(NS, "on", "");
        atomic_store(&s_logout, true);
    } else if (on && storage_set_str(NS, "on", cJSON_IsTrue(on) ? "1" : "") != ESP_OK) {
        return "could not save";
    }
    return kick() == ESP_OK ? NULL : "out of memory";
}
