#include "cam_model.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static void copy(char *dst, size_t len, const char *src)
{
    snprintf(dst, len, "%s", src ? src : "");
}

void cam_list_init(cam_list_t *l)
{
    memset(l, 0, sizeof(*l));
    l->next_n = 1;
}

cam_t *cam_find(cam_list_t *l, const char *id)
{
    for (int i = 0; id && i < l->count; i++)
        if (!strcmp(l->cams[i].id, id)) return &l->cams[i];
    return NULL;
}

/* host or host:port, letters/digits/dots/dashes only: it goes into a URL */
static bool host_ok(const char *h)
{
    size_t n = strlen(h);
    if (!n || n >= CAM_HOST_LEN) return false;
    const char *colon = strchr(h, ':');
    for (const char *p = h; *p; p++) {
        if (p == colon) continue;
        if (colon && p > colon) {
            if (!isdigit((unsigned char)*p)) return false;
        } else if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-') return false;
    }
    if (colon && (colon == h || !colon[1] || atoi(colon + 1) < 1 || atoi(colon + 1) > 65535)) return false;
    return true;
}

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

static int id_number(const char *id)
{
    return strncmp(id, "cam_", 4) ? 0 : atoi(id + 4);
}

const char *cam_put(cam_list_t *l, const cJSON *body, char *id_out, size_t id_len)
{
    if (!cJSON_IsObject(body)) return "expected an object";
    const char *id = str_of(body, "id"), *name = str_of(body, "name"), *host = str_of(body, "host");
    const char *user = str_of(body, "user"), *pass = str_of(body, "pass");
    cam_t *c = id ? cam_find(l, id) : NULL;
    if (id && !c) return "no such camera";
    if (!host || !host_ok(host)) return "host must be an address like 192.168.1.20 (or with :port)";
    if (!name || !*name) name = c && c->name[0] ? c->name : "Camera";
    if (strlen(name) >= HUB_NAME_LEN) return "name too long";
    if (user && strlen(user) >= CAM_USER_LEN) return "user too long";
    if (pass && strlen(pass) >= CAM_PASS_LEN) return "password too long";
    const cJSON *sz = cJSON_GetObjectItemCaseSensitive(body, "size"), *q = cJSON_GetObjectItemCaseSensitive(body, "quality");
    if (sz && (!cJSON_IsNumber(sz) || sz->valueint < 2 || sz->valueint > 4)) return "size must be 2 (320x240), 3 (640x480) or 4 (1280x720)";
    if (q && (!cJSON_IsNumber(q) || q->valueint < 1 || q->valueint > 5)) return "quality must be 1 (best) to 5";
    for (int i = 0; i < l->count; i++)
        if (&l->cams[i] != c && !strcmp(l->cams[i].host, host)) return "that camera is already added";
    if (!c) {
        if (l->count >= CAM_MAX) return "camera list is full";
        c = &l->cams[l->count++];
        memset(c, 0, sizeof(*c));
        snprintf(c->id, sizeof(c->id), "cam_%d", l->next_n++);
    } else if (strcmp(c->host, host)) {
        /* another camera at this entry: forget what was learnt about the old one */
        cam_t keep = *c;
        memset(c, 0, sizeof(*c));
        memcpy(c->id, keep.id, sizeof(c->id));
        if (!pass) copy(c->pass, sizeof(c->pass), keep.pass);
        c->size = keep.size, c->quality = keep.quality;
    }
    if (sz) c->size = (uint8_t)sz->valueint;
    if (q) c->quality = (uint8_t)q->valueint;
    copy(c->name, sizeof(c->name), name);
    copy(c->host, sizeof(c->host), host);
    if (user) copy(c->user, sizeof(c->user), user);
    if (pass) copy(c->pass, sizeof(c->pass), pass);
    if (id_out) copy(id_out, id_len, c->id);
    return NULL;
}

