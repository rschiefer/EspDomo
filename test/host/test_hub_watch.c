/* hub_watch: low battery and not-responding alerts. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_watch.h"
#include "testing.h"

static char s_said[8][160];
static int s_n;
static hub_watch_kind_t s_kind[8];

static void got(void *ctx, hub_watch_kind_t k, const char *id, const char *title, const char *msg)
{
    if (s_n < 8) s_kind[s_n] = k, snprintf(s_said[s_n++], sizeof(s_said[0]), "%s|%s", title, msg);
}

/* one battery device (sensor level, binary low), one mains device with "responding", a hub */
static cJSON *devices(const char *level, const char *low, int responding, const char *lamp_state)
{
    char js[1400];
    snprintf(js, sizeof(js),
             "[{\"id\":\"zw_1\",\"name\":\"Stick\"},"
             "{\"id\":\"zw_2\",\"name\":\"Leak sensor\",\"via_device\":\"zw_1\",\"entities\":["
             "{\"domain\":\"binary_sensor\",\"device_class\":\"moisture\",\"state\":\"off\"},"
             "{\"domain\":\"sensor\",\"device_class\":\"battery\",\"state\":\"%s\",\"entity_category\":\"diagnostic\"},"
             "{\"domain\":\"binary_sensor\",\"device_class\":\"battery\",\"state\":\"%s\",\"entity_category\":\"diagnostic\"}]},"
             "{\"id\":\"kasa_1\",\"name\":\"Plug\",%s\"entities\":[{\"domain\":\"switch\",\"state\":\"on\"}]},"
             "{\"id\":\"mesh_1\",\"name\":\"Lamp\",\"entities\":[{\"domain\":\"light\",\"state\":\"%s\"}]},"
             "{\"id\":\"group_1\",\"name\":\"All\",\"entities\":[{\"domain\":\"light\",\"state\":\"unavailable\"}]}]",
             level, low, responding < 0 ? "" : responding ? "\"responding\":true," : "\"responding\":false,", lamp_state);
    return cJSON_Parse(js);
}

static void scan(hub_watch_t *w, const char *level, const char *low, int resp, const char *lamp, int64_t now)
{
    cJSON *d = devices(level, low, resp, lamp);
    CHECK(d != NULL);
    s_n = 0;
    hub_watch_scan(w, d, now);
    cJSON_Delete(d);
}

TEST(hub_watch_battery)
{
    static hub_watch_t w;
    hub_watch_init(&w);
    w.alert = got;
    scan(&w, "80", "off", 1, "on", 0);
    CHECK_EQ(s_n, 0);
    scan(&w, "19", "off", 1, "on", 60);
    CHECK_EQ(s_n, 1);
    CHECK_EQ(s_kind[0], HUB_WATCH_LOW_BATTERY);
    CHECK_STR(s_said[0], "Low battery|Leak sensor: battery at 19%. Time to replace it.");
    CHECK(w.dirty);
    /* said once only */
    scan(&w, "15", "on", 1, "on", 120);
    CHECK_EQ(s_n, 0);
    /* not over until clearly higher */
    scan(&w, "25", "off", 1, "on", 180);
    CHECK_EQ(s_n, 0);
    scan(&w, "100", "off", 1, "on", 240);
    CHECK_EQ(s_n, 1);
    CHECK_EQ(s_kind[0], HUB_WATCH_BATTERY_OK);
    CHECK_STR(s_said[0], "Battery replaced|Leak sensor: battery now 100%.");
    /* only the low flag, level unknown */
    scan(&w, "unknown", "on", 1, "on", 300);
    CHECK_EQ(s_n, 1);
    CHECK_STR(s_said[0], "Low battery|Leak sensor: battery low. Time to replace it.");
    /* unknown level, flag off: over */
    scan(&w, "unknown", "off", 1, "on", 360);
    CHECK_EQ(s_n, 1);
    CHECK_STR(s_said[0], "Battery replaced|Leak sensor: battery OK again.");
    /* switched off: nothing */
    cJSON *c = cJSON_Parse("{\"battery\":false}");
    CHECK(hub_watch_configure(&w, c) == NULL);
    cJSON_Delete(c);
    scan(&w, "5", "on", 1, "on", 420);
    CHECK_EQ(s_n, 0);
}

TEST(hub_watch_offline)
{
    static hub_watch_t w;
    hub_watch_init(&w);
    w.alert = got;
    w.grace_s = 300;
    scan(&w, "90", "off", 0, "unavailable", 1000);
    CHECK_EQ(s_n, 0); /* grace */
    scan(&w, "90", "off", 0, "unavailable", 1299);
    CHECK_EQ(s_n, 0);
    scan(&w, "90", "off", 0, "unavailable", 1300);
    CHECK_EQ(s_n, 2); /* the plug (responding false) and the lamp (all unavailable); never the stick or group */
    CHECK_EQ(s_kind[0], HUB_WATCH_DOWN);
    CHECK_STR(s_said[0], "Device not responding|Plug is not responding.");
    CHECK_STR(s_said[1], "Device not responding|Lamp is not responding.");
    scan(&w, "90", "off", 0, "unavailable", 1400);
    CHECK_EQ(s_n, 0);
    /* a blip back and away again restarts the grace, without "back" if nothing was said */
    scan(&w, "90", "off", 1, "on", 1500);
    CHECK_EQ(s_n, 2);
    CHECK_EQ(s_kind[0], HUB_WATCH_UP);
    CHECK_STR(s_said[0], "Device back|Plug is responding again.");
    scan(&w, "90", "off", 0, "on", 1560);
    scan(&w, "90", "off", 1, "on", 1620);
    CHECK_EQ(s_n, 0);

    /* what was said survives a restart; settings too */
    scan(&w, "90", "off", 0, "on", 2000);
    scan(&w, "90", "off", 0, "on", 2400);
    CHECK_EQ(s_n, 1);
    char *js = hub_watch_export(&w);
    static hub_watch_t v;
    hub_watch_init(&v);
    v.alert = got;
    CHECK(hub_watch_load(&v, js));
    free(js);
    CHECK_EQ(v.grace_s, 300);
    CHECK(!v.dirty);
    scan(&v, "90", "off", 0, "on", 10);
    scan(&v, "90", "off", 0, "on", 1000);
    CHECK_EQ(s_n, 0);
    scan(&v, "90", "off", 1, "on", 1100);
    CHECK_EQ(s_n, 1);
    CHECK_EQ(s_kind[0], HUB_WATCH_UP);
    cJSON *o = hub_watch_json(&v);
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(o, "active")), 0);
    cJSON_Delete(o);

    /* a removed device is forgotten */
    scan(&v, "90", "off", 0, "on", 2000);
    scan(&v, "90", "off", 0, "on", 2400);
    cJSON *one = cJSON_Parse("[{\"id\":\"mesh_1\",\"name\":\"Lamp\",\"entities\":[{\"domain\":\"light\",\"state\":\"on\"}]}]");
    hub_watch_scan(&v, one, 2500);
    cJSON_Delete(one);
    CHECK_EQ(v.n, 1);

    /* bad settings */
    cJSON *c = cJSON_Parse("{\"low_pct\":200}");
    CHECK(hub_watch_configure(&v, c) != NULL);
    cJSON_Delete(c);
    CHECK(!hub_watch_load(&v, "nope"));
}
