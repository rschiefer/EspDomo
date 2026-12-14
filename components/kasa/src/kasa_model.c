#include "kasa_model.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"

static void copy(char *dst, size_t len, const char *src)
{
    snprintf(dst, len, "%s", src ? src : "");
}

void kasa_list_init(kasa_list_t *l)
{
    memset(l, 0, sizeof(*l));
    l->next_n = 1;
}

kasa_t *kasa_find(kasa_list_t *l, const char *id)
{
    for (int i = 0; id && i < l->count; i++)
        if (!strcmp(l->plugs[i].id, id)) return &l->plugs[i];
    return NULL;
}

kasa_t *kasa_of(kasa_list_t *l, const char *uid)
{
    for (int i = 0; uid && i < l->count; i++) {
        size_t n = strlen(l->plugs[i].id);
        if (!strncmp(uid, l->plugs[i].id, n) && (!uid[n] || uid[n] == '_')) return &l->plugs[i];
    }
    return NULL;
}

const char *kasa_name(const kasa_t *k)
{
    return k->name[0] ? k->name : k->alias[0] ? k->alias : "Plug";
}

/* a host name or address, letters/digits/dots/dashes only (no port: always 9999) */
static bool host_ok(const char *h)
{
    size_t n = strlen(h);
    if (!n || n >= KASA_HOST_LEN) return false;
    for (const char *p = h; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-') return false;
    return true;
}

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

static void init_plug(kasa_t *k)
{
    memset(k, 0, sizeof(*k));
    k->want = -1;
}

const char *kasa_put(kasa_list_t *l, const cJSON *body, char *id_out, size_t id_len)
{
    if (!cJSON_IsObject(body)) return "expected an object";
    const char *id = str_of(body, "id"), *name = str_of(body, "name"), *host = str_of(body, "host");
    kasa_t *k = id ? kasa_find(l, id) : NULL;
    if (id && !k) return "no such plug";
    char kept[KASA_HOST_LEN];
    if (!host && k) host = memcpy(kept, k->host, sizeof(kept)); /* a rename: same address */
    if (!host || !host_ok(host)) return "host must be an address like 192.168.1.20";
    if (name && strlen(name) >= HUB_NAME_LEN) return "name too long";
    for (int i = 0; i < l->count; i++)
        if (&l->plugs[i] != k && !strcmp(l->plugs[i].host, host)) return "that plug is already added";
    if (!k) {
        if (l->count >= KASA_MAX) return "plug list is full";
        k = &l->plugs[l->count++];
        init_plug(k);
        snprintf(k->id, sizeof(k->id), "kasa_%d", l->next_n++);
    } else if (strcmp(k->host, host)) {
        /* another plug at this entry: forget what was learnt about the old one */
        kasa_t keep = *k;
        init_plug(k);
        memcpy(k->id, keep.id, sizeof(k->id));
        copy(k->name, sizeof(k->name), keep.name);
    }
    if (name) copy(k->name, sizeof(k->name), name);
    copy(k->host, sizeof(k->host), host);
    if (id_out) copy(id_out, id_len, k->id);
    return NULL;
}

bool kasa_delete(kasa_list_t *l, const char *id)
{
    kasa_t *k = kasa_find(l, id);
    if (!k) return false;
    int i = (int)(k - l->plugs);
    memmove(&l->plugs[i], &l->plugs[i + 1], sizeof(kasa_t) * (size_t)(l->count - i - 1));
    l->count--;
    return true;
}

static void add_opt(cJSON *o, const char *k, const char *v)
{
    if (v && *v) cJSON_AddStringToObject(o, k, v);
}

cJSON *kasa_list_json(const kasa_list_t *l, bool stored)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < l->count; i++) {
        const kasa_t *k = &l->plugs[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", k->id);
        cJSON_AddStringToObject(o, "name", k->name);
        cJSON_AddStringToObject(o, "host", k->host);
        add_opt(o, "alias", k->alias);
        if (!stored) {
            cJSON_AddBoolToObject(o, "online", k->online);
            add_opt(o, "model", k->model);
            add_opt(o, "mac", k->mac);
            if (k->checked && k->online) cJSON_AddBoolToObject(o, "on", k->on);
            cJSON_AddBoolToObject(o, "energy", k->emeter);
            if (k->rssi) cJSON_AddNumberToObject(o, "rssi", k->rssi);
            add_opt(o, "error", k->error);
        }
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

bool kasa_list_load(kasa_list_t *l, const cJSON *arr)
{
    if (!cJSON_IsArray(arr)) return false;
    kasa_list_t *n = calloc(1, sizeof(*n));
    if (!n) return false;
    kasa_list_init(n);
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const char *id = str_of(x, "id"), *host = str_of(x, "host"), *name = str_of(x, "name");
        int num = id && !strncmp(id, "kasa_", 5) ? atoi(id + 5) : 0;
        if (num <= 0 || !host || !host_ok(host) || n->count >= KASA_MAX || kasa_find(n, id)) continue;
        kasa_t *k = &n->plugs[n->count++];
        init_plug(k);
        copy(k->id, sizeof(k->id), id);
        copy(k->host, sizeof(k->host), host);
        if (name && strlen(name) < HUB_NAME_LEN) copy(k->name, sizeof(k->name), name);
        const char *alias = str_of(x, "alias");
        if (alias && strlen(alias) < HUB_NAME_LEN) copy(k->alias, sizeof(k->alias), alias);
        if (num >= n->next_n) n->next_n = num + 1;
    }
    *l = *n;
    free(n);
    return true;
}

/* ---- the wire format ---- */

size_t kasa_encode(const char *json, uint8_t *out, size_t cap)
{
    size_t n = strlen(json);
    if (cap < n + 4) return 0;
    out[0] = (uint8_t)(n >> 24);
    out[1] = (uint8_t)(n >> 16);
    out[2] = (uint8_t)(n >> 8);
    out[3] = (uint8_t)n;
    uint8_t key = 171;
    for (size_t i = 0; i < n; i++) {
        key ^= (uint8_t)json[i];
        out[4 + i] = key;
    }
    return n + 4;
}

bool kasa_decode(const uint8_t *in, size_t len, char *out, size_t cap)
{
    if (cap < len + 1) return false;
    uint8_t key = 171;
    for (size_t i = 0; i < len; i++) {
        out[i] = (char)(key ^ in[i]);
        key = in[i];
    }
    out[len] = 0;
    return true;
}

/* ---- replies ---- */

static const cJSON *path2(const cJSON *o, const char *a, const char *b)
{
    return cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(o, a), b);
}