bool cam_delete(cam_list_t *l, const char *id)
{
    cam_t *c = cam_find(l, id);
    if (!c) return false;
    int i = (int)(c - l->cams);
    memmove(&l->cams[i], &l->cams[i + 1], sizeof(cam_t) * (size_t)(l->count - i - 1));
    l->count--;
    return true;
}

static void add_opt(cJSON *o, const char *k, const char *v)
{
    if (v && *v) cJSON_AddStringToObject(o, k, v);
}

cJSON *cam_list_json(const cam_list_t *l, bool secrets)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < l->count; i++) {
        const cam_t *c = &l->cams[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", c->id);
        cJSON_AddStringToObject(o, "name", c->name);
        cJSON_AddStringToObject(o, "host", c->host);
        cJSON_AddStringToObject(o, "user", c->user);
        cJSON_AddBoolToObject(o, "motion", c->motion_on);
        cJSON_AddNumberToObject(o, "size", cam_size(c));
        cJSON_AddNumberToObject(o, "quality", cam_quality(c));
        if (secrets) {
            cJSON_AddStringToObject(o, "pass", c->pass);
            if (c->key[0]) cJSON_AddStringToObject(o, "key", c->key);
            add_opt(o, "mac", c->mac); /* to know the camera again at another address */
        } else {
            cJSON_AddBoolToObject(o, "has_pass", c->pass[0] != 0);
            cJSON_AddBoolToObject(o, "online", c->online);
            add_opt(o, "model", c->model);
            add_opt(o, "firmware", c->firmware);
            add_opt(o, "mac", c->mac);
            add_opt(o, "error", c->error);
            if (c->signal > 0) {
                cJSON_AddNumberToObject(o, "signal", c->signal);
                cJSON_AddNumberToObject(o, "signal_at", (double)c->signal_at);
                if (c->channel) cJSON_AddNumberToObject(o, "channel", c->channel);
            }
            if (c->signal_unsupported) cJSON_AddTrueToObject(o, "signal_unsupported");
        }
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

bool cam_list_load(cam_list_t *l, const cJSON *arr, const cam_list_t *keep)
{
    if (!cJSON_IsArray(arr)) return false;
    cam_list_t *n = calloc(1, sizeof(*n));
    if (!n) return false;
    cam_list_init(n);
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const char *id = str_of(x, "id"), *host = str_of(x, "host");
        int num = id ? id_number(id) : 0;
        if (num <= 0 || !host || !host_ok(host) || n->count >= CAM_MAX || cam_find(n, id)) continue;
        cam_t *c = &n->cams[n->count++];
        copy(c->id, sizeof(c->id), id);
        copy(c->name, sizeof(c->name), str_of(x, "name") ? str_of(x, "name") : "Camera");
        copy(c->host, sizeof(c->host), host);
        copy(c->user, sizeof(c->user), str_of(x, "user"));
        const char *pass = str_of(x, "pass");
        if (pass) copy(c->pass, sizeof(c->pass), pass);
        else if (keep) {
            cam_t *k = cam_find((cam_list_t *)keep, id);
            if (k && !strcmp(k->host, host)) copy(c->pass, sizeof(c->pass), k->pass);
        }
        const char *key = str_of(x, "key");
        c->motion_on = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(x, "motion"));
        if (key && strlen(key) < CAM_KEY_LEN) copy(c->key, sizeof(c->key), key);
        else if (keep) {
            cam_t *k = cam_find((cam_list_t *)keep, id);
            if (k && !strcmp(k->host, host)) copy(c->key, sizeof(c->key), k->key);
        }
        if (!c->key[0]) c->motion_on = false;
        const char *mac = str_of(x, "mac");
        if (mac && strlen(mac) < sizeof(c->mac)) copy(c->mac, sizeof(c->mac), mac);
        const cJSON *sz = cJSON_GetObjectItemCaseSensitive(x, "size"), *q = cJSON_GetObjectItemCaseSensitive(x, "quality");
        if (cJSON_IsNumber(sz) && sz->valueint >= 2 && sz->valueint <= 4) c->size = (uint8_t)sz->valueint;
        if (cJSON_IsNumber(q) && q->valueint >= 1 && q->valueint <= 5) c->quality = (uint8_t)q->valueint;
        if (num >= n->next_n) n->next_n = num + 1;
    }
    *l = *n;
    free(n);
    return true;
}

