/* MQTT topic/payload mapping and Home Assistant discovery. See zw_mqtt.h. */
#include "zw_mqtt.h"
#include "zw_entity.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "zw_api.h"
#include "zw_defs.h"
#include "zw_internal.h"

static const char *const TMODES[] = {"off", "heat", "cool", "auto", "aux heat", "resume", "fan only", "furnace",
                                     "dry", "moist", "auto changeover", "energy heat", "energy cool", "away"};
#define N_TMODES (sizeof(TMODES) / sizeof(TMODES[0]))

static void value_key(const zw_value_t *v, char *buf, size_t len)
{
    snprintf(buf, len, "%u_%u_%u_%u", v->endpoint, v->cc, v->prop, v->prop2);
}

void zw_mqtt_state_topic(const char *prefix, uint16_t node, const zw_value_t *v, char *buf, size_t len)
{
    char key[24];
    value_key(v, key, sizeof(key));
    snprintf(buf, len, "%s/node%u/%s", prefix, node, key);
}

void zw_mqtt_state_payload(const zw_value_t *v, char *buf, size_t len) { zw_value_format(v, buf, len); }

bool zw_mqtt_value_retained(const zw_value_t *v)
{
    return v->cc != CC_CENTRAL_SCENE && v->cc != CC_SCENE_ACTIVATION; /* presses are events, not state */
}


static uint32_t fnv(uint32_t h, const void *data, size_t len)
{
    const uint8_t *p = data;
    for (size_t i = 0; i < len; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

uint32_t zw_mqtt_device_signature(const zw_node_t *n)
{
    const zw_node_info_t *i = &n->info;
    uint32_t h = 2166136261u;
    h = fnv(h, i->name, strnlen(i->name, sizeof(i->name)));
    h = fnv(h, "|", 1);
    h = fnv(h, i->location, strnlen(i->location, sizeof(i->location)));
    const uint16_t ids[] = {i->manufacturer_id, i->product_type, i->product_id};
    const uint8_t misc[] = {i->app_major, i->app_minor, i->generic, i->ep_count};
    h = fnv(h, ids, sizeof(ids));
    h = fnv(h, misc, sizeof(misc));
    return h ? h : 1;
}

void zw_mqtt_node_status_topic(const char *prefix, uint16_t node, char *buf, size_t len)
{
    snprintf(buf, len, "%s/node%u/status", prefix, node);
}

const char *zw_mqtt_node_status_payload(const zw_node_t *n)
{
    return n->status == ZW_STATUS_DEAD ? "offline" : "online";
}

/* which HA component: the hub entity model decides (zw_entity.c), so MQTT and the hub agree */
static const char *discovery_component(const zw_node_t *n, const zw_value_t *v) { return zw_entity_domain(n, v); }

static void node_dev_id(const zw_ctrl_t *c, uint16_t node, char *buf, size_t len)
{
    snprintf(buf, len, "espdomo_%08lx_%u", (unsigned long)c->info.home_id, node);
}

bool zw_mqtt_discovery_topic(const zw_ctrl_t *c, const char *disc_prefix, const zw_node_t *n, const zw_value_t *v,
                             char *topic, size_t topic_len)
{
    const char *component = discovery_component(n, v);
    if (!component) return false;
    char key[24], dev_id[40];
    value_key(v, key, sizeof(key));
    node_dev_id(c, n->info.id, dev_id, sizeof(dev_id));
    snprintf(topic, topic_len, "%s/%s/%s/%s/config", disc_prefix, component, dev_id, key);
    return true;
}

/* name, unique_id, availability and the device block shared by every entity of a node.
 * node_avail: also unavailable while the node is dead (not for its diagnostics). */
static cJSON *entity_base(const zw_ctrl_t *c, const char *prefix, const zw_node_t *n, const char *key,
                          const char *name, bool node_avail)
{
    char uid[64], dev_id[40], buf[64];
    node_dev_id(c, n->info.id, dev_id, sizeof(dev_id));
    snprintf(uid, sizeof(uid), "%s_%s", dev_id, key);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", name);
    cJSON_AddStringToObject(o, "unique_id", uid);
    cJSON *av = cJSON_AddArrayToObject(o, "availability");
    cJSON *a1 = cJSON_CreateObject();
    snprintf(buf, sizeof(buf), "%s/status", prefix);
    cJSON_AddStringToObject(a1, "topic", buf);
    cJSON_AddItemToArray(av, a1);
    if (node_avail) {
        cJSON *a2 = cJSON_CreateObject();
        zw_mqtt_node_status_topic(prefix, n->info.id, buf, sizeof(buf));
        cJSON_AddStringToObject(a2, "topic", buf);
        cJSON_AddItemToArray(av, a2);
        cJSON_AddStringToObject(o, "availability_mode", "all");
    }
    cJSON *dev = cJSON_AddObjectToObject(o, "device");
    cJSON *ids = cJSON_AddArrayToObject(dev, "identifiers");
    cJSON_AddItemToArray(ids, cJSON_CreateString(dev_id));
    if (n->info.name[0]) {
        cJSON_AddStringToObject(dev, "name", n->info.name);
    } else {
        snprintf(buf, sizeof(buf), "Z-Wave node %u", n->info.id);
        cJSON_AddStringToObject(dev, "name", buf);
    }
    if (n->info.location[0]) cJSON_AddStringToObject(dev, "suggested_area", n->info.location);
    snprintf(buf, sizeof(buf), "0x%04x", n->info.manufacturer_id);
    const char *mname = zw_manufacturer_name(n->info.manufacturer_id);
    cJSON_AddStringToObject(dev, "manufacturer", mname ? mname : buf);
    if (!zw_product_name(n->info.manufacturer_id, n->info.product_id, buf, sizeof(buf)))
        snprintf(buf, sizeof(buf), "%s 0x%04x/0x%04x", zw_generic_class_name(n->info.generic), n->info.product_type,
                 n->info.product_id);
    cJSON_AddStringToObject(dev, "model", buf);
    snprintf(buf, sizeof(buf), "%u.%u", n->info.app_major, n->info.app_minor);
    cJSON_AddStringToObject(dev, "sw_version", buf);
    snprintf(buf, sizeof(buf), "espdomo_%08lx", (unsigned long)c->info.home_id);
    cJSON_AddStringToObject(dev, "via_device", buf);
    return o;
}

/* Z-Wave thermostat mode -> HA climate mode, and back. Modes HA has no word for are left out. */
static const struct {
    uint8_t zw;
    const char *ha;
} CLIMATE_MODES[] = {{0, "off"}, {1, "heat"}, {2, "cool"}, {3, "heat_cool"}, {6, "fan_only"}, {8, "dry"}, {10, "auto"}};
#define N_CLIMATE_MODES (sizeof(CLIMATE_MODES) / sizeof(CLIMATE_MODES[0]))
/* Thermostat Operating State 0..11 -> HA hvac_action */
static const char *const CLIMATE_ACTIONS[] = {"idle",    "heating", "cooling", "fan",     "heating", "cooling",
                                              "fan",     "heating", "heating", "cooling", "heating", "heating"};
#define N_CLIMATE_ACTIONS (sizeof(CLIMATE_ACTIONS) / sizeof(CLIMATE_ACTIONS[0]))

static void topics_of(const char *prefix, uint16_t node, const zw_value_t *v, char *state, size_t slen, char *set,
                      size_t setlen)
{
    zw_mqtt_state_topic(prefix, node, v, state, slen);
    if (set) snprintf(set, setlen, "%s/set", state);
}

/* The setpoints a climate entity shows depend on the mode: one target in heat or cool, a
 * low/high range in auto. Home Assistant expects exactly that (a value on the single topic hides
 * the range and the other way round), so the hub publishes three topics of its own per thermostat,
 * each "None" when it doesn't apply. */
void zw_mqtt_climate_topic(const char *prefix, uint16_t node, uint8_t ep, const char *which, char *buf, size_t len)
{
    snprintf(buf, len, "%s/node%u/climate%u/%s", prefix, node, ep, which);
}

/* the setpoint type the single target means in this mode, 0 = none (off, range, fan only…) */
static uint8_t target_type(const zw_node_t *n, uint8_t ep, int mode)
{
    switch (mode) {
    case 1: case 4: case 7: return 1;                                                  /* heat, aux, furnace */
    case 2: return 2;                                                                  /* cool */
    case 11: return zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 11, 0) ? 11 : 1;      /* energy save heat */
    case 12: return zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 12, 0) ? 12 : 2;      /* energy save cool */
    default: return 0;
    }
}

