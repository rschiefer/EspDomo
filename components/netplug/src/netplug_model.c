#include "netplug_model.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"

static void copy(char *dst, size_t len, const char *src) { snprintf(dst, len, "%s", src ? src : ""); }

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

static const cJSON *obj(const cJSON *o, const char *k) { return cJSON_GetObjectItemCaseSensitive(o, k); }

void np_list_init(np_list_t *l)
{
    memset(l, 0, sizeof(*l));
    l->next_n = 1;
}

const char *np_kind_str(np_kind_t k)
{
    return k == NP_TASMOTA ? "tasmota" : k == NP_SHELLY1 ? "shelly1" : k == NP_SHELLY2 ? "shelly2" : "";
}

np_kind_t np_kind_of(const char *s)
{
    if (!s) return NP_NONE;
    if (!strcmp(s, "tasmota")) return NP_TASMOTA;
    if (!strcmp(s, "shelly1")) return NP_SHELLY1;
    if (!strcmp(s, "shelly2")) return NP_SHELLY2;
    return NP_NONE;
}

np_dev_t *np_find(np_list_t *l, const char *id)
{
    for (int i = 0; id && i < l->count; i++)
        if (!strcmp(l->devs[i].id, id)) return &l->devs[i];
    return NULL;
}

np_dev_t *np_of(np_list_t *l, const char *uid)
{
    for (int i = 0; uid && i < l->count; i++) {
        size_t n = strlen(l->devs[i].id);
        if (!strncmp(uid, l->devs[i].id, n) && (!uid[n] || uid[n] == '_')) return &l->devs[i];
    }
    return NULL;
}

const char *np_name(const np_dev_t *d)
{
    return d->name[0] ? d->name : d->label[0] ? d->label : d->kind == NP_TASMOTA ? "Plug" : "Shelly";
}

