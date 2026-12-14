#include "meshlight_model.h"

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

static void clear_wants(ml_bulb_t *b)
{
    b->want_on = -1;
    b->want_lightness = b->want_hue = b->want_sat = b->want_temp = -1;
}

void ml_list_init(ml_list_t *l)
{
    memset(l, 0, sizeof(*l));
    l->next_n = 1;
}

ml_bulb_t *ml_find(ml_list_t *l, const char *id)
{
    for (int i = 0; id && i < l->count; i++)
        if (!strcmp(l->b[i].id, id)) return &l->b[i];
    return NULL;
}

ml_bulb_t *ml_of(ml_list_t *l, const char *uid)
{
    for (int i = 0; uid && i < l->count; i++) {
        size_t n = strlen(l->b[i].id);
        if (!strncmp(uid, l->b[i].id, n) && (!uid[n] || uid[n] == '_')) return &l->b[i];
    }
    return NULL;
}

ml_bulb_t *ml_by_addr(ml_list_t *l, uint16_t addr)
{
    for (int i = 0; i < l->count; i++) {
        ml_bulb_t *b = &l->b[i];
        if (addr >= b->addr && addr < b->addr + (b->elems ? b->elems : 1)) return b;
    }
    return NULL;
}

static ml_bulb_t *new_bulb(ml_list_t *l, int n)
{
    if (l->count >= ML_MAX) return NULL;
    ml_bulb_t *b = &l->b[l->count++];
    memset(b, 0, sizeof(*b));
    snprintf(b->id, sizeof(b->id), "mesh_%d", n);
    clear_wants(b);
    return b;
}

ml_bulb_t *ml_add(ml_list_t *l, const uint8_t uuid[16], uint16_t addr, uint8_t elems, const char *name)
{
    /* the same bulb joined again (reset and added back): keep its id */
    for (int i = 0; i < l->count; i++) {
        ml_bulb_t *b = &l->b[i];
        if (!memcmp(b->uuid, uuid, 16)) {
            char id[16], nm[HUB_NAME_LEN];
            copy(id, sizeof(id), b->id);
            copy(nm, sizeof(nm), name && *name ? name : b->name);
            memset(b, 0, sizeof(*b));
            copy(b->id, sizeof(b->id), id);
            copy(b->name, sizeof(b->name), nm);
            memcpy(b->uuid, uuid, 16);
            b->addr = addr;
            b->elems = elems;
            clear_wants(b);
            return b;
        }
    }
    ml_bulb_t *b = new_bulb(l, l->next_n);
    if (!b) return NULL;
    l->next_n++;
    copy(b->name, sizeof(b->name), name && *name ? name : "Light");
    memcpy(b->uuid, uuid, 16);
    b->addr = addr;
    b->elems = elems;
    return b;
}

bool ml_delete(ml_list_t *l, const char *id)
{
    ml_bulb_t *b = ml_find(l, id);
    if (!b) return false;
    int i = (int)(b - l->b);
    memmove(&l->b[i], &l->b[i + 1], sizeof(ml_bulb_t) * (size_t)(l->count - i - 1));
    l->count--;
    return true;
}

const char *ml_rename(ml_list_t *l, const char *id, const char *name)
{
    ml_bulb_t *b = ml_find(l, id);
    if (!b) return "no such light";
    if (!name || !*name) return "name required";
    if (strlen(name) >= HUB_NAME_LEN) return "name too long";
    copy(b->name, sizeof(b->name), name);
    return NULL;
}

/* ---- JSON ---- */