static bool range_mode(int mode) { return mode == 3 || mode == 10; } /* auto, auto changeover */

void zw_mqtt_climate_payloads(const zw_node_t *n, uint8_t ep, char *target, char *low, char *high, size_t len)
{
    snprintf(target, len, "None");
    snprintf(low, len, "None");
    snprintf(high, len, "None");
    const zw_value_t *m = zw_node_value(n, ep, CC_THERMOSTAT_MODE, 0, 0);
    if (!m) return;
    int mode = (int)m->value;
    uint8_t t = target_type(n, ep, mode);
    const zw_value_t *sp = t ? zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, t, 0) : NULL;
    if (sp) zw_value_format(sp, target, len);
    if (range_mode(mode)) {
        const zw_value_t *h = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 1, 0);
        const zw_value_t *c = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 2, 0);
        if (h) zw_value_format(h, low, len);
        if (c) zw_value_format(c, high, len);
    }
}

/* One climate entity for a thermostat, on its mode value: mode, setpoint(s), current
 * temperature and what it is doing, each from its own value topic. */
static void climate_config(cJSON *o, const char *prefix, const zw_node_t *n, const zw_value_t *mode)
{
    char st[96], set[100], tpl[400];
    uint8_t ep = mode->endpoint;
    uint16_t id = n->info.id;
    topics_of(prefix, id, mode, st, sizeof(st), set, sizeof(set));
    cJSON_AddStringToObject(o, "mode_state_topic", st);
    cJSON_AddStringToObject(o, "mode_command_topic", set);
    cJSON *modes = cJSON_AddArrayToObject(o, "modes");
    const zw_value_t *sup = zw_node_value(n, ep, CC_THERMOSTAT_MODE, THERMO_PROP_SUPPORTED, 0);
    uint32_t mask = sup && sup->value ? (uint32_t)sup->value : 0xFFFFFFFF;
    int k = snprintf(tpl, sizeof(tpl), "{{ {");
    for (size_t i = 0; i < N_CLIMATE_MODES; i++) {
        if (mask & (1u << CLIMATE_MODES[i].zw)) cJSON_AddItemToArray(modes, cJSON_CreateString(CLIMATE_MODES[i].ha));
        k += snprintf(tpl + k, sizeof(tpl) - (size_t)k, "%s%u:'%s'", i ? "," : "", CLIMATE_MODES[i].zw,
                      CLIMATE_MODES[i].ha);
    }
    snprintf(tpl + k, sizeof(tpl) - (size_t)k, "}.get(value | int, 'None') }}");
    cJSON_AddStringToObject(o, "mode_state_template", tpl);
    k = snprintf(tpl, sizeof(tpl), "{{ {");
    for (size_t i = 0; i < N_CLIMATE_MODES; i++) {
        k += snprintf(tpl + k, sizeof(tpl) - (size_t)k, "%s'%s':%u", i ? "," : "", CLIMATE_MODES[i].ha,
                      CLIMATE_MODES[i].zw);
    }
    snprintf(tpl + k, sizeof(tpl) - (size_t)k, "}[value] }}");
    cJSON_AddStringToObject(o, "mode_command_template", tpl);

    const zw_value_t *heat = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 1, 0);
    const zw_value_t *cool = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 2, 0);
    const zw_value_t *sp = heat ? heat : cool;
    bool f = sp ? sp->scale == 1 : false;
    if (sp) {
        zw_mqtt_climate_topic(prefix, id, ep, "target", st, sizeof(st));
        snprintf(set, sizeof(set), "%s/set", st);
        cJSON_AddStringToObject(o, "temperature_state_topic", st);
        cJSON_AddStringToObject(o, "temperature_command_topic", set);
    }
    if (heat && cool && (mask & ((1u << 3) | (1u << 10)))) {
        zw_mqtt_climate_topic(prefix, id, ep, "low", st, sizeof(st));
        snprintf(set, sizeof(set), "%s/set", st);
        cJSON_AddStringToObject(o, "temperature_low_state_topic", st);
        cJSON_AddStringToObject(o, "temperature_low_command_topic", set);
        zw_mqtt_climate_topic(prefix, id, ep, "high", st, sizeof(st));
        snprintf(set, sizeof(set), "%s/set", st);
        cJSON_AddStringToObject(o, "temperature_high_state_topic", st);
        cJSON_AddStringToObject(o, "temperature_high_command_topic", set);
    }
    cJSON_AddStringToObject(o, "temperature_unit", f ? "F" : "C");
    cJSON_AddNumberToObject(o, "min_temp", f ? 40 : 5);
    cJSON_AddNumberToObject(o, "max_temp", f ? 95 : 35);
    cJSON_AddNumberToObject(o, "temp_step", 0.5);
    cJSON_AddNumberToObject(o, "precision", 0.5);

    const zw_value_t *cur = zw_node_value(n, ep, CC_SENSOR_MULTILEVEL, 1, 0);
    if (!cur && ep) cur = zw_node_value(n, 0, CC_SENSOR_MULTILEVEL, 1, 0);
    if (cur) {
        topics_of(prefix, id, cur, st, sizeof(st), NULL, 0);
        cJSON_AddStringToObject(o, "current_temperature_topic", st);
        /* the sensor may use the other scale than the setpoints (21 °C next to 67 °F setpoints) */
        if (f && cur->scale == 0)
            cJSON_AddStringToObject(o, "current_temperature_template", "{{ (value | float * 1.8 + 32) | round(1) }}");
        else if (!f && cur->scale == 1)
            cJSON_AddStringToObject(o, "current_temperature_template", "{{ ((value | float - 32) / 1.8) | round(1) }}");
    }
    const zw_value_t *fan = zw_node_value(n, ep, CC_THERMOSTAT_FAN_MODE, 0, 0);
    if (fan) {
        static const char *const FANS[] = {"auto", "on", "auto_high", "on_high", "auto_medium", "on_medium",
                                           "circulation", "humidity_circulation", "left_right", "up_down", "quiet",
                                           "external_circulation"};
        const zw_value_t *fs = zw_node_value(n, ep, CC_THERMOSTAT_FAN_MODE, THERMO_PROP_SUPPORTED, 0);
        uint32_t fmask = fs && fs->value ? (uint32_t)fs->value : 0x3;
        topics_of(prefix, id, fan, st, sizeof(st), set, sizeof(set));
        cJSON_AddStringToObject(o, "fan_mode_state_topic", st);
        cJSON_AddStringToObject(o, "fan_mode_command_topic", set);
        cJSON *fm = cJSON_AddArrayToObject(o, "fan_modes");
        k = snprintf(tpl, sizeof(tpl), "{%% set f = [");
        for (size_t i = 0; i < sizeof(FANS) / sizeof(FANS[0]); i++) {
            if (fmask & (1u << i)) cJSON_AddItemToArray(fm, cJSON_CreateString(FANS[i]));
            k += snprintf(tpl + k, sizeof(tpl) - (size_t)k, "%s'%s'", i ? "," : "", FANS[i]);
        }
        snprintf(tpl + k, sizeof(tpl) - (size_t)k, "] %%}{{ f[value | int] if value | int < f | length else 'auto' }}");
        cJSON_AddStringToObject(o, "fan_mode_state_template", tpl);
        k = snprintf(tpl, sizeof(tpl), "{{ [");
        for (size_t i = 0; i < sizeof(FANS) / sizeof(FANS[0]); i++)
            k += snprintf(tpl + k, sizeof(tpl) - (size_t)k, "%s'%s'", i ? "," : "", FANS[i]);
        snprintf(tpl + k, sizeof(tpl) - (size_t)k, "].index(value) }}");
        cJSON_AddStringToObject(o, "fan_mode_command_template", tpl);
    }
    const zw_value_t *op = zw_node_value(n, ep, CC_THERMOSTAT_OP_STATE, 0, 0);
    if (op) {
        topics_of(prefix, id, op, st, sizeof(st), NULL, 0);
        cJSON_AddStringToObject(o, "action_topic", st);
        k = snprintf(tpl, sizeof(tpl), "{%% set a = [");
        for (size_t i = 0; i < N_CLIMATE_ACTIONS; i++) {
            k += snprintf(tpl + k, sizeof(tpl) - (size_t)k, "%s'%s'", i ? "," : "", CLIMATE_ACTIONS[i]);
        }
        snprintf(tpl + k, sizeof(tpl) - (size_t)k, "] %%}{{ a[value | int] if value | int < a | length else 'idle' }}");
        cJSON_AddStringToObject(o, "action_template", tpl);
    }
}

