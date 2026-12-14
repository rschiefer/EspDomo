/* Z-Wave provider of the hub model. See zw_entity.h and hub_provider.h. */
#include "zw_entity.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "zw_api.h"
#include "zw_internal.h"

/* ------------------------------------------------------------------------- */
static long rnd(double x) { return (long)(x < 0 ? x - 0.5 : x + 0.5); }

/* which domain                                                               */

static void dev_class(const zw_node_t *n, uint8_t ep, uint8_t *generic, uint8_t *specific)
{
    if (ep && ep <= n->info.ep_count && ep <= ZW_MAX_ENDPOINTS) {
        *generic = n->info.ep[ep - 1].generic;
        *specific = n->info.ep[ep - 1].specific;
    } else {
        *generic = n->info.generic;
        *specific = n->info.specific;
    }
}

/* Multilevel Switch: a light unless the device class says motor (shades, blinds) or fan. */
static const char *multilevel_domain(const zw_node_t *n, uint8_t ep)
{
    uint8_t g, s;
    dev_class(n, ep, &g, &s);
    if (g == 0x11 && (s == 0x03 || s == 0x05 || s == 0x06 || s == 0x07)) return "cover"; /* motor control */
    if (g == 0x11 && s == 0x08) return "fan";
    if (g == 0x09) return "cover"; /* window covering */
    return "light";
}

/* Older sensors report by sending Basic Set to the lifeline: a binary sensor, but only for
 * sensor device classes with nothing better to report through. */
static bool basic_is_sensor(const zw_node_t *n, uint8_t ep)
{
    uint8_t g, s;
    dev_class(n, ep, &g, &s);
    if (g != 0x07 && g != 0x20 && g != 0x21 && g != 0xA1) return false;
    return !zw_node_has_cc(n, ep, CC_NOTIFICATION) && !zw_node_has_cc(n, ep, CC_SENSOR_BINARY) &&
           !zw_node_has_cc(n, 0, CC_NOTIFICATION) && !zw_node_has_cc(n, 0, CC_SENSOR_BINARY);
}

const char *zw_entity_domain(const zw_node_t *n, const zw_value_t *v)
{
    switch (v->cc) {
    case CC_SWITCH_BINARY: {
        uint8_t g = 0, sp = 0;
        if (n) dev_class(n, v->endpoint, &g, &sp);
        return g == 0x10 && sp == 0x05 ? "siren" : "switch"; /* binary switch, specific class Siren */
    }
    case CC_SWITCH_MULTILEVEL: return n ? multilevel_domain(n, v->endpoint) : "light";
    case CC_BASIC: return n && basic_is_sensor(n, v->endpoint) ? "binary_sensor" : NULL;
    case CC_SENSOR_MULTILEVEL:
    case CC_METER:
    case CC_BATTERY: return "sensor";
    case CC_SENSOR_BINARY: return "binary_sensor";
    case CC_NOTIFICATION: return v->prop ? "binary_sensor" : NULL;
    case CC_THERMOSTAT_SETPOINT: return "number";
    case CC_THERMOSTAT_MODE: return v->prop == 0 ? "climate" : NULL; /* not the supported-modes list */
    case CC_CENTRAL_SCENE:
    case CC_SCENE_ACTIVATION: return "event";
    default: return NULL;
    }
}

const char *zw_entity_sensor_class(const zw_value_t *v)
{
    const char *u = zw_value_unit(v);
    if (v->cc == CC_BATTERY) return "battery";
    if (!strcmp(u, "°C") || !strcmp(u, "°F")) return "temperature";
    /* HA checks the unit against the class: absolute humidity (g/m³) is not "humidity" */
    if (v->cc == CC_SENSOR_MULTILEVEL && v->prop == 5) return !strcmp(u, "%") ? "humidity" : NULL;
    if (!strcmp(u, "lux")) return "illuminance";
    if (!strcmp(u, "W")) return "power";
    if (!strcmp(u, "kWh")) return "energy";
    if (!strcmp(u, "V") || !strcmp(u, "mV")) return "voltage";
    if (!strcmp(u, "A") || !strcmp(u, "mA")) return "current";
    if (!strcmp(u, "kPa") || !strcmp(u, "inHg")) return "pressure";
    if (!strcmp(u, "ppm")) return "carbon_dioxide";
    return NULL;
}

const char *zw_entity_notification_class(uint8_t type)
{
    switch (type) {
    case 1: return "smoke";
    case 2: return "carbon_monoxide";
    case 5: return "moisture";
    case 6: return "door";
    case 7: return "motion";
    default: return "problem";
    }
}

bool zw_entity_notification_on(uint8_t type, int32_t event)
{
    switch (type) {
    case 6: return event == 22;                 /* door open (23 = closed) */
    case 7: return event == 7 || event == 8;    /* motion; 3 = tamper is not motion */
    case 1:
    case 2:
    case 5: return event == 1 || event == 2;    /* detected; a test is not smoke */
    default: return event != 0;
    }
}

/* Devices whose Binary Sensor does not say what it senses (version 1, or type "general purpose"),
 * by manufacturer / product type / product id. */
static const struct {
    uint16_t manuf, ptype, pid;
    const char *device_class, *name;
} BINARY_MODELS[] = {
    {0x0086, 0x0002, 0x0059, "door", "Door"}, /* Aeotec Recessed Door Sensor Gen5 ZW089 (EU) */
    {0x0086, 0x0102, 0x0059, "door", "Door"}, /* ZW089 (US) */
    {0x0086, 0x0202, 0x0059, "door", "Door"}, /* ZW089 (AU) */
};

/* Aeotec Siren Gen5 ZW080 (EU / US / AU): configuration parameter 37 picks the sound (high byte, 1..5)
 * and the volume (low byte, 1 = 88 dB, 2 = 100 dB, 3 = 105 dB). Default 0x0103. */
#define SIREN_PARAM 37
#define SIREN_TONES 5
static bool aeotec_siren(const zw_node_t *n)
{
    uint16_t t = n ? n->info.product_type : 0;
    return n && n->info.manufacturer_id == 0x0086 && n->info.product_id == 0x0050 &&
           (t == 0x0004 || t == 0x0104 || t == 0x0204);
}

static const char *model_binary(const zw_node_t *n, bool name)
{
    if (!n) return NULL;
    for (size_t i = 0; i < sizeof(BINARY_MODELS) / sizeof(BINARY_MODELS[0]); i++) {
        if (BINARY_MODELS[i].manuf == n->info.manufacturer_id && BINARY_MODELS[i].ptype == n->info.product_type &&
            BINARY_MODELS[i].pid == n->info.product_id) {
            return name ? BINARY_MODELS[i].name : BINARY_MODELS[i].device_class;
        }
    }
    return NULL;
}

const char *zw_entity_binary_class(const zw_node_t *n, const zw_value_t *v)
{
    static const char *const bdc[] = {
        [2] = "smoke", [3] = "carbon_monoxide", [4] = "gas",    [5] = "heat",        [6] = "moisture",
        [7] = "cold",  [8] = "tamper",          [10] = "door",  [11] = "garage_door", [12] = "motion",
        [13] = "vibration",
    };
    if (v->cc == CC_NOTIFICATION) return zw_entity_notification_class(v->prop);
    if (v->cc != CC_SENSOR_BINARY) return NULL;
    const char *dc = v->prop < sizeof(bdc) / sizeof(bdc[0]) ? bdc[v->prop] : NULL;
    return dc ? dc : (v->prop <= 1 ? model_binary(n, false) : NULL);
}

