/* Hub entities (not Z-Wave's) as Home Assistant MQTT entities: see hub_mqtt.h */
#include "hub_mqtt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static bool is(const char *a, const char *b) { return a && b && !strcmp(a, b); }

const char *hub_mqtt_component(const hub_entity_t *e)
{
    const char *d = e ? e->domain : NULL;
    if (!d) return NULL;
    static const char *const SAME[] = {"switch", "light", "binary_sensor", "sensor", "device_tracker", "select",
                                       "number", "scene", "button", "lock", "cover", "alarm_control_panel", "siren"};
    for (size_t i = 0; i < sizeof(SAME) / sizeof(SAME[0]); i++)
        if (!strcmp(d, SAME[i])) return SAME[i];
    if (!strcmp(d, "input_boolean")) return "switch";
    if (!strcmp(d, "input_select")) return "select";
    if (!strcmp(d, "timer")) return "sensor";
    return NULL; /* cameras (no image over MQTT here), events, climate, fans: not yet */
}

/* object ids and unique ids: letters, digits, _ and - only */
static void safe_id(const char *in, char *out, size_t len)
{
    size_t k = 0;
    for (; in && *in && k + 1 < len; in++)
        out[k++] = ((*in >= 'a' && *in <= 'z') || (*in >= 'A' && *in <= 'Z') || (*in >= '0' && *in <= '9') || *in == '-')
                       ? *in : '_';
    out[k] = 0;
}

void hub_mqtt_state_topic(const char *prefix, const char *entity_id, char *buf, size_t len)
{
    snprintf(buf, len, "%s/hub/%s/state", prefix, entity_id);
}

static void command_topic(const char *prefix, const char *entity_id, char *buf, size_t len)
{
    snprintf(buf, len, "%s/hub/%s/set", prefix, entity_id);
}

static const cJSON *attr(const cJSON *attrs, const char *k) { return attrs ? cJSON_GetObjectItemCaseSensitive(attrs, k) : NULL; }

/* the light's colour modes as HA names them; "onoff" when it doesn't say */
static cJSON *color_modes(const cJSON *attrs)
{
    const cJSON *m = attr(attrs, "supported_color_modes");
    cJSON *out = cJSON_CreateArray();
    const cJSON *x;
    cJSON_ArrayForEach(x, m) if (cJSON_IsString(x)) cJSON_AddItemToArray(out, cJSON_CreateString(x->valuestring));
    if (!cJSON_GetArraySize(out)) cJSON_AddItemToArray(out, cJSON_CreateString("onoff"));
    return out;
}

static const char *const NONE_IF_UNKNOWN = "{{ None if value_json.state in ('unknown', 'unavailable') else value_json.state }}";

