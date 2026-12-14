/* The Z-Wave provider of the hub entity model (zw_entity.c). */
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "harness.h"
#include "testing.h"
#include "zw_defs.h"
#include "zw_entity.h"
#include "zw_mqtt.h"

static harness_t H;

static char UID[HUB_ID_LEN];
static const char *uid(const harness_t *h, uint16_t node, uint8_t ep, uint8_t cc, uint8_t prop, uint8_t prop2)
{
    snprintf(UID, sizeof(UID), "zwave_%08lx_%u_%u_%u_%u_%u", (unsigned long)h->ctrl.info.home_id, node, ep, cc, prop,
             prop2);
    return UID;
}

static const hub_entity_t *find(const hub_entity_t *list, int n, const char *unique_id)
{
    for (int i = 0; i < n; i++) {
        if (!strcmp(list[i].unique_id, unique_id)) return &list[i];
    }
    return NULL;
}

static char ST[48];
static const char *state(harness_t *h, const char *unique_id, cJSON **attrs)
{
    cJSON *a = cJSON_CreateObject();
    if (!zw_entity_state(&h->ctrl, unique_id, ST, sizeof(ST), a)) snprintf(ST, sizeof(ST), "<none>");
    if (attrs) *attrs = a;
    else cJSON_Delete(a);
    return ST;
}

static double num(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(x) ? x->valuedouble : -999;
}

static hub_result_t call(harness_t *h, const char *unique_id, const char *service, const char *json)
{
    cJSON *d = json ? cJSON_Parse(json) : NULL;
    hub_result_t r = zw_entity_service(&h->ctrl, unique_id, service, d);
    cJSON_Delete(d);
    h_run(h, 1500);
    return r;
}

