#include "tuya_model.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static void copy(char *dst, size_t len, const char *src)
{
    snprintf(dst, len, "%s", src ? src : "");
}

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

void ty_list_init(ty_list_t *l)
{
    memset(l, 0, sizeof(*l));
    l->next_n = 1;
}

ty_dev_t *ty_find(ty_list_t *l, const char *id)
{
    for (int i = 0; id && i < l->count; i++)
        if (!strcmp(l->devs[i].id, id)) return &l->devs[i];
    return NULL;
}

ty_dev_t *ty_find_dev_id(ty_list_t *l, const char *dev_id)
{
    for (int i = 0; dev_id && i < l->count; i++)
        if (!strcmp(l->devs[i].dev_id, dev_id)) return &l->devs[i];
    return NULL;
}

static bool dev_id_ok(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (!n || n >= TUYA_ID_LEN) return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s)) return false;
    return true;
}

static bool key_ok(const char *s)
{
    if (!s || strlen(s) != 16) return false;
    for (; *s; s++)
        if (*s < 0x21 || *s > 0x7e) return false;
    return true;
}

static bool ip_ok(const char *s)
{
    int a, b, c, d;
    char tail;
    return s && strlen(s) < 16 && sscanf(s, "%d.%d.%d.%d%c", &a, &b, &c, &d, &tail) == 4 && a >= 0 && a < 256 &&
           b >= 0 && b < 256 && c >= 0 && c < 256 && d >= 0 && d < 256;
}

const char *ty_put(ty_list_t *l, const cJSON *body, char *id_out, size_t id_len)
{
    if (!cJSON_IsObject(body)) return "expected an object";
    const char *id = str_of(body, "id"), *name = str_of(body, "name"), *dev = str_of(body, "dev_id");
    const char *key = str_of(body, "key"), *ip = str_of(body, "ip");
    ty_dev_t *d = id ? ty_find(l, id) : NULL;
    if (id && !d) return "no such device";
    if (!d && !dev) return "give the device id";
    if (dev && !dev_id_ok(dev)) return "the device id is letters and digits";
    if (key && !key_ok(key)) return "the local key is 16 characters";
    if (!d && !key) return "give the local key";
    if (ip && *ip && !ip_ok(ip)) return "the address must be like 192.168.1.20";
    if (name && strlen(name) >= HUB_NAME_LEN) return "name too long";
    ty_dev_t *other = dev ? ty_find_dev_id(l, dev) : NULL;
    if (other && other != d) return "that device is already added";
    if (!d) {
        if (l->count >= TY_MAX) return "the list is full";
        d = &l->devs[l->count++];
        memset(d, 0, sizeof(*d));
        snprintf(d->id, sizeof(d->id), "tuya_%d", l->next_n++);
    }
    if (dev && strcmp(dev, d->dev_id)) { /* another device at this entry: forget what was learnt */
        char keep_id[16], keep_name[HUB_NAME_LEN];
        copy(keep_id, sizeof(keep_id), d->id);
        copy(keep_name, sizeof(keep_name), d->name);
        memset(d, 0, sizeof(*d));
        copy(d->id, sizeof(d->id), keep_id);
        copy(d->name, sizeof(d->name), keep_name);
        copy(d->dev_id, sizeof(d->dev_id), dev);
    }
    if (name) copy(d->name, sizeof(d->name), name);
    if (key) {
        if (strcmp(key, d->key)) d->checked = false, d->error[0] = 0;
        copy(d->key, sizeof(d->key), key);
    }
    if (ip) copy(d->ip, sizeof(d->ip), ip);
    if (id_out) copy(id_out, id_len, d->id);
    return NULL;
}

bool ty_delete(ty_list_t *l, const char *id)
{
    ty_dev_t *d = ty_find(l, id);
    if (!d) return false;
    int i = (int)(d - l->devs);
    memmove(&l->devs[i], &l->devs[i + 1], (size_t)(l->count - i - 1) * sizeof(ty_dev_t));
    l->count--;
    return true;
}

static void add_opt(cJSON *o, const char *k, const char *v)
{
    if (v && *v) cJSON_AddStringToObject(o, k, v);
}