cJSON *hub_mqtt_discovery(const hub_mqtt_ctx_t *x, const hub_device_t *d, const hub_entity_t *e, const char *name,
                          const char *dev_name, const char *area, const cJSON *attrs, char *topic, size_t topic_len)
{
    const char *comp = hub_mqtt_component(e);
    if (!comp || !x || !d || !*e->unique_id) return NULL;
    const char *dom = e->domain;
    bool light = !strcmp(comp, "light");
    if (!strcmp(comp, "select") && !cJSON_IsArray(attr(attrs, "options"))) return NULL; /* HA needs the options */

    const char *hub = x->hub_id && *x->hub_id ? x->hub_id : "espdomo";
    char uid[2 * HUB_ID_LEN], did[2 * HUB_ID_LEN], eid[HUB_ID_LEN], buf[HUB_ID_LEN], st_topic[128], cmd[128];
    safe_id(e->unique_id, eid, sizeof(eid));
    snprintf(uid, sizeof(uid), "%s_%s", hub, eid);
    safe_id(d->id, buf, sizeof(buf));
    snprintf(did, sizeof(did), "%s_%s", hub, buf);
    snprintf(topic, topic_len, "%s/%s/%s/%s/config", x->disc_prefix, comp, did, eid);
    hub_mqtt_state_topic(x->prefix, e->unique_id, st_topic, sizeof(st_topic));
    command_topic(x->prefix, e->unique_id, cmd, sizeof(cmd));

    cJSON *o = cJSON_CreateObject();
    const char *en = name && *name ? name : e->name, *dn = dev_name && *dev_name ? dev_name : d->name;
    /* HA's way: an entity named like its device is the device's main entity (no own name) */
    if (!*en || !strcmp(en, dn)) cJSON_AddNullToObject(o, "name");
    else cJSON_AddStringToObject(o, "name", en);
    cJSON_AddStringToObject(o, "unique_id", uid);
    cJSON_AddStringToObject(o, "state_topic", st_topic);

    cJSON *av = cJSON_AddArrayToObject(o, "availability");
    cJSON *a1 = cJSON_CreateObject();
    snprintf(buf, sizeof(buf), "%s/status", x->prefix);
    cJSON_AddStringToObject(a1, "topic", buf);
    cJSON_AddItemToArray(av, a1);
    if (!e->available_when_dead) {
        cJSON *a2 = cJSON_CreateObject();
        cJSON_AddStringToObject(a2, "topic", st_topic);
        cJSON_AddStringToObject(a2, "value_template", "{{ value_json.avail }}");
        cJSON_AddItemToArray(av, a2);
        cJSON_AddStringToObject(o, "availability_mode", "all");
    }
    if (!light) {
        cJSON_AddStringToObject(o, "json_attributes_topic", st_topic);
        cJSON_AddStringToObject(o, "json_attributes_template", "{{ value_json.attrs | tojson }}");
    }
    if (e->device_class) cJSON_AddStringToObject(o, "device_class", e->device_class);
    if (e->entity_category) cJSON_AddStringToObject(o, "entity_category", e->entity_category);

    if (light) {
        cJSON_AddStringToObject(o, "schema", "json");
        cJSON_AddStringToObject(o, "command_topic", cmd);
        cJSON *modes = color_modes(attrs);
        bool dims = false;
        const cJSON *m;
        cJSON_ArrayForEach(m, modes) if (strcmp(m->valuestring, "onoff")) dims = true;
        cJSON_AddItemToObject(o, "supported_color_modes", modes);
        cJSON_AddBoolToObject(o, "brightness", dims);
        cJSON_AddBoolToObject(o, "color_temp_kelvin", true);
        const cJSON *lo = attr(attrs, "min_color_temp_kelvin"), *hi = attr(attrs, "max_color_temp_kelvin");
        if (cJSON_IsNumber(lo)) cJSON_AddNumberToObject(o, "min_kelvin", lo->valuedouble);
        if (cJSON_IsNumber(hi)) cJSON_AddNumberToObject(o, "max_kelvin", hi->valuedouble);
    } else if (!strcmp(comp, "switch") || !strcmp(comp, "siren")) {
        cJSON_AddStringToObject(o, "value_template", "{{ value_json.state }}");
        cJSON_AddStringToObject(o, "command_topic", cmd);
        cJSON_AddStringToObject(o, "state_on", "on");
        cJSON_AddStringToObject(o, "state_off", "off");
        cJSON_AddStringToObject(o, "payload_on", "ON");
        cJSON_AddStringToObject(o, "payload_off", "OFF");
    } else if (!strcmp(comp, "binary_sensor")) {
        cJSON_AddStringToObject(o, "value_template", NONE_IF_UNKNOWN);
        cJSON_AddStringToObject(o, "payload_on", "on");
        cJSON_AddStringToObject(o, "payload_off", "off");
    } else if (!strcmp(comp, "sensor")) {
        cJSON_AddStringToObject(o, "value_template", NONE_IF_UNKNOWN);
        if (e->unit) cJSON_AddStringToObject(o, "unit_of_measurement", e->unit);
        if (e->state_class) cJSON_AddStringToObject(o, "state_class", e->state_class);
        if (is(dom, "timer")) cJSON_AddStringToObject(o, "icon", "mdi:timer-outline");
    } else if (!strcmp(comp, "device_tracker")) {
        /* its own plain topic: HA took the whole JSON as the zone name */
        char where[160];
        hub_mqtt_plain_state(x->prefix, e, "", where, sizeof(where), NULL, 0);
        cJSON_ReplaceItemInObject(o, "state_topic", cJSON_CreateString(where));
        cJSON_AddStringToObject(o, "payload_home", "home");
        cJSON_AddStringToObject(o, "payload_not_home", "not_home");
        cJSON_AddStringToObject(o, "source_type", "router");
    } else if (!strcmp(comp, "select")) {
        cJSON_AddStringToObject(o, "value_template", "{{ value_json.state }}");
        cJSON_AddStringToObject(o, "command_topic", cmd);
        cJSON_AddItemToObject(o, "options", cJSON_Duplicate(attr(attrs, "options"), true));
    } else if (!strcmp(comp, "number")) {
        cJSON_AddStringToObject(o, "value_template", "{{ value_json.state }}");
        cJSON_AddStringToObject(o, "command_topic", cmd);
        const cJSON *mn = attr(attrs, "min"), *mx = attr(attrs, "max"), *sp = attr(attrs, "step");
        cJSON_AddNumberToObject(o, "min", cJSON_IsNumber(mn) ? mn->valuedouble : 0);
        cJSON_AddNumberToObject(o, "max", cJSON_IsNumber(mx) ? mx->valuedouble : 100);
        cJSON_AddNumberToObject(o, "step", cJSON_IsNumber(sp) ? sp->valuedouble : 1);
        if (e->unit) cJSON_AddStringToObject(o, "unit_of_measurement", e->unit);
    } else if (!strcmp(comp, "scene")) {
        cJSON_DeleteItemFromObject(o, "state_topic"); /* a scene has no state in HA */
        cJSON_AddStringToObject(o, "command_topic", cmd);
        cJSON_AddStringToObject(o, "payload_on", "ON");
    } else if (!strcmp(comp, "button")) {
        cJSON_AddStringToObject(o, "command_topic", cmd);
        cJSON_AddStringToObject(o, "payload_press", "PRESS");
    } else if (!strcmp(comp, "lock")) {
        cJSON_AddStringToObject(o, "value_template", "{{ value_json.state }}");
        cJSON_AddStringToObject(o, "command_topic", cmd);
    } else if (!strcmp(comp, "cover")) {
        cJSON_AddStringToObject(o, "value_template", "{{ value_json.state }}");
        cJSON_AddStringToObject(o, "command_topic", cmd);
        if (!(e->supported_features & HUB_COVER_STOP)) cJSON_AddNullToObject(o, "payload_stop");
        if (e->supported_features & HUB_COVER_SET_POSITION) {
            cJSON_AddStringToObject(o, "position_topic", st_topic);
            cJSON_AddStringToObject(o, "position_template", "{{ value_json.attrs.current_position }}");
            cJSON_AddStringToObject(o, "set_position_topic", cmd);
        }
    } else if (!strcmp(comp, "alarm_control_panel")) {
        cJSON_AddStringToObject(o, "value_template", "{{ value_json.state }}");
        cJSON_AddStringToObject(o, "command_topic", cmd);
        cJSON_AddStringToObject(o, "command_template", "{\"action\":\"{{ action }}\",\"code\":\"{{ code }}\"}");
        /* HA's AlarmControlPanelEntityFeature bits: arm_home 1, arm_away 2, arm_night 4, trigger 8 */
        static const char *const F[] = {"arm_home", "arm_away", "arm_night", "trigger"};
        cJSON *sf = cJSON_AddArrayToObject(o, "supported_features");
        for (int i = 0; i < 4; i++)
            if (e->supported_features & (1u << i)) cJSON_AddItemToArray(sf, cJSON_CreateString(F[i]));
        bool code = cJSON_IsString(attr(attrs, "code_format"));
        if (code) cJSON_AddStringToObject(o, "code", "REMOTE_CODE"); /* HA asks for it and passes it on */
        cJSON_AddBoolToObject(o, "code_arm_required", code && cJSON_IsTrue(attr(attrs, "code_arm_required")));
        cJSON_AddBoolToObject(o, "code_disarm_required", code);
        cJSON_AddBoolToObject(o, "code_trigger_required", false);
    }

    cJSON *dev = cJSON_AddObjectToObject(o, "device");
    cJSON *ids = cJSON_AddArrayToObject(dev, "identifiers");
    cJSON_AddItemToArray(ids, cJSON_CreateString(did));
    cJSON_AddStringToObject(dev, "name", dn);
    if (*d->manufacturer) cJSON_AddStringToObject(dev, "manufacturer", d->manufacturer);
    if (*d->model) cJSON_AddStringToObject(dev, "model", d->model);
    if (*d->sw_version) cJSON_AddStringToObject(dev, "sw_version", d->sw_version);
    const char *ar = area && *area ? area : d->area;
    if (*ar) cJSON_AddStringToObject(dev, "suggested_area", ar);
    if (x->hub_id && *x->hub_id) cJSON_AddStringToObject(dev, "via_device", x->hub_id);
    return o;
}