/* value of "key=" at the start of a line of query.cgi output */
static void query_value(const char *text, const char *key, char *out, size_t len)
{
    size_t kl = strlen(key);
    for (const char *p = text; p && *p;) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            p += kl + 1;
            size_t n = strcspn(p, "\r\n");
            if (n >= len) n = len - 1;
            memcpy(out, p, n);
            out[n] = 0;
            return;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
}

bool cam_set_signal(cam_t *c, const char *text, int64_t now)
{
    char v[8] = "";
    query_value(text, "signal_strength", v, sizeof(v));
    char *end;
    long sig = strtol(v, &end, 10);
    if (!v[0] || *end || sig < 1 || sig > 100) return false;
    bool moved = c->signal == 0 || labs(sig - c->signal) >= 5;
    c->signal = (int8_t)sig;
    c->signal_at = now;
    v[0] = 0;
    query_value(text, "channel", v, sizeof(v));
    long ch = strtol(v, &end, 10);
    if (v[0] && !*end && ch > 0 && ch < 200) c->channel = (uint8_t)ch;
    return moved;
}

bool cam_set_info(cam_t *c, const char *text)
{
    char model[32] = "", fw[32] = "", mac[18] = "";
    query_value(text, "model_number", model, sizeof(model));
    query_value(text, "fw_ver", fw, sizeof(fw));
    if (!fw[0]) query_value(text, "firmware_version", fw, sizeof(fw));
    query_value(text, "mac", mac, sizeof(mac));
    bool changed = false;
    if (model[0] && strcmp(model, c->model)) copy(c->model, sizeof(c->model), model), changed = true;
    if (fw[0] && strcmp(fw, c->firmware)) copy(c->firmware, sizeof(c->firmware), fw), changed = true;
    if (mac[0] && strcmp(mac, c->mac)) copy(c->mac, sizeof(c->mac), mac), changed = true;
    return changed;
}

bool cam_set_result(cam_t *c, bool ok, const char *error, int64_t now)
{
    bool was = c->online, first = !c->checked;
    c->checked = true;
    if (ok) c->fails = 0;
    else if (c->fails < 255) c->fails++;
    if (!ok && was && c->fails < CAM_OFFLINE_FAILS) return false; /* a miss: still online */
    c->online = ok;
    copy(c->error, sizeof(c->error), ok ? "" : error);
    if (ok) c->last_image = now;
    return first || was != ok;
}

cam_t *cam_of(cam_list_t *l, const char *uid)
{
    for (int i = 0; uid && i < l->count; i++) {
        size_t n = strlen(l->cams[i].id);
        if (!strncmp(uid, l->cams[i].id, n) && (!uid[n] || uid[n] == '_')) return &l->cams[i];
    }
    return NULL;
}

int cam_device_count(void *list) { return ((cam_list_t *)list)->count; }

int cam_device(void *list, int i, hub_device_t *dev, hub_entity_t *ents, int max)
{
    cam_list_t *l = list;
    if (i < 0 || i >= l->count) return -1;
    const cam_t *c = &l->cams[i];
    memset(dev, 0, sizeof(*dev));
    copy(dev->id, sizeof(dev->id), c->id);
    copy(dev->name, sizeof(dev->name), c->name);
    copy(dev->manufacturer, sizeof(dev->manufacturer), c->model[0] ? "Sercomm" : "");
    copy(dev->model, sizeof(dev->model), c->model);
    copy(dev->sw_version, sizeof(dev->sw_version), c->firmware);
    dev->tracked = c->checked;
    dev->responding = c->online;
    dev->last_seen = c->last_image > 1600000000 ? c->last_image : 0;
    if (max < 1) return 0;
    hub_entity_t *e = &ents[0];
    memset(e, 0, sizeof(*e));
    snprintf(e->unique_id, sizeof(e->unique_id), "%s_camera", c->id);
    copy(e->device_id, sizeof(e->device_id), c->id);
    copy(e->name, sizeof(e->name), c->name);
    e->domain = "camera";
    if (!c->motion_on || max < 2) return 1;
    e = &ents[1];
    memset(e, 0, sizeof(*e));
    snprintf(e->unique_id, sizeof(e->unique_id), "%s_motion", c->id);
    copy(e->device_id, sizeof(e->device_id), c->id);
    copy(e->name, sizeof(e->name), "Motion");
    e->domain = "binary_sensor";
    e->device_class = "motion";
    return 2;
}