/* ------------------------------------------------------------------------- */
/* ids                                                                        */

static void dev_id(const zw_ctrl_t *c, uint16_t node, char *buf, size_t len)
{
    if (node) snprintf(buf, len, "zwave_%08lx_%u", (unsigned long)c->info.home_id, node);
    else snprintf(buf, len, "zwave_%08lx", (unsigned long)c->info.home_id);
}

static void value_uid(const zw_ctrl_t *c, uint16_t node, const zw_value_t *v, char *buf, size_t len)
{
    snprintf(buf, len, "zwave_%08lx_%u_%u_%u_%u_%u", (unsigned long)c->info.home_id, node, v->endpoint, v->cc,
             v->prop, v->prop2);
}

typedef struct {
    enum { UID_VALUE, UID_EXTRA, UID_GATEWAY } kind;
    uint16_t node;
    unsigned ep, cc, prop, prop2;
    char key[16];
} eid_t;

static bool parse_uid(const zw_ctrl_t *c, const char *uid, eid_t *u)
{
    char pre[24];
    int pl = snprintf(pre, sizeof(pre), "zwave_%08lx_", (unsigned long)c->info.home_id);
    if (!c->info.home_id || strncmp(uid, pre, (size_t)pl)) return false;
    const char *r = uid + pl;
    int used = 0;
    memset(u, 0, sizeof(*u));
    if (sscanf(r, "gw_%15[a-z_]%n", u->key, &used) == 1 && !r[used]) {
        u->kind = UID_GATEWAY;
        return true;
    }
    unsigned node;
    if (sscanf(r, "%u_x_%15[a-z_]%n", &node, u->key, &used) == 2 && !r[used] && node && node <= 4000) {
        u->kind = UID_EXTRA;
        u->node = (uint16_t)node;
        return true;
    }
    if (sscanf(r, "%u_%u_%u_%u_%u%n", &node, &u->ep, &u->cc, &u->prop, &u->prop2, &used) == 5 && !r[used] &&
        node && node <= 4000 && u->ep <= 127 && u->cc <= 255 && u->prop <= 255 && u->prop2 <= 255) {
        u->kind = UID_VALUE;
        u->node = (uint16_t)node;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* devices and entities                                                       */

static void copy(char *dst, size_t size, const char *src) { snprintf(dst, size, "%s", src ? src : ""); }

/* Unix time of uptime second `at`, 0 when the clock isn't set yet */
static int64_t unix_at(uint32_t up, uint32_t at)
{
    int64_t now = (int64_t)time(NULL);
    return now > 1600000000 ? now - (int64_t)(up - at) : 0;
}

void zw_entity_device(const zw_ctrl_t *c, const zw_node_t *n, hub_device_t *d)
{
    memset(d, 0, sizeof(*d));
    dev_id(c, n->info.id, d->id, sizeof(d->id));
    if (n->info.name[0]) copy(d->name, sizeof(d->name), n->info.name);
    else snprintf(d->name, sizeof(d->name), "Z-Wave node %u", n->info.id);
    const char *m = zw_manufacturer_name(n->info.manufacturer_id);
    if (m) copy(d->manufacturer, sizeof(d->manufacturer), m);
    else snprintf(d->manufacturer, sizeof(d->manufacturer), "0x%04x", n->info.manufacturer_id);
    char prod[48];
    if (zw_product_name(n->info.manufacturer_id, n->info.product_id, prod, sizeof(prod)))
        copy(d->model, sizeof(d->model), prod);
    else
        snprintf(d->model, sizeof(d->model), "%s 0x%04x/0x%04x", zw_generic_class_name(n->info.generic),
                 n->info.product_type, n->info.product_id);
    snprintf(d->sw_version, sizeof(d->sw_version), "%u.%u", n->info.app_major, n->info.app_minor);
    copy(d->area, sizeof(d->area), n->info.location);
    dev_id(c, 0, d->via_device, sizeof(d->via_device));
    /* dead after failed sends; a sleeping device also when it has missed two wake-ups
     * (counted from the hub's start when it hasn't been heard since) */
    uint32_t up = zw_ctrl_uptime_s(c);
    d->tracked = true;
    d->responding = n->status != ZW_STATUS_DEAD;
    uint32_t iv = n->info.wakeup_interval;
    if (d->responding && iv && zw_node_is_sleeping(n) && up - n->last_seen > 2 * iv + 600) d->responding = false;
    d->last_seen = n->last_seen ? unix_at(up, n->last_seen) : 0;
}

void zw_entity_gateway_device(const zw_ctrl_t *c, hub_device_t *d)
{
    memset(d, 0, sizeof(*d));
    dev_id(c, 0, d->id, sizeof(d->id));
    copy(d->name, sizeof(d->name), "Z-Wave controller");
    const char *m = c->info.manufacturer_id ? zw_manufacturer_name(c->info.manufacturer_id) : NULL;
    copy(d->manufacturer, sizeof(d->manufacturer), m ? m : "");
    snprintf(d->model, sizeof(d->model), "USB stick (%s)", c->info.version[0] ? c->info.version : "Z-Wave");
    d->tracked = true;
    d->responding = c->state == ZW_CTRL_READY;
    if (d->responding) d->last_seen = unix_at(0, 0);
}

typedef struct {
    const char *key, *domain, *name, *device_class, *unit, *category;
    uint8_t needs_cc;
    bool when_dead;
} extra_t;

static const extra_t EXTRAS[] = {
    {"status", "sensor", "Node status", NULL, NULL, "diagnostic", 0, true},
    {"rssi", "sensor", "Signal strength", "signal_strength", "dBm", "diagnostic", 0, true},
    {"identify", "button", "Identify", "identify", NULL, "config", CC_INDICATOR, false},
    {"refresh", "button", "Refresh values", NULL, NULL, "config", 0, false},
    {"battery_low", "binary_sensor", "Battery low", "battery", NULL, "diagnostic", CC_BATTERY, true},
};
#define N_EXTRAS (sizeof(EXTRAS) / sizeof(EXTRAS[0]))

static const extra_t GATEWAY[] = {
    {"nodes", "sensor", "Devices", NULL, NULL, "diagnostic", 0, true},
    {"inclusion", "sensor", "Inclusion", NULL, NULL, NULL, 0, true},
    {"include", "button", "Add device", NULL, NULL, NULL, 0, true},
    {"exclude", "button", "Remove device", NULL, NULL, NULL, 0, true},
    {"stop", "button", "Stop add/remove", NULL, NULL, NULL, 0, true},
    {"heal", "button", "Heal network", NULL, NULL, "config", 0, true},
    {"backup", "button", "Back up controller", NULL, NULL, "config", 0, true},
};
#define N_GATEWAY (sizeof(GATEWAY) / sizeof(GATEWAY[0]))

static void value_entity(const zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *v, const char *domain,
                         hub_entity_t *e)
{
    memset(e, 0, sizeof(*e));
    value_uid(c, n->info.id, v, e->unique_id, sizeof(e->unique_id));
    dev_id(c, n->info.id, e->device_id, sizeof(e->device_id));
    e->domain = domain;
    if (v->cc == CC_THERMOSTAT_MODE) copy(e->name, sizeof(e->name), "Thermostat");
    else zw_value_label(v, e->name, sizeof(e->name));
    if (v->endpoint && n->info.ep_count) {
        size_t l = strlen(e->name);
        snprintf(e->name + l, sizeof(e->name) - l, " %u", v->endpoint);
    }
    const char *unit = zw_value_unit(v);
    if (!strcmp(domain, "sensor")) {
        e->unit = *unit ? (!strcmp(unit, "lux") ? "lx" : unit) : NULL;
        e->device_class = zw_entity_sensor_class(v);
        bool total = v->cc == CC_METER && (!strcmp(unit, "kWh") || !strcmp(unit, "m³") || !strcmp(unit, "kVAh"));
        e->state_class = total ? "total_increasing" : "measurement";
        if (v->cc == CC_BATTERY) e->entity_category = "diagnostic";
    } else if (!strcmp(domain, "binary_sensor")) {
        e->device_class = zw_entity_binary_class(n, v);
        const char *nm = v->cc == CC_SENSOR_BINARY && v->prop <= 1 ? model_binary(n, true) : NULL;
        if (nm && !v->endpoint) copy(e->name, sizeof(e->name), nm);
    } else if (!strcmp(domain, "cover")) {
        e->device_class = "shade";
        e->supported_features = HUB_COVER_OPEN | HUB_COVER_CLOSE | HUB_COVER_SET_POSITION;
    } else if (!strcmp(domain, "fan")) {
        e->supported_features = HUB_FAN_SET_SPEED | HUB_FAN_TURN_ON | HUB_FAN_TURN_OFF;
    } else if (!strcmp(domain, "siren")) {
        e->supported_features = HUB_SIREN_TURN_ON | HUB_SIREN_TURN_OFF;
        if (!v->endpoint && aeotec_siren(n)) e->supported_features |= HUB_SIREN_TONES | HUB_SIREN_VOLUME_SET;
        if (!v->endpoint) copy(e->name, sizeof(e->name), "Siren");
    } else if (!strcmp(domain, "climate")) {
        bool heat = zw_node_value(n, v->endpoint, CC_THERMOSTAT_SETPOINT, 1, 0) != NULL;
        bool cool = zw_node_value(n, v->endpoint, CC_THERMOSTAT_SETPOINT, 2, 0) != NULL;
        e->supported_features = HUB_CLIMATE_TURN_OFF | HUB_CLIMATE_TURN_ON;
        if (heat || cool) e->supported_features |= HUB_CLIMATE_TARGET_TEMP;
        if (heat && cool) e->supported_features |= HUB_CLIMATE_TARGET_TEMP_RANGE;
        if (zw_node_value(n, v->endpoint, CC_THERMOSTAT_FAN_MODE, 0, 0)) e->supported_features |= HUB_CLIMATE_FAN_MODE;
    } else if (!strcmp(domain, "number")) {
        e->device_class = "temperature";
        e->unit = *unit ? unit : NULL;
        /* a thermostat's setpoints: the thermostat (climate) sets heating and cooling; the rest are
         * settings of the device, not tiles of their own */
        if (v->cc == CC_THERMOSTAT_SETPOINT && zw_node_value(n, v->endpoint, CC_THERMOSTAT_MODE, 0, 0))
            e->entity_category = "config";
    } else if (!strcmp(domain, "event")) {
        e->device_class = "button";
    }
}

static void extra_entity(const zw_ctrl_t *c, uint16_t node, const extra_t *x, hub_entity_t *e)
{
    memset(e, 0, sizeof(*e));
    if (node) {
        snprintf(e->unique_id, sizeof(e->unique_id), "zwave_%08lx_%u_x_%s", (unsigned long)c->info.home_id, node,
                 x->key);
    } else {
        snprintf(e->unique_id, sizeof(e->unique_id), "zwave_%08lx_gw_%s", (unsigned long)c->info.home_id, x->key);
    }
    dev_id(c, node, e->device_id, sizeof(e->device_id));
    copy(e->name, sizeof(e->name), x->name);
    e->domain = x->domain;
    e->device_class = x->device_class;
    e->unit = x->unit;
    e->entity_category = x->category;
    if (x->unit) e->state_class = "measurement";
    e->available_when_dead = x->when_dead;
}

int zw_entity_list(const zw_ctrl_t *c, const zw_node_t *n, hub_entity_t *out, int max)
{
    int k = 0;
    for (int i = 0; i < n->value_count && k < max; i++) {
        const char *d = zw_entity_domain(n, &n->values[i]);
        if (d) value_entity(c, n, &n->values[i], d, &out[k++]);
    }
    for (size_t i = 0; i < N_EXTRAS && k < max; i++) {
        if (EXTRAS[i].needs_cc && !zw_node_has_cc(n, 0, EXTRAS[i].needs_cc)) continue;
        extra_entity(c, n->info.id, &EXTRAS[i], &out[k++]);
    }
    return k;
}

int zw_entity_gateway_list(const zw_ctrl_t *c, hub_entity_t *out, int max)
{
    int k = 0;
    for (size_t i = 0; i < N_GATEWAY && k < max; i++) extra_entity(c, 0, &GATEWAY[i], &out[k++]);
    return k;
}

/* ------------------------------------------------------------------------- */
/* states                                                                     */

static int pct_of(int32_t level) { return level >= 99 ? 100 : level <= 0 ? 0 : (int)((level * 100 + 49) / 99); }
static int level_of_pct(double pct) { return pct >= 100 ? 99 : pct <= 0 ? 0 : (int)rnd(pct * 99 / 100); }

/* Z-Wave thermostat mode <-> HA hvac mode; modes HA has no word for are left out */
static const struct {
    uint8_t zw;
    const char *ha;
} HVAC[] = {{0, "off"}, {1, "heat"}, {2, "cool"}, {3, "heat_cool"}, {6, "fan_only"}, {8, "dry"}, {10, "auto"}};
#define N_HVAC (sizeof(HVAC) / sizeof(HVAC[0]))
static const char *const ACTIONS[] = {"idle", "heating", "cooling", "fan",     "heating", "cooling",
                                      "fan",  "heating", "heating", "cooling", "heating", "heating"};

/* Z-Wave fan mode <-> HA fan mode */
static const char *const FAN_MODES[] = {"auto", "on", "auto_high", "on_high", "auto_medium", "on_medium",
                                        "circulation", "humidity_circulation", "left_right", "up_down", "quiet",
                                        "external_circulation"};
#define N_FAN_MODES (sizeof(FAN_MODES) / sizeof(FAN_MODES[0]))

/* the modes a thermostat said it supports (bit n = mode n), all when it didn't say */
static uint32_t supported_modes(const zw_node_t *n, uint8_t ep, uint8_t cc, uint32_t all)
{
    const zw_value_t *s = zw_node_value(n, ep, cc, THERMO_PROP_SUPPORTED, 0);
    return s && s->value ? (uint32_t)s->value : all;
}

static const char *hvac_of(int32_t zw)
{
    for (size_t i = 0; i < N_HVAC; i++) {
        if (HVAC[i].zw == zw) return HVAC[i].ha;
    }
    return NULL;
}

static double value_num(const zw_value_t *v)
{
    double d = v->value;
    for (int i = 0; i < v->precision; i++) d /= 10;
    return d;
}

/* the setpoint "temperature" means: cooling setpoint while cooling, else heating (or whichever exists) */
static const zw_value_t *active_setpoint(const zw_node_t *n, uint8_t ep, int32_t mode)
{
    const zw_value_t *heat = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 1, 0);
    const zw_value_t *cool = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 2, 0);
    if (mode == 2 && cool) return cool;
    return heat ? heat : cool;
}