static void hex(const uint8_t *d, int n, char *out)
{
    for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

static bool unhex(const char *s, uint8_t *d, int n)
{
    if (!s || (int)strlen(s) != 2 * n) return false;
    for (int i = 0; i < n; i++) {
        unsigned v;
        char t[3] = {s[2 * i], s[2 * i + 1], 0};
        char *end;
        v = (unsigned)strtoul(t, &end, 16);
        if (*end) return false;
        d[i] = (uint8_t)v;
    }
    return true;
}

static const char *state_of(const ml_bulb_t *b)
{
    if (b->checked && !b->online) return "unavailable";
    if (!b->checked) return "unknown";
    return b->on ? "on" : "off";
}

static double r1(double v) { return round(v * 10) / 10; }

cJSON *ml_list_json(const ml_list_t *l, bool stored)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < l->count; i++) {
        const ml_bulb_t *b = &l->b[i];
        cJSON *o = cJSON_CreateObject();
        char u[33];
        hex(b->uuid, 16, u);
        cJSON_AddStringToObject(o, "id", b->id);
        cJSON_AddStringToObject(o, "name", b->name);
        cJSON_AddStringToObject(o, "uuid", u);
        cJSON_AddNumberToObject(o, "addr", b->addr);
        cJSON_AddNumberToObject(o, "elems", b->elems);
        cJSON_AddNumberToObject(o, "feat", b->feat);
        cJSON_AddNumberToObject(o, "cid", b->cid);
        cJSON_AddNumberToObject(o, "pid", b->pid);
        cJSON_AddBoolToObject(o, "configured", b->configured);
        if (stored && b->ble_known) {
            char a[13];
            hex(b->ble, 6, a);
            cJSON_AddStringToObject(o, "ble", a);
        }
        if (!stored) {
            cJSON_AddBoolToObject(o, "online", b->online);
            cJSON_AddStringToObject(o, "state", state_of(b));
            if (b->rssi) cJSON_AddNumberToObject(o, "rssi", b->rssi);
            if (b->rssi && b->rssi_at) cJSON_AddNumberToObject(o, "rssi_at", (double)b->rssi_at);
            if (b->adv_rssi) {
                cJSON_AddNumberToObject(o, "adv_rssi", b->adv_rssi);
                cJSON_AddNumberToObject(o, "adv_at", (double)b->adv_at);
            }
        }
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

static int num(const cJSON *o, const char *k, int dflt)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(x) ? x->valueint : dflt;
}

bool ml_list_load(ml_list_t *l, const cJSON *arr)
{
    if (!cJSON_IsArray(arr)) return false;
    ml_list_t *n = calloc(1, sizeof(*n));
    if (!n) return false;
    ml_list_init(n);
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(x, "id"), *name = cJSON_GetObjectItemCaseSensitive(x, "name");
        const cJSON *uu = cJSON_GetObjectItemCaseSensitive(x, "uuid");
        int k = cJSON_IsString(id) && !strncmp(id->valuestring, "mesh_", 5) ? atoi(id->valuestring + 5) : 0;
        uint8_t uuid[16];
        int addr = num(x, "addr", 0);
        if (k <= 0 || ml_find(n, id->valuestring) || !cJSON_IsString(uu) || !unhex(uu->valuestring, uuid, 16) ||
            addr <= 0 || addr > 0x7FFF)
            continue;
        ml_bulb_t *b = new_bulb(n, k);
        if (!b) break;
        copy(b->name, sizeof(b->name), cJSON_IsString(name) && *name->valuestring ? name->valuestring : "Light");
        memcpy(b->uuid, uuid, 16);
        b->addr = (uint16_t)addr;
        b->elems = (uint8_t)num(x, "elems", 1);
        b->feat = (uint8_t)num(x, "feat", 0);
        b->cid = (uint16_t)num(x, "cid", 0);
        b->pid = (uint16_t)num(x, "pid", 0);
        b->configured = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(x, "configured"));
        const cJSON *ble = cJSON_GetObjectItemCaseSensitive(x, "ble");
        b->ble_known = cJSON_IsString(ble) && strlen(ble->valuestring) == 12 && unhex(ble->valuestring, b->ble, 6);
        if (k >= n->next_n) n->next_n = k + 1;
    }
    *l = *n;
    free(n);
    return true;
}