static const cJSON *sysinfo_of(const cJSON *o)
{
    const cJSON *s = path2(o, "system", "get_sysinfo");
    if (!cJSON_IsObject(s)) return NULL;
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(s, "err_code");
    if (cJSON_IsNumber(err) && err->valueint) return NULL;
    /* a plug has a relay; strips (children) and bulbs are not handled */
    if (!cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(s, "relay_state"))) return NULL;
    return s;
}

bool kasa_probe_reply(const char *json, char *alias, size_t alias_len, char *model, size_t model_len)
{
    cJSON *o = cJSON_Parse(json);
    const cJSON *s = sysinfo_of(o);
    if (s) {
        copy(alias, alias_len, str_of(s, "alias"));
        copy(model, model_len, str_of(s, "model"));
    }
    cJSON_Delete(o);
    return s != NULL;
}

/* realtime values: newer firmware in mW / Wh, older in W / kWh */
static bool emeter_value(const cJSON *rt, const char *milli, const char *unit, double *out)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(rt, milli);
    if (cJSON_IsNumber(x)) { *out = x->valuedouble / 1000.0; return true; }
    x = cJSON_GetObjectItemCaseSensitive(rt, unit);
    if (cJSON_IsNumber(x)) { *out = x->valuedouble; return true; }
    return false;
}

static bool set_str(char *dst, size_t len, const char *v)
{
    if (!v || !strcmp(dst, v)) return false;
    copy(dst, len, v);
    return true;
}

int kasa_set_reply(kasa_t *k, const char *json)
{
    cJSON *o = cJSON_Parse(json);
    const cJSON *s = sysinfo_of(o);
    if (!s) {
        cJSON_Delete(o);
        return -1;
    }
    int ch = 0;
    if (!k->checked || !k->online) ch |= KASA_CHANGED_STATE;
    k->checked = k->online = true;
    k->heard = (int64_t)time(NULL);
    k->error[0] = 0;
    if (set_str(k->alias, sizeof(k->alias), str_of(s, "alias"))) ch |= k->name[0] ? KASA_CHANGED_STATE : KASA_CHANGED_DEVICE;
    if (set_str(k->model, sizeof(k->model), str_of(s, "model"))) ch |= KASA_CHANGED_DEVICE;
    if (set_str(k->sw, sizeof(k->sw), str_of(s, "sw_ver"))) ch |= KASA_CHANGED_DEVICE;
    const char *mac = str_of(s, "mac") ? str_of(s, "mac") : str_of(s, "mic_mac");
    if (set_str(k->mac, sizeof(k->mac), mac)) ch |= KASA_CHANGED_DEVICE;
    bool on = cJSON_GetObjectItemCaseSensitive(s, "relay_state")->valueint != 0;
    if (on != k->on) ch |= KASA_CHANGED_STATE;
    k->on = on;
    const char *feat = str_of(s, "feature");
    bool em = feat && strstr(feat, "ENE");
    if (em != k->emeter) ch |= KASA_CHANGED_DEVICE;
    k->emeter = em;
    const cJSON *rs = cJSON_GetObjectItemCaseSensitive(s, "rssi");
    k->rssi = cJSON_IsNumber(rs) && rs->valueint < 0 && rs->valueint > -128 ? (int8_t)rs->valueint : 0;
    const cJSON *rt = path2(o, "emeter", "get_realtime");
    if (cJSON_IsObject(rt)) {
        double p, e;
        if (emeter_value(rt, "power_mw", "power", &p)) {
            if (!k->have_power || fabs(p - k->power_w) >= 0.5) ch |= KASA_CHANGED_STATE;
            k->power_w = p;
            k->have_power = true;
        }
        if (emeter_value(rt, "total_wh", "total", &e)) {
            if (!k->have_energy || fabs(e - k->energy_kwh) >= 0.001) ch |= KASA_CHANGED_STATE;
            k->energy_kwh = e;
            k->have_energy = true;
        }
    }
    cJSON_Delete(o);
    return ch;
}

