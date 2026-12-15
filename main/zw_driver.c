#include "zw_driver.h"
#include "zw_entity.h"
#include "hub_registry.h"
#include "clock.h"
#include "hub_auto.h"
#include "hub_sun.h"
#include "hub_group.h"
#include "hub_helper.h"
#include "hub_scene.h"
#include "hub_alarm.h"
#include "hub_history.h"
#include "history.h"
#include "hub_stats.h"
#include "hub_watch.h"
#include "stats.h"
#include "notify.h"
#include "hub_notify.h"

#include "backup.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "mqtt.h"
#include "storage.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"
#include "usbinfo.h"
#include "soc/usb_dwc_struct.h"

static const char *TAG = "zw";

#define ZST39_VID 0x1A86
#define ZST39_PID 0x55D4

#define USB_EVT_DISCONNECTED (1u << 0)
#define USB_EVT_REOPEN       (1u << 1)

typedef enum {
    MSG_RX,
    MSG_CONNECTED,
    MSG_DISCONNECTED,
    MSG_CALL,
} msg_type_t;

typedef struct {
    msg_type_t type;
    cdc_acm_dev_hdl_t dev;
    zw_driver_fn fn;
    void *arg;
    SemaphoreHandle_t done;
} msg_t;

typedef struct {
    const char *method, *path, *body;
    char **out;
    int status;
} api_call_t;

static EXT_RAM_BSS_ATTR zw_ctrl_t s_ctrl;
static EXT_RAM_BSS_ATTR zw_event_log_t s_events;
static EXT_RAM_BSS_ATTR zw_hub_feed_t s_hub; /* GET /api/hub/changes */
static hub_registry_t s_reg;                   /* hub settings: names, areas, hidden */
static EXT_RAM_BSS_ATTR hub_auto_t s_auto;     /* entity automations */
static EXT_RAM_BSS_ATTR hub_watch_t s_watch;   /* low battery / not responding alerts */
static EXT_RAM_BSS_ATTR hub_group_t s_group;   /* device groups */
static EXT_RAM_BSS_ATTR hub_helper_t s_helper; /* helpers: toggles, selects, timers */
static EXT_RAM_BSS_ATTR hub_scene_t s_scene;   /* scenes */
static EXT_RAM_BSS_ATTR hub_alarm_t s_alarm;   /* the alarm panel */
static hub_stats_t s_stats;                   /* long-term statistics and energy (driver task) */
static cJSON *s_energy;                        /* {"price","currency","watts":{entity: W}} (driver task) */
static hub_history_t s_hist;                   /* state history (records in PSRAM) */
static const hub_provider_t *s_providers[14];  /* groups, helpers, then the app's */
static zw_api_t s_api;
static QueueHandle_t s_q;
static StreamBufferHandle_t s_rx;
static atomic_bool s_rx_posted;
static TaskHandle_t s_driver_task, s_usb_task;
static cdc_acm_dev_hdl_t s_dev; /* only touched by the driver task */
static volatile bool s_connected;
static bool s_trace;
static volatile uint32_t s_rx_dropped; /* bytes lost: RX stream buffer full (USB callback writes) */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* ------------------------------------------------------------------------- */
/* controller hooks (run in driver task)                                      */

