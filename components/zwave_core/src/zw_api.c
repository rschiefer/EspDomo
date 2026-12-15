#include "zw_api.h"
#include "zw_entity.h"
#include "hub_registry.h"
#include "hub_auto.h"
#include "hub_group.h"
#include "hub_helper.h"
#include "hub_scene.h"
#include "hub_alarm.h"
#include "hub_history.h"
#include "hub_stats.h"
#include "hub_watch.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "cJSON.h"
#include "zw_internal.h"

/* ------------------------------------------------------------------------- */
/* event log                                                                  */

void zw_event_log_init(zw_event_log_t *log)
{
    memset(log, 0, sizeof(*log));
    log->next_seq = 1;
}

void zw_event_log_push(zw_event_log_t *log, const zw_event_t *ev, uint32_t time_s)
{
    zw_event_rec_t *r = &log->recs[log->next_seq % ZW_EVENT_LOG_LEN];
    memset(r, 0, sizeof(*r));
    r->seq = log->next_seq++;
    r->time_s = time_s;
    r->type = (uint8_t)ev->type;
    r->node_id = ev->node_id;
    if (ev->value) {
        r->has_value = true;
        r->value = *ev->value;
    }
    if (ev->text) snprintf(r->text, sizeof(r->text), "%s", ev->text);
}

/* ------------------------------------------------------------------------- */
/* names / units                                                              */

const char *zw_generic_class_name(uint8_t g)
{
    switch (g) {
    case 0x01: return "Remote Controller";
    case 0x02: return "Static Controller";
    case 0x03: return "AV Control Point";
    case 0x04: return "Display";
    case 0x05: return "Network Extender";
    case 0x06: return "Appliance";
    case 0x07: return "Notification Sensor";
    case 0x08: return "Thermostat";
    case 0x09: return "Window Covering";
    case 0x0F: return "Repeater Slave";
    case 0x10: return "Binary Switch";
    case 0x11: return "Multilevel Switch";
    case 0x12: return "Remote Switch";
    case 0x13: return "Toggle Switch";
    case 0x15: return "Zensor Net";
    case 0x16: return "Ventilation";
    case 0x17: return "Security Panel";
    case 0x18: return "Wall Controller";
    case 0x20: return "Binary Sensor";
    case 0x21: return "Multilevel Sensor";
    case 0x30: return "Pulse Meter";
    case 0x31: return "Meter";
    case 0x40: return "Entry Control";
    case 0x50: return "Semi Interoperable";
    case 0xA1: return "Alarm Sensor";
    case 0xFF: return "Non Interoperable";
    default: return "Unknown";
    }
}

static const char *sensor_name(uint8_t type)
{
    switch (type) {
    case 1: return "Temperature";
    case 2: return "General purpose";
    case 3: return "Illuminance";
    case 4: return "Power";
    case 5: return "Humidity";
    case 6: return "Velocity";
    case 7: return "Direction";
    case 8: return "Atmospheric pressure";
    case 9: return "Barometric pressure";
    case 10: return "Solar radiation";
    case 11: return "Dew point";
    case 12: return "Rain rate";
    case 13: return "Tide level";
    case 14: return "Weight";
    case 15: return "Voltage";
    case 16: return "Current";
    case 17: return "CO2 level";
    case 18: return "Air flow";
    case 19: return "Tank capacity";
    case 20: return "Distance";
    case 23: return "Water temperature";
    case 24: return "Soil temperature";
    case 27: return "Ultraviolet";
    case 31: return "Moisture";
    case 40: return "Loudness";
    case 56: return "Water flow";
    default: return "Sensor";
    }
}

static const char *notification_name(uint8_t type)
{
    switch (type) {
    case 1: return "Smoke alarm";
    case 2: return "CO alarm";
    case 3: return "CO2 alarm";
    case 4: return "Heat alarm";
    case 5: return "Water alarm";
    case 6: return "Access control";
    case 7: return "Home security";
    case 8: return "Power management";
    case 9: return "System";
    case 10: return "Emergency alarm";
    case 11: return "Clock";
    case 12: return "Appliance";
    case 13: return "Home health";
    case 14: return "Siren";
    case 15: return "Water valve";
    case 16: return "Weather alarm";
    case 17: return "Irrigation";
    case 18: return "Gas alarm";
    default: return "Notification";
    }
}

static const char *meter_name(uint8_t type)
{
    switch (type) {
    case 1: return "Electric";
    case 2: return "Gas";
    case 3: return "Water";
    case 4: return "Heating";
    case 5: return "Cooling";
    default: return "Meter";
    }
}

const char *zw_value_label(const zw_value_t *v, char *buf, size_t len)
{
    switch (v->cc) {
    case CC_BASIC: snprintf(buf, len, "Level"); break;
    case CC_SWITCH_BINARY: snprintf(buf, len, "Switch"); break;
    case CC_SWITCH_MULTILEVEL: snprintf(buf, len, "Dimmer"); break;
    case CC_SENSOR_BINARY: snprintf(buf, len, "Binary sensor"); break;
    case CC_SENSOR_MULTILEVEL: snprintf(buf, len, "%s", sensor_name(v->prop)); break;
    case CC_METER: {
        const char *u = zw_value_unit(v);
        snprintf(buf, len, "%s meter%s%s%s", meter_name(v->prop), *u ? " " : "", u,
                 (v->prop2 & 0x80) ? " (export)" : "");
        break;
    }
    case CC_NOTIFICATION:
        if (v->prop) snprintf(buf, len, "%s", notification_name(v->prop));
        else snprintf(buf, len, "Alarm %u", v->prop2);
        break;
    case CC_BATTERY: snprintf(buf, len, "Battery"); break;
    case CC_CENTRAL_SCENE: snprintf(buf, len, "Scene %u", v->prop); break;
    case CC_SCENE_ACTIVATION: snprintf(buf, len, "Scene activated"); break;
    case CC_CONFIGURATION: snprintf(buf, len, "Parameter %u", v->prop); break;
    case CC_COLOR_SWITCH: {
        static const char *names[] = {"Warm white", "Cold white", "Red", "Green", "Blue"};
        snprintf(buf, len, "%s", v->prop <= 4 ? names[v->prop] : "Color");
        break;
    }
    case CC_THERMOSTAT_MODE:
        snprintf(buf, len, "%s", v->prop == THERMO_PROP_SUPPORTED ? "Thermostat modes supported" : "Thermostat mode");
        break;
    case CC_THERMOSTAT_FAN_MODE:
        snprintf(buf, len, "%s", v->prop == THERMO_PROP_SUPPORTED ? "Fan modes supported" : "Fan mode");
        break;
    case CC_THERMOSTAT_FAN_STATE: snprintf(buf, len, "Fan state"); break;
    case CC_THERMOSTAT_OP_STATE: snprintf(buf, len, "Thermostat state"); break;
    case CC_THERMOSTAT_SETPOINT: {
        /* Thermostat Setpoint types (SDS13781): 3-6 are unused */
        static const char *const SP[] = {NULL, "Heating", "Cooling", NULL, NULL, NULL, NULL, "Furnace", "Dry air",
                                         "Moist air", "Auto changeover", "Energy save heating", "Energy save cooling",
                                         "Away heating", "Away cooling", "Full power"};
        const char *w = v->prop < sizeof(SP) / sizeof(SP[0]) ? SP[v->prop] : NULL;
        if (w) snprintf(buf, len, "%s setpoint", w);
        else snprintf(buf, len, "Setpoint %u", v->prop);
        break;
    }
    default: snprintf(buf, len, "%s", zw_cc_name(v->cc)); break;
    }
    return buf;
}

const char *zw_value_unit(const zw_value_t *v)
{
    switch (v->cc) {
    case CC_SWITCH_MULTILEVEL:
    case CC_BATTERY: return "%";
    case CC_SENSOR_MULTILEVEL:
        switch (v->prop) {
        case 1: case 11: case 23: case 24: return v->scale ? "°F" : "°C";
        case 3: return v->scale ? "lux" : "%";
        case 4: return v->scale ? "BTU/h" : "W";
        case 5: return v->scale ? "g/m³" : "%";
        case 8: case 9: return v->scale ? "inHg" : "kPa";
        case 15: return v->scale ? "mV" : "V";
        case 16: return v->scale ? "mA" : "A";
        case 17: return "ppm";
        case 27: return "UV";
        default: return "";
        }
    case CC_THERMOSTAT_SETPOINT: return v->scale ? "°F" : "°C";
    case CC_METER:
        if (v->prop == 1) {
            static const char *el[] = {"kWh", "kVAh", "W", "pulses", "V", "A", "PF", "", "kVar", "kVarh"};
            return v->scale < 10 ? el[v->scale] : "";
        }
        if (v->prop == 2 || v->prop == 3) {
            static const char *wa[] = {"m³", "ft³", "gal", "pulses", "", "", "", ""};
            return wa[v->scale & 7];
        }
        return "";
    default: return "";
    }
}

void zw_value_format(const zw_value_t *v, char *buf, size_t len)
{
    if (v->precision == 0) {
        snprintf(buf, len, "%ld", (long)v->value);
        return;
    }
    long div = 1;
    for (int i = 0; i < v->precision && i < 9; i++) div *= 10;
    long val = v->value;
    const char *sign = val < 0 ? "-" : "";
    if (val < 0) val = -val;
    snprintf(buf, len, "%s%ld.%0*ld", sign, val / div, v->precision, val % div);
}

static const char *value_display(const zw_value_t *v, char *buf, size_t len)
{
    switch (v->cc) {
    case CC_SWITCH_BINARY: return v->value ? "on" : "off";
    case CC_SENSOR_BINARY: return v->value ? "triggered" : "idle";
    case CC_NOTIFICATION:
        if (v->prop == 0) break;
        if (v->value == 0) return "idle";
        if (v->prop == 6 && v->value == 22) return "door open";
        if (v->prop == 6 && v->value == 23) return "door closed";
        if (v->prop == 7 && (v->value == 7 || v->value == 8)) return "motion";
        if (v->prop == 7 && (v->value == 3 || v->value == 9)) return "tampered";
        if (v->prop == 5 && (v->value == 1 || v->value == 2)) return "leak detected";
        if (v->prop == 1 && (v->value == 1 || v->value == 2)) return "smoke detected";
        snprintf(buf, len, "event %ld", (long)v->value);
        return buf;
    case CC_THERMOSTAT_MODE:
    case CC_THERMOSTAT_FAN_MODE:
        if (v->prop == THERMO_PROP_SUPPORTED) { /* "heat, cool, off" */
            size_t k = 0;
            buf[0] = 0;
            for (int i = 0; i < 31 && k + 1 < len; i++) {
                if (!(v->value & (1L << i))) continue;
                zw_value_t one = *v;
                one.prop = 0;
                one.value = i;
                char w[24];
                const char *word = value_display(&one, w, sizeof(w));
                k += (size_t)snprintf(buf + k, len - k, "%s%s", k ? ", " : "", word);
                if (k >= len) k = len - 1;
            }
            return buf;
        }
        if (v->cc == CC_THERMOSTAT_FAN_MODE) {
            static const char *const f[] = {"auto", "on", "auto high", "on high", "auto medium", "on medium",
                                      "circulation", "humidity circulation", "left and right", "up and down",
                                      "quiet", "external circulation"};
            return v->value >= 0 && v->value < 12 ? f[v->value] : "?";
        }
        static const char *const m[] = {"off", "heat", "cool", "auto", "aux heat", "resume", "fan only",
                                        "furnace", "dry", "moist", "auto changeover", "energy heat",
                                        "energy cool", "away", "?", "full power"};
        return v->value >= 0 && v->value < 16 ? m[v->value] : "manufacturer";
    case CC_THERMOSTAT_FAN_STATE: {
        static const char *m[] = {"idle", "running", "running high", "running medium", "circulation",
                                  "humidity circulation", "right-left circulation", "up-down circulation",
                                  "quiet circulation"};
        return v->value >= 0 && v->value < 9 ? m[v->value] : "running";
    }
    case CC_THERMOSTAT_OP_STATE: {
        static const char *m[] = {"idle", "heating", "cooling", "fan only", "pending heat", "pending cool",
                                  "vent/economizer", "aux heating", "2nd stage heating", "2nd stage cooling",
                                  "2nd stage aux heat", "3rd stage aux heat"};
        return v->value >= 0 && v->value < 12 ? m[v->value] : "?";
    }
    case CC_CENTRAL_SCENE: {
        static const char *k[] = {"pressed", "released", "held", "pressed 2x", "pressed 3x",
                                  "pressed 4x", "pressed 5x", "?"};
        return k[v->value & 7];
    }
    default: break;
    }
    char num[24];
    zw_value_format(v, num, sizeof(num));
    const char *u = zw_value_unit(v);
    snprintf(buf, len, "%s%s%s", num, *u && strcmp(u, "%") ? " " : "", u);
    return buf;
}

