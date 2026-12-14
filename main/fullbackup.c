/* One-file backup of the whole hub (see zw_fullbackup.h): the newest controller backup saved on
 * flash, device records, names, rooms, automations, plus the time zone and MQTT settings. */
#include "fullbackup.h"
#include "hub_registry.h"
#include "cam.h"
#include "kasa.h"
#include "tuya.h"
#include "netplug.h"
#include "presence.h"
#include "notify.h"
#include "hub_group.h"
#include "hub_helper.h"
#include "hub_scene.h"
#include "hub_alarm.h"
#include "hub_auto.h"

#include <stdlib.h>
#include <string.h>

#include "backup.h"
#include "clock.h"
#include "weather.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mqtt.h"
#include "storage.h"
#include "zw_driver.h"
#include "zw_fullbackup.h"

static const char *TAG = "fullbackup";
#define PENDING_MS (3 * 60 * 1000) /* a restore that hasn't restarted the controller by then failed */

static cJSON *s_pending; /* driver task only */
static int64_t s_pending_until;

typedef struct {
    const uint8_t *nvm;
    size_t nvm_len;
    char *out;
    const char *err;
} export_t;

static void export_fn(zw_ctrl_t *c, void *arg)
{
    export_t *e = arg;
    cJSON *doc = zw_fullbackup_export(c, e->nvm, e->nvm_len);
    if (!doc) {
        e->err = "controller not ready";
        return;
    }
    cJSON_AddStringToObject(doc, "firmware", esp_app_get_description()->version);
    cJSON *p = cJSON_AddObjectToObject(doc, "platform");
    char buf[160];
    if (storage_get_str("sys", "tz", buf, sizeof(buf)) == ESP_OK && buf[0]) cJSON_AddStringToObject(p, "tz", buf);
    double lat, lon;
    if (clock_location(&lat, &lon)) {
        cJSON_AddNumberToObject(p, "lat", lat);
        cJSON_AddNumberToObject(p, "lon", lon);
    }
    if (storage_get_str("weather", "place", buf, sizeof(buf)) == ESP_OK && buf[0]) cJSON_AddStringToObject(p, "place", buf);
    if (storage_get_str("weather", "unit", buf, sizeof(buf)) == ESP_OK) cJSON_AddStringToObject(p, "unit", buf[0] == 'c' ? "C" : "F");
    cJSON *m = cJSON_AddObjectToObject(p, "mqtt");
    static const char *const keys[] = {"uri", "user", "pass", "prefix", "disc", "broker", "bpass"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (storage_get_str("mqtt", keys[i], buf, sizeof(buf)) == ESP_OK) cJSON_AddStringToObject(m, keys[i], buf);
    }
    /* the hub settings: names, areas, hidden entities */
    cJSON_AddItemToObject(p, "hub", cJSON_Duplicate(hub_registry_root(zw_driver_registry()), true));
    cJSON_AddItemToObject(p, "automations", cJSON_Duplicate(hub_auto_list(zw_driver_autos()), true));
    cJSON_AddItemToObject(p, "cameras", cam_backup_json());
    cJSON_AddItemToObject(p, "kasa", kasa_backup_json());
    cJSON_AddItemToObject(p, "tuya", tuya_backup_json());
    cJSON_AddItemToObject(p, "plugs", netplug_backup_json());
    cJSON_AddItemToObject(p, "presence", presence_backup_json());
    cJSON_AddItemToObject(p, "notify", notify_backup_json());
    cJSON_AddItemToObject(p, "groups", cJSON_Duplicate(hub_group_list(zw_driver_groups()), true));
    cJSON_AddItemToObject(p, "helpers", cJSON_Duplicate(hub_helper_list(zw_driver_helpers()), true));
    cJSON_AddItemToObject(p, "scenes", cJSON_Duplicate(hub_scene_list(zw_driver_scenes()), true));
    char *al = hub_alarm_export(zw_driver_alarm());
    if (al) cJSON_AddItemToObject(p, "alarm", cJSON_Parse(al));
    cJSON_free(al);
    e->out = cJSON_PrintUnformatted(doc);
    cJSON_Delete(doc);
    if (!e->out) e->err = "out of memory";
}