static int port_write(void *ctx, const uint8_t *data, size_t len)
{
    if (!s_dev) return -1;
    esp_err_t err = cdc_acm_host_data_tx_blocking(s_dev, data, len, 200);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "usb tx failed: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

static void trace(void *ctx, char dir, const uint8_t *data, size_t len)
{
    if (!s_trace) return;
    char buf[3 * 64 + 8];
    buf[0] = 0;
    size_t k = 0;
    for (size_t i = 0; i < len && k + 4 < sizeof(buf); i++) {
        k += (size_t)snprintf(buf + k, sizeof(buf) - k, "%02x ", data[i]);
    }
    ESP_LOGI(TAG, "%s %s%s", dir == 'T' ? ">>" : "<<", buf, len > 64 ? "..." : "");
}

static void on_event(void *ctx, const zw_event_t *ev)
{
    zw_event_log_push(&s_events, ev, zw_ctrl_uptime_s(&s_ctrl));
    zw_hub_feed_on_event(&s_ctrl, &s_hub, ev);
    if (ev->type == ZW_EVT_NODE_REMOVED && s_ctrl.info.home_id) {
        char dev[HUB_ID_LEN];
        snprintf(dev, sizeof(dev), "zwave_%08lx_%u", (unsigned long)s_ctrl.info.home_id, ev->node_id);
        hub_registry_forget_device(&s_reg, dev);
    }
    mqtt_on_event(&s_ctrl, ev);
    if (ev->value) {
        char lbl[48], num[24];
        zw_value_format(ev->value, num, sizeof(num));
        ESP_LOGI(TAG, "node %u ep %u: %s = %s%s", ev->node_id, ev->value->endpoint,
                 zw_value_label(ev->value, lbl, sizeof(lbl)), num, zw_value_unit(ev->value));
    } else if (ev->text) {
        ESP_LOGI(TAG, "%s", ev->text);
    }
}

static void flush_fn(zw_ctrl_t *c, void *arg)
{
    zw_ctrl_flush_values(c);
    history_flush(&s_hist);
}

/* esp_restart() runs this before rebooting (any reboot path: console, API, OTA). */
static void on_shutdown(void) { zw_driver_call(flush_fn, NULL, 1000); }

static void on_node_deleting(void *ctx, const zw_ctrl_t *c, const zw_node_t *n) { mqtt_on_node_deleting(c, n); }

static void on_recover(void *ctx, int level)
{
    ESP_LOGW(TAG, "recovery level %d: reopening USB port", level);
    if (s_usb_task) xTaskNotify(s_usb_task, USB_EVT_REOPEN, eSetBits);
}

/* ------------------------------------------------------------------------- */
/* driver task                                                                */

static void handle_msg(const msg_t *m)
{
    switch (m->type) {
    case MSG_RX:
        break; /* data is drained below */
    case MSG_CONNECTED:
        s_dev = m->dev;
        s_connected = true;
        { /* drop bytes left from the previous session (receiving is safe beside the writer) */
            uint8_t junk[64];
            while (xStreamBufferReceive(s_rx, junk, sizeof(junk), 0) > 0) {
            }
        }
        ESP_LOGI(TAG, "stick connected, starting controller");
        zw_ctrl_start(&s_ctrl, now_ms());
        break;
    case MSG_DISCONNECTED:
        s_dev = NULL;
        s_connected = false;
        zw_ctrl_stop(&s_ctrl);
        break;
    case MSG_CALL:
        m->fn(&s_ctrl, m->arg);
        break;
    }
    if (m->done) xSemaphoreGive(m->done);
}

static void stats_refresh(void);
static int32_t utc_offset(time_t now);

/* ---- built-in alerts (hub_watch.h): low batteries, devices not responding ---- */

static void watch_alert(void *ctx, hub_watch_kind_t kind, const char *id, const char *title, const char *msg)
{
    static const char *const types[] = {"low_battery", "battery_ok", "not_responding", "responding"};
    notify_send_event(title, msg, types[kind], id);
}

/* once a minute, after the first few (devices are still being heard from after a restart) */
static void watch_tick(void)
{
    int64_t up = esp_timer_get_time() / 1000000;
    static int64_t last;
    if (up < 180 || up - last < 60) return;
    last = up;
    char *js = NULL;
    if (zw_api_handle(&s_ctrl, &s_api, "GET", "/api/hub/devices", NULL, &js) == 200 && js) {
        cJSON *o = cJSON_Parse(js);
        free(js);
        js = NULL;
        if (o) hub_watch_scan(&s_watch, cJSON_GetObjectItemCaseSensitive(o, "devices"), up);
        cJSON_Delete(o);
    }
    free(js);
}

static void watch_save(void)
{
    if (!s_watch.dirty) return;
    s_watch.dirty = false;
    char *js = hub_watch_export(&s_watch);
    if (js) storage_save_blob("watch", js);
    free(js);
}

/* Local wall clock for time-of-day automations, once SNTP has set the time. */
static void feed_clock(void)
{
    static time_t last;
    static uint32_t saved_at;
    time_t now = time(NULL);
    if (now == last) return;
    last = now;
    hub_helper_tick(&s_helper, (int64_t)now);
    hub_alarm_tick(&s_alarm, (uint32_t)(esp_timer_get_time() / 1000000)); /* not now_ms: that wraps in 49 days */
    watch_tick();
    watch_save();
    if (now_ms() - saved_at > 60000) { /* history to flash once a minute */
        saved_at = now_ms();
        history_flush(&s_hist);
        if (now > 1700000000) {
            static int refresh;
            if (refresh-- <= 0) { /* new devices: every 5 minutes */
                refresh = 4;
                stats_refresh();
            }
            hub_stats_tick(&s_stats, (int64_t)now, utc_offset(now));
            stats_flush(&s_stats);
        }
    }
    if (now < 1700000000) {
        hub_auto_tick(&s_auto, now_ms(), 0, 0, -1); /* no clock yet: delays and for_s still run */
        return;
    }
    static bool stamped;
    if (!stamped) { /* the start-up states, recorded before the clock was set */
        stamped = true;
        hub_history_stamp(&s_hist, (int64_t)now);
    }
    struct tm tm;
    localtime_r(&now, &tm);
    /* days since 1970-01-01 of the local date (days_from_civil) */
    int y = tm.tm_year + 1900, mo = tm.tm_mon + 1;
    y -= mo <= 2;
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + tm.tm_mday - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int32_t day = era * 146097 + doe - 719468;
    zw_ctrl_set_clock(&s_ctrl, day, tm.tm_hour * 60 + tm.tm_min);
    static int32_t sun_day = -1;
    static unsigned sun_seq;
    if (day != sun_day || clock_seq() != sun_seq) { /* today's sunrise and sunset, local minutes */
        sun_day = day;
        sun_seq = clock_seq();
        double lat, lon;
        int64_t r, st;
        int rise = -1, set = -1;
        if (clock_location(&lat, &lon) && hub_sun_times(lat, lon, day, &r, &st)) {
            struct tm a, b;
            time_t tr = (time_t)r, ts = (time_t)st;
            localtime_r(&tr, &a);
            localtime_r(&ts, &b);
            rise = a.tm_hour * 60 + a.tm_min;
            set = b.tm_hour * 60 + b.tm_min;
        }
        hub_auto_set_sun(&s_auto, rise, set);
    }
    hub_auto_tick(&s_auto, now_ms(), (int64_t)now, day, tm.tm_hour * 60 + tm.tm_min);
}

/* ---- the one-file backup's alert and energy settings ---- */

typedef struct {
    const cJSON *alerts, *energy;
    bool ok;
} extras_t;

static void restore_extras_fn(zw_ctrl_t *c, void *arg)
{
    extras_t *x = arg;
    x->ok = true;
    if (cJSON_IsObject(x->alerts)) {
        char *js = cJSON_PrintUnformatted(x->alerts);
        hub_watch_t *w = &s_watch;
        if (js && hub_watch_load(w, js)) w->dirty = true; /* saved within a second */
        else x->ok = false;
        cJSON_free(js);
    }
    if (cJSON_IsObject(x->energy)) {
        cJSON_Delete(s_energy);
        s_energy = cJSON_Duplicate(x->energy, true);
        char *js = cJSON_PrintUnformatted(s_energy);
        if (js) storage_save_blob("energy", js);
        cJSON_free(js);
        stats_refresh();
    }
}

bool zw_driver_restore_extras(const cJSON *alerts, const cJSON *energy)
{
    extras_t x = {.alerts = alerts, .energy = energy};
    return zw_driver_call(restore_extras_fn, &x, 5000) == ESP_OK && x.ok;
}

/* ---- notifications: an entity's name and state in words ---- */

/* the entity and its device by id; false = not found. Driver task. */
static bool lookup_entity(const char *id, hub_entity_t *e, hub_device_t *d)
{
    hub_entity_t *list = malloc(sizeof(hub_entity_t) * ZW_ENTITY_MAX);
    if (!list) return false;
    bool found = false;
    const hub_provider_t *p = hub_provider_for(s_api.providers, s_api.provider_count, id);
    int nd = p ? p->device_count(p->ctx) : s_ctrl.node_count;
    for (int i = 0; i < nd && !found; i++) {
        int k = p ? p->device(p->ctx, i, d, list, ZW_ENTITY_MAX) : zw_entity_list(&s_ctrl, s_ctrl.nodes[i], list, ZW_ENTITY_MAX);
        for (int j = 0; j < k && !found; j++) {
            if (strcmp(list[j].unique_id, id)) continue;
            *e = list[j];
            if (!p) zw_entity_device(&s_ctrl, s_ctrl.nodes[i], d);
            found = true;
        }
    }
    free(list);
    return found;
}

/* "Back Deck Door": the user's name for the entity, else its device's name */
static void entity_label(const hub_entity_t *e, const hub_device_t *d, char *out, size_t len)
{
    const char *n = hub_registry_entity_name(&s_reg, e), *dn = hub_registry_device_name(&s_reg, d);
    snprintf(out, len, "%s", strcmp(n, e->name) || !dn || !*dn ? n : dn);
}

/* "open", "detected", "away", "21.5 °C" */
static void state_words(const hub_entity_t *e, const char *st, char *out, size_t len)
{
    const char *cls = hub_registry_entity_class(&s_reg, e);
    bool on = !strcmp(st, "on");
    if (e->domain && !strcmp(e->domain, "binary_sensor") && (on || !strcmp(st, "off"))) {
        static const struct { const char *cls, *on, *off; } W[] = {
            {"door", "open", "closed"},       {"window", "open", "closed"},   {"opening", "open", "closed"},
            {"garage_door", "open", "closed"}, {"motion", "detected", "clear"}, {"occupancy", "detected", "clear"},
            {"presence", "home", "away"},     {"moisture", "wet", "dry"},     {"smoke", "detected", "clear"},
            {"gas", "detected", "clear"},     {"carbon_monoxide", "detected", "clear"}, {"battery", "low", "normal"},
            {"tamper", "tampered", "clear"},  {"lock", "unlocked", "locked"}};
        for (size_t i = 0; cls && i < sizeof(W) / sizeof(W[0]); i++) {
            if (!strcmp(cls, W[i].cls)) {
                snprintf(out, len, "%s", on ? W[i].on : W[i].off);
                return;
            }
        }
    }
    if (e->domain && !strcmp(e->domain, "device_tracker")) {
        snprintf(out, len, "%s", !strcmp(st, "home") ? "home" : !strcmp(st, "not_home") ? "away" : st);
        return;
    }
    snprintf(out, len, "%s%s%s", st, e->unit ? " " : "", e->unit ? e->unit : "");
}

/* notify.* / persistent_notification.*: the text filled in and sent; NOT_FOUND = not one */
static hub_result_t notify_service(void *ctx, const char *svc, const cJSON *data)
{
    if (strncmp(svc, "notify.", 7) && strncmp(svc, "persistent_notification.", 24)) return HUB_ERR_NOT_FOUND;
    if (!strcmp(svc, "persistent_notification.dismiss")) return HUB_OK;
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(data, "message"), *t = cJSON_GetObjectItemCaseSensitive(data, "title");
    if (!cJSON_IsString(m) || !*m->valuestring) return HUB_ERR_INVALID;
    const cJSON *au = cJSON_GetObjectItemCaseSensitive(data, "_automation");
    const cJSON *tr = cJSON_GetObjectItemCaseSensitive(data, "_trigger");
    const cJSON *ts = cJSON_GetObjectItemCaseSensitive(data, "_state");
    const char *trig = cJSON_IsString(tr) ? tr->valuestring : "", *st = cJSON_IsString(ts) ? ts->valuestring : "";
    char who[HUB_NAME_LEN] = "", what[48] = "", when[8] = "";
    hub_entity_t *e = malloc(sizeof(*e));
    hub_device_t *d = malloc(sizeof(*d));
    if (*trig && e && d && lookup_entity(trig, e, d)) {
        entity_label(e, d, who, sizeof(who));
        state_words(e, st, what, sizeof(what));
    } else {
        snprintf(who, sizeof(who), "%s", trig);
        snprintf(what, sizeof(what), "%s", st);
    }
    free(e);
    free(d);
    time_t now = time(NULL);
    struct tm tm;
    if (now > 1700000000 && localtime_r(&now, &tm)) snprintf(when, sizeof(when), "%02d:%02d", tm.tm_hour, tm.tm_min);
    const char *aut = cJSON_IsString(au) ? au->valuestring : "";
    char title[HUB_NOTIFY_TITLE_LEN], msg[HUB_NOTIFY_MSG_LEN];
    hub_notify_fill(title, sizeof(title), cJSON_IsString(t) ? t->valuestring : "", aut, who, what, when);
    hub_notify_fill(msg, sizeof(msg), m->valuestring, aut, who, what, when);
    notify_send(title, msg);
    return HUB_OK;
}

/* ---- automations: hooks into the Z-Wave provider ---- */
static hub_result_t auto_call(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    if (!id || !*id) {
        hub_result_t r = notify_service(ctx, svc, data);
        return r == HUB_ERR_NOT_FOUND ? HUB_ERR_NOT_SUPPORTED : r;
    }
    const hub_provider_t *p = hub_provider_for(s_api.providers, s_api.provider_count, id);
    if (p) return p->service(p->ctx, id, svc, data);
    return zw_entity_service(&s_ctrl, id, svc, data);
}
static bool auto_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    const hub_provider_t *p = hub_provider_for(s_api.providers, s_api.provider_count, id);
    if (p) return p->state(p->ctx, id, st, len, attrs);
    return zw_entity_state(&s_ctrl, id, st, len, attrs);
}
static void auto_log(void *ctx, const char *text)
{
    ESP_LOGI(TAG, "%s", text);
    zw_event_t ev = {.type = ZW_EVT_LOG, .text = text};
    zw_event_log_push(&s_events, &ev, zw_ctrl_uptime_s(&s_ctrl));
}
static int64_t hist_time(void)
{
    time_t t = time(NULL);
    return t < 1700000000 ? 0 : (int64_t)t;
}