/* Basic is a control only for devices that have nothing better to offer. Sensors and remotes
 * often send Basic Set to the controller on their Lifeline: that is a reading, not a light. */
static bool basic_controllable(const zw_node_t *n, uint8_t ep)
{
    static const uint8_t other[] = {CC_SWITCH_BINARY, CC_SWITCH_MULTILEVEL, CC_SENSOR_BINARY,
                                    CC_SENSOR_MULTILEVEL, CC_NOTIFICATION, CC_METER};
    for (size_t i = 0; i < sizeof(other); i++) {
        if (zw_node_has_cc(n, ep, other[i])) return false;
    }
    if (zw_node_is_sleeping(n)) return false;
    uint8_t g = ep == 0 ? n->info.generic : ep <= ZW_MAX_ENDPOINTS ? n->info.ep[ep - 1].generic : 0;
    switch (g) {
    case 0x01: /* remote controller */
    case 0x07: /* notification sensor */
    case 0x18: /* wall controller */
    case 0x20: /* binary sensor */
    case 0x21: /* multilevel sensor */
    case 0xA1: /* alarm sensor */
        return false;
    default:
        return true;
    }
}

static bool value_writable(const zw_node_t *n, const zw_value_t *v)
{
    switch (v->cc) {
    case CC_SWITCH_BINARY:
    case CC_SWITCH_MULTILEVEL:
    case CC_CONFIGURATION:
    case CC_THERMOSTAT_MODE:
    case CC_THERMOSTAT_FAN_MODE:
        return v->prop != THERMO_PROP_SUPPORTED;
    case CC_THERMOSTAT_SETPOINT:
    case CC_COLOR_SWITCH:
        return true;
    case CC_BASIC:
        return basic_controllable(n, v->endpoint);
    default:
        return false;
    }
}

/* ------------------------------------------------------------------------- */
/* JSON builders                                                              */

static cJSON *value_json(const zw_node_t *n, const zw_value_t *v, uint32_t now_s)
{
    char buf[128]; /* a supported-modes list can be long */
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "ep", v->endpoint);
    cJSON_AddNumberToObject(o, "cc", v->cc);
    cJSON_AddStringToObject(o, "cc_name", zw_cc_name(v->cc));
    cJSON_AddNumberToObject(o, "prop", v->prop);
    cJSON_AddNumberToObject(o, "prop2", v->prop2);
    cJSON_AddNumberToObject(o, "value", v->value);
    cJSON_AddNumberToObject(o, "precision", v->precision);
    cJSON_AddNumberToObject(o, "scale", v->scale);
    if (v->cc == CC_CONFIGURATION) cJSON_AddNumberToObject(o, "size", v->size);
    cJSON_AddStringToObject(o, "label", zw_value_label(v, buf, sizeof(buf)));
    cJSON_AddStringToObject(o, "unit", zw_value_unit(v));
    cJSON_AddStringToObject(o, "display", value_display(v, buf, sizeof(buf)));
    cJSON_AddBoolToObject(o, "writable", value_writable(n, v));
    if (v->restored) cJSON_AddBoolToObject(o, "restored", true); /* last known, from before a reboot */
    else cJSON_AddNumberToObject(o, "age_s", now_s - v->updated);
    return o;
}

static void class_list(cJSON *o, const char *key, uint8_t classes)
{
    cJSON *l = cJSON_AddArrayToObject(o, key);
    if (classes & S2_CLASS_ACCESS) cJSON_AddItemToArray(l, cJSON_CreateString("S2 Access Control"));
    if (classes & S2_CLASS_AUTH) cJSON_AddItemToArray(l, cJSON_CreateString("S2 Authenticated"));
    if (classes & S2_CLASS_UNAUTH) cJSON_AddItemToArray(l, cJSON_CreateString("S2 Unauthenticated"));
    if (classes & S2_CLASS_S0) cJSON_AddItemToArray(l, cJSON_CreateString("S0"));
}

/* how a device talks to the hub: "S2 Authenticated" (its highest key), "none" or "failed" */
static cJSON *security_json(const zw_node_t *n, bool detail)
{
    const zw_node_info_t *in = &n->info;
    cJSON *o = cJSON_CreateObject();
    const char *level = "none";
    if (in->s2_granted & S2_CLASS_ACCESS) level = "S2 Access Control";
    else if (in->s2_granted & S2_CLASS_AUTH) level = "S2 Authenticated";
    else if (in->s2_granted & S2_CLASS_UNAUTH) level = "S2 Unauthenticated";
    else if (in->sec_flags & ZW_SEC_FAILED) level = "failed";
    cJSON_AddStringToObject(o, "level", level);
    cJSON_AddBoolToObject(o, "secure", in->s2_granted != 0);
    if (!detail) return o;
    class_list(o, "classes", in->s2_granted);
    if (in->sec_flags & ZW_SEC_DSK) {
        char dsk[48];
        zw_dsk_to_str(in->dsk, dsk);
        cJSON_AddStringToObject(o, "dsk", dsk);
    }
    if (in->sec_flags & ZW_SEC_LIST) {
        cJSON *l = cJSON_AddArrayToObject(o, "secure_command_classes");
        for (int i = 0; i < in->sec_cc_count; i++) cJSON_AddItemToArray(l, cJSON_CreateNumber(in->sec_ccs[i]));
    }
    cJSON_AddNumberToObject(o, "decrypt_failures", n->s2_rx_fail);
    cJSON_AddNumberToObject(o, "plain_dropped", n->s2_plain_dropped);
    return o;
}

static const char *boot_state_str(uint8_t st)
{
    static const char *names[] = {"idle", "kex", "public_key", "pin", "echo", "keys", "verify"};
    return st < sizeof(names) / sizeof(names[0]) ? names[st] : "?";
}

static cJSON *prov_json(const zw_prov_t *e)
{
    cJSON *x = cJSON_CreateObject();
    char dsk[48];
    zw_dsk_to_str(e->dsk, dsk);
    cJSON_AddStringToObject(x, "dsk", dsk);
    cJSON_AddStringToObject(x, "name", e->name);
    class_list(x, "classes", e->classes);
    cJSON_AddNumberToObject(x, "class_bits", e->classes);
    cJSON_AddStringToObject(x, "protocol", e->protocol == 1 ? "long_range" : "mesh");
    cJSON_AddBoolToObject(x, "active", e->active != 0);
    cJSON_AddNumberToObject(x, "node", e->node_id);
    if (e->manufacturer_id || e->product_type || e->product_id) {
        char hex[8];
        snprintf(hex, sizeof(hex), "0x%04x", e->manufacturer_id);
        cJSON_AddStringToObject(x, "manufacturer_id", hex);
        const char *m = zw_manufacturer_name(e->manufacturer_id);
        if (m) cJSON_AddStringToObject(x, "manufacturer", m);
        snprintf(hex, sizeof(hex), "0x%04x", e->product_type);
        cJSON_AddStringToObject(x, "product_type", hex);
        snprintf(hex, sizeof(hex), "0x%04x", e->product_id);
        cJSON_AddStringToObject(x, "product_id", hex);
    }
    return x;
}

/* the Security 2 part of /api/status */
static cJSON *sec_status_json(const zw_ctrl_t *c)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "keys", c->s2_key_mask != 0);
    const zw_s2_boot_t *b = &c->boot;
    cJSON_AddStringToObject(o, "bootstrap", boot_state_str(b->state));
    if (b->state != ZW_BOOT_IDLE) {
        cJSON_AddNumberToObject(o, "node", b->node);
        int32_t left = (int32_t)(b->deadline - c->now);
        cJSON_AddNumberToObject(o, "left_s", left > 0 ? (left + 999) / 1000 : 0);
        class_list(o, "requested", b->kex[3]);
        class_list(o, "granting", b->granted);
        if (b->state == ZW_BOOT_PIN) {
            char dsk[48];
            zw_ctrl_s2_prompt_dsk(c, dsk);
            cJSON_AddStringToObject(o, "dsk_hint", dsk);
        }
    }
    cJSON_AddBoolToObject(o, "code_ready", b->next_set);
    if (b->result != ZW_BOOT_RES_NONE) {
        cJSON *r = cJSON_AddObjectToObject(o, "last");
        cJSON_AddBoolToObject(r, "ok", b->result == ZW_BOOT_RES_OK);
        cJSON_AddNumberToObject(r, "node", b->result_node);
        class_list(r, "granted", b->result_granted);
        if (b->why[0]) cJSON_AddStringToObject(r, "why", b->why);
    }
    cJSON *ss = cJSON_AddObjectToObject(o, "smartstart");
    cJSON_AddBoolToObject(ss, "listening", c->smart_listen);
    cJSON_AddNumberToObject(ss, "entries", c->prov_count);
    int waiting = 0;
    for (int i = 0; i < c->prov_count; i++) waiting += c->prov[i].active && !c->prov[i].node_id;
    cJSON_AddNumberToObject(ss, "waiting", waiting);
    return o;
}