bool zw_mqtt_climate_input(const zw_value_t *v)
{
    return v->cc == CC_THERMOSTAT_SETPOINT || v->cc == CC_THERMOSTAT_OP_STATE || v->cc == CC_THERMOSTAT_FAN_MODE ||
           (v->cc == CC_SENSOR_MULTILEVEL && v->prop == 1);
}

cJSON *zw_mqtt_discovery(const zw_ctrl_t *c, const char *prefix, const char *disc_prefix, const zw_node_t *n,
                         const zw_value_t *v, char *topic, size_t topic_len)
{
    if (!zw_mqtt_discovery_topic(c, disc_prefix, n, v, topic, topic_len)) return NULL;
    const char *component = discovery_component(n, v);

    char key[24], state[96], set[100], name[48];
    value_key(v, key, sizeof(key));
    topics_of(prefix, n->info.id, v, state, sizeof(state), set, sizeof(set));
    if (v->cc == CC_THERMOSTAT_MODE) snprintf(name, sizeof(name), "Thermostat");
    else zw_value_label(v, name, sizeof(name));
    if (v->endpoint && n->info.ep_count) {
        size_t l = strlen(name);
        snprintf(name + l, sizeof(name) - l, " %u", v->endpoint);
    }
    cJSON *o = entity_base(c, prefix, n, key, name, true);
    if (v->cc != CC_THERMOSTAT_MODE) cJSON_AddStringToObject(o, "state_topic", state);

    const char *unit = zw_value_unit(v);
    switch (v->cc) {
    case CC_SWITCH_BINARY:
        cJSON_AddStringToObject(o, "command_topic", set);
        cJSON_AddStringToObject(o, "state_on", "1");
        cJSON_AddStringToObject(o, "state_off", "0");
        break;
    case CC_SWITCH_MULTILEVEL:
        if (!strcmp(component, "cover")) {
            /* 0 closed .. 99 open; no stop (Stop Level Change isn't sent) */
            cJSON_DeleteItemFromObject(o, "state_topic");
            cJSON_AddStringToObject(o, "command_topic", set);
            cJSON_AddStringToObject(o, "position_topic", state);
            cJSON_AddStringToObject(o, "set_position_topic", set);
            cJSON_AddNumberToObject(o, "position_open", 99);
            cJSON_AddNumberToObject(o, "position_closed", 0);
            cJSON_AddStringToObject(o, "payload_open", "99");
            cJSON_AddStringToObject(o, "payload_close", "0");
            cJSON_AddNullToObject(o, "payload_stop");
            cJSON_AddStringToObject(o, "device_class", "shade");
        } else if (!strcmp(component, "fan")) {
            cJSON_AddStringToObject(o, "command_topic", set);
            cJSON_AddStringToObject(o, "state_value_template", "{{ 'ON' if value | int > 0 else 'OFF' }}");
            cJSON_AddStringToObject(o, "percentage_command_topic", set);
            cJSON_AddStringToObject(o, "percentage_state_topic", state);
            cJSON_AddNumberToObject(o, "speed_range_min", 1);
            cJSON_AddNumberToObject(o, "speed_range_max", 99);
        } else {
            cJSON_AddStringToObject(o, "command_topic", set);
            cJSON_AddStringToObject(o, "state_value_template", "{{ 'ON' if value | int > 0 else 'OFF' }}");
            cJSON_AddStringToObject(o, "brightness_command_topic", set);
            cJSON_AddStringToObject(o, "brightness_state_topic", state);
            cJSON_AddNumberToObject(o, "brightness_scale", 99);
            cJSON_AddStringToObject(o, "on_command_type", "brightness");
        }
        break;
    case CC_BASIC: /* sensor that reports with Basic Set (basic_is_sensor) */
        cJSON_AddStringToObject(o, "value_template", "{{ 'ON' if value | int > 0 else 'OFF' }}");
        break;
    case CC_SENSOR_MULTILEVEL:
    case CC_METER:
    case CC_BATTERY: {
        /* Home Assistant spells lux "lx" (the only unit it accepts for illuminance) */
        if (*unit) cJSON_AddStringToObject(o, "unit_of_measurement", !strcmp(unit, "lux") ? "lx" : unit);
        const char *dc = zw_entity_sensor_class(v);
        if (dc) cJSON_AddStringToObject(o, "device_class", dc);
        bool total = v->cc == CC_METER && (!strcmp(unit, "kWh") || !strcmp(unit, "m³") || !strcmp(unit, "kVAh"));
        cJSON_AddStringToObject(o, "state_class", total ? "total_increasing" : "measurement");
        if (v->cc == CC_BATTERY) cJSON_AddStringToObject(o, "entity_category", "diagnostic");
        break;
    }
    case CC_SENSOR_BINARY: {
        cJSON_AddStringToObject(o, "payload_on", "1");
        cJSON_AddStringToObject(o, "payload_off", "0");
        const char *dc = zw_entity_binary_class(n, v); /* sensor type, or the device model */
        if (dc) cJSON_AddStringToObject(o, "device_class", dc);
        break;
    }
    case CC_NOTIFICATION: {
        /* The value is the type's last event. Only the events that mean what the device class
         * says turn it on (as value_display has them): a tamper event (Home Security 3) is not
         * motion, a smoke test (Smoke 3) is not smoke. 0 = idle. */
        const char *dc = "problem", *tpl = "{{ 'ON' if value | int != 0 else 'OFF' }}";
        switch (v->prop) {
        case 6: dc = "door"; tpl = "{{ 'ON' if value | int == 22 else 'OFF' }}"; break; /* 22 open, 23 closed */
        case 7: dc = "motion"; tpl = "{{ 'ON' if value | int in [7, 8] else 'OFF' }}"; break;
        case 5: dc = "moisture"; tpl = "{{ 'ON' if value | int in [1, 2] else 'OFF' }}"; break;
        case 1: dc = "smoke"; tpl = "{{ 'ON' if value | int in [1, 2] else 'OFF' }}"; break;
        case 2: dc = "carbon_monoxide"; tpl = "{{ 'ON' if value | int in [1, 2] else 'OFF' }}"; break;
        default: break;
        }
        cJSON_AddStringToObject(o, "device_class", dc);
        cJSON_AddStringToObject(o, "value_template", tpl);
        break;
    }
    case CC_THERMOSTAT_SETPOINT: {
        bool f = v->scale == 1;
        cJSON_AddStringToObject(o, "command_topic", set);
        cJSON_AddNumberToObject(o, "min", f ? 40 : 5);
        cJSON_AddNumberToObject(o, "max", f ? 95 : 35);
        cJSON_AddNumberToObject(o, "step", 0.5);
        cJSON_AddStringToObject(o, "unit_of_measurement", unit);
        cJSON_AddStringToObject(o, "device_class", "temperature");
        break;
    }
    case CC_CENTRAL_SCENE: { /* key attribute 0..6 -> HA event type */
        static const char *const keys[] = {"pressed", "released", "held", "pressed_2x", "pressed_3x",
                                           "pressed_4x", "pressed_5x"};
        cJSON *types = cJSON_AddArrayToObject(o, "event_types");
        for (int i = 0; i < 7; i++) cJSON_AddItemToArray(types, cJSON_CreateString(keys[i]));
        cJSON_AddStringToObject(o, "device_class", "button");
        cJSON_AddStringToObject(o, "value_template",
                                "{\"event_type\":\"{{ ['pressed','released','held','pressed_2x','pressed_3x',"
                                "'pressed_4x','pressed_5x'][value | int] | default('pressed') }}\"}");
        break;
    }
    case CC_THERMOSTAT_MODE:
        climate_config(o, prefix, n, v);
        break;
    case CC_SCENE_ACTIVATION: { /* older remotes: "scene N" */
        cJSON *types = cJSON_AddArrayToObject(o, "event_types");
        cJSON_AddItemToArray(types, cJSON_CreateString("activated"));
        cJSON_AddStringToObject(o, "device_class", "button");
        cJSON_AddStringToObject(o, "value_template", "{\"event_type\":\"activated\",\"scene\":{{ value | int }}}");
        break;
    }
    }
    return o;
}