static void climate_state(const zw_node_t *n, const zw_value_t *mode, char *state, size_t len, cJSON *attrs)
{
    const char *m = hvac_of(mode->value);
    copy(state, len, m ? m : "unknown");
    if (!attrs) return;
    uint8_t ep = mode->endpoint;
    cJSON *modes = cJSON_AddArrayToObject(attrs, "hvac_modes");
    uint32_t sup = supported_modes(n, ep, CC_THERMOSTAT_MODE, 0xFFFFFFFF);
    for (size_t i = 0; i < N_HVAC; i++)
        if (sup & (1u << HVAC[i].zw)) cJSON_AddItemToArray(modes, cJSON_CreateString(HVAC[i].ha));
    const zw_value_t *fan = zw_node_value(n, ep, CC_THERMOSTAT_FAN_MODE, 0, 0);
    if (fan) {
        if (fan->value >= 0 && fan->value < (int32_t)N_FAN_MODES)
            cJSON_AddStringToObject(attrs, "fan_mode", FAN_MODES[fan->value]);
        cJSON *fm = cJSON_AddArrayToObject(attrs, "fan_modes");
        uint32_t fsup = supported_modes(n, ep, CC_THERMOSTAT_FAN_MODE, 0x3); /* auto / on */
        for (size_t i = 0; i < N_FAN_MODES; i++)
            if (fsup & (1u << i)) cJSON_AddItemToArray(fm, cJSON_CreateString(FAN_MODES[i]));
    }
    const zw_value_t *fst = zw_node_value(n, ep, CC_THERMOSTAT_FAN_STATE, 0, 0);
    if (fst) cJSON_AddStringToObject(attrs, "fan_state", fst->value ? "running" : "idle");
    const zw_value_t *heat = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 1, 0);
    const zw_value_t *cool = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 2, 0);
    const zw_value_t *sp = active_setpoint(n, ep, mode->value);
    bool f = sp && sp->scale == 1;
    if (sp) cJSON_AddNumberToObject(attrs, "temperature", value_num(sp));
    if (heat && cool) {
        cJSON_AddNumberToObject(attrs, "target_temp_low", value_num(heat));
        cJSON_AddNumberToObject(attrs, "target_temp_high", value_num(cool));
    }
    const zw_value_t *cur = zw_node_value(n, ep, CC_SENSOR_MULTILEVEL, 1, 0);
    if (!cur && ep) cur = zw_node_value(n, 0, CC_SENSOR_MULTILEVEL, 1, 0);
    if (cur) {
        /* in the setpoints' unit: a thermostat may report its sensor in °C and its setpoints in °F
         * (both CCs: scale 0 = °C, 1 = °F) */
        double t = value_num(cur);
        if (sp && cur->scale != sp->scale && cur->scale <= 1 && sp->scale <= 1)
            t = sp->scale == 1 ? t * 9.0 / 5.0 + 32.0 : (t - 32.0) * 5.0 / 9.0;
        cJSON_AddNumberToObject(attrs, "current_temperature", round(t * 10.0) / 10.0);
    }
    const zw_value_t *hum = zw_node_value(n, ep, CC_SENSOR_MULTILEVEL, 5, 0);
    if (!hum && ep) hum = zw_node_value(n, 0, CC_SENSOR_MULTILEVEL, 5, 0);
    if (hum) cJSON_AddNumberToObject(attrs, "current_humidity", value_num(hum));
    const zw_value_t *op = zw_node_value(n, ep, CC_THERMOSTAT_OP_STATE, 0, 0);
    if (op) {
        int a = op->value;
        const char *act = a >= 0 && a < (int)(sizeof(ACTIONS) / sizeof(ACTIONS[0])) ? ACTIONS[a] : "idle";
        if (!strcmp(act, "idle") && fst && fst->value) act = "fan"; /* only the fan runs */
        cJSON_AddStringToObject(attrs, "hvac_action", act);
    }
    cJSON_AddNumberToObject(attrs, "min_temp", f ? 40 : 5);
    cJSON_AddNumberToObject(attrs, "max_temp", f ? 95 : 35);
    cJSON_AddNumberToObject(attrs, "target_temp_step", 0.5);
    cJSON_AddStringToObject(attrs, "temperature_unit", f ? "°F" : "°C");
}