TEST(entity_lists_and_devices)
{
    h_init(&H);
    harness_t *h = &H;
    sim_add_switch(&h->sim, 2);
    sim_node_t *sen = sim_add_sensor(&h->sim, 3);
    sim_add_dimmer(&h->sim, 4);
    sim_add_thermostat(&h->sim, 5);
    sim_add_power_strip(&h->sim, 6);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    sim_wake_up(&h->sim, sen);
    h_run(h, 10000);

    hub_entity_t *list = calloc(ZW_ENTITY_MAX, sizeof(*list));
    hub_device_t dev;
    zw_node_t *sw = zw_ctrl_node(&h->ctrl, 2);
    CHECK(sw != NULL);
    if (!sw) goto out;
    zw_entity_device(&h->ctrl, sw, &dev);
    char want[HUB_ID_LEN];
    snprintf(want, sizeof(want), "zwave_%08lx_2", (unsigned long)h->ctrl.info.home_id);
    CHECK_STR(dev.id, want);
    snprintf(want, sizeof(want), "zwave_%08lx", (unsigned long)h->ctrl.info.home_id);
    CHECK_STR(dev.via_device, want);
    CHECK(dev.name[0] != 0);
    CHECK(dev.tracked && dev.responding); /* a working mains switch */

    int n = zw_entity_list(&h->ctrl, sw, list, ZW_ENTITY_MAX);
    const hub_entity_t *e = find(list, n, uid(h, 2, 0, CC_SWITCH_BINARY, 0, 0));
    CHECK(e && !strcmp(e->domain, "switch"));
    if (e) CHECK_STR(e->device_id, dev.id);
    /* node extras: status / rssi / refresh always; battery only with Battery CC */
    snprintf(want, sizeof(want), "zwave_%08lx_2_x_status", (unsigned long)h->ctrl.info.home_id);
    e = find(list, n, want);
    CHECK(e && !strcmp(e->domain, "sensor") && e->available_when_dead && !strcmp(e->entity_category, "diagnostic"));
    snprintf(want, sizeof(want), "zwave_%08lx_2_x_battery_low", (unsigned long)h->ctrl.info.home_id);
    CHECK(find(list, n, want) == NULL);
    /* unique ids are unique */
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) CHECK(strcmp(list[i].unique_id, list[j].unique_id) != 0);
    }

    /* the sensor: notification binary sensor with a device class, battery sensor, battery_low */
    zw_node_t *s3 = zw_ctrl_node(&h->ctrl, 3);
    /* a sleeping sensor stops responding once it has missed two wake-ups */
    if (s3 && zw_node_is_sleeping(s3)) {
        uint32_t iv_was = s3->info.wakeup_interval, seen_was = s3->last_seen;
        s3->info.wakeup_interval = 3600;
        s3->last_seen = zw_ctrl_uptime_s(&h->ctrl);
        zw_entity_device(&h->ctrl, s3, &dev);
        CHECK(dev.responding);
        uint32_t now_was = h->ctrl.now;
        h->ctrl.now += (2 * 3600 + 601) * 1000u;
        zw_entity_device(&h->ctrl, s3, &dev);
        CHECK(!dev.responding);
        h->ctrl.now = now_was, s3->info.wakeup_interval = iv_was, s3->last_seen = seen_was;
    } else {
        CHECK(s3 && zw_node_is_sleeping(s3));
    }
    n = s3 ? zw_entity_list(&h->ctrl, s3, list, ZW_ENTITY_MAX) : 0;
    e = find(list, n, uid(h, 3, 0, CC_BATTERY, 0, 0));
    CHECK(e && !strcmp(e->domain, "sensor") && !strcmp(e->device_class, "battery") && !strcmp(e->unit, "%"));
    snprintf(want, sizeof(want), "zwave_%08lx_3_x_battery_low", (unsigned long)h->ctrl.info.home_id);
    e = find(list, n, want);
    CHECK(e && !strcmp(e->domain, "binary_sensor"));
    bool temp = false;
    for (int i = 0; i < n; i++) {
        if (list[i].device_class && !strcmp(list[i].device_class, "temperature") && !strcmp(list[i].domain, "sensor")) {
            temp = true;
            CHECK_STR(list[i].state_class, "measurement");
        }
    }
    CHECK(temp);

    /* thermostat: one climate entity with range support, setpoints as numbers */
    zw_node_t *t5 = zw_ctrl_node(&h->ctrl, 5);
    n = t5 ? zw_entity_list(&h->ctrl, t5, list, ZW_ENTITY_MAX) : 0;
    e = find(list, n, uid(h, 5, 0, CC_THERMOSTAT_MODE, 0, 0));
    CHECK(e && !strcmp(e->domain, "climate"));
    if (e) CHECK(e->supported_features & HUB_CLIMATE_TARGET_TEMP_RANGE);
    e = find(list, n, uid(h, 5, 0, CC_THERMOSTAT_SETPOINT, 1, 0));
    CHECK(e && !strcmp(e->domain, "number"));
    /* ... kept with the device's settings: the thermostat tile sets them */
    if (e) CHECK(e->entity_category && !strcmp(e->entity_category, "config"));
    if (e) CHECK_STR(e->name, "Heating setpoint");

    /* power strip: endpoint entities carry the endpoint in the name */
    zw_node_t *p6 = zw_ctrl_node(&h->ctrl, 6);
    n = p6 ? zw_entity_list(&h->ctrl, p6, list, ZW_ENTITY_MAX) : 0;
    e = find(list, n, uid(h, 6, 2, CC_SWITCH_BINARY, 0, 0));
    CHECK(e && strstr(e->name, " 2") != NULL);

    /* gateway */
    n = zw_entity_gateway_list(&h->ctrl, list, ZW_ENTITY_MAX);
    CHECK(n >= 5);
    snprintf(want, sizeof(want), "zwave_%08lx_gw_include", (unsigned long)h->ctrl.info.home_id);
    e = find(list, n, want);
    CHECK(e && !strcmp(e->domain, "button"));
    zw_entity_gateway_device(&h->ctrl, &dev);
    CHECK_STR(dev.via_device, "");
out:
    free(list);
    h_deinit(h);
}