ml_bulb_t *ml_heard_adv(ml_list_t *l, const uint8_t ble[6], int8_t rssi, int64_t now, bool *learnt)
{
    *learnt = false;
    if (!rssi || rssi > 20) return NULL;
    ml_bulb_t *b = NULL, *lone = NULL;
    int unknown = 0;
    for (int i = 0; i < l->count; i++) {
        ml_bulb_t *x = &l->b[i];
        if (x->ble_known && !memcmp(x->ble, ble, 6)) { b = x; break; }
        if (!x->ble_known) { unknown++; lone = x; }
    }
    if (!b && unknown == 1) {
        b = lone;
        memcpy(b->ble, ble, 6);
        b->ble_known = true;
        *learnt = true;
    }
    if (!b) return NULL;
    /* adverts come several times a second and jump around: smooth them (3/4 old, 1/4 new) */
    b->adv_rssi = b->adv_rssi && now - b->adv_at < 600 ? (int8_t)((3 * b->adv_rssi + rssi - 2) / 4) : rssi;
    b->adv_at = now;
    return b;
}

/* ---- composition data ---- */

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

bool ml_parse_comp(const uint8_t *d, size_t len, ml_comp_t *c)
{
    memset(c, 0, sizeof(*c));
    if (!d || len < 10) return false;
    c->cid = le16(d);
    c->pid = le16(d + 2);
    c->vid = le16(d + 4);
    size_t i = 10; /* after CRPL and features */
    while (i < len) {
        if (len - i < 4) return false;
        uint8_t ns = d[i + 2], nv = d[i + 3];
        i += 4;
        if (len - i < (size_t)ns * 2 + (size_t)nv * 4) return false;
        for (int k = 0; k < ns; k++, i += 2) {
            uint16_t m = le16(d + i);
            uint8_t f = m == ML_MODEL_ONOFF_SRV ? ML_FEAT_ONOFF : m == ML_MODEL_LIGHTNESS_SRV ? ML_FEAT_LIGHTNESS
                      : m == ML_MODEL_HSL_SRV ? ML_FEAT_HSL : m == ML_MODEL_CTL_SRV ? ML_FEAT_CTL : 0;
            c->feat |= f;
            bool bind = f || m == ML_MODEL_LEVEL_SRV || m == ML_MODEL_CTL_TEMP_SRV || m == ML_MODEL_HSL_HUE_SRV ||
                        m == ML_MODEL_HSL_SAT_SRV;
            if (bind && c->nbind < ML_BIND_MAX) {
                c->bind[c->nbind].elem = c->elems;
                c->bind[c->nbind].model = m;
                c->nbind++;
            }
        }
        i += (size_t)nv * 4;
        if (c->elems < 255) c->elems++;
    }
    return c->elems > 0;
}

void ml_apply_comp(ml_bulb_t *b, const ml_comp_t *c)
{
    b->cid = c->cid;
    b->pid = c->pid;
    b->feat = c->feat;
    if (b->mode == 0) b->mode = c->feat & ML_FEAT_HSL ? 'h' : c->feat & ML_FEAT_CTL ? 't' : 0;
}

/* ---- replies ---- */

static bool seen(ml_bulb_t *b)
{
    bool ch = !b->checked || !b->online;
    b->checked = b->online = true;
    b->heard = (int64_t)time(NULL);
    b->fails = 0;
    return ch;
}

bool ml_got_onoff(ml_bulb_t *b, bool on)
{
    bool ch = seen(b) | (b->on != on);
    b->on = on;
    return ch;
}

static bool set_l(ml_bulb_t *b, uint16_t l)
{
    bool ch = b->on != (l > 0) || (l && ml_l_to_bri(l) != ml_l_to_bri(b->lightness));
    b->on = l > 0;
    if (l) b->lightness = l;
    return ch;
}

bool ml_got_lightness(ml_bulb_t *b, uint16_t l)
{
    bool ch = seen(b);
    return set_l(b, l) | ch;
}

bool ml_got_hsl(ml_bulb_t *b, uint16_t l, uint16_t h, uint16_t s)
{
    bool ch = seen(b);
    ch |= set_l(b, l);
    if (b->hue != h || b->sat != s) ch = true;
    b->hue = h;
    b->sat = s;
    if (!b->mode) b->mode = 'h', ch = true;
    return ch;
}

bool ml_got_ctl(ml_bulb_t *b, uint16_t l, uint16_t temp)
{
    bool ch = seen(b);
    ch |= set_l(b, l);
    if (b->temp != temp) ch = true;
    b->temp = temp;
    if (!b->mode) b->mode = 't', ch = true;
    return ch;
}