typedef struct {
    uint32_t home;
    bool current;
} home_t;

static void home_fn(zw_ctrl_t *c, void *arg)
{
    home_t *h = arg;
    h->home = c->state == ZW_CTRL_READY ? c->info.home_id : 0;
    h->current = backup_is_current(c);
}

char *fullbackup_build(const char **err, char *filename, size_t fn_len)
{
    home_t hm = {0};
    zw_driver_call(home_fn, &hm, 2000);
    uint32_t home = hm.home;
    if (!home) {
        *err = "controller not ready";
        return NULL;
    }
    if (!hm.current) {
        *err = "devices were added or removed since the last controller backup: press Back up controller, "
               "then download again";
        return NULL;
    }
    char name[40];
    if (!backup_newest_name(home, name, sizeof(name))) {
        *err = "no controller backup saved for this network yet: press Back up controller first";
        return NULL;
    }
    size_t len = 0;
    uint8_t *nvm = backup_read(name, &len);
    if (!nvm) {
        *err = "could not read the saved controller backup";
        return NULL;
    }
    export_t e = {.nvm = nvm, .nvm_len = len};
    if (zw_driver_call(export_fn, &e, 5000) != ESP_OK && !e.err) e.err = "controller busy";
    free(nvm);
    if (!e.out) {
        *err = e.err ? e.err : "failed";
        return NULL;
    }
    snprintf(filename, fn_len, "espdomo-%08lx-full.json", (unsigned long)home);
    ESP_LOGI(TAG, "full backup built from %s (%u bytes)", name, (unsigned)strlen(e.out));
    return e.out;
}

typedef struct {
    cJSON *doc;
    const char *err;
    char why[128];
} restore_t;

static void restore_fn(zw_ctrl_t *c, void *arg)
{
    restore_t *r = arg;
    uint8_t *nvm = NULL;
    size_t len = 0;
    uint32_t home = 0;
    const char *why = zw_fullbackup_check(c, r->doc, &nvm, &len, &home);
    if (why) {
        snprintf(r->why, sizeof(r->why), "%s", why);
        r->err = r->why;
        return;
    }
    zw_status_t st = zw_ctrl_nvm_restore(c, nvm, len);
    free(nvm);
    if (st != ZW_OK) {
        r->err = "controller busy or not ready";
        return;
    }
    cJSON_Delete(s_pending);
    s_pending = r->doc; /* load_nodes takes the records from it after the restart */
    s_pending_until = esp_timer_get_time() / 1000 + PENDING_MS;
    r->doc = NULL;
    ESP_LOGW(TAG, "restoring a full backup of home %08lx (%u byte controller image)", (unsigned long)home,
             (unsigned)len);
}

/* time zone and hub settings: in the driver task (clock_set_tz reads local time there; the
 * registry belongs to it) */