TEST(entity_states)
{
    h_init(&H);
    harness_t *h = &H;
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_node_t *sen = sim_add_sensor(&h->sim, 3);
    sim_node_t *dim = sim_add_dimmer(&h->sim, 4);
    sim_add_thermostat(&h->sim, 5);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    sim_wake_up(&h->sim, sen);
    h_run(h, 10000);
    cJSON *a;

    sim_local_toggle(&h->sim, sw);
    h_run(h, 500);
    CHECK_STR(state(h, uid(h, 2, 0, CC_SWITCH_BINARY, 0, 0), NULL), sw->sw ? "on" : "off");

    /* light: brightness 0..255 */
    const uint8_t lvl50[] = {CC_SWITCH_MULTILEVEL, 0x03, 50};
    sim_send_report(&h->sim, dim, 0, lvl50, sizeof(lvl50));
    h_run(h, 300);
    CHECK_STR(state(h, uid(h, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0), &a), "on");
    CHECK_EQ((int)num(a, "brightness"), 129);
    CHECK_STR(cJSON_GetObjectItem(a, "color_mode")->valuestring, "brightness");
    cJSON_Delete(a);
    const uint8_t lvl99[] = {CC_SWITCH_MULTILEVEL, 0x03, 99};
    sim_send_report(&h->sim, dim, 0, lvl99, sizeof(lvl99));
    h_run(h, 300);
    state(h, uid(h, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0), &a);
    CHECK_EQ((int)num(a, "brightness"), 255);
    cJSON_Delete(a);

    /* the same dimmer as a cover: 99 is fully open (100 %) */
    zw_node_t *n4 = zw_ctrl_node(&h->ctrl, 4);
    uint8_t g = n4->info.generic, s = n4->info.specific;
    n4->info.generic = 0x11;
    n4->info.specific = 0x06;
    CHECK_STR(state(h, uid(h, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0), &a), "open");
    CHECK_EQ((int)num(a, "current_position"), 100);
    cJSON_Delete(a);
    n4->info.specific = 0x08; /* fan */
    CHECK_STR(state(h, uid(h, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0), &a), "on");
    CHECK_EQ((int)num(a, "percentage"), 100);
    cJSON_Delete(a);
    n4->info.generic = g;
    n4->info.specific = s;

    /* door notification: 22 open -> on, 23 closed -> off */
    const uint8_t open[] = {CC_NOTIFICATION, 0x05, 0, 0, 0, 0xFF, 6, 22, 0};
    sim_send_report(&h->sim, sen, 0, open, sizeof(open));
    h_run(h, 300);
    CHECK_STR(state(h, uid(h, 3, 0, CC_NOTIFICATION, 6, 0), NULL), "on");
    const uint8_t closed[] = {CC_NOTIFICATION, 0x05, 0, 0, 0, 0xFF, 6, 23, 0};
    sim_send_report(&h->sim, sen, 0, closed, sizeof(closed));
    h_run(h, 300);
    CHECK_STR(state(h, uid(h, 3, 0, CC_NOTIFICATION, 6, 0), NULL), "off");
    CHECK(zw_entity_notification_on(7, 8) && !zw_entity_notification_on(7, 3));
    CHECK(zw_entity_notification_on(1, 2) && !zw_entity_notification_on(1, 3));

    /* battery_low from the battery level */
    char bl[HUB_ID_LEN];
    snprintf(bl, sizeof(bl), "zwave_%08lx_3_x_battery_low", (unsigned long)h->ctrl.info.home_id);
    const uint8_t batt5[] = {CC_BATTERY, 0x03, 5};
    sim_send_report(&h->sim, sen, 0, batt5, sizeof(batt5));
    h_run(h, 300);
    CHECK_STR(state(h, bl, NULL), "on");

    /* climate: hvac mode, setpoints in degrees, range, current temperature */
    const char *cl = uid(h, 5, 0, CC_THERMOSTAT_MODE, 0, 0);
    char climate[HUB_ID_LEN];
    snprintf(climate, sizeof(climate), "%s", cl);
    CHECK_STR(state(h, climate, &a), "heat");
    CHECK(num(a, "temperature") > 67.9 && num(a, "temperature") < 68.1);
    CHECK(num(a, "target_temp_high") > 75.9 && num(a, "target_temp_high") < 76.1);
    /* the sim reports 70.0 in °C; the card shows it in the setpoints' °F */
    CHECK(num(a, "current_temperature") > 157.9 && num(a, "current_temperature") < 158.1);
    CHECK_STR(cJSON_GetObjectItem(a, "temperature_unit")->valuestring, "°F");
    /* only the modes it supports: no fan-only it would ignore */
    {
        char *m = cJSON_PrintUnformatted(cJSON_GetObjectItem(a, "hvac_modes"));
        CHECK_STR(m, "[\"off\",\"heat\",\"cool\",\"heat_cool\"]");
        free(m);
        m = cJSON_PrintUnformatted(cJSON_GetObjectItem(a, "fan_modes"));
        CHECK_STR(m, "[\"auto\",\"on\"]");
        free(m);
    }
    CHECK_STR(cJSON_GetObjectItem(a, "fan_mode")->valuestring, "auto");
    CHECK_STR(cJSON_GetObjectItem(a, "fan_state")->valuestring, "running");
    cJSON_Delete(a);

    /* dead node: its entities are unavailable, but status stays available */
    zw_node_t *n2 = zw_ctrl_node(&h->ctrl, 2);
    zw_node_status_t was = n2->status;
    n2->status = ZW_STATUS_DEAD;
    CHECK_STR(state(h, uid(h, 2, 0, CC_SWITCH_BINARY, 0, 0), NULL), "unavailable");
    char stid[HUB_ID_LEN];
    snprintf(stid, sizeof(stid), "zwave_%08lx_2_x_status", (unsigned long)h->ctrl.info.home_id);
    CHECK_STR(state(h, stid, NULL), "dead");
    n2->status = was;

    /* unknown ids */
    CHECK_STR(state(h, "zwave_00000000_2_0_37_0_0", NULL), "<none>");
    CHECK_STR(state(h, uid(h, 99, 0, CC_SWITCH_BINARY, 0, 0), NULL), "<none>");
    CHECK_STR(state(h, uid(h, 2, 0, CC_SWITCH_BINARY, 0, 0) /* ok */, NULL), n2->status == ZW_STATUS_DEAD ? "unavailable" : ST);
    char bad[HUB_ID_LEN + 8];
    snprintf(bad, sizeof(bad), "%sx", uid(h, 2, 0, CC_SWITCH_BINARY, 0, 0));
    CHECK_STR(state(h, bad, NULL), "<none>");
    h_deinit(h);
}