static const char *const SCENE_KEYS[] = {"pressed", "released", "held", "pressed_2x", "pressed_3x", "pressed_4x",
                                         "pressed_5x"};

static void value_state(const zw_node_t *n, const zw_value_t *v, const char *domain, char *state, size_t len,
                        cJSON *attrs)
{
    if (!strcmp(domain, "switch") || !strcmp(domain, "siren")) {
        copy(state, len, v->value ? "on" : "off");
        if (attrs && !strcmp(domain, "siren") && !v->endpoint && aeotec_siren(n)) {
            cJSON *tones = cJSON_AddArrayToObject(attrs, "available_tones");
            for (int i = 1; i <= SIREN_TONES; i++) cJSON_AddItemToArray(tones, cJSON_CreateNumber(i));
            const zw_value_t *cfg = zw_node_value(n, 0, CC_CONFIGURATION, SIREN_PARAM, 0);
            int tone = cfg ? (cfg->value >> 8) & 0xff : 0, vol = cfg ? cfg->value & 0xff : 0;
            if (tone >= 1 && tone <= SIREN_TONES) cJSON_AddNumberToObject(attrs, "tone", tone);
            if (vol >= 1 && vol <= 3) cJSON_AddNumberToObject(attrs, "volume_level", vol == 1 ? 0.33 : vol == 2 ? 0.67 : 1.0);
        }
    } else if (!strcmp(domain, "light")) {
        copy(state, len, v->value > 0 ? "on" : "off");
        if (attrs) {
            cJSON *modes = cJSON_AddArrayToObject(attrs, "supported_color_modes");
            cJSON_AddItemToArray(modes, cJSON_CreateString("brightness"));
            cJSON_AddStringToObject(attrs, "color_mode", "brightness");
            if (v->value > 0) cJSON_AddNumberToObject(attrs, "brightness", v->value >= 99 ? 255 : (v->value * 255 + 49) / 99);
            else cJSON_AddNullToObject(attrs, "brightness");
        }
    } else if (!strcmp(domain, "cover")) {
        copy(state, len, v->value > 0 ? "open" : "closed");
        if (attrs) cJSON_AddNumberToObject(attrs, "current_position", pct_of(v->value));
    } else if (!strcmp(domain, "fan")) {
        copy(state, len, v->value > 0 ? "on" : "off");
        if (attrs) cJSON_AddNumberToObject(attrs, "percentage", pct_of(v->value));
    } else if (!strcmp(domain, "climate")) {
        climate_state(n, v, state, len, attrs);
    } else if (!strcmp(domain, "binary_sensor")) {
        bool on = v->cc == CC_NOTIFICATION ? zw_entity_notification_on(v->prop, v->value) : v->value != 0;
        copy(state, len, on ? "on" : "off");
    } else if (!strcmp(domain, "event")) {
        copy(state, len, "unknown"); /* events are sent through the sink, not as state */
        if (attrs) {
            cJSON *types = cJSON_AddArrayToObject(attrs, "event_types");
            if (v->cc == CC_CENTRAL_SCENE) {
                for (int i = 0; i < 7; i++) cJSON_AddItemToArray(types, cJSON_CreateString(SCENE_KEYS[i]));
            } else {
                cJSON_AddItemToArray(types, cJSON_CreateString("activated"));
            }
        }
    } else { /* sensor, number */
        zw_value_format(v, state, len);
        if (attrs && !strcmp(domain, "number")) {
            bool f = v->scale == 1;
            cJSON_AddNumberToObject(attrs, "min", f ? 40 : 5);
            cJSON_AddNumberToObject(attrs, "max", f ? 95 : 35);
            cJSON_AddNumberToObject(attrs, "step", 0.5);
        }
    }
}