typedef struct {
    const char *key, *component, *name, *field, *unit, *dev_class, *category, *icon;
} gw_entity_t;

const char *const ZW_MQTT_NOTIFY_TYPES[] = {"notification", "low_battery", "battery_ok", "not_responding", "responding", NULL};

static const gw_entity_t GW[ZW_MQTT_GATEWAY_ENTITIES] = {
    {"uptime", "sensor", "Uptime", "uptime_s", "s", "duration", "diagnostic", NULL},
    {"heap", "sensor", "Free memory", "heap_kb", "KB", NULL, "diagnostic", "mdi:memory"},
    {"rssi", "sensor", "WiFi signal", "rssi", "dBm", "signal_strength", "diagnostic", NULL},
    {"nodes", "sensor", "Devices", "nodes", NULL, NULL, "diagnostic", "mdi:z-wave"},
    {"inclusion", "sensor", "Inclusion", "inclusion", NULL, NULL, NULL, "mdi:plus-network"},
    {"include", "button", "Add device", NULL, NULL, NULL, NULL, "mdi:plus-circle"},
    {"exclude", "button", "Remove device", NULL, NULL, NULL, NULL, "mdi:minus-circle"},
    {"stop", "button", "Stop add/remove", NULL, NULL, NULL, NULL, "mdi:stop-circle"},
    {"heal", "button", "Heal network", NULL, NULL, NULL, "config", "mdi:wrench"},
    {"backup", "button", "Back up controller", NULL, NULL, NULL, "config", "mdi:content-save"},
    {"notify", "event", "Notification", NULL, NULL, NULL, NULL, "mdi:bell"}, /* <prefix>/notify */
};