static cJSON *node_json(const zw_ctrl_t *c, const zw_node_t *n, bool detail)
{
    uint32_t now_s = zw_ctrl_uptime_s(c);
    cJSON *o = cJSON_CreateObject();
    const zw_node_info_t *in = &n->info;
    cJSON_AddNumberToObject(o, "id", in->id);
    cJSON_AddStringToObject(o, "name", in->name);
    cJSON_AddStringToObject(o, "location", in->location);
    cJSON_AddStringToObject(o, "state", zw_node_state_str((zw_node_state_t)in->state));
    cJSON_AddStringToObject(o, "status", zw_node_status_str(n->status));
    if (in->state != ZW_NODE_READY) {
        cJSON_AddStringToObject(o, "interview_stage", zw_interview_stage_str(n->interview_stage));
    }
    cJSON_AddBoolToObject(o, "sleeping", zw_node_is_sleeping(n));
    cJSON_AddBoolToObject(o, "long_range", in->id >= 256);
    cJSON_AddItemToObject(o, "security", security_json(n, detail));
    cJSON_AddStringToObject(o, "device_class", zw_generic_class_name(in->generic));
    char hex[8];
    snprintf(hex, sizeof(hex), "0x%04x", in->manufacturer_id);
    cJSON_AddStringToObject(o, "manufacturer_id", hex);
    const char *mname = zw_manufacturer_name(in->manufacturer_id);
    cJSON_AddStringToObject(o, "manufacturer", in->manufacturer_id || in->product_type ? (mname ? mname : hex) : "");
    snprintf(hex, sizeof(hex), "0x%04x", in->product_type);
    cJSON_AddStringToObject(o, "product_type", hex);
    snprintf(hex, sizeof(hex), "0x%04x", in->product_id);
    cJSON_AddStringToObject(o, "product_id", hex);
    cJSON_AddNumberToObject(o, "endpoints", in->ep_count);
    cJSON_AddNumberToObject(o, "last_seen_s", n->last_seen ? (double)(now_s - n->last_seen) : -1);
    cJSON *rs = cJSON_AddObjectToObject(o, "radio");
    cJSON_AddNumberToObject(rs, "tx_ok", n->tx_ok);
    cJSON_AddNumberToObject(rs, "tx_failed", n->tx_failed);
    cJSON_AddNumberToObject(rs, "rx", n->rx);
    if (n->tx_ok) cJSON_AddNumberToObject(rs, "last_tx_ms", n->last_tx_ms);
    if (n->rssi_valid) {
        cJSON_AddNumberToObject(rs, "rssi_dbm", n->rssi);
        cJSON_AddNumberToObject(rs, "rssi_avg_dbm", (double)n->rssi_avg4 / 4.0);
        cJSON_AddNumberToObject(rs, "rssi_min_dbm", n->rssi_min);
        cJSON_AddNumberToObject(rs, "rssi_max_dbm", n->rssi_max);
    }
    if (n->ack_rssi_valid) cJSON_AddNumberToObject(rs, "ack_rssi_dbm", n->ack_rssi);
    if (n->rx_at) cJSON_AddNumberToObject(rs, "rx_at", (double)n->rx_at);
    if (n->tx_at) cJSON_AddNumberToObject(rs, "tx_at", (double)n->tx_at);
    if (n->radio_restored) cJSON_AddTrueToObject(rs, "restored");
    if (n->noise_valid) cJSON_AddNumberToObject(rs, "noise_dbm", n->noise);
    if (n->route_valid) {
        cJSON *r = cJSON_AddObjectToObject(rs, "route");
        cJSON *via = cJSON_AddArrayToObject(r, "via");
        for (int i = 0; i < n->route_hops; i++) cJSON_AddItemToArray(via, cJSON_CreateNumber(n->route[i]));
        static const char *const SPEED[] = {"", "9.6k", "40k", "100k", "long range"};
        if (n->route_speed && n->route_speed < 5) cJSON_AddStringToObject(r, "speed", SPEED[n->route_speed]);
        cJSON_AddNumberToObject(r, "attempts", n->route_attempts);
    }
    if (n->nbrs_valid) {
        cJSON *nb = cJSON_AddArrayToObject(rs, "neighbours");
        for (int i = 0; i < 232; i++)
            if (n->nbrs[i / 8] & (1u << (i % 8))) cJSON_AddItemToArray(nb, cJSON_CreateNumber(i + 1));
        if (n->nbrs_at) cJSON_AddNumberToObject(rs, "neighbours_at", (double)n->nbrs_at);
    }
    cJSON_AddNumberToObject(o, "queued", n->q_count);

    cJSON *vals = cJSON_AddArrayToObject(o, "values");
    for (int i = 0; i < n->value_count; i++) {
        if (!detail && n->values[i].cc == CC_CONFIGURATION) continue;
        cJSON_AddItemToArray(vals, value_json(n, &n->values[i], now_s));
    }

    if (detail) {
        char ver[16];
        snprintf(ver, sizeof(ver), "%u.%u", in->app_major, in->app_minor);
        cJSON_AddStringToObject(o, "firmware", ver);
        snprintf(ver, sizeof(ver), "%u.%u", in->proto_major, in->proto_minor);
        cJSON_AddStringToObject(o, "protocol", ver);
        cJSON_AddNumberToObject(o, "generic", in->generic);
        cJSON_AddNumberToObject(o, "specific", in->specific);
        cJSON_AddBoolToObject(o, "zwave_plus", in->zwplus_version > 0);
        cJSON_AddNumberToObject(o, "wakeup_interval", in->wakeup_interval);
        cJSON *ccs = cJSON_AddArrayToObject(o, "command_classes");
        for (int i = 0; i < in->cc_count; i++) {
            cJSON *x = cJSON_CreateObject();
            cJSON_AddNumberToObject(x, "id", in->ccs[i]);
            cJSON_AddStringToObject(x, "name", zw_cc_name(in->ccs[i]));
            cJSON_AddNumberToObject(x, "version", in->cc_versions[i]);
            cJSON_AddItemToArray(ccs, x);
        }
        cJSON *eps = cJSON_AddArrayToObject(o, "endpoint_info");
        for (int e = 0; e < in->ep_count; e++) {
            cJSON *x = cJSON_CreateObject();
            cJSON_AddNumberToObject(x, "ep", e + 1);
            cJSON_AddStringToObject(x, "device_class", zw_generic_class_name(in->ep[e].generic));
            cJSON *l = cJSON_AddArrayToObject(x, "command_classes");
            for (int k = 0; k < in->ep[e].cc_count; k++) {
                cJSON_AddItemToArray(l, cJSON_CreateNumber(in->ep[e].ccs[k]));
            }
            cJSON_AddItemToArray(eps, x);
        }
    }
    return o;
}

static cJSON *status_json(zw_ctrl_t *c, const zw_api_t *api)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *ct = cJSON_AddObjectToObject(o, "controller");
    const zw_ctrl_info_t *in = &c->info;
    char hex[16];
    cJSON_AddStringToObject(ct, "state", zw_ctrl_state_str(c->state));
    cJSON_AddStringToObject(ct, "inclusion", zw_incl_state_str(c->incl_state));
    cJSON_AddStringToObject(ct, "inclusion_result", zw_incl_result_str(c->incl_result));
    if (c->incl_state != ZW_INCL_IDLE) {
        /* the controller's own deadline (moves on READY / device found), for the countdown */
        int32_t left = (int32_t)(c->incl_deadline - c->now);
        cJSON_AddNumberToObject(ct, "inclusion_left_s", left > 0 ? (left + 999) / 1000 : 0);
    }
    cJSON_AddItemToObject(ct, "security", sec_status_json(c));
    cJSON_AddStringToObject(ct, "version", in->version);
    snprintf(hex, sizeof(hex), "%08lx", (unsigned long)in->home_id);
    cJSON_AddStringToObject(ct, "home_id", hex);
    cJSON_AddNumberToObject(ct, "node_id", in->node_id);
    snprintf(hex, sizeof(hex), "%u.%u", in->app_version, in->app_revision);
    cJSON_AddStringToObject(ct, "firmware", hex);
    snprintf(hex, sizeof(hex), "0x%04x", in->manufacturer_id);
    cJSON_AddStringToObject(ct, "manufacturer_id", hex);
    cJSON_AddNumberToObject(ct, "region", in->rf_region);
    cJSON_AddStringToObject(ct, "region_name", zw_region_str(in->rf_region));
    cJSON_AddNumberToObject(ct, "node_id_bits", in->node_id_type * 8);
    cJSON_AddNumberToObject(ct, "chip_type", in->chip_type);
    cJSON_AddBoolToObject(ct, "is_suc", (in->ctrl_caps & CTRL_CAPS_SUC) != 0);
    cJSON_AddNumberToObject(ct, "nodes", c->node_count);
    if (c->noise_channels) {
        /* background radio noise per channel, dBm (null = not measured) */
        cJSON *nz = cJSON_AddArrayToObject(ct, "noise_dbm");
        for (int i = 0; i < c->noise_channels; i++)
            cJSON_AddItemToArray(nz, c->noise[i] == 127 ? cJSON_CreateNull() : cJSON_CreateNumber(c->noise[i]));
    }
    cJSON *hl = cJSON_AddObjectToObject(ct, "heal");
    cJSON_AddBoolToObject(hl, "running", c->heal_node != 0);
    cJSON_AddBoolToObject(hl, "paused", c->heal_wait);
    cJSON_AddNumberToObject(hl, "node", c->heal_node);
    cJSON_AddNumberToObject(hl, "done", c->heal_done);
    cJSON_AddNumberToObject(hl, "failed", c->heal_failed);
    cJSON *nv = cJSON_AddObjectToObject(ct, "nvm_backup");
    cJSON_AddStringToObject(nv, "state", zw_nvm_state_str((zw_nvm_state_t)c->nvm.state));
    cJSON_AddStringToObject(nv, "op", c->nvm.restore ? "restore" : "backup");
    cJSON_AddNumberToObject(nv, "size", c->nvm.size);
    cJSON_AddNumberToObject(nv, "read", c->nvm.offset);
    if (c->nvm.error[0]) cJSON_AddStringToObject(nv, "error", c->nvm.error);
    cJSON *st = cJSON_AddObjectToObject(ct, "serial_stats");
    const zw_engine_stats_t *s = &c->engine.stats;
    cJSON_AddNumberToObject(st, "tx_frames", s->tx_frames);
    cJSON_AddNumberToObject(st, "rx_frames", s->rx_frames);
    cJSON_AddNumberToObject(st, "retransmits", s->tx_retransmits);
    cJSON_AddNumberToObject(st, "nak", s->rx_nak);
    cJSON_AddNumberToObject(st, "can", s->rx_can);
    cJSON_AddNumberToObject(st, "bad_checksum", s->rx_bad_checksum);
    cJSON_AddNumberToObject(st, "ack_timeouts", s->ack_timeouts);
    cJSON_AddNumberToObject(st, "response_timeouts", s->response_timeouts);
    cJSON_AddNumberToObject(st, "callback_timeouts", s->callback_timeouts);
    if (api && api->events) cJSON_AddNumberToObject(o, "event_seq", api->events->next_seq - 1);
    if (api && api->sys_status) {
        cJSON *sys = cJSON_AddObjectToObject(o, "system");
        api->sys_status(api->ctx, sys);
    }
    return o;
}

static cJSON *events_json(const zw_event_log_t *log, uint32_t since)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(o, "events");
    uint32_t first = log->next_seq > ZW_EVENT_LOG_LEN ? log->next_seq - ZW_EVENT_LOG_LEN : 1;
    if (since + 1 > first) first = since + 1;
    static const char *types[] = {"controller", "inclusion", "node_added", "node_removed",
                                  "node_updated", "value", "notification", "log"};
    for (uint32_t s = first; s < log->next_seq; s++) {
        const zw_event_rec_t *r = &log->recs[s % ZW_EVENT_LOG_LEN];
        if (r->seq != s) continue;
        cJSON *e = cJSON_CreateObject();
        cJSON_AddNumberToObject(e, "seq", r->seq);
        cJSON_AddNumberToObject(e, "t", r->time_s);
        cJSON_AddStringToObject(e, "type", r->type < 8 ? types[r->type] : "?");
        if (r->node_id) cJSON_AddNumberToObject(e, "node", r->node_id);
        if (r->has_value) {
            char buf[48], lbl[48];
            char num[24];
            zw_value_format(&r->value, num, sizeof(num));
            snprintf(buf, sizeof(buf), "%s = %s%s", zw_value_label(&r->value, lbl, sizeof(lbl)), num,
                     zw_value_unit(&r->value));
            cJSON_AddStringToObject(e, "text", buf);
            cJSON_AddNumberToObject(e, "ep", r->value.endpoint);
        } else {
            cJSON_AddStringToObject(e, "text", r->text);
        }
        cJSON_AddItemToArray(arr, e);
    }
    cJSON_AddNumberToObject(o, "next", log->next_seq - 1);
    return o;
}

/* ------------------------------------------------------------------------- */
/* request handling                                                           */

static int reply(char **out, int status, cJSON *obj)
{
    *out = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    return status;
}

static int reply_msg(char **out, int status, const char *key, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, key, msg);
    return reply(out, status, o);
}

static int reply_status(char **out, zw_status_t st)
{
    if (st == ZW_OK) return reply_msg(out, 200, "result", "ok");
    return reply_msg(out, st == ZW_ERR_INVALID ? 409 : 503, "error", zw_status_str(st));
}