bool zw_entity_state(const zw_ctrl_t *c, const char *unique_id, char *state, size_t len, cJSON *attrs)
{
    eid_t u;
    if (!parse_uid(c, unique_id, &u)) return false;
    if (u.kind == UID_GATEWAY) {
        if (!strcmp(u.key, "nodes")) snprintf(state, len, "%d", c->node_count);
        else if (!strcmp(u.key, "inclusion")) copy(state, len, zw_incl_state_str(c->incl_state));
        else {
            bool known = false;
            for (size_t i = 0; i < N_GATEWAY; i++) known |= !strcmp(GATEWAY[i].key, u.key);
            if (!known) return false;
            copy(state, len, "unknown"); /* buttons */
        }
        return true;
    }
    const zw_node_t *n = zw_ctrl_node((zw_ctrl_t *)c, u.node);
    if (!n) return false;
    bool dead = n->status == ZW_STATUS_DEAD;
    if (u.kind == UID_EXTRA) {
        const extra_t *x = NULL;
        for (size_t i = 0; i < N_EXTRAS; i++) {
            if (!strcmp(EXTRAS[i].key, u.key)) x = &EXTRAS[i];
        }
        if (!x || (x->needs_cc && !zw_node_has_cc(n, 0, x->needs_cc))) return false;
        if (dead && !x->when_dead) {
            copy(state, len, "unavailable");
        } else if (!strcmp(x->key, "status")) {
            copy(state, len, zw_node_status_str(n->status));
        } else if (!strcmp(x->key, "rssi")) {
            if (n->rssi_valid) snprintf(state, len, "%d", n->rssi);
            else copy(state, len, "unknown");
        } else if (!strcmp(x->key, "battery_low")) {
            const zw_value_t *b = zw_node_value(n, 0, CC_BATTERY, 0, 0);
            copy(state, len, !b ? "unknown" : b->value <= 10 ? "on" : "off");
        } else {
            copy(state, len, "unknown"); /* buttons */
        }
        return true;
    }
    const zw_value_t *v = zw_node_value(n, (uint8_t)u.ep, (uint8_t)u.cc, (uint8_t)u.prop, (uint8_t)u.prop2);
    const char *domain = v ? zw_entity_domain(n, v) : NULL;
    if (!domain) return false;
    if (dead) {
        copy(state, len, "unavailable");
        return true;
    }
    value_state(n, v, domain, state, len, attrs);
    return true;
}

bool zw_entity_device_of(const zw_ctrl_t *c, const char *unique_id, char *device_id, size_t len)
{
    char st[48];
    eid_t u;
    if (!parse_uid(c, unique_id, &u) || !zw_entity_state(c, unique_id, st, sizeof(st), NULL)) return false;
    dev_id(c, u.kind == UID_GATEWAY ? 0 : u.node, device_id, len);
    return true;
}

bool zw_entity_device_exists(const zw_ctrl_t *c, const char *device_id)
{
    if (!c->info.home_id || !device_id) return false;
    char id[HUB_ID_LEN];
    dev_id(c, 0, id, sizeof(id));
    if (!strcmp(id, device_id)) return true;
    for (int i = 0; i < c->node_count; i++) {
        dev_id(c, c->nodes[i]->info.id, id, sizeof(id));
        if (!strcmp(id, device_id)) return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* services                                                                   */

static hub_result_t result_of(zw_status_t st)
{
    return st == ZW_OK ? HUB_OK : st == ZW_ERR_INVALID ? HUB_ERR_INVALID : HUB_ERR_BUSY;
}

static bool num_field(const cJSON *data, const char *key, double *out)
{
    const cJSON *x = data ? cJSON_GetObjectItemCaseSensitive(data, key) : NULL;
    if (!cJSON_IsNumber(x) || !isfinite(x->valuedouble)) return false;
    *out = x->valuedouble;
    return true;
}

static hub_result_t set(zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *v, int32_t value)
{
    return result_of(zw_ctrl_set_value(c, n->info.id, v->endpoint, v->cc, v->prop, value, v->size));
}

/* siren.turn_on data: "tone" 1..5 (number or text) and "volume_level" 0..1. On an Aeotec siren
 * these set parameter 37 first (only when it changes); elsewhere they are refused. */
static hub_result_t siren_sound(zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *v, const cJSON *data)
{
    const cJSON *t = data ? cJSON_GetObjectItemCaseSensitive(data, "tone") : NULL;
    double vol = 0;
    bool has_vol = num_field(data, "volume_level", &vol);
    if (!t && !has_vol) return HUB_OK;
    if (v->endpoint || !aeotec_siren(n)) return HUB_ERR_NOT_SUPPORTED;
    const zw_value_t *cfg = zw_node_value(n, 0, CC_CONFIGURATION, SIREN_PARAM, 0);
    int tone = cfg ? (cfg->value >> 8) & 0xff : 1, level = cfg ? cfg->value & 0xff : 3;
    if (tone < 1 || tone > SIREN_TONES) tone = 1;
    if (level < 1 || level > 3) level = 3;
    if (t) {
        double x;
        if (cJSON_IsNumber(t)) x = t->valuedouble;
        else if (cJSON_IsString(t) && t->valuestring[0]) {
            char *end;
            x = strtod(t->valuestring, &end);
            if (*end) return HUB_ERR_INVALID;
        } else return HUB_ERR_INVALID;
        if (!isfinite(x) || x != (int)x || x < 1 || x > SIREN_TONES) return HUB_ERR_INVALID;
        tone = (int)x;
    }
    if (has_vol) {
        if (vol < 0 || vol > 1) return HUB_ERR_INVALID;
        level = vol <= 0.34 ? 1 : vol <= 0.67 ? 2 : 3;
    }
    int32_t want = (tone << 8) | level;
    if (cfg && cfg->value == want) return HUB_OK;
    return result_of(zw_ctrl_set_value(c, n->info.id, 0, CC_CONFIGURATION, SIREN_PARAM, want, 2));
}

static hub_result_t set_setpoint(zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *sp, double degrees)
{
    if (!sp) return HUB_ERR_NOT_SUPPORTED;
    if (degrees < -100 || degrees > 200) return HUB_ERR_INVALID;
    return result_of(zw_ctrl_set_value(c, n->info.id, sp->endpoint, CC_THERMOSTAT_SETPOINT, sp->prop,
                                       (int32_t)rnd(degrees * 10), 0));
}

static hub_result_t climate_service(zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *mode, const char *svc,
                                    const cJSON *data)
{
    uint8_t ep = mode->endpoint;
    if (!strcmp(svc, "set_hvac_mode") || !strcmp(svc, "turn_off") || !strcmp(svc, "turn_on")) {
        const char *want;
        if (!strcmp(svc, "turn_off")) {
            want = "off";
        } else if (!strcmp(svc, "turn_on")) {
            want = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 1, 0) ? "heat" : "cool";
        } else {
            const cJSON *m = data ? cJSON_GetObjectItemCaseSensitive(data, "hvac_mode") : NULL;
            if (!cJSON_IsString(m)) return HUB_ERR_INVALID;
            want = m->valuestring;
        }
        uint32_t sup = supported_modes(n, ep, CC_THERMOSTAT_MODE, 0xFFFFFFFF);
        for (size_t i = 0; i < N_HVAC; i++) {
            if (!strcmp(HVAC[i].ha, want)) return sup & (1u << HVAC[i].zw) ? set(c, n, mode, HVAC[i].zw) : HUB_ERR_NOT_SUPPORTED;
        }
        return HUB_ERR_INVALID;
    }
    if (!strcmp(svc, "set_fan_mode")) {
        const cJSON *m = data ? cJSON_GetObjectItemCaseSensitive(data, "fan_mode") : NULL;
        const zw_value_t *fan = zw_node_value(n, ep, CC_THERMOSTAT_FAN_MODE, 0, 0);
        if (!fan) return HUB_ERR_NOT_SUPPORTED;
        if (!cJSON_IsString(m)) return HUB_ERR_INVALID;
        uint32_t fsup = supported_modes(n, ep, CC_THERMOSTAT_FAN_MODE, 0x3);
        for (size_t i = 0; i < N_FAN_MODES; i++) {
            if (!strcmp(FAN_MODES[i], m->valuestring)) return fsup & (1u << i) ? set(c, n, fan, (int32_t)i) : HUB_ERR_INVALID;
        }
        return HUB_ERR_INVALID;
    }
    if (!strcmp(svc, "set_temperature")) {
        double t, lo, hi;
        bool has_t = num_field(data, "temperature", &t);
        bool has_range = num_field(data, "target_temp_low", &lo) && num_field(data, "target_temp_high", &hi);
        if (!has_t && !has_range) return HUB_ERR_INVALID;
        const cJSON *m = data ? cJSON_GetObjectItemCaseSensitive(data, "hvac_mode") : NULL;
        if (cJSON_IsString(m)) {
            hub_result_t r = climate_service(c, n, mode, "set_hvac_mode", data);
            if (r != HUB_OK) return r;
        }
        hub_result_t r = HUB_OK;
        if (has_t) r = set_setpoint(c, n, active_setpoint(n, ep, mode->value), t);
        if (r == HUB_OK && has_range) {
            r = set_setpoint(c, n, zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 1, 0), lo);
            if (r == HUB_OK) r = set_setpoint(c, n, zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, 2, 0), hi);
        }
        return r;
    }
    return HUB_ERR_NOT_SUPPORTED;
}