bool cam_state(void *list, const char *uid, char *state, size_t len, cJSON *attrs)
{
    cam_t *c = cam_of(list, uid);
    if (c && c->motion_on && !strcmp(uid + strlen(c->id), "_motion")) {
        copy(state, len, c->checked && !c->online ? "unavailable" : c->motion ? "on" : "off");
        return true;
    }
    if (!c || strcmp(uid + strlen(c->id), "_camera")) return false;
    copy(state, len, !c->checked ? "unknown" : c->online ? "idle" : "unavailable");
    if (attrs) {
        char pic[64];
        snprintf(pic, sizeof(pic), "/api/cams/%s/snapshot", c->id);
        cJSON_AddStringToObject(attrs, "entity_picture", pic);
        if (c->last_image) cJSON_AddNumberToObject(attrs, "last_image", (double)c->last_image);
        add_opt(attrs, "error", c->error);
    }
    return true;
}

hub_result_t cam_service(void *list, const char *uid, const char *service, const cJSON *data)
{
    cam_t *c = cam_of(list, uid);
    if (c && c->motion_on && !strcmp(uid + strlen(c->id), "_motion")) return HUB_ERR_NOT_SUPPORTED;
    if (!c || strcmp(uid + strlen(c->id), "_camera")) return HUB_ERR_NOT_FOUND;
    return HUB_ERR_NOT_SUPPORTED;
}