/* Why add/remove can't start now, in words the user can act on (NULL = it can). */
static const char *incl_refusal(const zw_ctrl_t *c)
{
    if (c->state != ZW_CTRL_READY) return "controller not ready (starting or disconnected)";
    if (zw_ctrl_nvm_busy(c)) return "controller backup in progress (radio off): try again in a few seconds";
    if (c->incl_state != ZW_INCL_IDLE) return "add/remove device is already running";
    if (c->boot.state != ZW_BOOT_IDLE) return "the device just added is still setting up security: enter its PIN or skip that first";
    return NULL;
}

/* A Configuration value sent with a 1- or 2-byte size keeps only its low byte(s): 300 in one
 * byte would quietly become 44. Signed or unsigned reading both allowed. */
static bool config_fits(int cc, int size, double v)
{
    if (cc != CC_CONFIGURATION || (size != 1 && size != 2)) return true;
    return size == 1 ? v >= -128 && v <= 255 : v >= -32768 && v <= 65535;
}

static int reply_incl(char **out, const zw_ctrl_t *c, zw_status_t st)
{
    const char *why = st == ZW_ERR_INVALID ? incl_refusal(c) : NULL;
    return why ? reply_msg(out, 409, "error", why) : reply_status(out, st);
}

static int json_int(cJSON *body, const char *key, int def)
{
    cJSON *x = body ? cJSON_GetObjectItemCaseSensitive(body, key) : NULL;
    if (cJSON_IsNumber(x)) return x->valueint;
    if (cJSON_IsBool(x)) return cJSON_IsTrue(x) ? 1 : 0;
    return def;
}

static bool json_bool(cJSON *body, const char *key, bool def)
{
    cJSON *x = body ? cJSON_GetObjectItemCaseSensitive(body, key) : NULL;
    return cJSON_IsBool(x) ? cJSON_IsTrue(x) : def;
}

static const char *json_str(cJSON *body, const char *key)
{
    cJSON *x = body ? cJSON_GetObjectItemCaseSensitive(body, key) : NULL;
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

/* GET /api/smartstart, POST /api/smartstart {code, name?, protocol?: "mesh"|"long_range"},
 * POST /api/smartstart/remove {dsk}, POST /api/smartstart/active {dsk, active} */
static int handle_smartstart(zw_ctrl_t *c, bool get, bool post, const char *sub, cJSON *body, char **out)
{
    if (get && !*sub) {
        cJSON *o = cJSON_CreateObject();
        cJSON *l = cJSON_AddArrayToObject(o, "devices");
        for (int i = 0; i < c->prov_count; i++) cJSON_AddItemToArray(l, prov_json(&c->prov[i]));
        cJSON_AddBoolToObject(o, "listening", c->smart_listen);
        cJSON_AddBoolToObject(o, "long_range", c->info.rf_region == RF_REGION_US_LR || c->info.rf_region == RF_REGION_EU_LR);
        cJSON_AddNumberToObject(o, "max", ZW_MAX_PROV);
        return reply(out, 200, o);
    }
    if (!post) return reply_msg(out, 405, "error", "use GET or POST");
    if (!*sub) {
        const char *code = json_str(body, "code");
        if (!code) return reply_msg(out, 400, "error", "code (the QR code text or the DSK) is required");
        zw_prov_t e;
        memset(&e, 0, sizeof(e));
        e.active = 1;
        zw_qr_info_t q;
        const char *why = NULL;
        bool lr_ok = c->info.rf_region == RF_REGION_US_LR || c->info.rf_region == RF_REGION_EU_LR;
        const char *proto = json_str(body, "protocol");
        if (zw_qr_parse(code, &q, &why)) {
            if (!q.smart_start) {
                return reply_msg(out, 400, "error",
                                 "this QR code is for Add device, not SmartStart: use it there instead");
            }
            memcpy(e.dsk, q.dsk, 16);
            e.classes = q.classes & (S2_CLASS_UNAUTH | S2_CLASS_AUTH | S2_CLASS_ACCESS);
            /* the QR code says whether it does Long Range; a choice given wins */
            if (proto && !strcmp(proto, "mesh")) e.protocol = 0;
            else if (proto && !strcmp(proto, "long_range")) e.protocol = 1;
            else e.protocol = (q.protocols & 0x02) && lr_ok ? 1 : 0;
            if (q.have_product) {
                e.manufacturer_id = q.manufacturer_id;
                e.product_type = q.product_type;
                e.product_id = q.product_id;
            }
        } else if (zw_dsk_parse(code, e.dsk)) {
            /* a DSK alone: grant what it asks for */
            e.classes = (uint8_t)json_int(body, "classes", S2_CLASS_UNAUTH | S2_CLASS_AUTH | S2_CLASS_ACCESS);
            e.protocol = proto && !strcmp(proto, "long_range") ? 1 : 0;
        } else {
            return reply_msg(out, 400, "error", why && code[0] == '9' ? why : "not a Z-Wave QR code or DSK");
        }
        if (e.protocol == 1 && !lr_ok) return reply_msg(out, 409, "error", "the stick's region has no Long Range");
        const char *name = json_str(body, "name");
        if (name) zw_utf8_copy(e.name, sizeof(e.name), name);
        zw_status_t st = zw_ctrl_prov_add(c, &e);
        if (st == ZW_ERR_QUEUE_FULL) return reply_msg(out, 409, "error", "the SmartStart list is full");
        if (st != ZW_OK) return reply_status(out, st);
        for (int i = 0; i < c->prov_count; i++) /* as stored (Long Range keeps only what LR can do) */
            if (!memcmp(c->prov[i].dsk, e.dsk, 16)) return reply(out, 200, prov_json(&c->prov[i]));
        return reply(out, 200, prov_json(&e));
    }
    uint8_t dsk[16];
    const char *d = json_str(body, "dsk");
    if (!d || !zw_dsk_parse(d, dsk)) return reply_msg(out, 400, "error", "dsk is required");
    if (!strcmp(sub, "remove")) {
        zw_status_t st = zw_ctrl_prov_remove(c, dsk);
        return st == ZW_OK ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "not on the list");
    }
    if (!strcmp(sub, "active")) {
        for (int i = 0; i < c->prov_count; i++) {
            if (memcmp(c->prov[i].dsk, dsk, 16)) continue;
            zw_prov_t e = c->prov[i];
            e.active = json_bool(body, "active", true);
            zw_ctrl_prov_add(c, &e);
            return reply_msg(out, 200, "result", "ok");
        }
        return reply_msg(out, 404, "error", "not on the list");
    }
    return reply_msg(out, 404, "error", "unknown SmartStart request");
}

static cJSON *assoc_json(const zw_node_t *n)
{
    cJSON *o = cJSON_CreateObject();
    uint8_t cc = zw_ctrl_assoc_cc(n);
    cJSON_AddStringToObject(o, "cc", cc ? zw_cc_name(cc) : "");
    cJSON_AddBoolToObject(o, "multi_channel", cc == CC_MULTI_CHANNEL_ASSOCIATION);
    cJSON_AddNumberToObject(o, "groups", n->info.assoc_groups);
    cJSON_AddBoolToObject(o, "pending", n->assoc_refreshing);
    cJSON *items = cJSON_AddArrayToObject(o, "items");
    int groups = n->info.assoc_groups < ZW_MAX_ASSOC_GROUPS ? n->info.assoc_groups : ZW_MAX_ASSOC_GROUPS;
    for (int g = 0; g < groups; g++) {
        const zw_assoc_group_t *a = &n->assoc[g];
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "group", g + 1);
        cJSON_AddStringToObject(it, "name", a->name[0] ? a->name : g == 0 ? "Lifeline" : "");
        cJSON_AddBoolToObject(it, "valid", a->valid);
        cJSON_AddNumberToObject(it, "max", a->max);
        cJSON *m = cJSON_AddArrayToObject(it, "members");
        for (int k = 0; k < a->count; k++) {
            cJSON *x = cJSON_CreateObject();
            cJSON_AddNumberToObject(x, "node", a->m[k].node);
            cJSON_AddNumberToObject(x, "ep", a->m[k].ep);
            cJSON_AddBoolToObject(x, "mc", a->m[k].mc);
            cJSON_AddItemToArray(m, x);
        }
        cJSON_AddItemToArray(items, it);
    }
    return o;
}

static int handle_node(zw_ctrl_t *c, const char *method, uint16_t id, const char *action, cJSON *body,
                       char **out)
{
    zw_node_t *n = zw_ctrl_node(c, id);
    if (!n) return reply_msg(out, 404, "error", "no such node");
    bool post = strcmp(method, "POST") == 0;

    if (!*action) {
        if (strcmp(method, "GET") != 0) return reply_msg(out, 405, "error", "method not allowed");
        return reply(out, 200, node_json(c, n, true));
    }
    if (!strcmp(action, "associations") && !post) return reply(out, 200, assoc_json(n));
    if (!post) return reply_msg(out, 405, "error", "method not allowed");

    if (!strcmp(action, "set")) {
        int cc = json_int(body, "cc", -1), ep = json_int(body, "ep", 0), prop = json_int(body, "prop", 0);
        int size = json_int(body, "size", 0);
        const cJSON *jv = body ? cJSON_GetObjectItemCaseSensitive(body, "value") : NULL;
        if (cc < 0 || !cJSON_IsNumber(jv)) return reply_msg(out, 400, "error", "cc and value required");
        /* same limits as automation actions */
        if (cc < 1 || cc > 0xFF || ep < 0 || ep > 127 || prop < 0 || prop > 0xFF || size < 0 || size > 4 ||
            !(jv->valuedouble >= -2147483648.0 && jv->valuedouble <= 2147483647.0)) {
            return reply_msg(out, 400, "error", "value out of range");
        }
        if (!config_fits(cc, size, jv->valuedouble)) {
            return reply_msg(out, 400, "error", size == 1 ? "value does not fit in 1 byte (-128..255)"
                                                          : "value does not fit in 2 bytes (-32768..65535)");
        }
        return reply_status(out, zw_ctrl_set_value(c, id, (uint8_t)ep, (uint8_t)cc, (uint8_t)prop,
                                                   (int32_t)jv->valuedouble, (uint8_t)size));
    }
    if (!strcmp(action, "refresh")) return reply_status(out, zw_ctrl_refresh(c, id));
    if (!strcmp(action, "associations/refresh")) return reply_status(out, zw_ctrl_assoc_refresh(c, id));
    if (!strcmp(action, "associations/add") || !strcmp(action, "associations/remove")) {
        int group = json_int(body, "group", -1), target = json_int(body, "node", -1), ep = json_int(body, "ep", 0);
        if (group < 1 || group > 255 || target < 1 || target > 0xFFFF || ep < 0 || ep > 127) {
            return reply_msg(out, 400, "error", "group, node (and ep) required");
        }
        return reply_status(out, zw_ctrl_assoc_change(c, id, (uint8_t)group, (uint16_t)target, (uint8_t)ep,
                                                      json_bool(body, "mc", false), action[13] == 'a'));
    }
    if (!strcmp(action, "heal")) return reply_status(out, zw_ctrl_heal_node(c, id));
    if (!strcmp(action, "identify")) return reply_status(out, zw_ctrl_identify(c, id));
    if (!strcmp(action, "interview")) return reply_status(out, zw_ctrl_reinterview(c, id));
    if (!strcmp(action, "ping")) return reply_status(out, zw_ctrl_ping(c, id));
    if (!strcmp(action, "remove-failed")) return reply_status(out, zw_ctrl_remove_failed(c, id));
    if (!strcmp(action, "name")) {
        return reply_status(out, zw_ctrl_set_name(c, id, json_str(body, "name"), json_str(body, "location")));
    }
    if (!strcmp(action, "raw")) {
        const char *hex = json_str(body, "data");
        if (!hex) return reply_msg(out, 400, "error", "data (hex) required");
        uint8_t data[ZW_MAX_CMD_LEN];
        size_t n_bytes = 0;
        /* pairs of hex digits, optionally separated by spaces */
        for (const char *p = hex; *p;) {
            if (*p == ' ') { p++; continue; }
            if (!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1])) {
                return reply_msg(out, 400, "error", "bad hex: use byte pairs like 25 01 ff");
            }
            if (n_bytes >= sizeof(data)) return reply_msg(out, 400, "error", "command too long (max 46 bytes)");
            data[n_bytes++] = (uint8_t)strtoul((char[3]){p[0], p[1], 0}, NULL, 16);
            p += 2;
        }
        if (!n_bytes) return reply_msg(out, 400, "error", "empty");
        int ep = json_int(body, "ep", 0);
        if (ep < 0 || ep > 127) return reply_msg(out, 400, "error", "ep out of range");
        return reply_status(out, zw_ctrl_send_raw(c, id, (uint8_t)ep, data, (uint8_t)n_bytes));
    }
    return reply_msg(out, 404, "error", "unknown action");
}