static void platform_fn(zw_ctrl_t *c, void *arg)
{
    const cJSON *tz = cJSON_GetObjectItemCaseSensitive(arg, "tz");
    if (cJSON_IsString(tz) && clock_set_tz(tz->valuestring) != ESP_OK) ESP_LOGW(TAG, "time zone not restored");
    const cJSON *lat = cJSON_GetObjectItemCaseSensitive(arg, "lat"), *lon = cJSON_GetObjectItemCaseSensitive(arg, "lon");
    if (cJSON_IsNumber(lat) && cJSON_IsNumber(lon) && clock_set_location(lat->valuedouble, lon->valuedouble) != ESP_OK)
        ESP_LOGW(TAG, "location not restored");
    const cJSON *hub = cJSON_GetObjectItemCaseSensitive(arg, "hub");
    hub_registry_t *reg = zw_driver_registry();
    if (cJSON_IsObject(hub)) {
        if (hub_registry_load_json(reg, hub)) {
            char *s = hub_registry_export(reg);
            if (s && reg->save) reg->save(reg->ctx, s);
            free(s);
        } else {
            ESP_LOGW(TAG, "hub settings not restored");
        }
    }
    const cJSON *groups = cJSON_GetObjectItemCaseSensitive(arg, "groups");
    hub_group_t *gr = zw_driver_groups();
    if (cJSON_IsArray(groups)) {
        if (hub_group_load_json(gr, groups)) {
            char *s = hub_group_export(gr);
            if (s && gr->hooks.save) gr->hooks.save(gr->hooks.ctx, s);
            free(s);
        } else {
            ESP_LOGW(TAG, "groups not restored");
        }
    }
    const cJSON *helpers = cJSON_GetObjectItemCaseSensitive(arg, "helpers");
    hub_helper_t *hp = zw_driver_helpers();
    if (cJSON_IsArray(helpers)) {
        if (hub_helper_load_json(hp, helpers)) {
            char *s = hub_helper_export(hp);
            if (s && hp->hooks.save) hp->hooks.save(hp->hooks.ctx, s);
            free(s);
        } else {
            ESP_LOGW(TAG, "helpers not restored");
        }
    }
    const cJSON *scenes = cJSON_GetObjectItemCaseSensitive(arg, "scenes");
    hub_scene_t *sc = zw_driver_scenes();
    if (cJSON_IsArray(scenes)) {
        if (hub_scene_load_json(sc, scenes)) {
            char *s = hub_scene_export(sc);
            if (s && sc->hooks.save) sc->hooks.save(sc->hooks.ctx, s);
            free(s);
        } else {
            ESP_LOGW(TAG, "scenes not restored");
        }
    }
    const cJSON *alarm = cJSON_GetObjectItemCaseSensitive(arg, "alarm");
    hub_alarm_t *alm = zw_driver_alarm();
    if (cJSON_IsObject(alarm)) {
        if (hub_alarm_load_json(alm, alarm)) {
            char *s = hub_alarm_export(alm);
            if (s && alm->hooks.save) alm->hooks.save(alm->hooks.ctx, s);
            cJSON_free(s);
        } else {
            ESP_LOGW(TAG, "alarm settings not restored");
        }
    }
    const cJSON *autos = cJSON_GetObjectItemCaseSensitive(arg, "automations");
    hub_auto_t *au = zw_driver_autos();
    if (cJSON_IsArray(autos)) {
        if (hub_auto_load_json(au, autos)) {
            char *s = hub_auto_export(au);
            if (s && au->hooks.save) au->hooks.save(au->hooks.ctx, s);
            free(s);
        } else {
            ESP_LOGW(TAG, "automations not restored");
        }
    }
}

/* MQTT: in the HTTP task, like the settings page */
static void apply_mqtt(const cJSON *p)
{
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(p, "mqtt");
    if (!cJSON_IsObject(m)) return;
    const char *v[5] = {0};
    static const char *const keys[] = {"uri", "user", "pass", "prefix", "disc"};
    for (int i = 0; i < 5; i++) {
        const cJSON *x = cJSON_GetObjectItemCaseSensitive(m, keys[i]);
        v[i] = cJSON_IsString(x) ? x->valuestring : NULL;
    }
    const cJSON *br = cJSON_GetObjectItemCaseSensitive(m, "broker"), *bp = cJSON_GetObjectItemCaseSensitive(m, "bpass");
    if (cJSON_IsString(br) && !strcmp(br->valuestring, "1")) {
        /* the broker on the hub, with the same login, so Home Assistant keeps connecting */
        if (cJSON_IsString(bp) && strlen(bp->valuestring) >= 16 && strlen(bp->valuestring) < 25) storage_set_str("mqtt", "bpass", bp->valuestring);
        if (mqtt_broker_configure(true, v[3] ? v[3] : "zwave", !v[4] || strcmp(v[4], "0")) != ESP_OK) ESP_LOGW(TAG, "MQTT broker not restored");
        return;
    }
    if (!v[0] || !v[0][0]) return; /* MQTT was off */
    if (mqtt_configure(v[0], v[1], v[2] ? v[2] : "", v[3], !v[4] || strcmp(v[4], "0")) != ESP_OK) {
        ESP_LOGW(TAG, "MQTT settings not restored");
    }
}