int kasa_set_offline(kasa_t *k, const char *error)
{
    bool ch = !k->checked || k->online;
    k->checked = true;
    k->online = false;
    copy(k->error, sizeof(k->error), error);
    return ch ? KASA_CHANGED_STATE : 0;
}

/* ---- provider ---- */

int kasa_device_count(void *list) { return ((kasa_list_t *)list)->count; }

static void entity(hub_entity_t *e, const kasa_t *k, const char *suffix, const char *name, const char *domain)
{
    memset(e, 0, sizeof(*e));
    snprintf(e->unique_id, sizeof(e->unique_id), "%s_%s", k->id, suffix);
    copy(e->device_id, sizeof(e->device_id), k->id);
    copy(e->name, sizeof(e->name), name);
    e->domain = domain;
}

int kasa_device(void *list, int i, hub_device_t *dev, hub_entity_t *ents, int max)
{
    kasa_list_t *l = list;
    if (i < 0 || i >= l->count) return -1;
    const kasa_t *k = &l->plugs[i];
    memset(dev, 0, sizeof(*dev));
    copy(dev->id, sizeof(dev->id), k->id);
    copy(dev->name, sizeof(dev->name), kasa_name(k));
    copy(dev->manufacturer, sizeof(dev->manufacturer), "TP-Link");
    copy(dev->model, sizeof(dev->model), k->model);
    size_t v = strcspn(k->sw, " "); /* "1.5.6 Build 191125 Rel.135924" -> "1.5.6" */
    dev->tracked = k->checked;
    dev->responding = k->online;
    dev->last_seen = k->heard > 1600000000 ? k->heard : 0;
    snprintf(dev->sw_version, sizeof(dev->sw_version), "%.*s", (int)(v < sizeof(dev->sw_version) - 1 ? v : sizeof(dev->sw_version) - 1), k->sw);
    int n = 0;
    if (n < max) entity(&ents[n++], k, "switch", kasa_name(k), "switch");
    if (k->emeter && n < max) {
        entity(&ents[n], k, "power", "Power", "sensor");
        ents[n].device_class = "power";
        ents[n].state_class = "measurement";
        ents[n++].unit = "W";
    }
    if (k->emeter && n < max) {
        entity(&ents[n], k, "energy", "Energy", "sensor");
        ents[n].device_class = "energy";
        ents[n].state_class = "total_increasing";
        ents[n++].unit = "kWh";
    }
    return n;
}

bool kasa_state(void *list, const char *uid, char *state, size_t len, cJSON *attrs)
{
    kasa_t *k = kasa_of(list, uid);
    if (!k) return false;
    const char *what = uid + strlen(k->id);
    bool down = k->checked && !k->online;
    if (!strcmp(what, "_switch")) {
        copy(state, len, down ? "unavailable" : !k->checked ? "unknown" : k->on ? "on" : "off");
        return true;
    }
    if (k->emeter && !strcmp(what, "_power")) {
        if (down || !k->have_power) copy(state, len, down ? "unavailable" : "unknown");
        else snprintf(state, len, "%.1f", k->power_w);
        return true;
    }
    if (k->emeter && !strcmp(what, "_energy")) {
        if (down || !k->have_energy) copy(state, len, down ? "unavailable" : "unknown");
        else snprintf(state, len, "%.3f", k->energy_kwh);
        return true;
    }
    return false;
}

hub_result_t kasa_service(void *list, const char *uid, const char *service, const cJSON *data)
{
    kasa_t *k = kasa_of(list, uid);
    if (!k) return HUB_ERR_NOT_FOUND;
    const char *what = uid + strlen(k->id);
    if (strcmp(what, "_switch")) {
        if ((k->emeter && (!strcmp(what, "_power") || !strcmp(what, "_energy")))) return HUB_ERR_NOT_SUPPORTED;
        return HUB_ERR_NOT_FOUND;
    }
    /* "switch.turn_on", or "homeassistant.turn_on" from a group */
    const char *dot = strchr(service, '.');
    size_t dl = dot ? (size_t)(dot - service) : 0;
    if (!dot || !((dl == 6 && !strncmp(service, "switch", 6)) || (dl == 13 && !strncmp(service, "homeassistant", 13))))
        return HUB_ERR_NOT_SUPPORTED;
    const char *s = dot + 1;
    bool cur = k->want >= 0 ? k->want : k->on;
    if (!strcmp(s, "turn_on")) k->want = 1;
    else if (!strcmp(s, "turn_off")) k->want = 0;
    else if (!strcmp(s, "toggle")) k->want = cur ? 0 : 1;
    else return HUB_ERR_NOT_SUPPORTED;
    if (k->checked && !k->online) {
        k->want = -1;
        return HUB_ERR_BUSY;
    }
    return HUB_OK;
}