/* ------------------------------------------------------------------------- */
/* rules                                                                      */

static cJSON *action_json(const zw_rule_action_t *x)
{
    cJSON *a = cJSON_CreateObject();
    cJSON_AddNumberToObject(a, "node", x->node);
    cJSON_AddNumberToObject(a, "ep", x->ep);
    cJSON_AddNumberToObject(a, "cc", x->cc);
    cJSON_AddNumberToObject(a, "prop", x->prop);
    cJSON_AddNumberToObject(a, "value", x->value);
    if (x->size) cJSON_AddNumberToObject(a, "size", x->size);
    return a;
}

static bool action_from_json(cJSON *a, zw_rule_action_t *x)
{
    memset(x, 0, sizeof(*x));
    if (!cJSON_IsObject(a)) return false;
    int node = json_int(a, "node", 0), ep = json_int(a, "ep", 0), cc = json_int(a, "cc", 0);
    int prop = json_int(a, "prop", 0), size = json_int(a, "size", 0);
    cJSON *v = cJSON_GetObjectItemCaseSensitive(a, "value");
    if (!cJSON_IsNumber(v) || v->valuedouble > 2147483647.0 || v->valuedouble < -2147483648.0) return false;
    if (node <= 0 || node > 0xFFFF || cc <= 0 || cc > 0xFF || ep < 0 || ep > 127 || prop < 0 || prop > 0xFF ||
        size < 0 || size > 4 || !config_fits(cc, size, v->valuedouble)) {
        return false;
    }
    x->node = (uint16_t)node;
    x->ep = (uint8_t)ep;
    x->cc = (uint8_t)cc;
    x->prop = (uint8_t)prop;
    x->size = (uint8_t)size;
    x->value = (int32_t)v->valuedouble;
    return true;
}

static cJSON *rule_json(const zw_ctrl_t *c, const zw_rule_t *r, const zw_rule_state_t *s)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", r->id);
    cJSON_AddBoolToObject(o, "enabled", r->enabled);
    cJSON_AddStringToObject(o, "name", r->name);
    cJSON *t = cJSON_AddObjectToObject(o, "trigger");
    if (r->t_op == ZW_OP_TIME) {
        char at[8];
        snprintf(at, sizeof(at), "%02d:%02d", (int)(r->t_milli / 60) % 24, (int)(r->t_milli % 60));
        cJSON_AddStringToObject(t, "op", "time");
        cJSON_AddStringToObject(t, "at", at);
        cJSON *days = cJSON_AddArrayToObject(t, "days");
        for (int d = 0; d < 7; d++) {
            if ((r->t_prop >> d) & 1) cJSON_AddItemToArray(days, cJSON_CreateNumber(d));
        }
        cJSON_AddNumberToObject(t, "for_s", r->for_s);
    } else {
    cJSON_AddNumberToObject(t, "node", r->t_node);
    cJSON_AddNumberToObject(t, "ep", r->t_ep);
    cJSON_AddNumberToObject(t, "cc", r->t_cc);
    cJSON_AddNumberToObject(t, "prop", r->t_prop);
    if (r->t_has_prop2) cJSON_AddNumberToObject(t, "prop2", r->t_prop2);
    cJSON_AddStringToObject(t, "op", zw_rule_op_str((zw_rule_op_t)r->t_op));
    cJSON_AddNumberToObject(t, "value", r->t_milli / 1000.0);
    cJSON_AddNumberToObject(t, "for_s", r->for_s);
    }
    /* "action" is the first one (older clients), "actions" all of them */
    zw_rule_action_t first = {.node = r->a_node, .ep = r->a_ep, .cc = r->a_cc, .prop = r->a_prop,
                              .size = r->a_size, .value = r->a_value};
    cJSON_AddItemToObject(o, "action", action_json(&first));
    cJSON *acts = cJSON_AddArrayToObject(o, "actions");
    cJSON_AddItemToArray(acts, action_json(&first));
    for (int k = 0; k < r->extra_count && k < ZW_RULE_EXTRA; k++) cJSON_AddItemToArray(acts, action_json(&r->extra[k]));
    if (r->window) {
        char t[8];
        cJSON *w = cJSON_AddArrayToObject(o, "only_between");
        snprintf(t, sizeof(t), "%02u:%02u", r->win_from / 60, r->win_from % 60);
        cJSON_AddItemToArray(w, cJSON_CreateString(t));
        snprintf(t, sizeof(t), "%02u:%02u", r->win_to / 60, r->win_to % 60);
        cJSON_AddItemToArray(w, cJSON_CreateString(t));
    }
    cJSON_AddNumberToObject(o, "fired", s->fired);
    if (s->fired) cJSON_AddNumberToObject(o, "last_fired_s_ago", zw_ctrl_uptime_s(c) - s->last_fired_s);
    cJSON_AddBoolToObject(o, "pending", s->pending);
    return o;
}

#define RULE_MAX_FOR_S (7 * 86400)
#define BAD_RULE "invalid rule"

/* NULL when the rule is good, else why not. */
static const char *rule_from_json(cJSON *b, zw_rule_t *r)
{
    memset(r, 0, sizeof(*r));
    cJSON *t = cJSON_GetObjectItemCaseSensitive(b, "trigger");
    cJSON *a = cJSON_GetObjectItemCaseSensitive(b, "action");
    cJSON *acts = cJSON_GetObjectItemCaseSensitive(b, "actions");
    zw_rule_action_t list[1 + ZW_RULE_EXTRA];
    int nact = 0;
    if (acts && !cJSON_IsNull(acts)) {
        /* "actions" wins over "action" */
        cJSON *x;
        if (!cJSON_IsArray(acts)) return BAD_RULE;
        int n = cJSON_GetArraySize(acts);
        if (n < 1 || n > 1 + ZW_RULE_EXTRA) return BAD_RULE;
        cJSON_ArrayForEach(x, acts) {
            if (!action_from_json(x, &list[nact++])) return BAD_RULE;
        }
    } else {
        if (!action_from_json(a, &list[0])) return BAD_RULE;
        nact = 1;
    }
    if (!cJSON_IsObject(t)) return BAD_RULE;
    int rid = json_int(b, "id", 0);
    if (rid < 0 || rid > 255) return BAD_RULE;
    r->id = (uint8_t)rid;
    r->enabled = (uint8_t)json_int(b, "enabled", 1);
    const char *name = json_str(b, "name");
    if (name) zw_utf8_copy(r->name, sizeof(r->name), name);
    int op = zw_rule_op_parse(json_str(t, "op"));
    if (op < 0) return BAD_RULE;
    r->t_op = (uint8_t)op;
    int for_s = json_int(t, "for_s", 0);
    if (for_s < 0 || for_s > RULE_MAX_FOR_S) return "for_s must be 0..604800 (7 days)";
    r->for_s = (uint32_t)for_s;
    if (op == ZW_OP_TIME) {
        const char *at = json_str(t, "at");
        unsigned hh, mm;
        char extra;
        if (!at || sscanf(at, "%u:%u%c", &hh, &mm, &extra) != 2 || hh > 23 || mm > 59) return BAD_RULE;
        r->t_milli = (int32_t)(hh * 60 + mm);
        cJSON *days = cJSON_GetObjectItemCaseSensitive(t, "days");
        cJSON *d;
        if (!cJSON_IsArray(days)) return BAD_RULE;
        cJSON_ArrayForEach(d, days) {
            if (!cJSON_IsNumber(d) || d->valueint < 0 || d->valueint > 6) return BAD_RULE;
            r->t_prop |= (uint8_t)(1u << d->valueint);
        }
        if (!r->t_prop) return BAD_RULE;
    } else {
    int tn = json_int(t, "node", 0), te = json_int(t, "ep", 0), tc = json_int(t, "cc", 0),
        tp = json_int(t, "prop", 0);
    /* same limits as actions: out-of-range ids would wrap onto another device */
    if (tn < 1 || tn > 0xFFFF || te < 0 || te > 127 || tc < 1 || tc > 0xFF || tp < 0 || tp > 0xFF) return BAD_RULE;
    r->t_node = (uint16_t)tn;
    r->t_ep = (uint8_t)te;
    r->t_cc = (uint8_t)tc;
    r->t_prop = (uint8_t)tp;
    cJSON *tp2 = cJSON_GetObjectItemCaseSensitive(t, "prop2");
    if (tp2 && !cJSON_IsNull(tp2)) {
        /* absent: any prop2 (rules from before it existed) */
        if (!cJSON_IsNumber(tp2) || tp2->valuedouble < 0 || tp2->valuedouble > 255) return BAD_RULE;
        r->t_has_prop2 = 1;
        r->t_prop2 = (uint8_t)tp2->valueint;
    }
    cJSON *tv = cJSON_GetObjectItemCaseSensitive(t, "value");
    double v = cJSON_IsNumber(tv) ? tv->valuedouble : 0;
    if (v > 2e6 || v < -2e6) return BAD_RULE;
    r->t_milli = (int32_t)(v * 1000 + (v < 0 ? -0.5 : 0.5));
    if (!r->t_node || !r->t_cc) return BAD_RULE;
    }
    r->a_node = list[0].node;
    r->a_ep = list[0].ep;
    r->a_cc = list[0].cc;
    r->a_prop = list[0].prop;
    r->a_size = list[0].size;
    r->a_value = list[0].value;
    r->extra_count = (uint8_t)(nact - 1);
    for (int k = 1; k < nact; k++) r->extra[k - 1] = list[k];
    cJSON *win = cJSON_GetObjectItemCaseSensitive(b, "only_between");
    if (win && !cJSON_IsNull(win)) {
        unsigned m[2];
        if (!cJSON_IsArray(win) || cJSON_GetArraySize(win) != 2) return BAD_RULE;
        for (int i = 0; i < 2; i++) {
            cJSON *x = cJSON_GetArrayItem(win, i);
            unsigned hh, mm;
            char extra;
            if (!cJSON_IsString(x) || sscanf(x->valuestring, "%u:%u%c", &hh, &mm, &extra) != 2 || hh > 23 || mm > 59) {
                return BAD_RULE;
            }
            m[i] = hh * 60 + mm;
        }
        if (m[0] == m[1]) return BAD_RULE;
        r->window = 1;
        r->win_from = (uint16_t)m[0];
        r->win_to = (uint16_t)m[1];
    }
    return r->a_node && r->a_cc ? NULL : BAD_RULE;
}

/* Rules are stored with the network's Home ID: until the stick has reported it they can't be
 * saved (and the stored ones aren't loaded yet). */
#define NO_HOME_ID "controller not connected yet: automations can be edited once the stick is ready"