/* ---- long-term statistics and energy ---- */

static double energy_watts(const char *id)
{
    const cJSON *w = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(s_energy, "watts"), id);
    return cJSON_IsNumber(w) && w->valuedouble > 0 ? w->valuedouble : 0;
}

static bool is_one_of(const char *s, const char *const *list)
{
    for (; s && *list; list++)
        if (!strcmp(s, *list)) return true;
    return false;
}

/* what statistics an entity gets: HUB_STAT_* (0 = none) */
static int stat_kind(const hub_entity_t *e, bool device_has_meter, bool *energy, double *watts)
{
    static const char *const ENERGY_UNITS[] = {"Wh", "kWh", "MWh", NULL}, *const POWER_UNITS[] = {"W", "kW", NULL};
    static const char *const SWITCHED[] = {"switch", "light", "fan", "input_boolean", "siren", NULL};
    *energy = false;
    *watts = 0;
    if (e->domain && !strcmp(e->domain, "sensor") && e->state_class && e->unit) {
        const char *cls = hub_registry_entity_class(&s_reg, e);
        if (is_one_of(cls, (const char *const[]){"energy", NULL}) && is_one_of(e->unit, ENERGY_UNITS) &&
            strcmp(e->state_class, "measurement")) {
            *energy = true;
            return HUB_STAT_METER;
        }
        if (is_one_of(cls, (const char *const[]){"power", NULL}) && is_one_of(e->unit, POWER_UNITS)) {
            *energy = !device_has_meter; /* a meter on the same device counts it already */
            return HUB_STAT_POWER;
        }
        return !strcmp(e->state_class, "measurement") ? HUB_STAT_MEAN : HUB_STAT_NONE;
    }
    double w = energy_watts(e->unique_id);
    if (w > 0 && is_one_of(e->domain, SWITCHED)) {
        *energy = true;
        *watts = w;
        return HUB_STAT_ESTIMATE;
    }
    return HUB_STAT_NONE;
}