static hub_result_t value_service(zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *v, const char *domain,
                                  const char *svc, const cJSON *data)
{
    double x;
    bool on = v->value > 0;
    if (!strcmp(domain, "siren") && !strcmp(svc, "turn_on")) {
        hub_result_t r = siren_sound(c, n, v, data);
        return r == HUB_OK ? set(c, n, v, 1) : r;
    }
    if (!strcmp(domain, "switch") || !strcmp(domain, "siren")) {
        if (!strcmp(svc, "turn_on")) return set(c, n, v, 1);
        if (!strcmp(svc, "turn_off")) return set(c, n, v, 0);
        if (!strcmp(svc, "toggle")) return set(c, n, v, on ? 0 : 1);
    } else if (!strcmp(domain, "light")) {
        if (!strcmp(svc, "turn_on") || (!strcmp(svc, "toggle") && !on)) {
            if (num_field(data, "brightness", &x)) {
                if (x < 0 || x > 255) return HUB_ERR_INVALID;
                return set(c, n, v, x <= 0 ? 0 : x >= 255 ? 99 : (int32_t)rnd(x * 99 / 255) ? (int32_t)rnd(x * 99 / 255) : 1);
            }
            if (num_field(data, "brightness_pct", &x)) {
                if (x < 0 || x > 100) return HUB_ERR_INVALID;
                return set(c, n, v, level_of_pct(x));
            }
            return set(c, n, v, 255); /* on at the last level */
        }
        if (!strcmp(svc, "turn_off") || !strcmp(svc, "toggle")) return set(c, n, v, 0);
    } else if (!strcmp(domain, "cover")) {
        if (!strcmp(svc, "open_cover")) return set(c, n, v, 99);
        if (!strcmp(svc, "close_cover")) return set(c, n, v, 0);
        if (!strcmp(svc, "set_cover_position")) {
            if (!num_field(data, "position", &x) || x < 0 || x > 100) return HUB_ERR_INVALID;
            return set(c, n, v, level_of_pct(x));
        }
        if (!strcmp(svc, "toggle")) return set(c, n, v, on ? 0 : 99);
    } else if (!strcmp(domain, "fan")) {
        if (!strcmp(svc, "turn_on") || !strcmp(svc, "set_percentage") || (!strcmp(svc, "toggle") && !on)) {
            if (num_field(data, "percentage", &x)) {
                if (x < 0 || x > 100) return HUB_ERR_INVALID;
                return set(c, n, v, level_of_pct(x));
            }
            if (!strcmp(svc, "set_percentage")) return HUB_ERR_INVALID;
            return set(c, n, v, 255);
        }
        if (!strcmp(svc, "turn_off") || !strcmp(svc, "toggle")) return set(c, n, v, 0);
    } else if (!strcmp(domain, "climate")) {
        return climate_service(c, n, v, svc, data);
    } else if (!strcmp(domain, "number")) {
        if (!strcmp(svc, "set_value")) {
            if (!num_field(data, "value", &x)) return HUB_ERR_INVALID;
            return set_setpoint(c, n, v, x);
        }
    }
    return HUB_ERR_NOT_SUPPORTED;
}

hub_result_t zw_entity_service(zw_ctrl_t *c, const char *unique_id, const char *service, const cJSON *data)
{
    eid_t u;
    if (!unique_id || !service || !parse_uid(c, unique_id, &u)) return HUB_ERR_NOT_FOUND;
    const char *dot = strchr(service, '.');
    if (!dot) return HUB_ERR_NOT_SUPPORTED;
    const char *svc = dot + 1;
    size_t dl = (size_t)(dot - service);
    if (u.kind == UID_GATEWAY) {
        if (strncmp(service, "button", dl) || dl != 6 || strcmp(svc, "press")) {
            bool known = false;
            for (size_t i = 0; i < N_GATEWAY; i++) known |= !strcmp(GATEWAY[i].key, u.key);
            return known ? HUB_ERR_NOT_SUPPORTED : HUB_ERR_NOT_FOUND;
        }
        if (!strcmp(u.key, "include")) return result_of(zw_ctrl_start_inclusion(c));
        if (!strcmp(u.key, "exclude")) return result_of(zw_ctrl_start_exclusion(c));
        if (!strcmp(u.key, "stop")) return result_of(zw_ctrl_stop_inclusion(c));
        if (!strcmp(u.key, "heal")) return result_of(zw_ctrl_heal_network(c));
        if (!strcmp(u.key, "backup")) return result_of(zw_ctrl_nvm_backup(c));
        for (size_t i = 0; i < N_GATEWAY; i++) {
            if (!strcmp(GATEWAY[i].key, u.key)) return HUB_ERR_NOT_SUPPORTED; /* a sensor, not a button */
        }
        return HUB_ERR_NOT_FOUND;
    }
    zw_node_t *n = zw_ctrl_node(c, u.node);
    if (!n) return HUB_ERR_NOT_FOUND;
    if (u.kind == UID_EXTRA) {
        bool is_button = !strcmp(u.key, "identify") || !strcmp(u.key, "refresh");
        if (!is_button) return HUB_ERR_NOT_SUPPORTED;
        if (strncmp(service, "button", dl) || dl != 6 || strcmp(svc, "press")) return HUB_ERR_NOT_SUPPORTED;
        if (!strcmp(u.key, "identify")) {
            if (!zw_node_has_cc(n, 0, CC_INDICATOR)) return HUB_ERR_NOT_FOUND;
            return result_of(zw_ctrl_identify(c, n->info.id));
        }
        return result_of(zw_ctrl_refresh(c, n->info.id));
    }
    const zw_value_t *v = zw_node_value(n, (uint8_t)u.ep, (uint8_t)u.cc, (uint8_t)u.prop, (uint8_t)u.prop2);
    const char *domain = v ? zw_entity_domain(n, v) : NULL;
    if (!domain) return HUB_ERR_NOT_FOUND;
    if (strlen(domain) != dl || strncmp(service, domain, dl)) {
        /* "homeassistant.turn_on" style generic calls go to the entity's own domain */
        if (dl != 13 || strncmp(service, "homeassistant", 13)) return HUB_ERR_NOT_SUPPORTED;
    }
    return value_service(c, n, v, domain, svc, data);
}