static bool host_ok(const char *h)
{
    size_t n = strlen(h);
    if (!n || n >= NP_HOST_LEN) return false;
    for (const char *p = h; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-' && *p != ':') return false;
    return true;
}

static void init_dev(np_dev_t *d)
{
    memset(d, 0, sizeof(*d));
    for (int i = 0; i < NP_CH_MAX; i++) d->want[i] = -1;
    d->n_ch = 1;
}

static int clamp_ch(int n) { return n < 1 ? 1 : n > NP_CH_MAX ? NP_CH_MAX : n; }

const char *np_put(np_list_t *l, const cJSON *body, const np_info_t *info, char *id_out, size_t id_len)
{
    if (!cJSON_IsObject(body)) return "expected an object";
    const char *id = str_of(body, "id"), *name = str_of(body, "name"), *host = str_of(body, "host");
    const char *pass = str_of(body, "pass");
    np_dev_t *d = id ? np_find(l, id) : NULL;
    if (id && !d) return "no such device";
    if (!d && (!info || info->kind == NP_NONE)) return "not a Tasmota or Shelly device";
    char kept[NP_HOST_LEN];
    if (!host && d) host = memcpy(kept, d->host, sizeof(kept));
    if (!host || !host_ok(host)) return "host must be an address like 192.168.1.20";
    if (name && strlen(name) >= HUB_NAME_LEN) return "name too long";
    if (pass && strlen(pass) >= NP_PASS_LEN) return "password too long";
    for (int i = 0; i < l->count; i++)
        if (&l->devs[i] != d && !strcmp(l->devs[i].host, host)) return "that device is already added";
    if (!d) {
        if (l->count >= NP_MAX) return "device list is full";
        d = &l->devs[l->count++];
        init_dev(d);
        snprintf(d->id, sizeof(d->id), "plug_%d", l->next_n++);
    }
    if (info && info->kind != NP_NONE) {
        d->kind = info->kind;
        d->n_ch = clamp_ch(info->n_ch);
        d->meter = info->meter;
        copy(d->label, sizeof(d->label), info->label);
        copy(d->model, sizeof(d->model), info->model);
        copy(d->sw, sizeof(d->sw), info->sw);
        copy(d->mac, sizeof(d->mac), info->mac);
    }
    if (name) copy(d->name, sizeof(d->name), name);
    if (pass) copy(d->pass, sizeof(d->pass), pass);
    copy(d->host, sizeof(d->host), host);
    if (id_out) copy(id_out, id_len, d->id);
    return NULL;
}

bool np_delete(np_list_t *l, const char *id)
{
    np_dev_t *d = np_find(l, id);
    if (!d) return false;
    int i = (int)(d - l->devs);
    memmove(&l->devs[i], &l->devs[i + 1], sizeof(np_dev_t) * (size_t)(l->count - i - 1));
    l->count--;
    return true;
}

static void add_opt(cJSON *o, const char *k, const char *v)
{
    if (v && *v) cJSON_AddStringToObject(o, k, v);
}

cJSON *np_list_json(const np_list_t *l, bool stored)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < l->count; i++) {
        const np_dev_t *d = &l->devs[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", d->id);
        cJSON_AddStringToObject(o, "name", d->name);
        cJSON_AddStringToObject(o, "host", d->host);
        cJSON_AddStringToObject(o, "kind", np_kind_str(d->kind));
        cJSON_AddNumberToObject(o, "channels", d->n_ch);
        cJSON_AddBoolToObject(o, "meter", d->meter);
        add_opt(o, "label", d->label);
        add_opt(o, "model", d->model);
        if (stored) {
            add_opt(o, "pass", d->pass);
            add_opt(o, "mac", d->mac);
        } else {
            cJSON_AddBoolToObject(o, "has_pass", d->pass[0] != 0);
            cJSON_AddBoolToObject(o, "online", d->online);
            add_opt(o, "mac", d->mac);
            add_opt(o, "sw", d->sw);
            if (d->checked && d->online) {
                cJSON *on = cJSON_AddArrayToObject(o, "on");
                for (int c = 0; c < d->n_ch; c++) cJSON_AddItemToArray(on, cJSON_CreateBool(d->ch[c].on));
            }
            add_opt(o, "error", d->error);
        }
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

bool np_list_load(np_list_t *l, const cJSON *arr)
{
    if (!cJSON_IsArray(arr)) return false;
    np_list_t *n = calloc(1, sizeof(*n));
    if (!n) return false;
    np_list_init(n);
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const char *id = str_of(x, "id"), *host = str_of(x, "host");
        int num = id && !strncmp(id, "plug_", 5) ? atoi(id + 5) : 0;
        np_kind_t kind = np_kind_of(str_of(x, "kind"));
        if (num <= 0 || !host || !host_ok(host) || !kind || n->count >= NP_MAX || np_find(n, id)) continue;
        np_dev_t *d = &n->devs[n->count++];
        init_dev(d);
        copy(d->id, sizeof(d->id), id);
        copy(d->host, sizeof(d->host), host);
        d->kind = kind;
        const cJSON *ch = obj(x, "channels");
        d->n_ch = clamp_ch(cJSON_IsNumber(ch) ? ch->valueint : 1);
        d->meter = cJSON_IsTrue(obj(x, "meter"));
        const char *s;
        if ((s = str_of(x, "name")) && strlen(s) < HUB_NAME_LEN) copy(d->name, sizeof(d->name), s);
        if ((s = str_of(x, "label")) && strlen(s) < HUB_NAME_LEN) copy(d->label, sizeof(d->label), s);
        if ((s = str_of(x, "pass")) && strlen(s) < NP_PASS_LEN) copy(d->pass, sizeof(d->pass), s);
        if ((s = str_of(x, "model"))) copy(d->model, sizeof(d->model), s);
        if ((s = str_of(x, "mac"))) copy(d->mac, sizeof(d->mac), s);
        if (num >= n->next_n) n->next_n = num + 1;
    }
    *l = *n;
    free(n);
    return true;
}

/* ---- identifying ---- */

/* "AABBCCDDEEFF" or "aa:bb:..." -> "aa:bb:cc:dd:ee:ff" */
static void mac_norm(const char *in, char *out, size_t len)
{
    char hex[13];
    int n = 0;
    for (const char *p = in ? in : ""; *p && n < 12; p++)
        if (isxdigit((unsigned char)*p)) hex[n++] = (char)tolower((unsigned char)*p);
    if (n != 12) { copy(out, len, ""); return; }
    snprintf(out, len, "%c%c:%c%c:%c%c:%c%c:%c%c:%c%c", hex[0], hex[1], hex[2], hex[3], hex[4], hex[5], hex[6], hex[7],
             hex[8], hex[9], hex[10], hex[11]);
}

/* Tasmota's relays: "POWER" (one) or "POWER1".."POWERn" in StatusSTS (or a State reply) */
static int tasmota_relays(const cJSON *sts, bool on[NP_CH_MAX])
{
    const char *one = str_of(sts, "POWER");
    if (one) {
        on[0] = !strcmp(one, "ON");
        return 1;
    }
    int n = 0;
    for (int i = 1; i <= NP_CH_MAX; i++) {
        char k[20];
        snprintf(k, sizeof(k), "POWER%d", i);
        const char *v = str_of(sts, k);
        if (!v) break;
        on[n++] = !strcmp(v, "ON");
    }
    return n;
}

/* the n-th number of an ENERGY field: a number, or an array with one per channel */
static bool energy_num(const cJSON *e, const char *k, int i, double *out)
{
    const cJSON *x = obj(e, k);
    if (cJSON_IsArray(x)) x = cJSON_GetArrayItem(x, i);
    else if (i > 0) return false;
    if (!cJSON_IsNumber(x)) return false;
    *out = x->valuedouble;
    return true;
}

/* "13.2.0(tasmota)" -> "13.2.0"; "20230913-114008/v1.14.0-gcb84623" -> "1.14.0" */
static void short_version(const char *v, char *out, size_t len)
{
    if (!v) { copy(out, len, ""); return; }
    const char *s = strstr(v, "/v");
    if (s) v = s + 2;
    size_t n = strcspn(v, "(- ");
    snprintf(out, len, "%.*s", (int)(n < len - 1 ? n : len - 1), v);
}

/* "PlusPlugUS" -> "Plus Plug US" */
static void spaced(const char *in, char *out, size_t len)
{
    size_t o = 0;
    for (size_t i = 0; in && in[i] && o + 2 < len; i++) {
        if (i && isupper((unsigned char)in[i]) && (islower((unsigned char)in[i - 1]) ||
            (in[i + 1] && islower((unsigned char)in[i + 1]) && isupper((unsigned char)in[i - 1]))))
            out[o++] = ' ';
        out[o++] = in[i];
    }
    out[o] = 0;
}

static int shelly2_switches(const cJSON *st, bool *meter)
{
    int n = 0;
    *meter = false;
    for (int i = 0; i < NP_CH_MAX; i++) {
        char k[24];
        snprintf(k, sizeof(k), "switch:%d", i);
        const cJSON *s = obj(st, k);
        if (!cJSON_IsObject(s)) break;
        if (cJSON_IsNumber(obj(s, "apower"))) *meter = true;
        n++;
    }
    return n;
}

bool np_identify(const char *shelly, const char *tasmota, const char *status2, np_info_t *info)
{
    memset(info, 0, sizeof(*info));
    cJSON *o = shelly ? cJSON_Parse(shelly) : NULL;
    bool found = false;
    if (cJSON_IsObject(o) && (str_of(o, "type") || cJSON_IsNumber(obj(o, "gen")))) {
        const cJSON *gen = obj(o, "gen");
        mac_norm(str_of(o, "mac"), info->mac, sizeof(info->mac));
        if (cJSON_IsNumber(gen) && gen->valueint >= 2) {
            info->kind = NP_SHELLY2;
            const char *app = str_of(o, "app"), *model = str_of(o, "model"), *name = str_of(o, "name");
            char nice[32];
            spaced(app ? app : "", nice, sizeof(nice));
            copy(info->model, sizeof(info->model), model ? model : app);
            if (name) copy(info->label, sizeof(info->label), name);
            else snprintf(info->label, sizeof(info->label), "Shelly %s", nice[0] ? nice : "switch");
            copy(info->sw, sizeof(info->sw), str_of(o, "ver"));
            info->needs_pass = cJSON_IsTrue(obj(o, "auth_en"));
            cJSON *st = status2 ? cJSON_Parse(status2) : NULL;
            info->n_ch = shelly2_switches(st, &info->meter);
            cJSON_Delete(st);
            found = info->needs_pass || info->n_ch > 0; /* no switch: a sensor, dimmer, cover... */
        } else {
            info->kind = NP_SHELLY1;
            const char *type = str_of(o, "type");
            copy(info->model, sizeof(info->model), type);
            snprintf(info->label, sizeof(info->label), "Shelly %s", type ? type : "");
            short_version(str_of(o, "fw"), info->sw, sizeof(info->sw));
            info->needs_pass = cJSON_IsTrue(obj(o, "auth"));
            const cJSON *no = obj(o, "num_outputs"), *nm = obj(o, "num_meters");
            info->n_ch = cJSON_IsNumber(no) ? no->valueint : 1;
            info->meter = cJSON_IsNumber(nm) && nm->valueint > 0;
            found = info->n_ch > 0;
        }
        if (info->n_ch > NP_CH_MAX) info->n_ch = NP_CH_MAX;
    }
    cJSON_Delete(o);
    if (found) return true;
    memset(info, 0, sizeof(*info));
    o = tasmota ? cJSON_Parse(tasmota) : NULL;
    const cJSON *s = obj(o, "Status");
    if (cJSON_IsObject(s)) {
        info->kind = NP_TASMOTA;
        const cJSON *fn = obj(s, "FriendlyName");
        const char *label = cJSON_IsArray(fn) && cJSON_IsString(cJSON_GetArrayItem(fn, 0))
            ? cJSON_GetArrayItem(fn, 0)->valuestring : str_of(s, "DeviceName");
        copy(info->label, sizeof(info->label), label);
        copy(info->model, sizeof(info->model), "Tasmota");
        short_version(str_of(obj(o, "StatusFWR"), "Version"), info->sw, sizeof(info->sw));
        mac_norm(str_of(obj(o, "StatusNET"), "Mac"), info->mac, sizeof(info->mac));
        bool on[NP_CH_MAX];
        info->n_ch = tasmota_relays(obj(o, "StatusSTS"), on);
        info->meter = cJSON_IsObject(obj(obj(o, "StatusSNS"), "ENERGY"));
        found = info->n_ch > 0;
    }
    cJSON_Delete(o);
    if (!found) memset(info, 0, sizeof(*info));
    return found;
}

/* ---- talking ---- */

const char *np_status_path(const np_dev_t *d)
{
    switch (d->kind) {
    case NP_TASMOTA: return "/cm?cmnd=Status%200";
    case NP_SHELLY1: return "/status";
    case NP_SHELLY2: return "/rpc/Shelly.GetStatus";
    default: return NULL;
    }
}

bool np_switch_path(const np_dev_t *d, int ch, bool on, char *buf, size_t len)
{
    if (ch < 0 || ch >= d->n_ch) return false;
    switch (d->kind) {
    case NP_TASMOTA: snprintf(buf, len, "/cm?cmnd=Power%d%%20%s", ch + 1, on ? "On" : "Off"); return true;
    case NP_SHELLY1: snprintf(buf, len, "/relay/%d?turn=%s", ch, on ? "on" : "off"); return true;
    case NP_SHELLY2: snprintf(buf, len, "/rpc/Switch.Set?id=%d&on=%s", ch, on ? "true" : "false"); return true;
    default: return false;
    }
}

static int set_ch(np_dev_t *d, int c, bool on, bool hp, double p, bool he, double e)
{
    np_ch_t *x = &d->ch[c];
    int ch = 0;
    if (on != x->on) ch |= NP_CHANGED_STATE;
    x->on = on;
    if (hp) {
        if (!x->have_power || fabs(p - x->power_w) >= 0.5) ch |= NP_CHANGED_STATE;
        x->power_w = p;
        x->have_power = true;
    }
    if (he) {
        if (!x->have_energy || fabs(e - x->energy_kwh) >= 0.001) ch |= NP_CHANGED_STATE;
        x->energy_kwh = e;
        x->have_energy = true;
    }
    return ch;
}

int np_set_reply(np_dev_t *d, const char *json)
{
    cJSON *o = cJSON_Parse(json);
    if (!cJSON_IsObject(o)) {
        cJSON_Delete(o);
        return -1;
    }
    int ch = 0, n = 0;
    bool meter = false;
    char mac[18] = "";
    if (d->kind == NP_TASMOTA) {
        bool on[NP_CH_MAX] = {0};
        n = tasmota_relays(obj(o, "StatusSTS"), on);
        if (!cJSON_IsObject(obj(o, "Status")) || !n) goto bad;
        const cJSON *e = obj(obj(o, "StatusSNS"), "ENERGY");
        meter = cJSON_IsObject(e);
        mac_norm(str_of(obj(o, "StatusNET"), "Mac"), mac, sizeof(mac));
        const cJSON *fn = obj(obj(o, "Status"), "FriendlyName");
        const char *label = cJSON_IsArray(fn) && cJSON_IsString(cJSON_GetArrayItem(fn, 0)) ? cJSON_GetArrayItem(fn, 0)->valuestring : NULL;
        if (label && strcmp(label, d->label)) {
            copy(d->label, sizeof(d->label), label);
            ch |= d->name[0] ? 0 : NP_CHANGED_DEVICE;
        }
        for (int c = 0; c < n && c < NP_CH_MAX; c++) {
            double p = 0, t = 0;
            /* one meter for the whole device unless it gives one per channel */
            bool hp = meter && energy_num(e, "Power", c, &p), he = meter && energy_num(e, "Total", c, &t);
            ch |= set_ch(d, c, on[c], hp, p, he, t);
        }
    } else if (d->kind == NP_SHELLY1) {
        const cJSON *relays = obj(o, "relays"), *meters = obj(o, "meters");
        if (!cJSON_IsArray(relays)) goto bad;
        n = cJSON_GetArraySize(relays);
        mac_norm(str_of(o, "mac"), mac, sizeof(mac));
        for (int c = 0; c < n && c < NP_CH_MAX; c++) {
            const cJSON *r = cJSON_GetArrayItem(relays, c), *m = cJSON_GetArrayItem(meters, c);
            const cJSON *pw = obj(m, "power"), *tot = obj(m, "total");
            meter |= cJSON_IsNumber(pw);
            /* total is in watt-minutes */
            ch |= set_ch(d, c, cJSON_IsTrue(obj(r, "ison")), cJSON_IsNumber(pw), cJSON_IsNumber(pw) ? pw->valuedouble : 0,
                         cJSON_IsNumber(tot), cJSON_IsNumber(tot) ? tot->valuedouble / 60000.0 : 0);
        }
    } else if (d->kind == NP_SHELLY2) {
        n = shelly2_switches(o, &meter);
        if (!n) goto bad;
        mac_norm(str_of(obj(o, "sys"), "mac"), mac, sizeof(mac));
        for (int c = 0; c < n; c++) {
            char k[24];
            snprintf(k, sizeof(k), "switch:%d", c);
            const cJSON *s = obj(o, k), *pw = obj(s, "apower"), *tot = obj(obj(s, "aenergy"), "total");
            /* aenergy.total is in Wh */
            ch |= set_ch(d, c, cJSON_IsTrue(obj(s, "output")), cJSON_IsNumber(pw), cJSON_IsNumber(pw) ? pw->valuedouble : 0,
                         cJSON_IsNumber(tot), cJSON_IsNumber(tot) ? tot->valuedouble / 1000.0 : 0);
        }
    } else {
        goto bad;
    }
    if (n > NP_CH_MAX) n = NP_CH_MAX;
    if (n != d->n_ch || meter != d->meter) ch |= NP_CHANGED_DEVICE;
    d->n_ch = n;
    d->meter = meter;
    if (mac[0] && strcmp(mac, d->mac)) {
        copy(d->mac, sizeof(d->mac), mac);
        ch |= NP_CHANGED_DEVICE;
    }
    if (!d->checked || !d->online) ch |= NP_CHANGED_STATE;
    d->checked = d->online = true;
    d->heard = (int64_t)time(NULL);
    d->error[0] = 0;
    cJSON_Delete(o);
    return ch;
bad:
    cJSON_Delete(o);
    return -1;
}

int np_set_offline(np_dev_t *d, const char *error)
{
    bool ch = !d->checked || d->online;
    d->checked = true;
    d->online = false;
    copy(d->error, sizeof(d->error), error);
    return ch ? NP_CHANGED_STATE : 0;
}

/* ---- provider ---- */

int np_device_count(void *list) { return ((np_list_t *)list)->count; }

/* "switch", "switch_2" ... */
static void suffix(char *buf, size_t len, const char *what, int c)
{
    if (c) snprintf(buf, len, "%s_%d", what, c + 1);
    else copy(buf, len, what);
}

static void entity(hub_entity_t *e, const np_dev_t *d, const char *what, int c, const char *name, const char *domain)
{
    char s[16];
    suffix(s, sizeof(s), what, c);
    memset(e, 0, sizeof(*e));
    snprintf(e->unique_id, sizeof(e->unique_id), "%s_%s", d->id, s);
    copy(e->device_id, sizeof(e->device_id), d->id);
    copy(e->name, sizeof(e->name), name);
    e->domain = domain;
}

int np_device(void *list, int i, hub_device_t *dev, hub_entity_t *ents, int max)
{
    np_list_t *l = list;
    if (i < 0 || i >= l->count) return -1;
    const np_dev_t *d = &l->devs[i];
    memset(dev, 0, sizeof(*dev));
    copy(dev->id, sizeof(dev->id), d->id);
    copy(dev->name, sizeof(dev->name), np_name(d));
    copy(dev->manufacturer, sizeof(dev->manufacturer), d->kind == NP_TASMOTA ? "Tasmota" : "Shelly");
    copy(dev->model, sizeof(dev->model), d->model);
    copy(dev->sw_version, sizeof(dev->sw_version), d->sw);
    dev->tracked = d->checked;
    dev->responding = d->online;
    dev->last_seen = d->heard > 1600000000 ? d->heard : 0;
    int n = 0;
    for (int c = 0; c < d->n_ch && n < max; c++) {
        char nm[HUB_NAME_LEN];
        if (d->n_ch > 1) snprintf(nm, sizeof(nm), "Relay %d", c + 1);
        else copy(nm, sizeof(nm), np_name(d));
        entity(&ents[n++], d, "switch", c, nm, "switch");
    }
    for (int c = 0; d->meter && c < d->n_ch; c++) {
        /* Tasmota usually has one meter for the whole plug */
        if (c && d->kind == NP_TASMOTA && !d->ch[c].have_power) break;
        char nm[HUB_NAME_LEN];
        if (n < max) {
            if (d->n_ch > 1 && !(d->kind == NP_TASMOTA && !d->ch[1].have_power)) snprintf(nm, sizeof(nm), "Power %d", c + 1);
            else copy(nm, sizeof(nm), "Power");
            entity(&ents[n], d, "power", c, nm, "sensor");
            ents[n].device_class = "power";
            ents[n].state_class = "measurement";
            ents[n++].unit = "W";
        }
        if (n < max) {
            if (d->n_ch > 1 && !(d->kind == NP_TASMOTA && !d->ch[1].have_power)) snprintf(nm, sizeof(nm), "Energy %d", c + 1);
            else copy(nm, sizeof(nm), "Energy");
            entity(&ents[n], d, "energy", c, nm, "sensor");
            ents[n].device_class = "energy";
            ents[n].state_class = "total_increasing";
            ents[n++].unit = "kWh";
        }
    }
    return n;
}

/* "_switch_2" -> ("switch", 1); returns false if malformed */
static bool parse_what(const char *what, char *kind, size_t klen, int *c)
{
    if (*what != '_') return false;
    what++;
    const char *u = strchr(what, '_');
    size_t n = u ? (size_t)(u - what) : strlen(what);
    if (n >= klen) return false;
    memcpy(kind, what, n);
    kind[n] = 0;
    *c = 0;
    if (u) {
        int x = atoi(u + 1);
        if (x < 2 || x > NP_CH_MAX) return false;
        *c = x - 1;
    }
    return true;
}

bool np_state(void *list, const char *uid, char *state, size_t len, cJSON *attrs)
{
    (void)attrs;
    np_dev_t *d = np_of(list, uid);
    if (!d) return false;
    char kind[12];
    int c;
    if (!parse_what(uid + strlen(d->id), kind, sizeof(kind), &c) || c >= d->n_ch) return false;
    bool down = d->checked && !d->online;
    const np_ch_t *x = &d->ch[c];
    if (!strcmp(kind, "switch")) {
        copy(state, len, down ? "unavailable" : !d->checked ? "unknown" : x->on ? "on" : "off");
        return true;
    }
    if (!d->meter) return false;
    if (!strcmp(kind, "power")) {
        if (down || !x->have_power) copy(state, len, down ? "unavailable" : "unknown");
        else snprintf(state, len, "%.1f", x->power_w);
        return true;
    }
    if (!strcmp(kind, "energy")) {
        if (down || !x->have_energy) copy(state, len, down ? "unavailable" : "unknown");
        else snprintf(state, len, "%.3f", x->energy_kwh);
        return true;
    }
    return false;
}

hub_result_t np_service(void *list, const char *uid, const char *service, const cJSON *data)
{
    (void)data;
    np_dev_t *d = np_of(list, uid);
    if (!d) return HUB_ERR_NOT_FOUND;
    char kind[12];
    int c;
    if (!parse_what(uid + strlen(d->id), kind, sizeof(kind), &c) || c >= d->n_ch) return HUB_ERR_NOT_FOUND;
    if (strcmp(kind, "switch")) return (!strcmp(kind, "power") || !strcmp(kind, "energy")) ? HUB_ERR_NOT_SUPPORTED : HUB_ERR_NOT_FOUND;
    const char *dot = strchr(service, '.');
    size_t dl = dot ? (size_t)(dot - service) : 0;
    if (!dot || !((dl == 6 && !strncmp(service, "switch", 6)) || (dl == 13 && !strncmp(service, "homeassistant", 13))))
        return HUB_ERR_NOT_SUPPORTED;
    const char *s = dot + 1;
    bool cur = d->want[c] >= 0 ? d->want[c] : d->ch[c].on;
    int8_t w;
    if (!strcmp(s, "turn_on")) w = 1;
    else if (!strcmp(s, "turn_off")) w = 0;
    else if (!strcmp(s, "toggle")) w = cur ? 0 : 1;
    else return HUB_ERR_NOT_SUPPORTED;
    if (d->checked && !d->online) return HUB_ERR_BUSY;
    d->want[c] = w;
    return HUB_OK;
}