/* one device's entities into the statistics (new ones start from their state now) */
static void stats_device(const hub_entity_t *list, int n)
{
    bool meter = false, energy;
    double watts;
    for (int j = 0; j < n; j++) meter |= stat_kind(&list[j], false, &energy, &watts) == HUB_STAT_METER;
    for (int j = 0; j < n; j++) {
        const hub_entity_t *e = &list[j];
        int kind = stat_kind(e, meter, &energy, &watts);
        if (!kind) continue;
        bool fresh = !hub_stats_get(&s_stats, e->unique_id);
        const char *unit = kind == HUB_STAT_ESTIMATE ? "W" : e->unit;
        if (!hub_stats_track(&s_stats, e->unique_id, kind, unit, watts, energy) || !fresh) continue;
        char st[48];
        cJSON *attrs = cJSON_CreateObject();
        if (auto_state(NULL, e->unique_id, st, sizeof(st), attrs)) {
            const cJSON *br = cJSON_GetObjectItemCaseSensitive(attrs, "brightness");
            hub_stats_state(&s_stats, e->unique_id, st, cJSON_IsNumber(br) ? br->valueint : -1, hist_time());
        }
        cJSON_Delete(attrs);
    }
}

/* which entities get statistics: every few minutes (new devices) and when the energy settings
 * change */
static void stats_refresh(void)
{
    hub_entity_t *list = malloc(sizeof(hub_entity_t) * ZW_ENTITY_MAX);
    hub_device_t *d = malloc(sizeof(*d));
    if (list && d) {
        for (int i = 0; i < s_ctrl.node_count; i++) stats_device(list, zw_entity_list(&s_ctrl, s_ctrl.nodes[i], list, ZW_ENTITY_MAX));
        for (int k = 0; k < s_api.provider_count; k++) {
            const hub_provider_t *p = s_api.providers[k];
            for (int i = 0, nd = p->device_count(p->ctx); i < nd; i++) {
                int n = p->device(p->ctx, i, d, list, ZW_ENTITY_MAX);
                if (n > 0) stats_device(list, n);
            }
        }
    }
    free(list);
    free(d);
    /* estimates taken out of the settings */
    for (int i = s_stats.n - 1; i >= 0; i--)
        if (s_stats.ents[i]->kind == HUB_STAT_ESTIMATE && energy_watts(s_stats.ents[i]->id) <= 0)
            hub_stats_untrack(&s_stats, s_stats.ents[i]->id);
}

static int32_t utc_offset(time_t now)
{
    struct tm l, g;
    localtime_r(&now, &l);
    gmtime_r(&now, &g);
    int days = l.tm_year != g.tm_year ? (l.tm_year > g.tm_year ? 1 : -1) : l.tm_yday - g.tm_yday;
    return days * 86400 + (l.tm_hour - g.tm_hour) * 3600 + (l.tm_min - g.tm_min) * 60;
}

static void set_item(cJSON *o, const char *key, cJSON *item)
{
    if (cJSON_GetObjectItemCaseSensitive(o, key)) cJSON_ReplaceItemInObjectCaseSensitive(o, key, item);
    else cJSON_AddItemToObject(o, key, item);
}

/* GET /api/hub/energy?days=N: the settings and kWh by source and day.
 * POST {"price":0.15,"currency":"$","watts":{"kasa_1_switch":60}}: the settings. */
static int energy_request(void *ctx, const char *method, const char *query, const cJSON *body, char **out)
{
    if (!strcmp(method, "POST")) {
        const cJSON *price = cJSON_GetObjectItemCaseSensitive(body, "price");
        const cJSON *cur = cJSON_GetObjectItemCaseSensitive(body, "currency");
        const cJSON *watts = cJSON_GetObjectItemCaseSensitive(body, "watts");
        const char *bad = NULL;
        if (price && !cJSON_IsNull(price) && (!cJSON_IsNumber(price) || price->valuedouble < 0 || price->valuedouble > 100))
            bad = "price is a number per kWh (0 to 100)";
        else if (cur && (!cJSON_IsString(cur) || strlen(cur->valuestring) > 4)) bad = "currency is up to 4 characters";
        else if (watts && !cJSON_IsObject(watts)) bad = "watts is {\"entity_id\": watts}";
        const cJSON *w;
        cJSON_ArrayForEach(w, watts) if (!bad && (!cJSON_IsNumber(w) || w->valuedouble < 0 || w->valuedouble > 20000 ||
                                                  strlen(w->string) >= HUB_ID_LEN)) bad = "each wattage is 0 to 20000";
        if (bad) {
            char m[96];
            snprintf(m, sizeof(m), "{\"error\":\"%s\"}", bad);
            *out = strdup(m);
            return 400;
        }
        if (!s_energy) s_energy = cJSON_CreateObject();
        if (price) set_item(s_energy, "price", cJSON_Duplicate(price, false));
        if (cur) set_item(s_energy, "currency", cJSON_Duplicate(cur, false));
        if (watts) {
            cJSON *keep = cJSON_CreateObject(); /* 0 = no estimate */
            cJSON_ArrayForEach(w, watts) if (w->valuedouble > 0) cJSON_AddNumberToObject(keep, w->string, w->valuedouble);
            set_item(s_energy, "watts", keep);
        }
        char *js = cJSON_PrintUnformatted(s_energy);
        if (js) storage_save_blob("energy", js);
        free(js);
        stats_refresh();
    }
    const char *q = query ? strstr(query, "days=") : NULL;
    long days = q ? strtol(q + 5, NULL, 10) : 31;
    if (days < 1 || days > HUB_STATS_DAYS) days = 31;
    time_t now = time(NULL);
    cJSON *o = hub_stats_energy_json(&s_stats, (int64_t)now - days * 86400, (int64_t)now);
    const cJSON *price = cJSON_GetObjectItemCaseSensitive(s_energy, "price");
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(s_energy, "currency");
    if (cJSON_IsNumber(price)) cJSON_AddNumberToObject(o, "price", price->valuedouble);
    cJSON_AddStringToObject(o, "currency", cJSON_IsString(cur) ? cur->valuestring : "$");
    const cJSON *w = cJSON_GetObjectItemCaseSensitive(s_energy, "watts");
    cJSON_AddItemToObject(o, "watts", w ? cJSON_Duplicate(w, true) : cJSON_CreateObject());
    cJSON_AddBoolToObject(o, "clock", now > 1700000000);
    *out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return 200;
}