bool ml_missed(ml_bulb_t *b)
{
    if (b->fails < 255) b->fails++;
    if (b->fails >= 2 && (b->online || !b->checked)) {
        b->online = false;
        b->checked = true;
        return true;
    }
    return false;
}

/* ---- what to send ---- */

bool ml_next(ml_bulb_t *b, ml_action_t *a)
{
    memset(a, 0, sizeof(*a));
    uint16_t l = b->want_lightness > 0 ? (uint16_t)b->want_lightness : b->lightness ? b->lightness : 65535;
    if (b->want_on == 0) {
        a->what = ML_SEND_ONOFF;
        a->on = false;
    } else if (b->want_hue >= 0 && (b->feat & ML_FEAT_HSL)) {
        a->what = ML_SEND_HSL;
        a->lightness = l;
        a->hue = (uint16_t)b->want_hue;
        a->sat = (uint16_t)(b->want_sat >= 0 ? b->want_sat : 65535);
        b->mode = 'h';
    } else if (b->want_temp >= 0 && (b->feat & ML_FEAT_CTL)) {
        a->what = ML_SEND_CTL;
        a->lightness = l;
        a->temp = (uint16_t)b->want_temp;
        b->mode = 't';
    } else if (b->want_lightness > 0) {
        if (b->feat & ML_FEAT_LIGHTNESS) {
            a->what = ML_SEND_LIGHTNESS;
            a->lightness = l;
        } else if (b->feat & ML_FEAT_HSL) {
            a->what = ML_SEND_HSL;
            a->lightness = l, a->hue = b->hue, a->sat = b->sat;
        } else if (b->feat & ML_FEAT_CTL) {
            a->what = ML_SEND_CTL;
            a->lightness = l, a->temp = b->temp ? b->temp : 4000;
        } else {
            a->what = ML_SEND_ONOFF;
            a->on = true;
        }
    } else if (b->want_on == 1) {
        a->what = ML_SEND_ONOFF;
        a->on = true;
    }
    clear_wants(b);
    return a->what != ML_SEND_NONE;
}

bool ml_retry(ml_bulb_t *b, const ml_action_t *a)
{
    if (b->want_on >= 0 || b->want_lightness >= 0 || b->want_hue >= 0 || b->want_temp >= 0) return false; /* newer */
    switch (a->what) {
    case ML_SEND_ONOFF: b->want_on = a->on ? 1 : 0; return true;
    case ML_SEND_LIGHTNESS: b->want_lightness = a->lightness; return true;
    case ML_SEND_HSL:
        b->want_lightness = a->lightness;
        b->want_hue = a->hue;
        b->want_sat = a->sat;
        return true;
    case ML_SEND_CTL:
        b->want_lightness = a->lightness;
        b->want_temp = a->temp;
        return true;
    default: return false;
    }
}

/* ---- conversions ---- */

uint16_t ml_bri_to_l(int bri)
{
    if (bri <= 0) return 0;
    if (bri >= 255) return 65535;
    return (uint16_t)((bri * 65535 + 127) / 255);
}

int ml_l_to_bri(uint16_t l)
{
    if (!l) return 0;
    int b = (int)(((uint32_t)l * 255 + 32767) / 65535);
    return b < 1 ? 1 : b;
}

void ml_rgb_to_hs(int r, int g, int b, double *h, double *s)
{
    double R = r / 255.0, G = g / 255.0, B = b / 255.0;
    double mx = fmax(R, fmax(G, B)), mn = fmin(R, fmin(G, B)), d = mx - mn;
    double hue = 0;
    if (d > 0) {
        if (mx == R) hue = fmod((G - B) / d, 6);
        else if (mx == G) hue = (B - R) / d + 2;
        else hue = (R - G) / d + 4;
        hue *= 60;
        if (hue < 0) hue += 360;
    }
    *h = hue;
    *s = mx > 0 ? d / mx * 100 : 0;
}

/* ---- provider ---- */

/* Bluetooth SIG company ids of mesh light makers, NULL if not in the table. */
const char *ml_company_name(uint16_t cid)
{
    switch (cid) {
    case 0x08B4: return "Sengled";
    default: return NULL;
    }
}