void zw_mqtt_gateway_state_topic(const char *prefix, char *buf, size_t len)
{
    snprintf(buf, len, "%s/gateway/state", prefix);
}

cJSON *zw_mqtt_gateway_discovery(const zw_ctrl_t *c, const char *prefix, const char *disc_prefix, int i,
                                 const char *sw_version, char *topic, size_t topic_len)
{
    if (i < 0 || i >= ZW_MQTT_GATEWAY_ENTITIES || !c->info.home_id) return NULL;
    const gw_entity_t *g = &GW[i];
    char dev_id[32], buf[128];
    snprintf(dev_id, sizeof(dev_id), "espdomo_%08lx", (unsigned long)c->info.home_id);
    snprintf(topic, topic_len, "%s/%s/%s/gw_%s/config", disc_prefix, g->component, dev_id, g->key);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", g->name);
    snprintf(buf, sizeof(buf), "%s_gw_%s", dev_id, g->key);
    cJSON_AddStringToObject(o, "unique_id", buf);
    snprintf(buf, sizeof(buf), "%s/status", prefix);
    cJSON_AddStringToObject(o, "availability_topic", buf);
    if (!strcmp(g->component, "event")) {
        /* the hub's notifications: {"event_type","title","message","time", "device"?} */
        snprintf(buf, sizeof(buf), "%s/notify", prefix);
        cJSON_AddStringToObject(o, "state_topic", buf);
        cJSON *types = cJSON_AddArrayToObject(o, "event_types");
        for (int k = 0; ZW_MQTT_NOTIFY_TYPES[k]; k++) cJSON_AddItemToArray(types, cJSON_CreateString(ZW_MQTT_NOTIFY_TYPES[k]));
    } else if (g->field) {
        zw_mqtt_gateway_state_topic(prefix, buf, sizeof(buf));
        cJSON_AddStringToObject(o, "state_topic", buf);
        snprintf(buf, sizeof(buf), "{{ value_json.%s }}", g->field);
        cJSON_AddStringToObject(o, "value_template", buf);
        if (g->unit) {
            cJSON_AddStringToObject(o, "unit_of_measurement", g->unit);
            cJSON_AddStringToObject(o, "state_class", "measurement");
        }
    } else {
        snprintf(buf, sizeof(buf), "%s/gateway/%s/set", prefix, g->key);
        cJSON_AddStringToObject(o, "command_topic", buf);
        cJSON_AddStringToObject(o, "payload_press", "1");
    }
    if (g->dev_class) cJSON_AddStringToObject(o, "device_class", g->dev_class);
    if (g->category) cJSON_AddStringToObject(o, "entity_category", g->category);
    if (g->icon) cJSON_AddStringToObject(o, "icon", g->icon);
    cJSON *dev = cJSON_AddObjectToObject(o, "device");
    cJSON *ids = cJSON_AddArrayToObject(dev, "identifiers");
    cJSON_AddItemToArray(ids, cJSON_CreateString(dev_id));
    cJSON_AddStringToObject(dev, "name", "EspDomo controller");
    cJSON_AddStringToObject(dev, "manufacturer", "EspDomo");
    snprintf(buf, sizeof(buf), "ESP32-S3 + %s", c->info.version[0] ? c->info.version : "Z-Wave stick");
    cJSON_AddStringToObject(dev, "model", buf);
    if (sw_version) cJSON_AddStringToObject(dev, "sw_version", sw_version);
    return o;
}