static void tap_state(void *ctx, const char *id, const char *st, const cJSON *attrs)
{
    hub_history_state(&s_hist, id, st, hist_time());
    const cJSON *br = cJSON_GetObjectItemCaseSensitive(attrs, "brightness");
    hub_stats_state(&s_stats, id, st, cJSON_IsNumber(br) ? br->valueint : -1, hist_time());
    hub_auto_on_state(&s_auto, id, st, attrs);
    hub_group_on_state(&s_group, id);
    hub_alarm_on_state(&s_alarm, id, st);
    mqtt_on_hub_state(id, st, attrs);
}

/* a group's state moved: into the feed (and so to automations and the dashboard) */
static void group_changed(void *ctx, const char *id)
{
    char st[48];
    cJSON *attrs = cJSON_CreateObject();
    if (s_group.provider.state(&s_group, id, st, sizeof(st), attrs)) zw_hub_feed_state(&s_hub, id, st, attrs);
    cJSON_Delete(attrs);
}
static void tap_event(void *ctx, const char *id, const char *type, const cJSON *data)
{
    hub_history_event(&s_hist, id, type, hist_time());
    hub_auto_on_event(&s_auto, id, type, data);
}

/* a helper's state moved, or a timer finished */
static void helper_changed(void *ctx, const char *id)
{
    char st[48];
    cJSON *attrs = cJSON_CreateObject();
    if (s_helper.provider.state(&s_helper, id, st, sizeof(st), attrs)) zw_hub_feed_state(&s_hub, id, st, attrs);
    cJSON_Delete(attrs);
}
static void helper_event(void *ctx, const char *id, const char *type) { tap_event(NULL, id, type, NULL); }
static void helpers_save(void *ctx, const char *json) { storage_save_blob("helpers", json); }
static void scene_changed(void *ctx, const char *id)
{
    char st[48];
    cJSON *attrs = cJSON_CreateObject();
    if (s_scene.provider.state(&s_scene, id, st, sizeof(st), attrs)) zw_hub_feed_state(&s_hub, id, st, attrs);
    cJSON_Delete(attrs);
}
static void scenes_save(void *ctx, const char *json) { storage_save_blob("scenes", json); }
static int64_t scene_now(void *ctx) { return hist_time(); }
static void alarm_changed(void *ctx, const char *id)
{
    char st[48];
    cJSON *attrs = cJSON_CreateObject();
    if (s_alarm.provider.state(&s_alarm, id, st, sizeof(st), attrs)) zw_hub_feed_state(&s_hub, id, st, attrs);
    cJSON_Delete(attrs);
}
static void alarm_save(void *ctx, const char *json) { storage_save_blob("alarm", json); }
static const hub_sink_t s_tap = {.state = tap_state, .event = tap_event};

static void s2_tick(uint32_t now);

static void driver_task(void *arg)
{
    uint8_t buf[256];
    /* The loop wakes at least once a second: a stuck controller reboots via the task WDT. */
    bool wdt = esp_task_wdt_add(NULL) == ESP_OK;
    for (;;) {
        if (wdt) esp_task_wdt_reset();
        uint32_t t = zw_ctrl_next_timeout(&s_ctrl, now_ms());
        if (t > 1000) t = 1000;
        msg_t m;
        if (xQueueReceive(s_q, &m, pdMS_TO_TICKS(t) + 1) == pdTRUE) {
            handle_msg(&m);
        }
        size_t n;
        atomic_store(&s_rx_posted, false); /* data sent after this posts a new MSG_RX */
        while ((n = xStreamBufferReceive(s_rx, buf, sizeof(buf), 0)) > 0) {
            if (s_dev) zw_ctrl_on_rx(&s_ctrl, buf, n, now_ms());
        }
        feed_clock();
        static uint32_t last_tick;
        if ((uint32_t)(now_ms() - last_tick) >= 1000) {
            last_tick = now_ms();
            backup_tick(&s_ctrl, last_tick);
            s2_tick(last_tick);
            /* lost bytes break Serial API frames (bad checksums, missing callbacks): say so */
            static uint32_t logged_drops, last_drop_log;
            uint32_t drops = s_rx_dropped;
            if (drops != logged_drops && (!last_drop_log || last_tick - last_drop_log >= 10000)) {
                ESP_LOGW(TAG, "USB receive buffer overflowed: %lu byte(s) from the stick lost so far",
                         (unsigned long)drops);
                logged_drops = drops;
                last_drop_log = last_tick;
            }
        }
        zw_ctrl_poll(&s_ctrl, now_ms());
    }
}