void cam_auth_header(const cam_t *c, char *out, size_t len)
{
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    out[0] = 0;
    if (!c->user[0] || len < 8) return;
    char plain[CAM_USER_LEN + CAM_PASS_LEN + 2];
    snprintf(plain, sizeof(plain), "%s:%s", c->user, c->pass);
    size_t n = strlen(plain), o = 0;
    o += (size_t)snprintf(out, len, "Basic ");
    for (size_t i = 0; i < n && o + 5 < len; i += 3) {
        uint32_t v = (uint32_t)(unsigned char)plain[i] << 16;
        if (i + 1 < n) v |= (uint32_t)(unsigned char)plain[i + 1] << 8;
        if (i + 2 < n) v |= (unsigned char)plain[i + 2];
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = i + 1 < n ? B64[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? B64[v & 63] : '=';
    }
    out[o] = 0;
}

bool cam_motion(cam_t *c, const char *key, int64_t now, bool *changed)
{
    *changed = false;
    if (!c->motion_on || !c->key[0] || !key || strcmp(key, c->key)) return false;
    *changed = !c->motion;
    c->motion = true;
    c->motion_at = now;
    return true;
}

int cam_motion_expire(cam_list_t *l, int64_t now, char ids[][16], int max)
{
    int n = 0;
    for (int i = 0; i < l->count; i++) {
        cam_t *c = &l->cams[i];
        if (!c->motion || now - c->motion_at < CAM_MOTION_HOLD_S) continue;
        c->motion = false;
        if (n < max) copy(ids[n++], 16, c->id);
    }
    return n;
}

bool cam_set_motion(cam_t *c, bool on, const char *new_key)
{
    if (on && !c->key[0]) {
        if (!new_key || !*new_key) return false;
        copy(c->key, sizeof(c->key), new_key);
    }
    if (c->motion_on == on) return false;
    c->motion_on = on;
    if (!on) c->motion = false;
    return true;
}

void cam_motion_path(const cam_t *c, char *out, size_t len)
{
    snprintf(out, len, "/api/cams/%s/motion?key=%s", c->id, c->key);
}

/* ---- picture settings ---- */

int cam_size(const cam_t *c) { return c->size >= 2 && c->size <= 4 ? c->size : 4; }
int cam_quality(const cam_t *c) { return c->quality >= 1 && c->quality <= 5 ? c->quality : 1; }

void cam_snapshot_path(const cam_t *c, bool live, char *out, size_t len)
{
    int q = cam_quality(c);
    if (!live && q < 4) q = 4;
    snprintf(out, len, "/img/snapshot.cgi?size=%d&quality=%d", cam_size(c), q);
}

/* ---- the camera's own settings ---- */

typedef struct {
    const char *name, *group, *key;
    int min, max; /* allowed: min..max, except those in skip */
    int skip;     /* -1 = none */
} cam_setting_t;

static const cam_setting_t SETTINGS[] = {
    {"night", "VIDEO", "dn_sch", 0, 3, 1},
    {"ir_level", "SYSTEM", "irled_lum", 0, 5, -1},
    {"light", "VIDEO", "color", 0, 5, -1},
    {"brightness", "VIDEO", "exposure", 1, 7, -1},
    {"sharpness", "VIDEO", "sharpness", 1, 7, -1},
    {"contrast", "VIDEO", "contrast", 1, 7, -1},
    {"saturation", "VIDEO", "saturation", 1, 7, -1},
    {"flip", "VIDEO", "flip", 0, 1, -1},
    {"mirror", "VIDEO", "mirror", 0, 1, -1},
    {"timestamp", "VIDEO", "time_stamp", 0, 1, -1},
    {"power_line", "VIDEO", "power_line", 50, 60, -2}, /* 50 or 60 */
    {"status_light", "SYSTEM", "led_mode", 0, 1, -1},
};
#define NSETTINGS (sizeof(SETTINGS) / sizeof(SETTINGS[0]))

const char *const CAM_SETTING_GROUPS[2] = {"VIDEO", "SYSTEM"};

static bool setting_ok(const cam_setting_t *s, int v)
{
    if (v < s->min || v > s->max || v == s->skip) return false;
    return s->skip != -2 || v == s->min || v == s->max;
}

void cam_settings_json(const char *group, const char *text, cJSON *o)
{
    for (size_t i = 0; text && i < NSETTINGS; i++) {
        if (strcmp(SETTINGS[i].group, group)) continue;
        char v[12] = "";
        query_value(text, SETTINGS[i].key, v, sizeof(v));
        char *end;
        long n = strtol(v, &end, 10);
        if (v[0] && !*end && setting_ok(&SETTINGS[i], (int)n)) cJSON_AddNumberToObject(o, SETTINGS[i].name, (double)n);
    }
}

const char *cam_settings_query(const char *group, const cJSON *body, char *out, size_t len)
{
    size_t n = 0;
    out[0] = 0;
    for (size_t i = 0; i < NSETTINGS; i++) {
        const cJSON *x = cJSON_GetObjectItemCaseSensitive(body, SETTINGS[i].name);
        if (!x) continue;
        int v = cJSON_IsBool(x) ? cJSON_IsTrue(x) : x->valueint;
        if ((!cJSON_IsNumber(x) && !cJSON_IsBool(x)) || (cJSON_IsNumber(x) && x->valuedouble != (double)v) ||
            !setting_ok(&SETTINGS[i], v))
            return "a camera setting is out of range";
        if (strcmp(SETTINGS[i].group, group)) continue;
        int w = snprintf(out + n, len - n, "%s%s=%d", n ? "&" : "", SETTINGS[i].key, v);
        if (w < 0 || (size_t)w >= len - n) return "too many settings";
        n += (size_t)w;
    }
    return NULL;
}