static int handle_rules(zw_ctrl_t *c, bool get, bool post, const char *sub, cJSON *body, char **out)
{
    if (!*sub) {
        if (get) {
            cJSON *arr = cJSON_CreateArray();
            for (int i = 0; i < c->rule_count; i++) {
                cJSON_AddItemToArray(arr, rule_json(c, &c->rules[i], &c->rule_state[i]));
            }
            return reply(out, 200, arr);
        }
        if (!post) return reply_msg(out, 405, "error", "method not allowed");
        if (!c->info.home_id) return reply_msg(out, 409, "error", NO_HOME_ID);
        zw_rule_t r;
        const char *why = body ? rule_from_json(body, &r) : BAD_RULE;
        if (why) return reply_msg(out, 400, "error", why);
        uint8_t id = zw_rule_put(c, &r);
        if (!id) return reply_msg(out, 409, "error", "rule table full or invalid");
        const zw_rule_state_t *s;
        return reply(out, 200, rule_json(c, zw_rule_get(c, id, &s), s));
    }
    char *end;
    long id = strtol(sub, &end, 10);
    if (end == sub || id <= 0 || id > 255) return reply_msg(out, 400, "error", "bad rule id");
    const zw_rule_state_t *s;
    const zw_rule_t *r = zw_rule_get(c, (uint8_t)id, &s);
    if (!r) return reply_msg(out, 404, "error", "no such rule");
    if (!*end && get) return reply(out, 200, rule_json(c, r, s));
    if (!post) return reply_msg(out, 405, "error", "method not allowed");
    if (!c->info.home_id) return reply_msg(out, 409, "error", NO_HOME_ID);
    if (!strcmp(end, "/delete")) return reply_status(out, zw_rule_delete(c, (uint8_t)id));
    if (!strcmp(end, "/run")) return reply_status(out, zw_rule_run(c, (uint8_t)id));
    if (!strcmp(end, "/enable") || !strcmp(end, "/disable")) {
        zw_rule_t copy = *r;
        copy.enabled = !strcmp(end, "/enable");
        zw_rule_put(c, &copy);
        return reply_status(out, ZW_OK);
    }
    return reply_msg(out, 404, "error", "unknown rule action");
}

/* ---- export / import of what lives only on the ESP32: names, rooms, automations ---- */

static cJSON *export_json(const zw_ctrl_t *c)
{
    cJSON *o = cJSON_CreateObject();
    char hex[12];
    snprintf(hex, sizeof(hex), "%08lx", (unsigned long)c->info.home_id);
    cJSON_AddNumberToObject(o, "version", 1);
    cJSON_AddStringToObject(o, "home_id", hex);
    cJSON *nodes = cJSON_AddArrayToObject(o, "nodes");
    for (int i = 0; i < c->node_count; i++) {
        const zw_node_info_t *in = &c->nodes[i]->info;
        if (!in->name[0] && !in->location[0]) continue;
        cJSON *n = cJSON_CreateObject();
        cJSON_AddNumberToObject(n, "id", in->id);
        cJSON_AddStringToObject(n, "name", in->name);
        cJSON_AddStringToObject(n, "location", in->location);
        cJSON_AddItemToArray(nodes, n);
    }
    cJSON *rules = cJSON_AddArrayToObject(o, "rules");
    for (int i = 0; i < c->rule_count; i++) cJSON_AddItemToArray(rules, rule_json(c, &c->rules[i], &c->rule_state[i]));
    return o;
}

/* Names go to nodes with the same id; the rules replace the current ones. A file from another
 * network (Home ID) is refused unless "force": true, as node ids would mean other devices. */
static int import_json(zw_ctrl_t *c, cJSON *b, char **out)
{
    if (!cJSON_IsObject(b)) return reply_msg(out, 400, "error", "export file required");
    if (!c->info.home_id) return reply_msg(out, 409, "error", NO_HOME_ID);
    const char *home = json_str(b, "home_id");
    char hex[12];
    snprintf(hex, sizeof(hex), "%08lx", (unsigned long)c->info.home_id);
    if (!json_bool(b, "force", false) && (!home || strcmp(home, hex))) {
        return reply_msg(out, 409, "error", "the file is from another Z-Wave network (Home ID differs)");
    }
    cJSON *rules = cJSON_GetObjectItemCaseSensitive(b, "rules");
    cJSON *nodes = cJSON_GetObjectItemCaseSensitive(b, "nodes");
    if ((rules && !cJSON_IsArray(rules)) || (nodes && !cJSON_IsArray(nodes))) {
        return reply_msg(out, 400, "error", "nodes and rules must be arrays");
    }
    /* validate every rule before touching anything */
    int n_rules = 0;
    cJSON *it;
    zw_rule_t *parsed = calloc(ZW_MAX_RULES, sizeof(zw_rule_t));
    if (!parsed) return reply_msg(out, 500, "error", "out of memory");
    cJSON_ArrayForEach(it, rules) {
        const char *why = n_rules >= ZW_MAX_RULES ? "too many rules" : rule_from_json(it, &parsed[n_rules]);
        if (why) {
            char m[96];
            snprintf(m, sizeof(m), "rule %d: %s: nothing imported", n_rules + 1, why);
            free(parsed);
            return reply_msg(out, 400, "error", m);
        }
        n_rules++;
    }
    int names = 0, skipped = 0;
    cJSON_ArrayForEach(it, nodes) {
        int id = json_int(it, "id", 0);
        if (id > 0 && id < 0xFFFF && zw_ctrl_node(c, (uint16_t)id) &&
            zw_ctrl_set_name(c, (uint16_t)id, json_str(it, "name"), json_str(it, "location")) == ZW_OK) {
            names++;
        } else {
            skipped++;
        }
    }
    if (rules) zw_rules_replace(c, parsed, n_rules);
    free(parsed);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", "ok");
    cJSON_AddNumberToObject(o, "names", names);
    cJSON_AddNumberToObject(o, "rules", rules ? c->rule_count : 0);
    cJSON_AddNumberToObject(o, "skipped_nodes", skipped);
    return reply(out, 200, o);
}

/* ------------------------------------------------------------------------- */
/* hub model: devices, entities, states, services (zw_entity.c)               */

static void add_opt(cJSON *o, const char *k, const char *v)
{
    if (v && *v) cJSON_AddStringToObject(o, k, v);
}

/* ids that start with another provider's prefix belong to it; the rest are Z-Wave's */
static const hub_provider_t *provider_of(const zw_api_t *api, const char *id)
{
    return api ? hub_provider_for(api->providers, api->provider_count, id) : NULL;
}

static bool any_state(const zw_ctrl_t *c, const zw_api_t *api, const char *id, char *st, size_t len, cJSON *attrs)
{
    const hub_provider_t *p = provider_of(api, id);
    if (p) return p->state(p->ctx, id, st, len, attrs);
    return c->info.home_id && zw_entity_state(c, id, st, len, attrs);
}

/* finds a provider device by id, or the device of a provider entity; false = not a provider's */
static bool provider_lookup(const zw_api_t *api, const char *id, bool entity, char *dev, size_t len)
{
    const hub_provider_t *p = provider_of(api, id);
    if (!p) return false;
    hub_entity_t *list = malloc(sizeof(hub_entity_t) * 16);
    if (!list) return false;
    bool found = false;
    hub_device_t d;
    for (int i = 0, n = p->device_count(p->ctx); i < n && !found; i++) {
        int k = p->device(p->ctx, i, &d, list, 16);
        if (k < 0) continue;
        if (!entity) found = !strcmp(d.id, id);
        for (int j = 0; entity && j < k && !found; j++) found = !strcmp(list[j].unique_id, id);
        if (found && dev) snprintf(dev, len, "%s", d.id);
    }
    free(list);
    return found;
}

static cJSON *hub_entity_json(const zw_ctrl_t *c, const zw_api_t *api, const hub_registry_t *reg,
                              const hub_entity_t *e, const hub_device_t *d)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "entity_id", e->unique_id);
    cJSON_AddStringToObject(o, "domain", e->domain);
    cJSON_AddStringToObject(o, "name", reg ? hub_registry_entity_name(reg, e) : e->name);
    cJSON_AddStringToObject(o, "original_name", e->name);
    add_opt(o, "device_class", reg ? hub_registry_entity_class(reg, e) : e->device_class);
    add_opt(o, "original_device_class", e->device_class);
    add_opt(o, "state_class", e->state_class);
    add_opt(o, "unit", e->unit);
    add_opt(o, "entity_category", e->entity_category);
    if (e->supported_features) cJSON_AddNumberToObject(o, "supported_features", e->supported_features);
    if (reg) {
        add_opt(o, "area", hub_registry_entity_area(reg, e, d));
        const cJSON *own = cJSON_GetObjectItemCaseSensitive(hub_registry_entity(reg, e->unique_id), "area");
        if (cJSON_IsString(own)) cJSON_AddStringToObject(o, "own_area", own->valuestring);
        if (hub_registry_entity_hidden(reg, e)) cJSON_AddTrueToObject(o, "hidden");
        if (hub_registry_entity_favorite(reg, e)) cJSON_AddTrueToObject(o, "favorite");
    }
    char st[48];
    cJSON *attrs = cJSON_CreateObject();
    if (any_state(c, api, e->unique_id, st, sizeof(st), attrs)) cJSON_AddStringToObject(o, "state", st);
    cJSON_AddItemToObject(o, "attributes", attrs);
    int64_t lc = api && api->history ? hub_history_last_changed(api->history, e->unique_id) : 0;
    if (lc) cJSON_AddNumberToObject(o, "last_changed", (double)lc);
    return o;
}

static cJSON *hub_device_json(const zw_ctrl_t *c, const zw_api_t *api, const hub_registry_t *reg,
                              const hub_device_t *d, const hub_entity_t *e, int n)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", d->id);
    cJSON_AddStringToObject(o, "name", reg ? hub_registry_device_name(reg, d) : d->name);
    cJSON_AddStringToObject(o, "original_name", d->name);
    add_opt(o, "manufacturer", d->manufacturer);
    add_opt(o, "model", d->model);
    add_opt(o, "sw_version", d->sw_version);
    add_opt(o, "area", reg ? hub_registry_device_area(reg, d) : d->area);
    add_opt(o, "suggested_area", d->area);
    add_opt(o, "via_device", d->via_device);
    if (d->tracked) {
        cJSON_AddBoolToObject(o, "responding", d->responding);
        if (d->last_seen) cJSON_AddNumberToObject(o, "last_seen", (double)d->last_seen);
    }
    cJSON *arr = cJSON_AddArrayToObject(o, "entities");
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(arr, hub_entity_json(c, api, reg, &e[i], d));
    return o;
}

static void add_area_name(cJSON *arr, const char *name)
{
    if (!name || !*name) return;
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        if (!strcasecmp(x->valuestring, name)) return;
    }
    cJSON_AddItemToArray(arr, cJSON_CreateString(name));
}

static int reply_hub(char **out, hub_result_t r)
{
    if (r == HUB_OK) return reply_msg(out, 200, "result", "ok");
    int code = r == HUB_ERR_NOT_FOUND ? 404 : r == HUB_ERR_BUSY ? 409 : 400;
    return reply_msg(out, code, "error", hub_result_str(r));
}