esp_err_t zw_driver_call(zw_driver_fn fn, void *arg, uint32_t timeout_ms)
{
    if (xTaskGetCurrentTaskHandle() == s_driver_task) {
        fn(&s_ctrl, arg);
        return ESP_OK;
    }
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    if (!done) return ESP_ERR_NO_MEM;
    msg_t m = {.type = MSG_CALL, .fn = fn, .arg = arg, .done = done};
    if (xQueueSend(s_q, &m, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        vSemaphoreDelete(done);
        return ESP_ERR_TIMEOUT;
    }
    /* The driver gives `done` after fn returns; wait for it even past the timeout so the
     * semaphore and arg stay valid while fn may still run. */
    if (xSemaphoreTake(done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        ESP_LOGW(TAG, "driver call slow");
        xSemaphoreTake(done, portMAX_DELAY);
    }
    vSemaphoreDelete(done);
    return ESP_OK;
}

esp_err_t zw_driver_post(zw_driver_fn fn, void *arg)
{
    return zw_driver_post_wait(fn, arg, 0);
}

esp_err_t zw_driver_post_wait(zw_driver_fn fn, void *arg, uint32_t timeout_ms)
{
    msg_t m = {.type = MSG_CALL, .fn = fn, .arg = arg};
    /* the driver task must never wait on its own queue */
    TickType_t wait = xTaskGetCurrentTaskHandle() == s_driver_task ? 0 : pdMS_TO_TICKS(timeout_ms);
    return xQueueSend(s_q, &m, wait) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

static void api_fn(zw_ctrl_t *c, void *arg)
{
    api_call_t *a = arg;
    a->status = zw_api_handle(c, &s_api, a->method, a->path, a->body, a->out);
}

int zw_driver_api(const char *method, const char *path, const char *body, char **out)
{
    api_call_t a = {.method = method, .path = path, .body = body, .out = out, .status = 500};
    *out = NULL;
    if (zw_driver_call(api_fn, &a, 5000) != ESP_OK) {
        *out = strdup("{\"error\":\"driver busy\"}");
        return 503;
    }
    return a.status;
}

void zw_driver_set_trace(bool on) { s_trace = on; }
bool zw_driver_connected(void) { return s_connected; }
uint32_t zw_driver_rx_dropped(void) { return s_rx_dropped; }

/* ------------------------------------------------------------------------- */
/* USB                                                                        */

static bool usb_rx(const uint8_t *data, size_t len, void *arg)
{
    size_t sent = xStreamBufferSend(s_rx, data, len, 0);
    if (sent < len) s_rx_dropped += len - sent;
    /* one MSG_RX in flight at most: a burst of packets must not fill the queue */
    if (!atomic_exchange(&s_rx_posted, true)) {
        msg_t m = {.type = MSG_RX};
        if (xQueueSend(s_q, &m, 0) != pdTRUE) atomic_store(&s_rx_posted, false);
    }
    return true;
}

static void usb_event(const cdc_acm_host_dev_event_data_t *event, void *ctx)
{
    switch (event->type) {
    case CDC_ACM_HOST_ERROR:
        ESP_LOGE(TAG, "CDC-ACM error %d", event->data.error);
        break;
    case CDC_ACM_HOST_DEVICE_DISCONNECTED:
        ESP_LOGW(TAG, "stick disconnected");
        xTaskNotify(s_usb_task, USB_EVT_DISCONNECTED, eSetBits);
        break;
    default:
        break;
    }
}

static void usb_lib_task(void *arg)
{
    for (;;) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    }
}

static void send_sync(msg_t *m)
{
    m->done = xSemaphoreCreateBinary();
    xQueueSend(s_q, m, portMAX_DELAY);
    xSemaphoreTake(m->done, portMAX_DELAY);
    vSemaphoreDelete(m->done);
}

static void usb_task(void *arg)
{
    const usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    ESP_ERROR_CHECK(usb_host_install(&host_config));
    xTaskCreate(usb_lib_task, "usb_lib", 4096, NULL, 10, NULL);
    ESP_ERROR_CHECK(cdc_acm_host_install(NULL));
    /* no notification endpoints: with the C6 radio on the same USB hub, the S3's 8 USB host
     * channels are just enough for the hub, the stick and the C6 (see the driver's patch) */
    cdc_acm_host_set_skip_notif(true);

    const cdc_acm_host_device_config_t cfg = {
        .connection_timeout_ms = 3000,
        .out_buffer_size = 512,
        .in_buffer_size = 512,
        .event_cb = usb_event,
        .data_cb = usb_rx,
        .user_arg = NULL,
    };

    bool announced = false;
    TickType_t waiting_since = 0;
    uint32_t reset_after_ms = 20000; /* then longer each time, up to 10 min */
    for (;;) {
        cdc_acm_dev_hdl_t dev = NULL;
        /* Clear before opening, so a disconnect that happens right after the open isn't lost. */
        xTaskNotifyStateClear(NULL);
        ulTaskNotifyValueClear(NULL, UINT32_MAX);
        esp_err_t err = cdc_acm_host_open(ZST39_VID, ZST39_PID, 0, &cfg, &dev);
        if (err != ESP_OK) {
            /* other 700/800-series sticks: a CDC-ACM device that isn't an ESP32 board (the C6 radio
             * on the same USB hub must never be sent Z-Wave frames) */
            usbinfo_dev_t ud[8];
            int un = usbinfo_list(ud, 8);
            for (int i = 0; i < un && err != ESP_OK; i++) {
                if (ud[i].cls == 0x09 || usbinfo_is_espressif_board(ud[i].vid, ud[i].pid)) continue;
                err = cdc_acm_host_open(ud[i].vid, ud[i].pid, 0, &cfg, &dev);
                if (err == ESP_OK) ESP_LOGW(TAG, "no ZST39: trying USB device %04x:%04x as the Z-Wave stick", ud[i].vid, ud[i].pid);
            }
        }
        if (err != ESP_OK) {
            if (!announced) {
                ESP_LOGW(TAG, "waiting for Z-Wave stick on the USB port...");
                announced = true;
                waiting_since = xTaskGetTickCount();
            } else if (xTaskGetTickCount() - waiting_since >= pdMS_TO_TICKS(reset_after_ms)) {
                /* A stick left powered through a restart can sit there unseen. Switching the port
                 * off and on makes it connect afresh, as a replug would (its power stays on). */
                uint8_t addrs[8];
                int n = 0;
                usb_host_device_addr_list_fill(sizeof(addrs), addrs, &n);
                /* the port's wires, as the S3 sees them: a powered hub or stick holds D+ high (idle);
                 * both low means nothing is electrically there (no power, loose cable or adapter) */
                usb_dwc_hprt_reg_t h = {.val = USB_DWC.hprt_reg.val};
                int dp = h.prtlnsts & 1, dm = (h.prtlnsts >> 1) & 1;
                ESP_LOGW(TAG, "no Z-Wave stick after %lu s (USB devices seen: %d; wires D+=%d D-=%d: %s): "
                         "switching the USB port off and on",
                         (unsigned long)((xTaskGetTickCount() - waiting_since) * portTICK_PERIOD_MS / 1000), n, dp, dm,
                         !dp && !dm ? "nothing attached electrically - check the USB hub's power and cable"
                                    : "something is attached but not answering");
                esp_err_t e = usb_host_lib_set_root_port_power(false);
                if (e != ESP_OK) ESP_LOGW(TAG, "USB port off: %s", esp_err_to_name(e));
                vTaskDelay(pdMS_TO_TICKS(1000));
                e = usb_host_lib_set_root_port_power(true);
                if (e != ESP_OK) ESP_LOGW(TAG, "USB port on: %s", esp_err_to_name(e));
                waiting_since = xTaskGetTickCount();
                reset_after_ms = reset_after_ms >= 300000 ? 600000 : reset_after_ms * 2;
            }
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (announced) ESP_LOGI(TAG, "Z-Wave stick found on the USB port");
        announced = false;
        reset_after_ms = 20000;
        const cdc_acm_line_coding_t lc = {.dwDTERate = 115200, .bCharFormat = 0, .bParityType = 0, .bDataBits = 8};
        if (cdc_acm_host_line_coding_set(dev, &lc) != ESP_OK) ESP_LOGW(TAG, "line coding not accepted");
        cdc_acm_host_set_control_line_state(dev, true, true);

        msg_t m = {.type = MSG_CONNECTED, .dev = dev};
        send_sync(&m);

        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, portMAX_DELAY);
        msg_t d = {.type = MSG_DISCONNECTED};
        send_sync(&d); /* driver stops using dev before we close it */
        cdc_acm_host_close(dev);
        if (!(bits & USB_EVT_REOPEN)) {
            /* gone by itself: say whether the whole USB hub went with it, for the next time this happens */
            vTaskDelay(pdMS_TO_TICKS(1000));
            uint8_t addrs[8];
            int n = 0;
            usb_host_device_addr_list_fill(sizeof(addrs), addrs, &n);
            ESP_LOGW(TAG, "stick gone at uptime %llu s; USB devices still seen: %d (0 = the USB hub went too)",
                     (unsigned long long)(esp_timer_get_time() / 1000000), n);
        }
        if (bits & USB_EVT_REOPEN) vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/* ------------------------------------------------------------------------- */

static bool s_s2_need_keys;

/* On the driver task, every second. The chip's random numbers are only truly random with the
 * radio on (WiFi starts after the driver): new keys wait for it, and the generator gets fresh
 * entropy every 10 minutes. */
static void s2_tick(uint32_t now)
{
    static uint32_t last_reseed;
    if (now < 20000) return;
    if (s_s2_need_keys) {
        uint8_t pnk[S2_KEY_COUNT][16];
        esp_fill_random(pnk, sizeof(pnk));
        uint8_t mask = (1u << S2_KEY_COUNT) - 1;
        storage_save_s2_keys(NULL, (const uint8_t(*)[16])pnk, mask);
        zw_ctrl_s2_set_keys(&s_ctrl, (const uint8_t(*)[16])pnk, mask);
        memset(pnk, 0, sizeof(pnk));
        s_s2_need_keys = false;
        ESP_LOGI(TAG, "Security 2: new network keys made");
    }
    if (!last_reseed || now - last_reseed >= 600000) {
        uint8_t seed[32];
        esp_fill_random(seed, sizeof(seed));
        zw_ctrl_s2_seed(&s_ctrl, seed);
        memset(seed, 0, sizeof(seed));
        last_reseed = now;
    }
}

/* Security 2: seed the generator, and the network keys: made once (random), then kept. Without
 * them devices would be included without security. The keys are never logged. */
static void s2_setup(void)
{
    uint8_t seed[32];
    esp_fill_random(seed, sizeof(seed));
    zw_ctrl_s2_seed(&s_ctrl, seed);
    uint8_t pnk[S2_KEY_COUNT][16];
    uint8_t mask = 0;
    if (storage_load_s2_keys(pnk, &mask)) {
        zw_ctrl_s2_set_keys(&s_ctrl, (const uint8_t(*)[16])pnk, mask);
    } else {
        s_s2_need_keys = true; /* made by s2_tick once the radio is on */
    }
    memset(pnk, 0, sizeof(pnk));
    memset(seed, 0, sizeof(seed));
    zw_prov_t *list = calloc(ZW_MAX_PROV, sizeof(zw_prov_t));
    if (list) {
        int n = storage_load_prov(list, ZW_MAX_PROV);
        zw_ctrl_prov_restore(&s_ctrl, list, (uint8_t)n);
        if (n) ESP_LOGI(TAG, "SmartStart: %d device(s) listed", n);
        free(list);
    }
}

esp_err_t zw_driver_start(const zw_driver_app_hooks_t *app)
{
    s_q = xQueueCreate(64, sizeof(msg_t));
    s_rx = xStreamBufferCreate(4096, 1);
    if (!s_q || !s_rx) return ESP_ERR_NO_MEM;

    zw_event_log_init(&s_events);
    s_api.events = &s_events;
    zw_hub_feed_init(&s_hub);
    s_api.hub = &s_hub;
    hub_registry_init(&s_reg, storage_save_registry, NULL);
    char *saved = storage_load_registry();
    if (saved && !hub_registry_load(&s_reg, saved)) ESP_LOGW(TAG, "hub settings unreadable, starting empty");
    free(saved);
    s_api.registry = &s_reg;
    s_api.free_service = notify_service;
    s_api.notify_seq = notify_seq;
    const hub_auto_hooks_t ah = {.call = auto_call, .state = auto_state, .save = storage_save_autos, .log = auto_log};
    hub_auto_init(&s_auto, &ah);
    saved = storage_load_autos();
    if (saved && !hub_auto_load(&s_auto, saved)) ESP_LOGW(TAG, "automations unreadable, starting empty");
    free(saved);
    const hub_group_hooks_t gh = {.call = auto_call, .state = auto_state, .save = storage_save_groups,
                                  .changed = group_changed};
    hub_group_init(&s_group, &gh);
    saved = storage_load_groups();
    if (saved && !hub_group_load(&s_group, saved)) ESP_LOGW(TAG, "groups unreadable, starting empty");
    free(saved);
    s_api.groups = &s_group;
    const hub_helper_hooks_t hh = {.save = helpers_save, .changed = helper_changed, .event = helper_event};
    hub_helper_init(&s_helper, &hh);
    hub_helper_tick(&s_helper, (int64_t)time(NULL));
    saved = storage_load_blob("helpers");
    if (saved && !hub_helper_load(&s_helper, saved)) ESP_LOGW(TAG, "helpers unreadable, starting empty");
    free(saved);
    s_api.helpers = &s_helper;
    const hub_scene_hooks_t sh = {.call = auto_call, .save = scenes_save, .changed = scene_changed, .now = scene_now};
    hub_scene_init(&s_scene, &sh);
    saved = storage_load_blob("scenes");
    if (saved && !hub_scene_load(&s_scene, saved)) ESP_LOGW(TAG, "scenes unreadable, starting empty");
    free(saved);
    s_api.scenes = &s_scene;
    const hub_alarm_hooks_t alh = {.call = auto_call, .state = auto_state, .save = alarm_save, .changed = alarm_changed};
    hub_alarm_init(&s_alarm, &alh);
    saved = storage_load_blob("alarm");
    if (saved && !hub_alarm_load(&s_alarm, saved)) ESP_LOGW(TAG, "alarm settings unreadable: alarm off");
    free(saved);
    s_api.alarm = &s_alarm;
    hub_stats_init(&s_stats);
    stats_load(&s_stats);
    s_api.stats = &s_stats;
    s_api.energy_request = energy_request;
    hub_watch_init(&s_watch);
    s_watch.alert = watch_alert;
    saved = storage_load_blob("watch");
    if (saved && !hub_watch_load(&s_watch, saved)) ESP_LOGW(TAG, "alert settings unreadable, using the defaults");
    free(saved);
    s_api.watch = &s_watch;
    saved = storage_load_blob("energy");
    s_energy = saved ? cJSON_Parse(saved) : NULL;
    free(saved);
    if (hub_history_init(&s_hist, 30000)) {
        history_load(&s_hist);
        s_api.history = &s_hist;
    } else {
        ESP_LOGE(TAG, "no memory for history");
    }
    if (!s_api.providers) zw_driver_set_providers(NULL, 0);
    s_hub.tap = &s_tap;
    s_api.autos = &s_auto;
    if (app) {
        s_api.sys_status = app->sys_status;
        s_api.sys_request = app->sys_request;
    }

    zw_port_t port = {.write = port_write};
    zw_ctrl_hooks_t hooks = {
        .event = on_event,
        .load_nodes = storage_load_nodes,
        .save_node = storage_save_node,
        .delete_node = storage_delete_node,
        .save_values = storage_save_values,
        .save_radio = storage_save_radio,
        .save_rules = storage_save_rules,
        .recover = on_recover,
        .node_deleting = on_node_deleting,
        .save_prov = storage_save_prov,
        .save_s2_keys = storage_save_s2_keys,
    };
    zw_ctrl_init(&s_ctrl, &port, &hooks);
    s_ctrl.engine.trace = trace;
    s2_setup();

    esp_register_shutdown_handler(on_shutdown);
    /* 10 KB: the S2 key exchange (X25519) runs here, from the radio receive path */
    xTaskCreatePinnedToCore(driver_task, "zw_driver", 10240, NULL, 6, &s_driver_task, 1);
    xTaskCreate(usb_task, "zw_usb", 4096, NULL, 7, &s_usb_task);
    return ESP_OK;
}

hub_registry_t *zw_driver_registry(void) { return &s_reg; }

int zw_driver_providers(const hub_provider_t *const **list)
{
    *list = s_api.providers;
    return s_api.providers ? s_api.provider_count : 0;
}

void zw_driver_set_providers(const hub_provider_t *const *list, int n)
{
    int k = 0;
    s_providers[k++] = &s_group.provider;
    s_providers[k++] = &s_helper.provider;
    s_providers[k++] = &s_scene.provider;
    s_providers[k++] = &s_alarm.provider;
    for (int i = 0; i < n && k < (int)(sizeof(s_providers) / sizeof(s_providers[0])); i++) s_providers[k++] = list[i];
    s_api.providers = s_providers;
    s_api.provider_count = k;
}

typedef struct {
    int what;
    char id[HUB_ID_LEN];
} hub_change_msg_t;

/* on the driver task: tell the feed (and so the dashboard and automations) */
static void hub_changed_fn(zw_ctrl_t *c, void *arg)
{
    hub_change_msg_t *m = arg;
    const hub_provider_t *p = hub_provider_for(s_api.providers, s_api.provider_count, m->id);
    if (m->what == ZW_PROVIDER_REMOVED) {
        zw_hub_feed_device(&s_hub, m->id, true);
        hub_registry_forget_device(&s_reg, m->id);
    } else if (p) {
        if (m->what == ZW_PROVIDER_DEVICE) zw_hub_feed_device(&s_hub, m->id, false);
        hub_entity_t *list = malloc(sizeof(hub_entity_t) * 16);
        hub_device_t d;
        for (int i = 0, n = list ? p->device_count(p->ctx) : 0; i < n; i++) {
            int k = p->device(p->ctx, i, &d, list, 16);
            if (k < 0 || strcmp(d.id, m->id)) continue;
            for (int j = 0; j < k; j++) {
                char st[48];
                cJSON *attrs = cJSON_CreateObject();
                if (p->state(p->ctx, list[j].unique_id, st, sizeof(st), attrs))
                    zw_hub_feed_state(&s_hub, list[j].unique_id, st, attrs);
                cJSON_Delete(attrs);
            }
        }
        free(list);
    }
    free(m);
}

esp_err_t zw_driver_provider_changed(const char *device_id, int what)
{
    hub_change_msg_t *m = calloc(1, sizeof(*m));
    if (!m) return ESP_ERR_NO_MEM;
    m->what = what;
    snprintf(m->id, sizeof(m->id), "%s", device_id);
    esp_err_t err = zw_driver_post_wait(hub_changed_fn, m, 200);
    if (err != ESP_OK) free(m);
    return err;
}
hub_auto_t *zw_driver_autos(void) { return &s_auto; }
hub_group_t *zw_driver_groups(void) { return &s_group; }
hub_helper_t *zw_driver_helpers(void) { return &s_helper; }
hub_scene_t *zw_driver_scenes(void) { return &s_scene; }
hub_alarm_t *zw_driver_alarm(void) { return &s_alarm; }