char *hub_mqtt_state_payload(const hub_entity_t *e, const char *state, const cJSON *attrs)
{
    cJSON *o = cJSON_CreateObject();
    bool avail = strcmp(state, "unavailable") != 0;
    if (e->domain && !strcmp(e->domain, "light")) {
        /* HA's JSON light: ON / OFF, brightness 0..255, colour as {h, s}, colour temperature */
        cJSON_AddStringToObject(o, "state", !strcmp(state, "on") ? "ON" : "OFF");
        const cJSON *b = attr(attrs, "brightness"), *m = attr(attrs, "color_mode"), *hs = attr(attrs, "hs_color");
        const cJSON *ct = attr(attrs, "color_temp_kelvin");
        if (cJSON_IsNumber(b)) cJSON_AddNumberToObject(o, "brightness", b->valuedouble);
        if (cJSON_IsString(m)) cJSON_AddStringToObject(o, "color_mode", m->valuestring);
        if (cJSON_IsArray(hs) && cJSON_GetArraySize(hs) == 2) {
            cJSON *c = cJSON_AddObjectToObject(o, "color");
            cJSON_AddNumberToObject(c, "h", cJSON_GetArrayItem(hs, 0)->valuedouble);
            cJSON_AddNumberToObject(c, "s", cJSON_GetArrayItem(hs, 1)->valuedouble);
        }
        if (cJSON_IsNumber(ct)) cJSON_AddNumberToObject(o, "color_temp", ct->valuedouble);
    } else {
        cJSON_AddStringToObject(o, "state", state);
        cJSON_AddItemToObject(o, "attrs", attrs ? cJSON_Duplicate(attrs, true) : cJSON_CreateObject());
    }
    cJSON_AddStringToObject(o, "avail", avail ? "online" : "offline");
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

bool hub_mqtt_plain_state(const char *prefix, const hub_entity_t *e, const char *state, char *topic, size_t topic_len,
                          char *payload, size_t payload_len)
{
    if (!e || !is(e->domain, "device_tracker")) return false;
    snprintf(topic, topic_len, "%s/hub/%s/where", prefix, e->unique_id);
    if (payload)
        snprintf(payload, payload_len, "%s", !strcmp(state, "home") || !strcmp(state, "not_home") ? state : "None");
    return true;
}

bool hub_mqtt_command_entity(const char *prefix, const char *topic, char *id, size_t len)
{
    size_t pl = strlen(prefix);
    if (strncmp(topic, prefix, pl) || strncmp(topic + pl, "/hub/", 5)) return false;
    const char *s = topic + pl + 5, *slash = strchr(s, '/');
    if (!slash || slash == s || strcmp(slash, "/set") || (size_t)(slash - s) >= len) return false;
    memcpy(id, s, (size_t)(slash - s));
    id[slash - s] = 0;
    return true;
}

/* payload equals word (HA sends exact words) */
static bool word(const char *p, size_t n, const char *w) { return strlen(w) == n && !memcmp(p, w, n); }

bool hub_mqtt_command(const hub_entity_t *e, const char *payload, size_t len, char *service, size_t service_len,
                      cJSON **data)
{
    *data = NULL;
    const char *comp = hub_mqtt_component(e), *dom = e ? e->domain : NULL;
    if (!comp || !payload || len > 200) return false;
    char p[201];
    memcpy(p, payload, len);
    p[len] = 0;
    const char *svc = NULL;
    cJSON *d = cJSON_CreateObject();

    if (!strcmp(comp, "switch") || !strcmp(comp, "siren")) {
        svc = word(p, len, "ON") ? "turn_on" : word(p, len, "OFF") ? "turn_off" : NULL;
    } else if (!strcmp(comp, "light")) {
        cJSON *j = cJSON_Parse(p);
        const cJSON *st = cJSON_GetObjectItemCaseSensitive(j, "state");
        if (cJSON_IsString(st) && !strcmp(st->valuestring, "OFF")) {
            svc = "turn_off";
        } else if (cJSON_IsString(st) && !strcmp(st->valuestring, "ON")) {
            svc = "turn_on";
            const cJSON *b = cJSON_GetObjectItemCaseSensitive(j, "brightness");
            const cJSON *c = cJSON_GetObjectItemCaseSensitive(j, "color");
            const cJSON *ct = cJSON_GetObjectItemCaseSensitive(j, "color_temp");
            const cJSON *tr = cJSON_GetObjectItemCaseSensitive(j, "transition");
            if (cJSON_IsNumber(b)) cJSON_AddNumberToObject(d, "brightness", b->valuedouble);
            const cJSON *h = cJSON_GetObjectItemCaseSensitive(c, "h"), *s = cJSON_GetObjectItemCaseSensitive(c, "s");
            if (cJSON_IsNumber(h) && cJSON_IsNumber(s)) {
                cJSON *hs = cJSON_AddArrayToObject(d, "hs_color");
                cJSON_AddItemToArray(hs, cJSON_CreateNumber(h->valuedouble));
                cJSON_AddItemToArray(hs, cJSON_CreateNumber(s->valuedouble));
            }
            if (cJSON_IsNumber(ct)) cJSON_AddNumberToObject(d, "color_temp_kelvin", ct->valuedouble);
            if (cJSON_IsNumber(tr)) cJSON_AddNumberToObject(d, "transition", tr->valuedouble);
        }
        cJSON_Delete(j);
    } else if (!strcmp(comp, "select")) {
        if (len) {
            svc = "select_option";
            cJSON_AddStringToObject(d, "option", p);
        }
    } else if (!strcmp(comp, "number")) {
        char *end;
        double v = strtod(p, &end);
        if (len && !*end && isfinite(v)) {
            svc = "set_value";
            cJSON_AddNumberToObject(d, "value", v);
        }
    } else if (!strcmp(comp, "scene")) {
        svc = word(p, len, "ON") ? "turn_on" : NULL;
    } else if (!strcmp(comp, "button")) {
        svc = word(p, len, "PRESS") ? "press" : NULL;
    } else if (!strcmp(comp, "lock")) {
        svc = word(p, len, "LOCK") ? "lock" : word(p, len, "UNLOCK") ? "unlock" : word(p, len, "OPEN") ? "open" : NULL;
    } else if (!strcmp(comp, "cover")) {
        svc = word(p, len, "OPEN") ? "open_cover" : word(p, len, "CLOSE") ? "close_cover" : word(p, len, "STOP") ? "stop_cover" : NULL;
        char *end;
        long pos = len ? strtol(p, &end, 10) : -1;
        if (!svc && len && !*end && pos >= 0 && pos <= 100) {
            svc = "set_cover_position";
            cJSON_AddNumberToObject(d, "position", (double)pos);
        }
    } else if (!strcmp(comp, "alarm_control_panel")) {
        cJSON *j = cJSON_Parse(p);
        const cJSON *a = cJSON_GetObjectItemCaseSensitive(j, "action"), *c = cJSON_GetObjectItemCaseSensitive(j, "code");
        static const char *const A[][2] = {{"ARM_HOME", "alarm_arm_home"}, {"ARM_AWAY", "alarm_arm_away"},
                                           {"ARM_NIGHT", "alarm_arm_night"}, {"DISARM", "alarm_disarm"},
                                           {"TRIGGER", "alarm_trigger"}};
        for (int i = 0; cJSON_IsString(a) && i < 5; i++)
            if (!strcmp(a->valuestring, A[i][0])) svc = A[i][1];
        if (svc && cJSON_IsString(c) && *c->valuestring) cJSON_AddStringToObject(d, "code", c->valuestring);
        cJSON_Delete(j);
    }
    if (!svc) {
        cJSON_Delete(d);
        return false;
    }
    /* the hub's own domain: an input_boolean is turned on as one, not as a switch */
    snprintf(service, service_len, "%s.%s", dom, svc);
    *data = d;
    return true;
}