cJSON *zw_mqtt_gateway_state(const zw_ctrl_t *c)
{
    cJSON *o = cJSON_CreateObject();
    char hid[12];
    snprintf(hid, sizeof(hid), "%08lx", (unsigned long)c->info.home_id);
    cJSON_AddStringToObject(o, "home_id", hid);
    cJSON_AddNumberToObject(o, "nodes", c->node_count);
    cJSON_AddStringToObject(o, "inclusion", zw_incl_state_str(c->incl_state));
    cJSON_AddBoolToObject(o, "healing", c->heal_all);
    return o;
}

/* ---- per-node entities that aren't a value: diagnostics and buttons ---- */

typedef struct {
    const char *key, *component, *name, *field, *unit, *dev_class, *category, *icon;
    uint8_t needs_cc; /* 0 = every node */
} node_extra_t;

static const node_extra_t NX[ZW_MQTT_NODE_EXTRAS] = {
    {"status", "sensor", "Node status", "status", NULL, NULL, "diagnostic", "mdi:heart-pulse", 0},
    {"rssi", "sensor", "Signal strength", "rssi", "dBm", "signal_strength", "diagnostic", NULL, 0},
    {"identify", "button", "Identify", NULL, NULL, "identify", "config", NULL, CC_INDICATOR},
    {"refresh", "button", "Refresh values", NULL, NULL, NULL, "config", "mdi:refresh", 0},
    {"battery_low", "binary_sensor", "Battery low", NULL, NULL, "battery", "diagnostic", NULL, CC_BATTERY},
};