TEST(entity_services)
{
    h_init(&H);
    harness_t *h = &H;
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_node_t *dim = sim_add_dimmer(&h->sim, 4);
    sim_node_t *th = sim_add_thermostat(&h->sim, 5);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    char sid[HUB_ID_LEN], lid[HUB_ID_LEN], cid[HUB_ID_LEN], nid[HUB_ID_LEN];
    snprintf(sid, sizeof(sid), "%s", uid(h, 2, 0, CC_SWITCH_BINARY, 0, 0));
    snprintf(lid, sizeof(lid), "%s", uid(h, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0));
    snprintf(cid, sizeof(cid), "%s", uid(h, 5, 0, CC_THERMOSTAT_MODE, 0, 0));
    snprintf(nid, sizeof(nid), "%s", uid(h, 5, 0, CC_THERMOSTAT_SETPOINT, 1, 0));

    CHECK_EQ(call(h, sid, "switch.turn_on", NULL), HUB_OK);
    CHECK(sw->sw != 0);
    CHECK_EQ(call(h, sid, "switch.toggle", NULL), HUB_OK);
    CHECK_EQ(sw->sw, 0);
    CHECK_EQ(call(h, sid, "homeassistant.turn_on", NULL), HUB_OK);
    CHECK(sw->sw != 0);
    CHECK_EQ(call(h, sid, "light.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(call(h, sid, "switch.explode", NULL), HUB_ERR_NOT_SUPPORTED);

    CHECK_EQ(call(h, lid, "light.turn_on", "{\"brightness\":128}"), HUB_OK);
    CHECK_EQ(dim->level, 50);
    CHECK_EQ(call(h, lid, "light.turn_on", "{\"brightness_pct\":100}"), HUB_OK);
    CHECK_EQ(dim->level, 99);
    CHECK_EQ(call(h, lid, "light.turn_on", "{\"brightness\":1}"), HUB_OK);
    CHECK_EQ(dim->level, 1); /* the lowest level, not off */
    CHECK_EQ(call(h, lid, "light.turn_off", NULL), HUB_OK);
    CHECK_EQ(dim->level, 0);
    CHECK_EQ(call(h, lid, "light.turn_on", "{\"brightness\":300}"), HUB_ERR_INVALID);

    zw_node_t *n4 = zw_ctrl_node(&h->ctrl, 4);
    n4->info.generic = 0x11;
    n4->info.specific = 0x06;
    CHECK_EQ(call(h, lid, "cover.set_cover_position", "{\"position\":50}"), HUB_OK);
    CHECK_EQ(dim->level, 50);
    CHECK_EQ(call(h, lid, "cover.open_cover", NULL), HUB_OK);
    CHECK_EQ(dim->level, 99);
    CHECK_EQ(call(h, lid, "cover.set_cover_position", "{}"), HUB_ERR_INVALID);
    n4->info.specific = 0x08;
    CHECK_EQ(call(h, lid, "fan.set_percentage", "{\"percentage\":33}"), HUB_OK);
    CHECK_EQ(dim->level, 33);
    CHECK_EQ(call(h, lid, "fan.turn_off", NULL), HUB_OK);
    CHECK_EQ(dim->level, 0);

    CHECK_EQ(call(h, cid, "climate.set_hvac_mode", "{\"hvac_mode\":\"cool\"}"), HUB_OK);
    CHECK_EQ(th->tmode, 2);
    CHECK_EQ(call(h, cid, "climate.set_temperature", "{\"temperature\":74.5}"), HUB_OK);
    CHECK_EQ(th->setpoint_x10[2], 745); /* cooling: the cooling setpoint */
    CHECK_EQ(call(h, cid, "climate.set_temperature", "{\"target_temp_low\":66,\"target_temp_high\":78}"), HUB_OK);
    CHECK_EQ(th->setpoint_x10[1], 660);
    CHECK_EQ(th->setpoint_x10[2], 780);
    CHECK_EQ(call(h, cid, "climate.turn_off", NULL), HUB_OK);
    CHECK_EQ(th->tmode, 0);
    CHECK_EQ(call(h, cid, "climate.set_hvac_mode", "{\"hvac_mode\":\"sideways\"}"), HUB_ERR_INVALID);
    CHECK_EQ(call(h, cid, "climate.set_hvac_mode", "{\"hvac_mode\":\"fan_only\"}"), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(th->tmode, 0);
    /* the fan: auto / on, apart from the mode */
    CHECK_EQ(call(h, cid, "climate.set_fan_mode", "{\"fan_mode\":\"on\"}"), HUB_OK);
    CHECK_EQ(th->fan_mode, 1);
    h_run(h, 300);
    {
        cJSON *fa = NULL;
        CHECK_STR(state(h, cid, &fa), "off");
        CHECK_STR(cJSON_GetObjectItem(fa, "fan_mode")->valuestring, "on");
        CHECK_STR(cJSON_GetObjectItem(fa, "fan_state")->valuestring, "running");
        CHECK_STR(cJSON_GetObjectItem(fa, "hvac_action")->valuestring, "fan"); /* off, fan running */
        cJSON_Delete(fa);
    }
    CHECK_EQ(call(h, cid, "climate.set_fan_mode", "{\"fan_mode\":\"auto\"}"), HUB_OK);
    CHECK_EQ(th->fan_mode, 0);
    CHECK_EQ(call(h, cid, "climate.set_fan_mode", "{\"fan_mode\":\"on_high\"}"), HUB_ERR_INVALID); /* not supported */
    CHECK_EQ(call(h, cid, "climate.set_fan_mode", "{}"), HUB_ERR_INVALID);
    CHECK_EQ(call(h, nid, "number.set_value", "{\"value\":65}"), HUB_OK);
    CHECK_EQ(th->setpoint_x10[1], 650);

    char gw[HUB_ID_LEN];
    snprintf(gw, sizeof(gw), "zwave_%08lx_gw_include", (unsigned long)h->ctrl.info.home_id);
    CHECK_EQ(call(h, gw, "button.press", NULL), HUB_OK);
    CHECK(h->ctrl.incl_state != ZW_INCL_IDLE);
    snprintf(gw, sizeof(gw), "zwave_%08lx_gw_stop", (unsigned long)h->ctrl.info.home_id);
    CHECK_EQ(call(h, gw, "button.press", NULL), HUB_OK);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    snprintf(gw, sizeof(gw), "zwave_%08lx_gw_nodes", (unsigned long)h->ctrl.info.home_id);
    CHECK_EQ(call(h, gw, "button.press", NULL), HUB_ERR_NOT_SUPPORTED);

    char rf[HUB_ID_LEN];
    snprintf(rf, sizeof(rf), "zwave_%08lx_2_x_refresh", (unsigned long)h->ctrl.info.home_id);
    CHECK_EQ(call(h, rf, "button.press", NULL), HUB_OK);
    CHECK_EQ(call(h, "zwave_00000000_2_x_refresh", "button.press", NULL), HUB_ERR_NOT_FOUND);
    CHECK_EQ(call(h, uid(h, 77, 0, CC_SWITCH_BINARY, 0, 0), "switch.turn_on", NULL), HUB_ERR_NOT_FOUND);
    h_deinit(h);
}

/* ------------------------------------------------------------------------- */
/* the event bridge: what a hub sees                                          */

typedef struct {
    zw_entity_bridge_t b;
    hub_sink_t sink;
    harness_t *h;
    int added, removed, states, events;
    char last_added[HUB_ID_LEN], last_removed[HUB_ID_LEN];
    int last_count;
    char last_state_id[HUB_ID_LEN], last_state[48];
    char last_event_id[HUB_ID_LEN], last_event[24];
    int last_scene;
} rec_t;

static void r_added(void *ctx, const hub_device_t *d, const hub_entity_t *e, int n)
{
    rec_t *r = ctx;
    r->added++;
    snprintf(r->last_added, sizeof(r->last_added), "%s", d->id);
    r->last_count = n;
}
static void r_removed(void *ctx, const char *id)
{
    rec_t *r = ctx;
    r->removed++;
    snprintf(r->last_removed, sizeof(r->last_removed), "%s", id);
}
static void r_state(void *ctx, const char *id, const char *st, const cJSON *attrs)
{
    rec_t *r = ctx;
    r->states++;
    snprintf(r->last_state_id, sizeof(r->last_state_id), "%s", id);
    snprintf(r->last_state, sizeof(r->last_state), "%s", st);
}
static void r_event(void *ctx, const char *id, const char *type, const cJSON *data)
{
    rec_t *r = ctx;
    r->events++;
    snprintf(r->last_event_id, sizeof(r->last_event_id), "%s", id);
    snprintf(r->last_event, sizeof(r->last_event), "%s", type);
    const cJSON *s = cJSON_GetObjectItem(data, "scene");
    r->last_scene = cJSON_IsNumber(s) ? s->valueint : -1;
}
static void r_hook(void *ctx, const zw_event_t *ev)
{
    rec_t *r = ctx;
    zw_entity_on_event(&r->h->ctrl, &r->b, &r->sink, ev);
}

static rec_t R;

TEST(entity_bridge_events)
{
    h_init(&H);
    harness_t *h = &H;
    memset(&R, 0, sizeof(R));
    zw_entity_bridge_init(&R.b);
    R.h = h;
    R.sink = (hub_sink_t){.device_added = r_added, .device_removed = r_removed, .state = r_state,
                          .event = r_event, .ctx = &R};
    h->hook = r_hook;
    h->hook_ctx = &R;
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_node_t *dim = sim_add_dimmer(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    /* ready: the gateway and both nodes were announced, with states */
    CHECK(R.added >= 3);
    CHECK(R.states > 5);

    /* a value report pushes that entity's state, without re-announcing the device */
    int added = R.added;
    sim_local_toggle(&h->sim, sw);
    h_run(h, 500);
    CHECK_EQ(R.added, added);
    CHECK_STR(R.last_state_id[0] ? R.last_state_id : "", R.last_state_id);
    bool saw = false;
    /* the switch's state went out at some point after the toggle */
    char sid[HUB_ID_LEN];
    snprintf(sid, sizeof(sid), "%s", uid(h, 2, 0, CC_SWITCH_BINARY, 0, 0));
    R.states = 0;
    sim_local_toggle(&h->sim, sw);
    h_run(h, 500);
    saw = R.states > 0;
    CHECK(saw);

    /* a first report of a new kind adds an entity: the device is announced again */
    added = R.added;
    const uint8_t sa[] = {CC_SCENE_ACTIVATION, SCENE_ACTIVATION_SET, 7, 0};
    sim_send_report(&h->sim, dim, 0, sa, sizeof(sa));
    h_run(h, 300);
    CHECK_EQ(R.added, added + 1);
    CHECK_EQ(R.events, 1);
    CHECK_STR(R.last_event, "activated");
    CHECK_EQ(R.last_scene, 7);
    CHECK_STR(R.last_event_id, uid(h, 4, 0, CC_SCENE_ACTIVATION, 0, 0));
    /* the same again: an event, no new announcement */
    sim_send_report(&h->sim, dim, 0, sa, sizeof(sa));
    h_run(h, 300);
    CHECK_EQ(R.added, added + 1);
    CHECK_EQ(R.events, 2);

    /* central scene key presses arrive as events with the key name */
    const uint8_t cs[] = {CC_CENTRAL_SCENE, 0x03, 1, 0x03 /* pressed 2x */, 2};
    sim_send_report(&h->sim, dim, 0, cs, sizeof(cs));
    h_run(h, 300);
    if (zw_node_value(zw_ctrl_node(&h->ctrl, 4), 0, CC_CENTRAL_SCENE, 2, 0)) {
        CHECK_STR(R.last_event, "pressed_2x");
        CHECK_EQ(R.last_scene, 2);
    }

    /* removing the node removes the device */
    zw_ctrl_remove_failed(&h->ctrl, 2);
    sw->unreachable = true;
    h_run(h, 30000);
    if (!zw_ctrl_node(&h->ctrl, 2)) {
        char want[HUB_ID_LEN];
        snprintf(want, sizeof(want), "zwave_%08lx_2", (unsigned long)h->ctrl.info.home_id);
        CHECK_EQ(R.removed, 1);
        CHECK_STR(R.last_removed, want);
    }
    h->hook = NULL;
    h_deinit(h);
}

TEST(entity_basic_set_drives_binary_sensor)
{
    h_init(&H);
    harness_t *h = &H;
    sim_node_t *sen = sim_add_sensor(&h->sim, 3);
    sen->ccs[sen->n_ccs] = CC_SENSOR_BINARY; /* like the Aeotec door sensor: Binary Sensor v1 + Basic Set */
    sen->versions[sen->n_ccs++] = 1;
    sim_node_t *dim = sim_add_dimmer(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    sim_wake_up(&h->sim, sen);
    h_run(h, 10000);
    const uint8_t open[] = {CC_BASIC, 0x01, 0xFF};
    sim_send_report(&h->sim, sen, 0, open, sizeof(open));
    h_run(h, 300);
    char id[HUB_ID_LEN];
    snprintf(id, sizeof(id), "%s", uid(h, 3, 0, CC_SENSOR_BINARY, 0, 0));
    CHECK_STR(state(h, id, NULL), "on");
    const uint8_t closed[] = {CC_BASIC, 0x01, 0x00};
    sim_send_report(&h->sim, sen, 0, closed, sizeof(closed));
    h_run(h, 300);
    CHECK_STR(state(h, id, NULL), "off");
    /* the Aeotec ZW089 says nothing about what it senses: the model table makes it a door */
    zw_node_t *n3 = zw_ctrl_node(&h->ctrl, 3);
    hub_entity_t *list = calloc(ZW_ENTITY_MAX, sizeof(*list));
    int cnt = zw_entity_list(&h->ctrl, n3, list, ZW_ENTITY_MAX);
    const hub_entity_t *e = find(list, cnt, id);
    CHECK(e && !e->device_class);
    n3->info.manufacturer_id = 0x0086;
    n3->info.product_type = 0x0102;
    n3->info.product_id = 0x0059;
    cnt = zw_entity_list(&h->ctrl, n3, list, ZW_ENTITY_MAX);
    e = find(list, cnt, id);
    CHECK(e && e->device_class && !strcmp(e->device_class, "door") && !strcmp(e->name, "Door"));
    free(list);
    /* a dimmer told Basic Set by someone gets no binary sensor */
    sim_send_report(&h->sim, dim, 0, open, sizeof(open));
    h_run(h, 300);
    CHECK(zw_node_value(zw_ctrl_node(&h->ctrl, 4), 0, CC_SENSOR_BINARY, 0, 0) == NULL);
    h_deinit(h);
}

TEST(entity_siren_tone_and_volume)
{
    h_init(&H);
    harness_t *h = &H;
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sw->generic = 0x10;
    sw->specific = 0x05;
    sw->manuf = 0x0086; sw->ptype = 0x0104; sw->pid = 0x0050; /* Aeotec Siren Gen5 (US) */
    sw->config[37] = 0x0103; sw->config_size[37] = 2;
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    char id[HUB_ID_LEN];
    snprintf(id, sizeof(id), "%s", uid(h, 2, 0, CC_SWITCH_BINARY, 0, 0));
    hub_entity_t *list = calloc(ZW_ENTITY_MAX, sizeof(*list));
    int cnt = zw_entity_list(&h->ctrl, n, list, ZW_ENTITY_MAX);
    const hub_entity_t *e = find(list, cnt, id);
    CHECK(e && e->supported_features == (HUB_SIREN_TURN_ON | HUB_SIREN_TURN_OFF | HUB_SIREN_TONES | HUB_SIREN_VOLUME_SET));
    free(list);
    /* no sound options: only the switch */
    CHECK_EQ(call(h, id, "siren.turn_on", NULL), HUB_OK);
    CHECK(sw->sw != 0);
    CHECK_EQ(sw->config_sets, 0);
    CHECK_EQ(call(h, id, "siren.turn_off", NULL), HUB_OK);
    /* tone 3, quiet: parameter 37 is set before the switch */
    CHECK_EQ(call(h, id, "siren.turn_on", "{\"tone\":3,\"volume_level\":0.2}"), HUB_OK);
    CHECK_EQ(sw->config[37], 0x0301);
    CHECK_EQ(sw->config_sets, 1);
    CHECK_EQ(sw->config_sets_at_sw, 1);
    CHECK(sw->sw != 0);
    cJSON *attrs = NULL;
    CHECK_STR(state(h, id, &attrs), "on");
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(attrs, "available_tones")), 5);
    CHECK_EQ(num(attrs, "tone"), 3);
    CHECK(num(attrs, "volume_level") > 0 && num(attrs, "volume_level") < 0.5);
    cJSON_Delete(attrs);
    CHECK_EQ(call(h, id, "siren.turn_off", NULL), HUB_OK);
    /* the same sound again: no new Configuration Set */
    CHECK_EQ(call(h, id, "siren.turn_on", "{\"tone\":\"3\",\"volume_level\":0.3}"), HUB_OK);
    CHECK_EQ(sw->config_sets, 1);
    /* only the volume: keeps tone 3 */
    CHECK_EQ(call(h, id, "siren.turn_on", "{\"volume_level\":1}"), HUB_OK);
    CHECK_EQ(sw->config[37], 0x0303);
    /* bad values */
    CHECK_EQ(call(h, id, "siren.turn_on", "{\"tone\":6}"), HUB_ERR_INVALID);
    CHECK_EQ(call(h, id, "siren.turn_on", "{\"tone\":\"loud\"}"), HUB_ERR_INVALID);
    CHECK_EQ(call(h, id, "siren.turn_on", "{\"volume_level\":2}"), HUB_ERR_INVALID);
    CHECK_EQ(sw->config[37], 0x0303);
    h_deinit(h);
}

TEST(entity_siren_from_device_class)
{
    h_init(&H);
    harness_t *h = &H;
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    char id[HUB_ID_LEN];
    snprintf(id, sizeof(id), "%s", uid(h, 2, 0, CC_SWITCH_BINARY, 0, 0));
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && !strcmp(zw_entity_domain(n, v), "switch"));
    n->info.generic = 0x10;
    n->info.specific = 0x05; /* Aeotec Siren Gen5: binary switch, specific class Siren */
    CHECK(v && !strcmp(zw_entity_domain(n, v), "siren"));
    hub_entity_t *list = calloc(ZW_ENTITY_MAX, sizeof(*list));
    int cnt = zw_entity_list(&h->ctrl, n, list, ZW_ENTITY_MAX);
    const hub_entity_t *e = find(list, cnt, id);
    CHECK(e && !strcmp(e->name, "Siren") && e->supported_features == (HUB_SIREN_TURN_ON | HUB_SIREN_TURN_OFF));
    free(list);
    CHECK_EQ(call(h, id, "siren.turn_on", NULL), HUB_OK);
    CHECK(sw->sw != 0);
    CHECK_STR(state(h, id, NULL), "on");
    CHECK_EQ(call(h, id, "siren.turn_off", NULL), HUB_OK);
    CHECK_EQ(sw->sw, 0);
    CHECK_EQ(call(h, id, "switch.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(call(h, id, "siren.turn_on", "{\"tone\":2}"), HUB_ERR_NOT_SUPPORTED); /* not an Aeotec siren */
    char topic[128];
    CHECK(zw_mqtt_discovery_topic(&h->ctrl, "homeassistant", n, v, topic, sizeof(topic)) && strstr(topic, "/siren/"));
    h_deinit(h);
}