int fullbackup_restore(char *json, char *msg, size_t msg_len)
{
    restore_t r = {.doc = cJSON_Parse(json)};
    if (!r.doc) {
        snprintf(msg, msg_len, "not a backup file (invalid JSON)");
        return 400;
    }
    cJSON *platform = cJSON_DetachItemFromObjectCaseSensitive(r.doc, "platform");
    if (zw_driver_call(restore_fn, &r, 5000) != ESP_OK && !r.err) r.err = "controller busy";
    cJSON_Delete(r.doc); /* NULL if handed over */
    if (r.err) {
        cJSON_Delete(platform);
        snprintf(msg, msg_len, "%s", r.err);
        return strstr(r.err, "busy") || strstr(r.err, "not ready") ? 409 : 400;
    }
    if (platform) {
        zw_driver_call(platform_fn, platform, 5000);
        apply_mqtt(platform);
        const cJSON *place = cJSON_GetObjectItemCaseSensitive(platform, "place"), *unit = cJSON_GetObjectItemCaseSensitive(platform, "unit");
        if ((cJSON_IsString(place) || cJSON_IsString(unit)) &&
            weather_set(cJSON_GetStringValue(place), cJSON_GetStringValue(unit)) != NULL) ESP_LOGW(TAG, "weather settings not restored");
        const cJSON *cams = cJSON_GetObjectItemCaseSensitive(platform, "cameras");
        if (cJSON_IsArray(cams) && !cam_restore_json(cams)) ESP_LOGW(TAG, "cameras not restored");
        const cJSON *plugs = cJSON_GetObjectItemCaseSensitive(platform, "kasa");
        if (cJSON_IsArray(plugs) && !kasa_restore_json(plugs)) ESP_LOGW(TAG, "plugs not restored");
        const cJSON *tuya = cJSON_GetObjectItemCaseSensitive(platform, "tuya");
        if (cJSON_IsArray(tuya) && !tuya_restore_json(tuya)) ESP_LOGW(TAG, "Tuya devices not restored");
        const cJSON *relays = cJSON_GetObjectItemCaseSensitive(platform, "plugs");
        if (cJSON_IsArray(relays) && !netplug_restore_json(relays)) ESP_LOGW(TAG, "Tasmota / Shelly devices not restored");
        const cJSON *tracked = cJSON_GetObjectItemCaseSensitive(platform, "presence");
        if (cJSON_IsArray(tracked) && !presence_restore_json(tracked)) ESP_LOGW(TAG, "tracked devices not restored");
        const cJSON *nc = cJSON_GetObjectItemCaseSensitive(platform, "notify");
        if (cJSON_IsObject(nc) && !notify_restore_json(nc)) ESP_LOGW(TAG, "notification settings not restored");
        cJSON_Delete(platform);
    }
    snprintf(msg, msg_len, "ok");
    return 200;
}

bool fullbackup_load_pending(zw_ctrl_t *c, uint32_t home_id)
{
    if (!s_pending) return false;
    if (esp_timer_get_time() / 1000 > s_pending_until) {
        ESP_LOGW(TAG, "full backup restore did not complete in time: dropped");
        cJSON_Delete(s_pending);
        s_pending = NULL;
        return false;
    }
    int n = zw_fullbackup_load(c, s_pending, home_id);
    if (n < 0) return false; /* the stick came up with another network: keep waiting */
    cJSON_Delete(s_pending);
    s_pending = NULL;
    ESP_LOGI(TAG, "full backup restored: %d device record(s)", n);
    return true;
}