void zw_mqtt_node_diag_topic(const char *prefix, uint16_t node, char *buf, size_t len)
{
    snprintf(buf, len, "%s/node%u/diag", prefix, node);
}

cJSON *zw_mqtt_node_diag(const zw_node_t *n)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "status", zw_node_status_str(n->status));
    if (n->rssi_valid) cJSON_AddNumberToObject(o, "rssi", n->rssi);
    else cJSON_AddNullToObject(o, "rssi");
    return o;
}

cJSON *zw_mqtt_node_extra(const zw_ctrl_t *c, const char *prefix, const char *disc_prefix, const zw_node_t *n,
                          int i, char *topic, size_t topic_len)
{
    if (i < 0 || i >= ZW_MQTT_NODE_EXTRAS) return NULL;
    const node_extra_t *x = &NX[i];
    if (x->needs_cc && !zw_node_has_cc(n, 0, x->needs_cc)) return NULL;
    char dev_id[40], key[24], buf[100];
    node_dev_id(c, n->info.id, dev_id, sizeof(dev_id));
    snprintf(key, sizeof(key), "x_%s", x->key);
    snprintf(topic, topic_len, "%s/%s/%s/%s/config", disc_prefix, x->component, dev_id, key);
    /* diagnostics stay available while the node is dead: that's what they report */
    cJSON *o = entity_base(c, prefix, n, key, x->name, x->field == NULL && x->needs_cc != CC_BATTERY);
    if (x->field) {
        zw_mqtt_node_diag_topic(prefix, n->info.id, buf, sizeof(buf));
        cJSON_AddStringToObject(o, "state_topic", buf);
        snprintf(buf, sizeof(buf), "{{ value_json.%s }}", x->field);
        cJSON_AddStringToObject(o, "value_template", buf);
        if (x->unit) {
            cJSON_AddStringToObject(o, "unit_of_measurement", x->unit);
            cJSON_AddStringToObject(o, "state_class", "measurement");
        }
    } else if (!strcmp(x->component, "button")) {
        snprintf(buf, sizeof(buf), "%s/node%u/%s/set", prefix, n->info.id, x->key);
        cJSON_AddStringToObject(o, "command_topic", buf);
        cJSON_AddStringToObject(o, "payload_press", "1");
    } else { /* battery_low: from the battery level (0xFF "low battery" is stored as 0) */
        zw_value_t bat = {.cc = CC_BATTERY};
        zw_mqtt_state_topic(prefix, n->info.id, &bat, buf, sizeof(buf));
        cJSON_AddStringToObject(o, "state_topic", buf);
        cJSON_AddStringToObject(o, "value_template", "{{ 'ON' if value | int <= 10 else 'OFF' }}");
    }
    if (x->dev_class) cJSON_AddStringToObject(o, "device_class", x->dev_class);
    if (x->category) cJSON_AddStringToObject(o, "entity_category", x->category);
    if (x->icon) cJSON_AddStringToObject(o, "icon", x->icon);
    return o;
}

static zw_status_t node_cmd(zw_ctrl_t *c, uint16_t node, const char *cmd)
{
    if (!zw_ctrl_node(c, node)) return ZW_ERR_INVALID;
    if (!strcmp(cmd, "identify")) return zw_ctrl_identify(c, node);
    if (!strcmp(cmd, "refresh")) return zw_ctrl_refresh(c, node);
    return ZW_ERR_INVALID;
}

static zw_status_t gateway_cmd(zw_ctrl_t *c, const char *cmd)
{
    if (!strcmp(cmd, "include")) return zw_ctrl_start_inclusion(c);
    if (!strcmp(cmd, "exclude")) return zw_ctrl_start_exclusion(c);
    if (!strcmp(cmd, "stop")) return zw_ctrl_stop_inclusion(c);
    if (!strcmp(cmd, "heal")) return zw_ctrl_heal_network(c);
    if (!strcmp(cmd, "backup")) return zw_ctrl_nvm_backup(c);
    return ZW_ERR_INVALID;
}