/* ------------------------------------------------------------------------- */
/* event bridge                                                               */

static uint32_t fnv(uint32_t h, const void *data, size_t len)
{
    const uint8_t *p = data;
    for (size_t i = 0; i < len; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

static uint32_t list_sig(const hub_device_t *d, const hub_entity_t *e, int count)
{
    uint32_t h = fnv(2166136261u, d, sizeof(*d));
    for (int i = 0; i < count; i++) {
        h = fnv(h, e[i].unique_id, strlen(e[i].unique_id));
        h = fnv(h, e[i].name, strlen(e[i].name));
        h = fnv(h, e[i].domain, strlen(e[i].domain));
        h = fnv(h, &e[i].supported_features, sizeof(e[i].supported_features));
    }
    return h ? h : 1;
}

static int bridge_slot(zw_entity_bridge_t *b, uint16_t id, bool add)
{
    for (int i = 0; i < b->count; i++) {
        if (b->id[i] == id) return i;
    }
    if (!add || b->count >= ZW_MAX_NODES) return -1;
    b->id[b->count] = id;
    b->sig[b->count] = 0;
    return b->count++;
}

static void bridge_drop(zw_entity_bridge_t *b, uint16_t id)
{
    int i = bridge_slot(b, id, false);
    if (i < 0) return;
    b->count--;
    b->id[i] = b->id[b->count];
    b->sig[i] = b->sig[b->count];
}

void zw_entity_bridge_init(zw_entity_bridge_t *b) { memset(b, 0, sizeof(*b)); }

static void push_state(const zw_ctrl_t *c, const hub_sink_t *sink, const char *uid)
{
    if (!sink->state) return;
    char state[48];
    cJSON *attrs = cJSON_CreateObject();
    if (zw_entity_state(c, uid, state, sizeof(state), attrs)) {
        sink->state(sink->ctx, uid, state, cJSON_GetArraySize(attrs) ? attrs : NULL);
    }
    cJSON_Delete(attrs);
}

/* announce the node if its entity list changed; with all_states also push every state */
static void sync_node(zw_ctrl_t *c, zw_entity_bridge_t *b, const hub_sink_t *sink, const zw_node_t *n, bool force,
                      bool all_states)
{
    hub_entity_t *list = malloc(sizeof(hub_entity_t) * ZW_ENTITY_MAX);
    if (!list) return;
    hub_device_t dev;
    zw_entity_device(c, n, &dev);
    int count = zw_entity_list(c, n, list, ZW_ENTITY_MAX);
    uint32_t sig = list_sig(&dev, list, count);
    int slot = bridge_slot(b, n->info.id, true);
    bool changed = force || slot < 0 || b->sig[slot] != sig;
    if (changed && sink->device_added) sink->device_added(sink->ctx, &dev, list, count);
    if (slot >= 0) b->sig[slot] = sig;
    if (changed || all_states) {
        for (int i = 0; i < count; i++) push_state(c, sink, list[i].unique_id);
    }
    free(list);
}

static void sync_gateway(zw_ctrl_t *c, const hub_sink_t *sink)
{
    hub_entity_t list[N_GATEWAY];
    hub_device_t dev;
    zw_entity_gateway_device(c, &dev);
    int count = zw_entity_gateway_list(c, list, (int)N_GATEWAY);
    if (sink->device_added) sink->device_added(sink->ctx, &dev, list, count);
    for (int i = 0; i < count; i++) push_state(c, sink, list[i].unique_id);
}

void zw_entity_sync_all(zw_ctrl_t *c, zw_entity_bridge_t *b, const hub_sink_t *sink)
{
    if (!c->info.home_id) return;
    sync_gateway(c, sink);
    for (int i = 0; i < c->node_count; i++) sync_node(c, b, sink, c->nodes[i], true, true);
}

static void push_gateway_state(const zw_ctrl_t *c, const hub_sink_t *sink, const char *key)
{
    char uid[HUB_ID_LEN];
    snprintf(uid, sizeof(uid), "zwave_%08lx_gw_%s", (unsigned long)c->info.home_id, key);
    push_state(c, sink, uid);
}

static void push_extra_state(const zw_ctrl_t *c, const hub_sink_t *sink, uint16_t node, const char *key)
{
    char uid[HUB_ID_LEN];
    snprintf(uid, sizeof(uid), "zwave_%08lx_%u_x_%s", (unsigned long)c->info.home_id, node, key);
    push_state(c, sink, uid);
}

void zw_entity_on_event(zw_ctrl_t *c, zw_entity_bridge_t *b, const hub_sink_t *sink, const zw_event_t *ev)
{
    if (!c->info.home_id) return;
    zw_node_t *n = ev->node_id ? zw_ctrl_node(c, ev->node_id) : NULL;
    switch (ev->type) {
    case ZW_EVT_CTRL_STATE:
        if (c->state == ZW_CTRL_READY && b->count == 0) zw_entity_sync_all(c, b, sink);
        break;
    case ZW_EVT_NODE_ADDED:
    case ZW_EVT_NODE_UPDATED:
        /* status changes (alive/dead/asleep) change every entity's availability */
        if (n) sync_node(c, b, sink, n, false, true);
        push_gateway_state(c, sink, "nodes");
        break;
    case ZW_EVT_NODE_REMOVED: {
        char id[HUB_ID_LEN];
        dev_id(c, ev->node_id, id, sizeof(id));
        bridge_drop(b, ev->node_id);
        if (sink->device_removed) sink->device_removed(sink->ctx, id);
        push_gateway_state(c, sink, "nodes");
        break;
    }
    case ZW_EVT_INCLUSION:
        push_gateway_state(c, sink, "inclusion");
        break;
    case ZW_EVT_VALUE: {
        if (!n || !ev->value) break;
        const zw_value_t *v = ev->value;
        sync_node(c, b, sink, n, false, false); /* a first report can add an entity */
        const char *domain = zw_entity_domain(n, v);
        char uid[HUB_ID_LEN];
        if (domain && !strcmp(domain, "event")) {
            if (sink->event) {
                value_uid(c, n->info.id, v, uid, sizeof(uid));
                cJSON *data = cJSON_CreateObject();
                const char *type = "activated";
                if (v->cc == CC_CENTRAL_SCENE) {
                    type = v->value >= 0 && v->value < 7 ? SCENE_KEYS[v->value] : "pressed";
                    cJSON_AddNumberToObject(data, "scene", v->prop);
                } else {
                    cJSON_AddNumberToObject(data, "scene", v->value);
                }
                sink->event(sink->ctx, uid, type, data);
                cJSON_Delete(data);
            }
        } else if (domain) {
            value_uid(c, n->info.id, v, uid, sizeof(uid));
            push_state(c, sink, uid);
        }
        /* entities that read this value too */
        bool climate_input = v->cc == CC_THERMOSTAT_SETPOINT || v->cc == CC_THERMOSTAT_OP_STATE ||
                             v->cc == CC_THERMOSTAT_FAN_MODE || v->cc == CC_THERMOSTAT_FAN_STATE ||
                             (v->cc == CC_THERMOSTAT_MODE && v->prop == THERMO_PROP_SUPPORTED) ||
                             (v->cc == CC_SENSOR_MULTILEVEL && v->prop == 1);
        if (climate_input) {
            for (int ep = 0; ep <= n->info.ep_count; ep++) {
                const zw_value_t *mode = zw_node_value(n, (uint8_t)ep, CC_THERMOSTAT_MODE, 0, 0);
                if (!mode || (ep != v->endpoint && v->endpoint != 0)) continue;
                value_uid(c, n->info.id, mode, uid, sizeof(uid));
                push_state(c, sink, uid);
            }
        }
        if (v->cc == CC_BATTERY) push_extra_state(c, sink, n->info.id, "battery_low");
        push_extra_state(c, sink, n->info.id, "rssi");
        break;
    }
    default:
        break;
    }
}

/* ------------------------------------------------------------------------- */
/* change feed                                                                */

void zw_hub_feed_init(zw_hub_feed_t *f)
{
    memset(f, 0, sizeof(*f));
    f->next_seq = 1;
    zw_entity_bridge_init(&f->bridge);
}

static char *dup_json(const cJSON *o)
{
    return o ? cJSON_PrintUnformatted(o) : NULL;
}

static void feed_push(zw_hub_feed_t *f, uint8_t kind, const char *id, const char *text, const cJSON *data)
{
    char *json = dup_json(data);
    if (kind == ZW_HUB_STATE) {
        /* a state that did not change (re-sent for a whole node) is not a change */
        for (uint32_t s = f->next_seq; s > 1 && f->next_seq - s < ZW_HUB_FEED_LEN; s--) {
            const zw_hub_change_t *r = &f->recs[(s - 1) % ZW_HUB_FEED_LEN];
            if (r->seq != s - 1 || strcmp(r->id, id)) continue;
            if (r->kind == ZW_HUB_STATE && !strcmp(r->text, text) &&
                ((!r->json && !json) || (r->json && json && !strcmp(r->json, json)))) {
                free(json);
                return;
            }
            break;
        }
    }
    zw_hub_change_t *r = &f->recs[f->next_seq % ZW_HUB_FEED_LEN];
    free(r->json);
    r->seq = f->next_seq++;
    r->kind = kind;
    copy(r->id, sizeof(r->id), id);
    copy(r->text, sizeof(r->text), text);
    r->json = json;
}

static void f_added(void *ctx, const hub_device_t *d, const hub_entity_t *e, int n)
{
    feed_push(ctx, ZW_HUB_DEVICE, d->id, "", NULL);
}
static void f_removed(void *ctx, const char *id) { feed_push(ctx, ZW_HUB_DEVICE_REMOVED, id, "", NULL); }
static void f_state(void *ctx, const char *id, const char *st, const cJSON *attrs)
{
    zw_hub_feed_t *f = ctx;
    feed_push(f, ZW_HUB_STATE, id, st, attrs);
    if (f->tap && f->tap->state) f->tap->state(f->tap->ctx, id, st, attrs);
}
static void f_event(void *ctx, const char *id, const char *type, const cJSON *data)
{
    zw_hub_feed_t *f = ctx;
    feed_push(f, ZW_HUB_EVENT, id, type, data);
    if (f->tap && f->tap->event) f->tap->event(f->tap->ctx, id, type, data);
}

void zw_hub_feed_on_event(zw_ctrl_t *c, zw_hub_feed_t *f, const zw_event_t *ev)
{
    hub_sink_t sink = {.device_added = f_added, .device_removed = f_removed, .state = f_state, .event = f_event,
                       .ctx = f};
    zw_entity_on_event(c, &f->bridge, &sink, ev);
}

void zw_hub_feed_state(zw_hub_feed_t *f, const char *id, const char *st, const cJSON *attrs)
{
    f_state(f, id, st, attrs);
}

void zw_hub_feed_device(zw_hub_feed_t *f, const char *id, bool removed)
{
    if (removed) f_removed(f, id);
    else feed_push(f, ZW_HUB_DEVICE, id, "", NULL);
}

cJSON *zw_hub_feed_json(const zw_hub_feed_t *f, uint32_t since)
{
    cJSON *o = cJSON_CreateObject();
    uint32_t last = f->next_seq - 1;
    uint32_t oldest = f->next_seq > ZW_HUB_FEED_LEN ? f->next_seq - ZW_HUB_FEED_LEN : 1;
    cJSON_AddNumberToObject(o, "seq", last);
    /* since ahead of us = the device restarted; since before the oldest kept = some were lost */
    bool resync = since > last || (since + 1 < oldest);
    cJSON_AddBoolToObject(o, "resync", resync);
    cJSON *arr = cJSON_AddArrayToObject(o, "changes");
    if (since > last) since = 0;
    for (uint32_t s = since + 1 > oldest ? since + 1 : oldest; s <= last; s++) {
        const zw_hub_change_t *r = &f->recs[s % ZW_HUB_FEED_LEN];
        if (r->seq != s) continue;
        cJSON *x = cJSON_CreateObject();
        cJSON_AddNumberToObject(x, "seq", s);
        cJSON *data = r->json ? cJSON_Parse(r->json) : NULL;
        switch (r->kind) {
        case ZW_HUB_STATE:
            cJSON_AddStringToObject(x, "type", "state");
            cJSON_AddStringToObject(x, "entity_id", r->id);
            cJSON_AddStringToObject(x, "state", r->text);
            cJSON_AddItemToObject(x, "attributes", data ? data : cJSON_CreateObject());
            break;
        case ZW_HUB_EVENT:
            cJSON_AddStringToObject(x, "type", "event");
            cJSON_AddStringToObject(x, "entity_id", r->id);
            cJSON_AddStringToObject(x, "event_type", r->text);
            cJSON_AddItemToObject(x, "data", data ? data : cJSON_CreateObject());
            break;
        case ZW_HUB_DEVICE:
            cJSON_Delete(data);
            cJSON_AddStringToObject(x, "type", "device");
            cJSON_AddStringToObject(x, "device_id", r->id);
            break;
        default:
            cJSON_Delete(data);
            cJSON_AddStringToObject(x, "type", "device_removed");
            cJSON_AddStringToObject(x, "device_id", r->id);
            break;
        }
        cJSON_AddItemToArray(arr, x);
    }
    return o;
}