/* what kind of light, from the models it has */
const char *ml_kind(uint8_t feat)
{
    if (feat & ML_FEAT_HSL) return "Colour bulb (Bluetooth Mesh)";
    if (feat & ML_FEAT_CTL) return "Tunable white bulb (Bluetooth Mesh)";
    if (feat & ML_FEAT_LIGHTNESS) return "Dimmable bulb (Bluetooth Mesh)";
    return "Light (Bluetooth Mesh)";
}

int ml_device_count(void *list) { return ((ml_list_t *)list)->count; }

int ml_device(void *list, int i, hub_device_t *dev, hub_entity_t *ents, int max)
{
    ml_list_t *l = list;
    if (i < 0 || i >= l->count) return -1;
    const ml_bulb_t *b = &l->b[i];
    memset(dev, 0, sizeof(*dev));
    copy(dev->id, sizeof(dev->id), b->id);
    copy(dev->name, sizeof(dev->name), b->name);
    const char *maker = ml_company_name(b->cid);
    if (maker) copy(dev->manufacturer, sizeof(dev->manufacturer), maker);
    else if (b->configured) snprintf(dev->manufacturer, sizeof(dev->manufacturer), "Company 0x%04X", b->cid);
    copy(dev->model, sizeof(dev->model), ml_kind(b->feat));
    dev->tracked = b->checked;
    dev->responding = b->online;
    dev->last_seen = b->heard > 1600000000 ? b->heard : 0;
    if (max < 1) return 0;
    hub_entity_t *e = &ents[0];
    memset(e, 0, sizeof(*e));
    snprintf(e->unique_id, sizeof(e->unique_id), "%s_light", b->id);
    copy(e->device_id, sizeof(e->device_id), b->id);
    copy(e->name, sizeof(e->name), b->name);
    e->domain = "light";
    return 1;
}

static bool is_light(ml_bulb_t *b, const char *uid) { return b && !strcmp(uid + strlen(b->id), "_light"); }

bool ml_state(void *list, const char *uid, char *state, size_t len, cJSON *attrs)
{
    ml_bulb_t *b = ml_of(list, uid);
    if (!is_light(b, uid)) return false;
    copy(state, len, !b->configured && !b->checked ? "unknown" : state_of(b));
    if (!attrs) return true;
    cJSON *modes = cJSON_AddArrayToObject(attrs, "supported_color_modes");
    bool hs = b->feat & ML_FEAT_HSL, ct = b->feat & ML_FEAT_CTL;
    bool dim = hs || ct || (b->feat & ML_FEAT_LIGHTNESS);
    if (ct) cJSON_AddItemToArray(modes, cJSON_CreateString("color_temp"));
    if (hs) cJSON_AddItemToArray(modes, cJSON_CreateString("hs"));
    if (!hs && !ct) cJSON_AddItemToArray(modes, cJSON_CreateString(dim ? "brightness" : "onoff"));
    const char *mode = b->mode == 'h' && hs ? "hs" : b->mode == 't' && ct ? "color_temp" : hs ? "hs" : ct ? "color_temp"
                     : dim ? "brightness" : "onoff";
    bool on = b->online && b->on;
    if (on) cJSON_AddStringToObject(attrs, "color_mode", mode);
    else cJSON_AddNullToObject(attrs, "color_mode");
    if (dim) {
        if (on) cJSON_AddNumberToObject(attrs, "brightness", ml_l_to_bri(b->lightness ? b->lightness : 65535));
        else cJSON_AddNullToObject(attrs, "brightness");
    }
    if (hs && on && !strcmp(mode, "hs")) {
        cJSON *a = cJSON_AddArrayToObject(attrs, "hs_color");
        cJSON_AddItemToArray(a, cJSON_CreateNumber(r1(b->hue * 360.0 / 65536)));
        cJSON_AddItemToArray(a, cJSON_CreateNumber(r1(b->sat * 100.0 / 65535)));
    }
    if (ct) {
        cJSON_AddNumberToObject(attrs, "min_color_temp_kelvin", ML_TEMP_MIN);
        cJSON_AddNumberToObject(attrs, "max_color_temp_kelvin", ML_TEMP_MAX);
        if (on && !strcmp(mode, "color_temp") && b->temp) cJSON_AddNumberToObject(attrs, "color_temp_kelvin", b->temp);
    }
    return true;
}