/* settings: /api/hub/areas..., /api/hub/entities/{id}, /api/hub/devices/{id} (POST) */
static int handle_hub_settings(zw_ctrl_t *c, const zw_api_t *api, hub_registry_t *reg, bool get, bool post, const char *rest,
                               const cJSON *body, char **out)
{
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(body, "name");
    if (!strcmp(rest, "areas") && get) {
        /* the user's areas, then the providers' suggestions in use */
        cJSON *o = cJSON_CreateObject();
        cJSON *arr = cJSON_AddArrayToObject(o, "areas");
        for (int i = 0; i < hub_registry_area_count(reg); i++) add_area_name(arr, hub_registry_area(reg, i));
        hub_device_t d;
        for (int i = 0; i < c->node_count; i++) {
            zw_entity_device(c, c->nodes[i], &d);
            add_area_name(arr, hub_registry_device_area(reg, &d));
        }
        return reply(out, 200, o);
    }
    if (!post) return reply_msg(out, 405, "error", "use POST");
    if (!strcmp(rest, "areas")) {
        return reply_hub(out, cJSON_IsString(name) ? hub_registry_add_area(reg, name->valuestring) : HUB_ERR_INVALID);
    }
    if (!strcmp(rest, "areas/rename")) {
        const cJSON *from = cJSON_GetObjectItemCaseSensitive(body, "from"), *to = cJSON_GetObjectItemCaseSensitive(body, "to");
        if (!cJSON_IsString(from) || !cJSON_IsString(to)) return reply_hub(out, HUB_ERR_INVALID);
        /* an area only suggested by a device becomes a real one when renamed */
        if (!hub_registry_has_area(reg, from->valuestring)) {
            bool used = false;
            hub_device_t d;
            for (int i = 0; i < c->node_count && !used; i++) {
                zw_entity_device(c, c->nodes[i], &d);
                const char *a = hub_registry_device_area(reg, &d);
                used = a && !strcasecmp(a, from->valuestring);
            }
            if (!used) return reply_hub(out, HUB_ERR_NOT_FOUND);
            hub_result_t r = hub_registry_add_area(reg, from->valuestring);
            if (r != HUB_OK) return reply_hub(out, r);
            for (int i = 0; i < c->node_count; i++) {
                zw_entity_device(c, c->nodes[i], &d);
                const char *a = hub_registry_device_area(reg, &d);
                if (a && !strcasecmp(a, from->valuestring)) {
                    cJSON *p = cJSON_CreateObject();
                    cJSON_AddStringToObject(p, "area", from->valuestring);
                    hub_registry_update_device(reg, d.id, p);
                    cJSON_Delete(p);
                }
            }
        }
        return reply_hub(out, hub_registry_rename_area(reg, from->valuestring, to->valuestring));
    }
    if (!strcmp(rest, "areas/order")) {
        return reply_hub(out, hub_registry_order_areas(reg, cJSON_GetObjectItemCaseSensitive(body, "areas")));
    }
    if (!strcmp(rest, "areas/delete")) {
        return reply_hub(out, cJSON_IsString(name) ? hub_registry_delete_area(reg, name->valuestring) : HUB_ERR_INVALID);
    }
    if (!strncmp(rest, "entities/", 9)) {
        char dev[HUB_ID_LEN];
        if (!provider_lookup(api, rest + 9, true, dev, sizeof(dev)) &&
            (provider_of(api, rest + 9) || !zw_entity_device_of(c, rest + 9, dev, sizeof(dev))))
            return reply_hub(out, HUB_ERR_NOT_FOUND);
        return reply_hub(out, hub_registry_update_entity(reg, rest + 9, dev, body));
    }
    if (!strncmp(rest, "devices/", 8)) {
        if (!provider_lookup(api, rest + 8, false, NULL, 0) &&
            (provider_of(api, rest + 8) || !zw_entity_device_exists(c, rest + 8)))
            return reply_hub(out, HUB_ERR_NOT_FOUND);
        return reply_hub(out, hub_registry_update_device(reg, rest + 8, body));
    }
    return reply_msg(out, 404, "error", "unknown hub request");
}

/* /api/hub/automations[/{id}/delete|run|enable|disable] */
static int handle_hub_autos(hub_auto_t *au, bool get, bool post, const char *rest, const cJSON *body, char **out)
{
    if (!*rest && get) return reply(out, 200, hub_auto_status_json(au));
    if (!post) return reply_msg(out, 405, "error", "use POST");
    if (!*rest) {
        char id[16];
        const char *why = hub_auto_put(au, body, id, sizeof(id));
        if (why) return reply_msg(out, 400, "error", why);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "result", "ok");
        cJSON_AddStringToObject(o, "id", id);
        return reply(out, 200, o);
    }
    char id[16];
    const char *slash = strchr(rest + 1, '/');
    if (*rest != '/' || !slash || (size_t)(slash - rest - 1) >= sizeof(id)) return reply_msg(out, 404, "error", "unknown request");
    snprintf(id, sizeof(id), "%.*s", (int)(slash - rest - 1), rest + 1);
    const char *act = slash + 1;
    bool ok;
    if (!strcmp(act, "delete")) ok = hub_auto_delete(au, id);
    else if (!strcmp(act, "run")) ok = hub_auto_run(au, id);
    else if (!strcmp(act, "enable")) ok = hub_auto_enable(au, id, true);
    else if (!strcmp(act, "disable")) ok = hub_auto_enable(au, id, false);
    else return reply_msg(out, 404, "error", "unknown request");
    return ok ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no automation with that id");
}

/* /api/hub/groups[/{id}/delete] */
static int handle_hub_groups(hub_group_t *g, bool get, bool post, const char *rest, const cJSON *body, char **out)
{
    if (!*rest && get) return reply(out, 200, hub_group_status_json(g));
    if (!post) return reply_msg(out, 405, "error", "use POST");
    if (!*rest) {
        char id[16];
        const char *why = hub_group_put(g, body, id, sizeof(id));
        if (why) return reply_msg(out, 400, "error", why);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "result", "ok");
        cJSON_AddStringToObject(o, "id", id);
        return reply(out, 200, o);
    }
    char id[16];
    const char *slash = strchr(rest + 1, '/');
    size_t n = slash ? (size_t)(slash - rest - 1) : 0;
    if (!slash || n >= sizeof(id) || strcmp(slash, "/delete")) return reply_msg(out, 404, "error", "unknown group request");
    memcpy(id, rest + 1, n);
    id[n] = 0;
    return hub_group_delete(g, id) ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no such group");
}

/* /api/hub/helpers[/{id}/delete] */
static int handle_hub_helpers(hub_helper_t *h, bool get, bool post, const char *rest, const cJSON *body, char **out)
{
    if (!*rest && get) return reply(out, 200, hub_helper_status_json(h));
    if (!post) return reply_msg(out, 405, "error", "use POST");
    if (!*rest) {
        char id[16];
        const char *why = hub_helper_put(h, body, id, sizeof(id));
        if (why) return reply_msg(out, 400, "error", why);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "result", "ok");
        cJSON_AddStringToObject(o, "id", id);
        return reply(out, 200, o);
    }
    char id[16];
    const char *slash = strchr(rest + 1, '/');
    size_t n = slash ? (size_t)(slash - rest - 1) : 0;
    if (!slash || n >= sizeof(id) || strcmp(slash, "/delete")) return reply_msg(out, 404, "error", "unknown helper request");
    memcpy(id, rest + 1, n);
    id[n] = 0;
    return hub_helper_delete(h, id) ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no such helper");
}

/* /api/hub/scenes[/{id}/delete|activate] */
static int handle_hub_scenes(hub_scene_t *s, bool get, bool post, const char *rest, const cJSON *body, char **out)
{
    if (!*rest && get) return reply(out, 200, hub_scene_status_json(s));
    if (!post) return reply_msg(out, 405, "error", "use POST");
    if (!*rest) {
        char id[16];
        const char *why = hub_scene_put(s, body, id, sizeof(id));
        if (why) return reply_msg(out, 400, "error", why);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "result", "ok");
        cJSON_AddStringToObject(o, "id", id);
        return reply(out, 200, o);
    }
    char id[16];
    const char *slash = strchr(rest + 1, '/');
    size_t n = slash ? (size_t)(slash - rest - 1) : 0;
    if (!slash || n >= sizeof(id) || (strcmp(slash, "/delete") && strcmp(slash, "/activate")))
        return reply_msg(out, 404, "error", "unknown scene request");
    memcpy(id, rest + 1, n);
    id[n] = 0;
    if (!strcmp(slash, "/delete"))
        return hub_scene_delete(s, id) ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no such scene");
    int failed = 0;
    hub_result_t r = hub_scene_activate(s, id, &failed);
    if (r == HUB_ERR_NOT_FOUND) return reply_msg(out, 404, "error", "no such scene");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", r == HUB_OK ? "ok" : "failed");
    cJSON_AddNumberToObject(o, "failed", failed);
    return reply(out, r == HUB_OK ? 200 : 503, o);
}