zw_status_t zw_mqtt_handle_set(zw_ctrl_t *c, const char *prefix, const char *topic, const char *payload,
                               size_t payload_len)
{
    size_t pl = strlen(prefix);
    if (!strncmp(topic, prefix, pl) && !strncmp(topic + pl, "/gateway/", 9)) {
        char cmd[12];
        const char *k = topic + pl + 9, *slash = strchr(k, '/');
        if (!slash || strcmp(slash, "/set") || (size_t)(slash - k) >= sizeof(cmd)) return ZW_ERR_INVALID;
        memcpy(cmd, k, (size_t)(slash - k));
        cmd[slash - k] = 0;
        return gateway_cmd(c, cmd);
    }
    if (strncmp(topic, prefix, pl) || strncmp(topic + pl, "/node", 5)) return ZW_ERR_INVALID;
    unsigned node, ep, cc, prop, prop2;
    char tail[8], word[16];
    int used = 0;
    /* the climate entity's target / low / high: the setpoint they mean now */
    if (sscanf(topic + pl + 5, "%u/climate%u/%15[a-z]/set%n", &node, &ep, word, &used) == 3 && used &&
        topic[pl + 5 + used] == 0) {
        const zw_node_t *n = node && node <= 4000 && ep <= 127 ? zw_ctrl_node(c, (uint16_t)node) : NULL;
        const zw_value_t *m = n ? zw_node_value(n, (uint8_t)ep, CC_THERMOSTAT_MODE, 0, 0) : NULL;
        uint8_t type = !strcmp(word, "low") ? 1 : !strcmp(word, "high") ? 2
                     : !strcmp(word, "target") && m ? target_type(n, (uint8_t)ep, (int)m->value) : 0;
        char p[24];
        if (!n || !type || payload_len >= sizeof(p)) return ZW_ERR_INVALID;
        memcpy(p, payload, payload_len);
        p[payload_len] = 0;
        char *end;
        double d = strtod(p, &end);
        while (*end && isspace((unsigned char)*end)) end++;
        if (end == p || *end || d < -100 || d > 200) return ZW_ERR_INVALID;
        const zw_value_t *cur = zw_node_value(n, (uint8_t)ep, CC_THERMOSTAT_SETPOINT, type, 0);
        if (!cur) return ZW_ERR_INVALID;
        d *= 10; /* degrees -> tenths */
        return zw_ctrl_set_value(c, (uint16_t)node, (uint8_t)ep, CC_THERMOSTAT_SETPOINT, type,
                                 (int32_t)(d < 0 ? d - 0.5 : d + 0.5), cur->size);
    }
    if (sscanf(topic + pl + 5, "%u/%15[a-z_]/set%n", &node, word, &used) == 2 && used &&
        topic[pl + 5 + used] == 0) {
        if (node == 0 || node > 4000) return ZW_ERR_INVALID;
        return node_cmd(c, (uint16_t)node, word);
    }
    if (sscanf(topic + pl + 5, "%u/%u_%u_%u_%u/%7s", &node, &ep, &cc, &prop, &prop2, tail) != 6 ||
        strcmp(tail, "set") || node == 0 || node > 4000 || ep > 127 || cc > 255 || prop > 255) {
        return ZW_ERR_INVALID;
    }
    char p[32];
    if (payload_len >= sizeof(p)) return ZW_ERR_INVALID;
    memcpy(p, payload, payload_len);
    p[payload_len] = 0;
    while (payload_len && isspace((unsigned char)p[payload_len - 1])) p[--payload_len] = 0;

    int32_t value;
    if (!strcasecmp(p, "on") || !strcasecmp(p, "true")) {
        value = cc == CC_SWITCH_BINARY ? 1 : 255;
    } else if (!strcasecmp(p, "off") || !strcasecmp(p, "false")) {
        value = 0;
    } else if (cc == CC_THERMOSTAT_MODE && isalpha((unsigned char)p[0])) {
        value = -1;
        for (size_t i = 0; i < N_TMODES; i++) {
            if (!strcasecmp(p, TMODES[i])) value = (int32_t)i;
        }
        if (value < 0) return ZW_ERR_INVALID;
    } else {
        char *end;
        double d = strtod(p, &end);
        if (end == p || *end || d < -1e7 || d > 1e8) return ZW_ERR_INVALID;
        if (cc == CC_THERMOSTAT_SETPOINT) d *= 10; /* degrees -> tenths */
        value = (int32_t)(d < 0 ? d - 0.5 : d + 0.5);
    }
    const zw_node_t *n = zw_ctrl_node(c, (uint16_t)node);
    const zw_value_t *cur = n ? zw_node_value(n, (uint8_t)ep, (uint8_t)cc, (uint8_t)prop, (uint8_t)prop2) : NULL;
    return zw_ctrl_set_value(c, (uint16_t)node, (uint8_t)ep, (uint8_t)cc, (uint8_t)prop, value,
                             cur ? cur->size : 0);
}