cJSON *ty_list_json(const ty_list_t *l, bool secrets)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < l->count; i++) {
        const ty_dev_t *d = &l->devs[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", d->id);
        add_opt(o, "name", d->name);
        cJSON_AddStringToObject(o, "dev_id", d->dev_id);
        add_opt(o, "ip", d->ip);
        add_opt(o, "product", d->product);
        add_opt(o, "version", d->version);
        if (secrets) cJSON_AddStringToObject(o, "key", d->key);
        else {
            cJSON_AddBoolToObject(o, "online", d->online);
            add_opt(o, "error", d->error);
            static const char *const KIND[] = {"device", "mattress pad", "plug"};
            cJSON_AddStringToObject(o, "kind", KIND[ty_kind(d)]);
            cJSON *dps = cJSON_AddObjectToObject(o, "dps");
            for (int k = 0; k < d->ndp; k++) {
                char n[12];
                snprintf(n, sizeof(n), "%d", d->dp[k].id);
                const ty_dp_t *p = &d->dp[k];
                if (p->type == TY_DP_BOOL) cJSON_AddBoolToObject(dps, n, p->b);
                else if (p->type == TY_DP_INT) cJSON_AddNumberToObject(dps, n, p->v);
                else cJSON_AddStringToObject(dps, n, p->s);
            }
        }
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

bool ty_list_load(ty_list_t *l, const cJSON *arr)
{
    if (!cJSON_IsArray(arr)) return false;
    ty_list_t *n = calloc(1, sizeof(*n));
    if (!n) return false;
    ty_list_init(n);
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const char *id = str_of(x, "id"), *dev = str_of(x, "dev_id"), *key = str_of(x, "key");
        int num = id && !strncmp(id, "tuya_", 5) ? atoi(id + 5) : 0;
        if (num <= 0 || !dev_id_ok(dev) || !key_ok(key) || n->count >= TY_MAX || ty_find(n, id)) continue;
        ty_dev_t *d = &n->devs[n->count++];
        copy(d->id, sizeof(d->id), id);
        copy(d->name, sizeof(d->name), str_of(x, "name"));
        copy(d->dev_id, sizeof(d->dev_id), dev);
        copy(d->key, sizeof(d->key), key);
        const char *ip = str_of(x, "ip"), *pr = str_of(x, "product"), *v = str_of(x, "version");
        if (ip_ok(ip)) copy(d->ip, sizeof(d->ip), ip);
        if (pr && strlen(pr) < sizeof(d->product)) copy(d->product, sizeof(d->product), pr);
        if (v && strlen(v) < sizeof(d->version)) copy(d->version, sizeof(d->version), v);
        if (num >= n->next_n) n->next_n = num + 1;
    }
    *l = *n;
    free(n);
    return true;
}

/* ---- data points ---- */

const ty_dp_t *ty_dp(const ty_dev_t *d, int id)
{
    for (int i = 0; i < d->ndp; i++)
        if (d->dp[i].id == id) return &d->dp[i];
    return NULL;
}

int ty_set_dps(ty_dev_t *d, const cJSON *in, int64_t now)
{
    const cJSON *dps = cJSON_GetObjectItemCaseSensitive(in, "dps");
    if (!dps) dps = in;
    int ch = 0;
    if (!d->online) ch |= TY_CHANGED_DEVICE;
    d->online = d->checked = true;
    d->error[0] = 0;
    d->heard = now;
    const cJSON *x;
    cJSON_ArrayForEach(x, dps)
    {
        char *end;
        long id = x->string ? strtol(x->string, &end, 10) : 0;
        if (!x->string || *end || id < 1 || id > 255) continue;
        ty_dp_t *p = (ty_dp_t *)ty_dp(d, (int)id);
        if (!p) {
            if (d->ndp >= TY_DP_MAX) continue;
            p = &d->dp[d->ndp++];
            memset(p, 0, sizeof(*p));
            p->id = (uint8_t)id;
            ch |= TY_CHANGED_DEVICE;
        }
        ty_dp_t old = *p;
        if (cJSON_IsBool(x)) p->type = TY_DP_BOOL, p->b = cJSON_IsTrue(x);
        else if (cJSON_IsNumber(x)) p->type = TY_DP_INT, p->v = (int32_t)x->valuedouble;
        else if (cJSON_IsString(x)) p->type = TY_DP_STR, copy(p->s, sizeof(p->s), x->valuestring);
        else continue;
        if (old.type != p->type) ch |= TY_CHANGED_DEVICE;
        if (memcmp(&old, p, sizeof(old))) ch |= TY_CHANGED_STATE;
    }
    return ch;
}

int ty_set_offline(ty_dev_t *d, const char *error)
{
    bool was = d->online;
    d->online = false;
    d->checked = true;
    copy(d->error, sizeof(d->error), error);
    return was ? TY_CHANGED_DEVICE | TY_CHANGED_STATE : 0;
}

ty_kind_t ty_kind(const ty_dev_t *d)
{
    const ty_dp_t *lvl = ty_dp(d, 20);
    if ((lvl && lvl->type == TY_DP_STR && !strncmp(lvl->s, "level_", 6)) || ty_dp(d, 24) || ty_dp(d, 14))
        return TY_PAD;
    const ty_dp_t *p1 = ty_dp(d, 1);
    if (p1 && p1->type == TY_DP_BOOL) return TY_PLUG;
    return TY_GENERIC;
}

/* ---- entities ---- */

typedef enum { R_SWITCH, R_LEVEL, R_TIMER, R_MINUTES, R_TEXT, R_POWER, R_VOLTAGE } role_t;
typedef struct {
    uint8_t dp;
    role_t role;
    const char *single, *dual; /* names on a one-zone / two-zone pad */
} pad_dp_t;

static const pad_dp_t PAD[] = {
    {1, R_SWITCH, "Power", "Power"},
    {4, R_LEVEL, "Heat level", "Heat level"},
    {8, R_SWITCH, "Preheat (both)", "Preheat (both)"},
    {14, R_SWITCH, "Heat", "Side A heat"},
    {15, R_SWITCH, "Side B heat", "Side B heat"},
    {20, R_LEVEL, "Heat level", "Side A heat level"},
    {21, R_LEVEL, "Side B heat level", "Side B heat level"},
    {24, R_SWITCH, "Preheat", "Side A preheat"},
    {25, R_SWITCH, "Side B preheat", "Side B preheat"},
    {26, R_TIMER, "Auto off", "Side A auto off"},
    {27, R_TIMER, "Side B auto off", "Side B auto off"},
    {28, R_MINUTES, "Turns off in", "Side A turns off in"},
    {29, R_MINUTES, "Side B turns off in", "Side B turns off in"},
    {102, R_MINUTES, "Preheat time left", "Preheat time left"},
    {103, R_TEXT, "Safety hold", "Safety hold"},
};
#define NPAD (sizeof(PAD) / sizeof(PAD[0]))

/* the auto-off choices, as the pad names them and as shown */
static const char *const TIMER_RAW[] = {"30m", "1h", "1h30m", "2h", "2h30m", "3h", "3h30m", "4h", "4h30m", "5h", "5h30m",
                                        "6h", "6h30m", "7h", "7h30m", "8h", "8h30m", "9h", "9h30m", "10h", "Stay_On"};
#define NTIMER (sizeof(TIMER_RAW) / sizeof(TIMER_RAW[0]))

static void timer_label(const char *raw, char *out, size_t len)
{
    int h = 0, m = 0;
    if (!strcmp(raw, "Stay_On")) copy(out, len, "Stay on");
    else if (sscanf(raw, "%dh%dm", &h, &m) == 2) snprintf(out, len, "%d h %d min", h, m);
    else if (strchr(raw, 'h') && sscanf(raw, "%dh", &h) == 1) snprintf(out, len, "%d h", h);
    else if (sscanf(raw, "%dm", &m) == 1) snprintf(out, len, "%d min", m);
    else copy(out, len, raw);
}

typedef struct {
    int dp;
    role_t role;
    char name[HUB_NAME_LEN];
} ent_t;

/* the entities of a device, from the data points it reported */
static int entities_of(const ty_dev_t *d, ent_t *out, int max)
{
    int n = 0;
    ty_kind_t k = ty_kind(d);
    if (k == TY_PAD) {
        bool dual = ty_dp(d, 15) != NULL;
        for (size_t i = 0; i < NPAD && n < max; i++) {
            if (!ty_dp(d, PAD[i].dp)) continue;
            out[n].dp = PAD[i].dp, out[n].role = PAD[i].role;
            copy(out[n].name, sizeof(out[n].name), dual ? PAD[i].dual : PAD[i].single);
            n++;
        }
        return n;
    }
    for (int i = 0; i < d->ndp && n < max; i++) {
        const ty_dp_t *p = &d->dp[i];
        role_t r;
        if (p->type == TY_DP_BOOL && p->id <= 6) r = R_SWITCH;
        else if (k == TY_PLUG && p->id == 19 && p->type == TY_DP_INT) r = R_POWER;
        else if (k == TY_PLUG && p->id == 20 && p->type == TY_DP_INT) r = R_VOLTAGE;
        else continue;
        out[n].dp = p->id, out[n].role = r;
        if (r == R_SWITCH) {
            int outlets = 0;
            for (int j = 0; j < d->ndp; j++) outlets += d->dp[j].type == TY_DP_BOOL && d->dp[j].id <= 6;
            if (outlets > 1) snprintf(out[n].name, sizeof(out[n].name), "Outlet %d", p->id);
            else copy(out[n].name, sizeof(out[n].name), "Power");
        } else copy(out[n].name, sizeof(out[n].name), r == R_POWER ? "Power use" : "Voltage");
        n++;
    }
    return n;
}

static void uid(const ty_dev_t *d, int dp, char *out, size_t len)
{
    snprintf(out, len, "%s_dp%d", d->id, dp);
}

int ty_device_count(void *list)
{
    return ((ty_list_t *)list)->count;
}

static const char *dev_name(const ty_dev_t *d)
{
    if (d->name[0]) return d->name;
    const char *pn = tuya_product_name(d->product);
    if (pn) return pn;
    return ty_kind(d) == TY_PAD ? "Heated mattress pad" : ty_kind(d) == TY_PLUG ? "Tuya plug" : "Tuya device";
}

int ty_device(void *list, int i, hub_device_t *dev, hub_entity_t *e, int max)
{
    ty_list_t *l = list;
    if (i < 0 || i >= l->count) return -1;
    const ty_dev_t *d = &l->devs[i];
    memset(dev, 0, sizeof(*dev));
    copy(dev->id, sizeof(dev->id), d->id);
    copy(dev->name, sizeof(dev->name), dev_name(d));
    ty_kind_t k = ty_kind(d);
    copy(dev->manufacturer, sizeof(dev->manufacturer), k == TY_PAD ? "Sunbeam (Tuya)" : "Tuya");
    copy(dev->model, sizeof(dev->model),
         k == TY_PAD ? (ty_dp(d, 15) ? "Dual heated mattress pad" : "Heated mattress pad") : k == TY_PLUG ? "Smart plug" : "Device");
    copy(dev->sw_version, sizeof(dev->sw_version), d->version);
    dev->tracked = true;
    dev->responding = d->online;
    dev->last_seen = d->heard;
    ent_t ents[TY_DP_MAX];
    int n = entities_of(d, ents, TY_DP_MAX);
    int c = 0;
    for (int j = 0; j < n && c < max; j++, c++) {
        hub_entity_t *x = &e[c];
        memset(x, 0, sizeof(*x));
        uid(d, ents[j].dp, x->unique_id, sizeof(x->unique_id));
        copy(x->device_id, sizeof(x->device_id), d->id);
        copy(x->name, sizeof(x->name), ents[j].name);
        switch (ents[j].role) {
        case R_SWITCH: x->domain = "switch"; break;
        case R_LEVEL:
        case R_TIMER: x->domain = "select"; break;
        case R_MINUTES:
            x->domain = "sensor", x->device_class = "duration", x->unit = "min", x->state_class = "measurement";
            break;
        case R_TEXT: x->domain = "sensor", x->entity_category = "diagnostic"; break;
        case R_POWER: x->domain = "sensor", x->device_class = "power", x->unit = "W", x->state_class = "measurement"; break;
        case R_VOLTAGE: x->domain = "sensor", x->device_class = "voltage", x->unit = "V", x->state_class = "measurement"; break;
        }
    }
    return c;
}

/* the device and entity an id names */
static ty_dev_t *find_ent(ty_list_t *l, const char *unique_id, ent_t *ent)
{
    for (int i = 0; unique_id && i < l->count; i++) {
        ty_dev_t *d = &l->devs[i];
        size_t n = strlen(d->id);
        if (strncmp(unique_id, d->id, n) || strncmp(unique_id + n, "_dp", 3)) continue;
        int dp = atoi(unique_id + n + 3);
        ent_t ents[TY_DP_MAX];
        int m = entities_of(d, ents, TY_DP_MAX);
        for (int j = 0; j < m; j++)
            if (ents[j].dp == dp) {
                *ent = ents[j];
                return d;
            }
    }
    return NULL;
}

bool ty_state(void *list, const char *unique_id, char *st, size_t len, cJSON *attrs)
{
    ent_t e;
    ty_dev_t *d = find_ent(list, unique_id, &e);
    if (!d) return false;
    const ty_dp_t *p = ty_dp(d, e.dp);
    if (attrs && e.role == R_LEVEL) {
        cJSON *o = cJSON_AddArrayToObject(attrs, "options");
        for (int i = 1; i <= 10; i++) {
            char s[12];
            snprintf(s, sizeof(s), "%d", i);
            cJSON_AddItemToArray(o, cJSON_CreateString(s));
        }
    }
    if (attrs && e.role == R_TIMER) {
        cJSON *o = cJSON_AddArrayToObject(attrs, "options");
        for (size_t i = 0; i < NTIMER; i++) {
            char s[24];
            timer_label(TIMER_RAW[i], s, sizeof(s));
            cJSON_AddItemToArray(o, cJSON_CreateString(s));
        }
    }
    if (!d->online || !p) {
        copy(st, len, "unavailable");
        return true;
    }
    switch (e.role) {
    case R_SWITCH: copy(st, len, p->type == TY_DP_BOOL && p->b ? "on" : "off"); break;
    case R_LEVEL: {
        int lv = p->type == TY_DP_STR && !strncmp(p->s, "level_", 6) ? atoi(p->s + 6) : p->type == TY_DP_INT ? p->v : 0;
        if (lv >= 1 && lv <= 10) snprintf(st, len, "%d", lv);
        else copy(st, len, "unknown");
        break;
    }
    case R_TIMER: timer_label(p->type == TY_DP_STR ? p->s : "", st, len); break;
    case R_MINUTES: snprintf(st, len, "%d", p->type == TY_DP_INT ? (int)((p->v + 30) / 60) : 0); break;
    case R_TEXT: {
        copy(st, len, p->type == TY_DP_STR ? p->s : "");
        for (char *c = st; *c; c++)
            if (*c == '_') *c = ' ';
        break;
    }
    case R_POWER:
    case R_VOLTAGE: snprintf(st, len, "%.1f", p->type == TY_DP_INT ? p->v / 10.0 : 0.0); break;
    }
    return true;
}

hub_result_t ty_service(void *list, const char *unique_id, const char *svc, const cJSON *data, cJSON **dps_out,
                        char *dev_out, size_t dev_len)
{
    *dps_out = NULL;
    ent_t e;
    ty_dev_t *d = find_ent(list, unique_id, &e);
    if (!d) return HUB_ERR_NOT_FOUND;
    char k[12];
    snprintf(k, sizeof(k), "%d", e.dp);
    cJSON *dps = cJSON_CreateObject();
    hub_result_t r = HUB_OK;
    if (e.role == R_SWITCH) {
        bool on;
        if (!strcmp(svc, "turn_on")) on = true;
        else if (!strcmp(svc, "turn_off")) on = false;
        else if (!strcmp(svc, "toggle")) {
            const ty_dp_t *p = ty_dp(d, e.dp);
            on = !(p && p->type == TY_DP_BOOL && p->b);
        } else r = HUB_ERR_NOT_SUPPORTED;
        if (r == HUB_OK) cJSON_AddBoolToObject(dps, k, on);
    } else if ((e.role == R_LEVEL || e.role == R_TIMER) && !strcmp(svc, "select_option")) {
        const char *opt = str_of(data, "option");
        r = HUB_ERR_INVALID;
        if (opt && e.role == R_LEVEL) {
            char *end;
            long lv = strtol(opt, &end, 10);
            if (!*end && lv >= 1 && lv <= 10) {
                char raw[12];
                snprintf(raw, sizeof(raw), "level_%ld", lv);
                cJSON_AddStringToObject(dps, k, raw);
                r = HUB_OK;
            }
        } else if (opt) {
            for (size_t i = 0; i < NTIMER; i++) {
                char s[24];
                timer_label(TIMER_RAW[i], s, sizeof(s));
                if (!strcmp(s, opt) || !strcmp(TIMER_RAW[i], opt)) {
                    cJSON_AddStringToObject(dps, k, TIMER_RAW[i]);
                    r = HUB_OK;
                    break;
                }
            }
        }
    } else r = HUB_ERR_NOT_SUPPORTED;
    if (r != HUB_OK) {
        cJSON_Delete(dps);
        return r;
    }
    *dps_out = dps;
    copy(dev_out, dev_len, d->id);
    return HUB_OK;
}