static int handle_hub(zw_ctrl_t *c, const zw_api_t *api, bool get, bool post, const char *rest, const char *query,
                      const cJSON *body, char **out)
{
    if (!strcmp(rest, "changes") && get) {
        if (!api || !api->hub) return reply_msg(out, 404, "error", "no change feed");
        uint32_t since = 0;
        const char *s = query ? strstr(query, "since=") : NULL;
        if (s) since = (uint32_t)strtoul(s + 6, NULL, 10);
        cJSON *feed = zw_hub_feed_json(api->hub, since);
        if (feed && api->notify_seq) cJSON_AddNumberToObject(feed, "notify", api->notify_seq());
        return reply(out, 200, feed);
    }
    if (!strcmp(rest, "devices") && get) {
        /* Z-Wave's devices (when the stick is ready), then each other provider's */
        hub_entity_t *list = malloc(sizeof(hub_entity_t) * ZW_ENTITY_MAX);
        if (!list) return reply_msg(out, 503, "error", "out of memory");
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "provider", "zwave");
        /* the change feed's position as this list is made: the page follows the feed from here
         * instead of fetching (and replaying) every change it still holds */
        if (api && api->hub) cJSON_AddNumberToObject(o, "seq", api->hub->next_seq - 1);
        cJSON *arr = cJSON_AddArrayToObject(o, "devices");
        hub_device_t d;
        hub_registry_t *reg = api ? api->registry : NULL;
        if (c->info.home_id) {
            zw_entity_gateway_device(c, &d);
            int n = zw_entity_gateway_list(c, list, ZW_ENTITY_MAX);
            cJSON_AddItemToArray(arr, hub_device_json(c, api, reg, &d, list, n));
            for (int i = 0; i < c->node_count; i++) {
                zw_entity_device(c, c->nodes[i], &d);
                n = zw_entity_list(c, c->nodes[i], list, ZW_ENTITY_MAX);
                cJSON_AddItemToArray(arr, hub_device_json(c, api, reg, &d, list, n));
            }
        }
        for (int k = 0; api && k < api->provider_count; k++) {
            const hub_provider_t *p = api->providers[k];
            for (int i = 0, nd = p->device_count(p->ctx); i < nd; i++) {
                int n = p->device(p->ctx, i, &d, list, ZW_ENTITY_MAX);
                if (n >= 0) cJSON_AddItemToArray(arr, hub_device_json(c, api, reg, &d, list, n));
            }
        }
        free(list);
        return reply(out, 200, o);
    }
    if ((!strncmp(rest, "history/", 8) || !strcmp(rest, "logbook")) && get) {
        if (!api || !api->history) return reply_msg(out, 404, "error", "no history");
        const char *q;
        long long since = 0, before = 0;
        long limit = 0;
        if (query && (q = strstr(query, "since="))) since = strtoll(q + 6, NULL, 10);
        if (query && (q = strstr(query, "before="))) before = strtoll(q + 7, NULL, 10);
        if (query && (q = strstr(query, "limit="))) limit = strtol(q + 6, NULL, 10);
        if (rest[0] == 'h') {
            if (limit <= 0 || limit > 2000) limit = 500;
            return reply(out, 200, hub_history_entity_json(api->history, rest + 8, since, (int)limit));
        }
        if (limit <= 0 || limit > 500) limit = 100;
        return reply(out, 200, hub_history_logbook_json(api->history, before, (int)limit));
    }
    /* long-term statistics: GET statistics/<entity>?period=hour|day&since=<unix> */
    if (!strncmp(rest, "statistics/", 11) && get) {
        if (!api || !api->stats) return reply_msg(out, 404, "error", "no statistics");
        const char *q;
        long long since = 0;
        if (query && (q = strstr(query, "since="))) since = strtoll(q + 6, NULL, 10);
        bool days = query && strstr(query, "period=day");
        cJSON *j = hub_stats_series_json(api->stats, rest + 11, days, since, (int64_t)time(NULL));
        if (!j) return reply_msg(out, 404, "error", "no statistics for this entity (numeric sensors and energy only)");
        return reply(out, 200, j);
    }
    if (!strcmp(rest, "alerts")) {
        /* the built-in alerts: GET settings and what is active; POST {"battery","offline","low_pct","grace_s"} */
        if (!api || !api->watch) return reply_msg(out, 404, "error", "no alerts");
        if (!get) {
            if (!post) return reply_msg(out, 405, "error", "use GET or POST");
            const char *bad = hub_watch_configure(api->watch, body);
            if (bad) return reply_msg(out, 400, "error", bad);
        }
        return reply(out, 200, hub_watch_json(api->watch));
    }
    if (!strcmp(rest, "energy")) {
        if (!api || !api->energy_request) return reply_msg(out, 404, "error", "no energy");
        if (!get && !cJSON_IsObject(body)) return reply_msg(out, 400, "error", "expected a JSON object");
        return api->energy_request(api->ctx, get ? "GET" : "POST", query, body, out);
    }
    if (!strncmp(rest, "groups", 6) && (!rest[6] || rest[6] == '/')) {
        if (!api || !api->groups) return reply_msg(out, 404, "error", "no groups");
        return handle_hub_groups(api->groups, get, post, rest + 6, body, out);
    }
    if (!strcmp(rest, "alarm")) {
        if (!api || !api->alarm) return reply_msg(out, 404, "error", "no alarm");
        if (get) return reply(out, 200, hub_alarm_status_json(api->alarm));
        if (!post) return reply_msg(out, 405, "error", "use POST");
        const char *why = hub_alarm_configure(api->alarm, body);
        return why ? reply_msg(out, 400, "error", why) : reply(out, 200, hub_alarm_status_json(api->alarm));
    }
    if (!strncmp(rest, "scenes", 6) && (!rest[6] || rest[6] == '/')) {
        if (!api || !api->scenes) return reply_msg(out, 404, "error", "no scenes");
        return handle_hub_scenes(api->scenes, get, post, rest + 6, body, out);
    }
    if (!strncmp(rest, "helpers", 7) && (!rest[7] || rest[7] == '/')) {
        if (!api || !api->helpers) return reply_msg(out, 404, "error", "no helpers");
        return handle_hub_helpers(api->helpers, get, post, rest + 7, body, out);
    }
    if (!strncmp(rest, "automations", 11) && (!rest[11] || rest[11] == '/')) {
        if (!api || !api->autos) return reply_msg(out, 404, "error", "no automations");
        return handle_hub_autos(api->autos, get, post, rest + 11, body, out);
    }
    if (!strncmp(rest, "areas", 5) || (post && (!strncmp(rest, "entities/", 9) || !strncmp(rest, "devices/", 8)))) {
        if (!api || !api->registry) return reply_msg(out, 404, "error", "no settings store");
        return handle_hub_settings(c, api, api->registry, get, post, rest, body, out);
    }
    if (!strncmp(rest, "states/", 7) && get) {
        char st[48];
        cJSON *attrs = cJSON_CreateObject();
        if (!any_state(c, api, rest + 7, st, sizeof(st), attrs)) {
            cJSON_Delete(attrs);
            return reply_msg(out, 404, "error", "no such entity");
        }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "entity_id", rest + 7);
        cJSON_AddStringToObject(o, "state", st);
        cJSON_AddItemToObject(o, "attributes", attrs);
        return reply(out, 200, o);
    }
    if (!strncmp(rest, "services/", 9) && post) {
        /* /api/hub/services/<domain>/<service>, body {"entity_id": "...", ...service data} */
        char svc[128];
        snprintf(svc, sizeof(svc), "%s", rest + 9);
        char *slash = strchr(svc, '/');
        if (!slash || strchr(slash + 1, '/') || !slash[1] || slash == svc) return reply_msg(out, 400, "error", "use /api/hub/services/<domain>/<service>");
        *slash = '.';
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(body, "entity_id");
        if (!id && api && api->free_service) {
            hub_result_t r = api->free_service(api->ctx, svc, body);
            if (r == HUB_OK) return reply_msg(out, 200, "result", "ok");
            if (r != HUB_ERR_NOT_FOUND) return reply_msg(out, r == HUB_ERR_BUSY ? 409 : 400, "error", hub_result_str(r));
        }
        if (!cJSON_IsString(id)) return reply_msg(out, 400, "error", "entity_id required");
        const hub_provider_t *p = provider_of(api, id->valuestring);
        hub_result_t r = p ? p->service(p->ctx, id->valuestring, svc, body)
                         : !c->info.home_id ? HUB_ERR_BUSY : zw_entity_service(c, id->valuestring, svc, body);
        if (r == HUB_OK) return reply_msg(out, 200, "result", "ok");
        int code = r == HUB_ERR_NOT_FOUND ? 404 : r == HUB_ERR_BUSY ? 409 : 400;
        return reply_msg(out, code, "error", hub_result_str(r));
    }
    return reply_msg(out, 404, "error", "unknown hub request");
}

int zw_api_handle(zw_ctrl_t *c, const zw_api_t *api, const char *method, const char *path_in,
                  const char *body_str, char **out)
{
    *out = NULL;
    char path[128];
    snprintf(path, sizeof(path), "%s", path_in);
    char *query = strchr(path, '?');
    if (query) *query++ = 0;
    size_t pl = strlen(path);
    while (pl > 1 && path[pl - 1] == '/') path[--pl] = 0;

    cJSON *body = NULL;
    if (body_str && *body_str) {
        body = cJSON_Parse(body_str);
        if (!body) return reply_msg(out, 400, "error", "invalid JSON");
    }
    bool get = strcmp(method, "GET") == 0;
    bool post = strcmp(method, "POST") == 0;
    int rc;

    if (!strcmp(path, "/api/status") && get) {
        rc = reply(out, 200, status_json(c, api));
    } else if (!strcmp(path, "/api/nodes") && get) {
        cJSON *arr = cJSON_CreateArray();
        for (int i = 0; i < c->node_count; i++) cJSON_AddItemToArray(arr, node_json(c, c->nodes[i], false));
        rc = reply(out, 200, arr);
    } else if (!strncmp(path, "/api/nodes/", 11)) {
        char *end;
        long id = strtol(path + 11, &end, 10);
        if (end == path + 11 || id <= 0 || id > 4000) {
            rc = reply_msg(out, 400, "error", "bad node id");
        } else {
            const char *action = *end == '/' ? end + 1 : end;
            rc = handle_node(c, method, (uint16_t)id, action, body, out);
        }
    } else if (!strcmp(path, "/api/rules") || !strncmp(path, "/api/rules/", 11)) {
        rc = handle_rules(c, get, post, path[10] == '/' ? path + 11 : "", body, out);
    } else if (!strncmp(path, "/api/hub/", 9)) {
        rc = handle_hub(c, api, get, post, path + 9, query, body, out);
    } else if (!strcmp(path, "/api/export") && get) {
        rc = reply(out, 200, export_json(c));
    } else if (!strcmp(path, "/api/import") && post) {
        rc = import_json(c, body, out);
    } else if (!strcmp(path, "/api/inclusion/start") && post) {
        /* optional: the device's PIN, DSK or QR code, so no PIN prompt is needed */
        const char *code = json_str(body, "code");
        zw_qr_info_t q;
        if (code && zw_qr_parse(code, &q, NULL) && q.smart_start) {
            /* a SmartStart QR code (every Long Range device has one): Add device can't take it
             * over Long Range, the SmartStart list can. The reply is the list entry (has "dsk"). */
            rc = handle_smartstart(c, false, true, "", body, out);
        } else if (code && *code && incl_refusal(c)) {
            rc = reply_msg(out, 409, "error", incl_refusal(c));
        } else if (zw_ctrl_s2_preset(c, code) != ZW_OK) {
            rc = reply_msg(out, 400, "error", "not a 5-digit PIN, DSK or Z-Wave QR code");
        } else {
            zw_status_t st = zw_ctrl_start_inclusion(c);
            if (st != ZW_OK) zw_ctrl_s2_preset(c, NULL);
            rc = reply_incl(out, c, st);
        }
    } else if (!strcmp(path, "/api/inclusion/pin") && post) {
        const char *pin = json_str(body, "pin");
        if (c->boot.state != ZW_BOOT_PIN) {
            rc = reply_msg(out, 409, "error", "no device is waiting for a PIN");
        } else if (zw_ctrl_s2_pin(c, pin) != ZW_OK) {
            rc = reply_msg(out, 400, "error", "enter the 5 digits printed on the device (the start of its DSK)");
        } else {
            rc = reply_msg(out, 200, "result", "ok");
        }
    } else if (!strcmp(path, "/api/inclusion/security/cancel") && post) {
        rc = zw_ctrl_s2_cancel(c) == ZW_OK ? reply_msg(out, 200, "result", "ok")
                                           : reply_msg(out, 409, "error", "no key exchange is running");
    } else if (!strcmp(path, "/api/security/selftest") && get) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", zw_crypto_selftest());
        rc = reply(out, 200, o);
    } else if (!strcmp(path, "/api/smartstart") || !strncmp(path, "/api/smartstart/", 16)) {
        rc = handle_smartstart(c, get, post, path[15] == '/' ? path + 16 : "", body, out);
    } else if (!strcmp(path, "/api/inclusion/stop") && post) {
        rc = reply_status(out, zw_ctrl_stop_inclusion(c));
    } else if (!strcmp(path, "/api/exclusion/start") && post) {
        rc = reply_incl(out, c, zw_ctrl_start_exclusion(c));
    } else if (!strcmp(path, "/api/exclusion/stop") && post) {
        rc = reply_status(out, zw_ctrl_stop_inclusion(c));
    } else if (!strcmp(path, "/api/controller/soft-reset") && post) {
        rc = reply_status(out, zw_ctrl_soft_reset(c));
    } else if (!strcmp(path, "/api/network/heal") && post) {
        rc = reply_status(out, zw_ctrl_heal_network(c));
    } else if (!strcmp(path, "/api/controller/nvm-backup") && post) {
        rc = reply_status(out, zw_ctrl_nvm_backup(c));
    } else if (!strcmp(path, "/api/controller/nvm-backup/clear") && post) {
        zw_ctrl_nvm_free(c);
        rc = reply_status(out, ZW_OK);
    } else if (!strcmp(path, "/api/controller/region") && post) {
        int r = json_int(body, "region", -1);
        const char *rn = r >= 0 && r < 0xFF ? zw_region_str((uint8_t)r) : "";
        rc = !strcmp(rn, "") || !strcmp(rn, "other") ? reply_msg(out, 400, "error", "unknown region")
                                                     : reply_status(out, zw_ctrl_set_region(c, (uint8_t)r));
    } else if (!strcmp(path, "/api/events") && get) {
        if (!api || !api->events) {
            rc = reply_msg(out, 404, "error", "no event log");
        } else {
            uint32_t since = 0;
            if (query) {
                const char *s = strstr(query, "since=");
                if (s) since = (uint32_t)strtoul(s + 6, NULL, 10);
            }
            rc = reply(out, 200, events_json(api->events, since));
        }
    } else if (post && zw_ctrl_nvm_busy(c) && (!strcmp(path, "/api/system/reboot") || !strcmp(path, "/api/system/wifi"))) {
        /* a restart now would leave the stick's memory half-written (restore) */
        rc = reply_msg(out, 409, "error", "a controller backup or restore is running: restart once it is done");
    } else if (!strncmp(path, "/api/system/", 12) && api && api->sys_request) {
        rc = api->sys_request(api->ctx, method, path, body, out);
        if (!*out) rc = reply_msg(out, rc ? rc : 500, "error", "no response");
    } else {
        rc = reply_msg(out, 404, "error", "not found");
    }
    cJSON_Delete(body);
    return rc;
}

/* for zw_fullbackup.c */
cJSON *zw_api_export_json(const zw_ctrl_t *c) { return export_json(c); }
const char *zw_api_rule_from_json(cJSON *b, zw_rule_t *r) { return rule_from_json(b, r); }