static bool numf(const cJSON *d, const char *k, double *v)
{
    const cJSON *x = d ? cJSON_GetObjectItemCaseSensitive(d, k) : NULL;
    if (!cJSON_IsNumber(x)) return false;
    *v = x->valuedouble;
    return true;
}

static bool nums(const cJSON *d, const char *k, double *v, int n)
{
    const cJSON *a = d ? cJSON_GetObjectItemCaseSensitive(d, k) : NULL;
    if (!cJSON_IsArray(a) || cJSON_GetArraySize(a) != n) return false;
    for (int i = 0; i < n; i++) {
        const cJSON *x = cJSON_GetArrayItem(a, i);
        if (!cJSON_IsNumber(x)) return false;
        v[i] = x->valuedouble;
    }
    return true;
}

hub_result_t ml_service(void *list, const char *uid, const char *service, const cJSON *data)
{
    ml_bulb_t *b = ml_of(list, uid);
    if (!is_light(b, uid)) return HUB_ERR_NOT_FOUND;
    const char *dot = strchr(service, '.');
    size_t dl = dot ? (size_t)(dot - service) : 0;
    if (!dot || !((dl == 5 && !strncmp(service, "light", 5)) || (dl == 13 && !strncmp(service, "homeassistant", 13))))
        return HUB_ERR_NOT_SUPPORTED;
    const char *s = dot + 1;
    if (!strcmp(s, "toggle")) s = b->on ? "turn_off" : "turn_on";
    if (!strcmp(s, "turn_off")) {
        clear_wants(b);
        b->want_on = 0;
        return HUB_OK;
    }
    if (strcmp(s, "turn_on")) return HUB_ERR_NOT_SUPPORTED;

    /* check everything before changing anything */
    double bri = -1, v, hs[2], rgb[3];
    int32_t hue = -1, sat = -1, temp = -1;
    if (numf(data, "brightness", &v)) {
        if (v < 0 || v > 255) return HUB_ERR_INVALID;
        bri = v;
    }
    if (numf(data, "brightness_pct", &v)) {
        if (v < 0 || v > 100) return HUB_ERR_INVALID;
        bri = v * 255 / 100;
    }
    if (nums(data, "hs_color", hs, 2)) {
        if (hs[0] < 0 || hs[0] > 360 || hs[1] < 0 || hs[1] > 100) return HUB_ERR_INVALID;
    } else if (nums(data, "rgb_color", rgb, 3)) {
        for (int i = 0; i < 3; i++)
            if (rgb[i] < 0 || rgb[i] > 255) return HUB_ERR_INVALID;
        ml_rgb_to_hs((int)rgb[0], (int)rgb[1], (int)rgb[2], &hs[0], &hs[1]);
    } else {
        hs[0] = -1;
    }
    if (hs[0] >= 0) {
        if (!(b->feat & ML_FEAT_HSL)) return HUB_ERR_INVALID;
        hue = (int32_t)lround(fmod(hs[0], 360) * 65536 / 360) & 0xFFFF;
        sat = (int32_t)lround(hs[1] * 65535 / 100);
    }
    if (numf(data, "color_temp_kelvin", &v) || numf(data, "kelvin", &v)) {
        if (!(b->feat & ML_FEAT_CTL)) return HUB_ERR_INVALID;
        if (v < 800 || v > 20000) return HUB_ERR_INVALID;
        temp = (int32_t)lround(v);
    }
    if (bri == 0) { /* brightness 0 is off */
        clear_wants(b);
        b->want_on = 0;
        return HUB_OK;
    }
    b->want_on = 1;
    if (bri > 0) b->want_lightness = ml_bri_to_l(bri < 1 ? 1 : (int)lround(bri));
    if (hue >= 0) b->want_hue = hue, b->want_sat = sat, b->want_temp = -1;
    if (temp >= 0) b->want_temp = temp, b->want_hue = b->want_sat = -1;
    return HUB_OK;
}
