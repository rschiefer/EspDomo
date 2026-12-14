#include "hub_scene.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"

#define PREFIX "scene_"

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}
static const cJSON *num_item(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(x) ? x : NULL;
}

static void save(hub_scene_t *s)
{
    if (!s->hooks.save) return;
    char *j = cJSON_PrintUnformatted(s->list);
    if (j) s->hooks.save(s->hooks.ctx, j);
    cJSON_free(j);
}

static cJSON *find(const hub_scene_t *s, const char *id, int *pos)
{
    int i = 0;
    cJSON *x;
    cJSON_ArrayForEach(x, s->list)
    {
        const char *xid = str_of(x, "id");
        if (xid && id && !strcmp(xid, id)) {
            if (pos) *pos = i;
            return x;
        }
        i++;
    }
    return NULL;
}

/* "scene_s2_state" -> "s2" */
static bool id_of_uid(const char *uid, char *id, size_t len)
{
    if (!uid || strncmp(uid, PREFIX, strlen(PREFIX))) return false;
    snprintf(id, len, "%s", uid + strlen(PREFIX));
    char *us = strstr(id, "_state");
    if (!us || us[6]) return false;
    *us = 0;
    return true;
}

static void entity_id_of(const cJSON *def, char *out, size_t len)
{
    snprintf(out, len, PREFIX "%s_state", str_of(def, "id"));
}

static const char *const DOMAINS[] = {"light", "switch", "siren", "input_boolean", "fan", "cover",
                                      "climate", "input_select", "select", "number", "lock"};

static const char *domain_static(const char *d)
{
    for (size_t i = 0; d && i < sizeof(DOMAINS) / sizeof(DOMAINS[0]); i++)
        if (!strcmp(DOMAINS[i], d)) return DOMAINS[i];
    return NULL;
}

static bool on_off(const char *st) { return st && (!strcmp(st, "on") || !strcmp(st, "off")); }

/* one entry; NULL = ok */
static const char *check_entry(const cJSON *e)
{
    if (!cJSON_IsObject(e)) return "entities are objects";
    const char *id = str_of(e, "entity_id"), *dom = domain_static(str_of(e, "domain")), *st = str_of(e, "state");
    if (!id || !*id || strlen(id) >= HUB_ID_LEN) return "an entry needs an entity_id";
    if (!strncmp(id, PREFIX, strlen(PREFIX))) return "a scene can't hold another scene";
    if (!dom) return "an entry's domain must be one a scene can set (light, switch, cover, climate, ...)";
    if (!st || !*st || strlen(st) > 31) return "an entry needs the state to set";
    if (!strcmp(dom, "light") || !strcmp(dom, "switch") || !strcmp(dom, "siren") || !strcmp(dom, "input_boolean") ||
        !strcmp(dom, "fan")) {
        if (!on_off(st)) return "the state is on or off";
    } else if (!strcmp(dom, "cover")) {
        if (strcmp(st, "open") && strcmp(st, "closed")) return "a cover's state is open or closed";
    } else if (!strcmp(dom, "lock")) {
        if (strcmp(st, "locked") && strcmp(st, "unlocked")) return "a lock's state is locked or unlocked";
    } else if (!strcmp(dom, "number")) {
        char *end;
        strtod(st, &end);
        if (*end) return "a number's state is a number";
    }
    const cJSON *b = num_item(e, "brightness"), *p = num_item(e, "position"), *f = num_item(e, "percentage"),
                *k = num_item(e, "color_temp_kelvin");
    if (b && (b->valuedouble < 0 || b->valuedouble > 255)) return "brightness is 0..255";
    if (p && (p->valuedouble < 0 || p->valuedouble > 100)) return "position is 0..100";
    if (f && (f->valuedouble < 0 || f->valuedouble > 100)) return "percentage is 0..100";
    if (k && (k->valuedouble < 1000 || k->valuedouble > 12000)) return "color_temp_kelvin is 1000..12000";
    return NULL;
}

static const char *check(const cJSON *d)
{
    if (!cJSON_IsObject(d)) return "expected an object";
    const char *name = str_of(d, "name");
    if (!name || !*name || strlen(name) >= HUB_NAME_LEN) return "name required (up to 47 characters)";
    const cJSON *ents = cJSON_GetObjectItemCaseSensitive(d, "entities"), *x, *y;
    int n = cJSON_GetArraySize(ents);
    if (!cJSON_IsArray(ents) || n < 1) return "a scene needs entities";
    if (n > HUB_SCENE_MAX_ENTITIES) return "too many entities (32 at most)";
    cJSON_ArrayForEach(x, ents)
    {
        const char *why = check_entry(x);
        if (why) return why;
        for (y = x->next; y; y = y->next)
            if (!strcmp(str_of(y, "entity_id") ? str_of(y, "entity_id") : "", str_of(x, "entity_id"))) return "an entity is listed twice";
    }
    return NULL;
}

static cJSON *clean(const cJSON *d, const char *id)
{
    static const char *const NUMS[] = {"brightness", "color_temp_kelvin", "position", "percentage", "temperature"};
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddStringToObject(o, "name", str_of(d, "name"));
    cJSON *arr = cJSON_AddArrayToObject(o, "entities");
    const cJSON *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(d, "entities"))
    {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "entity_id", str_of(x, "entity_id"));
        cJSON_AddStringToObject(e, "domain", str_of(x, "domain"));
        cJSON_AddStringToObject(e, "state", str_of(x, "state"));
        for (size_t i = 0; i < sizeof(NUMS) / sizeof(NUMS[0]); i++) {
            const cJSON *v = num_item(x, NUMS[i]);
            if (v) cJSON_AddNumberToObject(e, NUMS[i], v->valuedouble);
        }
        cJSON_AddItemToArray(arr, e);
    }
    return o;
}

static int id_number(const char *id) { return id && id[0] == 's' ? atoi(id + 1) : 0; }

/* ---- turning a scene on ---- */

static hub_result_t call(hub_scene_t *s, const char *id, const char *svc, cJSON *data)
{
    hub_result_t r = s->hooks.call ? s->hooks.call(s->hooks.ctx, id, svc, data) : HUB_ERR_NOT_FOUND;
    cJSON_Delete(data);
    return r;
}

static hub_result_t apply(hub_scene_t *s, const cJSON *e)
{
    const char *id = str_of(e, "entity_id"), *dom = str_of(e, "domain"), *st = str_of(e, "state");
    const cJSON *b = num_item(e, "brightness"), *k = num_item(e, "color_temp_kelvin"), *p = num_item(e, "position"),
                *f = num_item(e, "percentage"), *t = num_item(e, "temperature");
    char svc[48];
    cJSON *data;
    if (!strcmp(dom, "light")) {
        if (!strcmp(st, "off")) return call(s, id, "light.turn_off", NULL);
        data = cJSON_CreateObject();
        if (b) cJSON_AddNumberToObject(data, "brightness", b->valuedouble);
        if (k) cJSON_AddNumberToObject(data, "color_temp_kelvin", k->valuedouble);
        return call(s, id, "light.turn_on", data);
    }
    if (!strcmp(dom, "fan") && f && !strcmp(st, "on")) {
        data = cJSON_CreateObject();
        cJSON_AddNumberToObject(data, "percentage", f->valuedouble);
        return call(s, id, "fan.set_percentage", data);
    }
    if (on_off(st)) {
        snprintf(svc, sizeof(svc), "%s.%s", dom, !strcmp(st, "on") ? "turn_on" : "turn_off");
        return call(s, id, svc, NULL);
    }
    if (!strcmp(dom, "cover")) {
        if (p) {
            data = cJSON_CreateObject();
            cJSON_AddNumberToObject(data, "position", p->valuedouble);
            return call(s, id, "cover.set_cover_position", data);
        }
        return call(s, id, !strcmp(st, "open") ? "cover.open_cover" : "cover.close_cover", NULL);
    }
    if (!strcmp(dom, "climate")) {
        data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "hvac_mode", st);
        hub_result_t r = call(s, id, "climate.set_hvac_mode", data);
        if (t && r == HUB_OK && strcmp(st, "off")) {
            data = cJSON_CreateObject();
            cJSON_AddNumberToObject(data, "temperature", t->valuedouble);
            r = call(s, id, "climate.set_temperature", data);
        }
        return r;
    }
    if (!strcmp(dom, "input_select") || !strcmp(dom, "select")) {
        data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "option", st);
        return call(s, id, !strcmp(dom, "select") ? "select.select_option" : "input_select.select_option", data);
    }
    if (!strcmp(dom, "number")) {
        data = cJSON_CreateObject();
        cJSON_AddNumberToObject(data, "value", strtod(st, NULL));
        return call(s, id, "number.set_value", data);
    }
    if (!strcmp(dom, "lock")) return call(s, id, !strcmp(st, "locked") ? "lock.lock" : "lock.unlock", NULL);
    return HUB_ERR_NOT_SUPPORTED;
}

hub_result_t hub_scene_activate(hub_scene_t *s, const char *id, int *failed)
{
    int pos;
    const cJSON *d = find(s, id, &pos);
    if (failed) *failed = 0;
    if (!d) return HUB_ERR_NOT_FOUND;
    int bad = 0, n = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(d, "entities"))
    {
        n++;
        if (apply(s, e) != HUB_OK) bad++;
    }
    if (failed) *failed = bad;
    if (pos < HUB_SCENE_MAX) {
        int64_t now = s->hooks.now ? s->hooks.now(s->hooks.ctx) : 0;
        s->last[pos] = now > 0 ? now : 1;
    }
    char eid[HUB_ID_LEN];
    entity_id_of(d, eid, sizeof(eid));
    if (s->hooks.changed) s->hooks.changed(s->hooks.ctx, eid);
    /* the scene is on when some of it was set; none at all is the first entry's error */
    return bad < n ? HUB_OK : HUB_ERR_BUSY;
}

/* ---- provider ---- */

static int p_count(void *ctx) { return cJSON_GetArraySize(((hub_scene_t *)ctx)->list); }

static int p_device(void *ctx, int i, hub_device_t *dev, hub_entity_t *ents, int max)
{
    hub_scene_t *s = ctx;
    const cJSON *d = cJSON_GetArrayItem(s->list, i);
    if (!d) return -1;
    memset(dev, 0, sizeof(*dev));
    snprintf(dev->id, sizeof(dev->id), PREFIX "%s", str_of(d, "id"));
    snprintf(dev->name, sizeof(dev->name), "%s", str_of(d, "name"));
    snprintf(dev->model, sizeof(dev->model), "Scene");
    if (max < 1) return 0;
    hub_entity_t *e = &ents[0];
    memset(e, 0, sizeof(*e));
    entity_id_of(d, e->unique_id, sizeof(e->unique_id));
    snprintf(e->device_id, sizeof(e->device_id), "%s", dev->id);
    snprintf(e->name, sizeof(e->name), "%s", str_of(d, "name"));
    e->domain = "scene";
    return 1;
}

static void iso(int64_t t, char *out, size_t len)
{
    time_t tt = (time_t)t;
    struct tm tm;
    gmtime_r(&tt, &tm);
    strftime(out, len, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static bool p_state(void *ctx, const char *uid, char *st, size_t len, cJSON *attrs)
{
    hub_scene_t *s = ctx;
    char id[24];
    int pos;
    if (!id_of_uid(uid, id, sizeof(id))) return false;
    const cJSON *d = find(s, id, &pos);
    if (!d) return false;
    int64_t t = pos < HUB_SCENE_MAX ? s->last[pos] : 0;
    if (t > 1700000000) iso(t, st, len);
    else snprintf(st, len, "%s", t ? "activated" : "unknown");
    if (attrs) {
        cJSON *ids = cJSON_AddArrayToObject(attrs, "entity_id");
        const cJSON *e;
        cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(d, "entities"))
            cJSON_AddItemToArray(ids, cJSON_CreateString(str_of(e, "entity_id")));
    }
    return true;
}

static hub_result_t p_service(void *ctx, const char *uid, const char *svc, const cJSON *data)
{
    hub_scene_t *s = ctx;
    char id[24];
    if (!id_of_uid(uid, id, sizeof(id)) || !find(s, id, NULL)) return HUB_ERR_NOT_FOUND;
    if (strcmp(svc, "scene.turn_on") && strcmp(svc, "homeassistant.turn_on")) return HUB_ERR_NOT_SUPPORTED;
    return hub_scene_activate(s, id, NULL);
}

/* ---- list ---- */

void hub_scene_init(hub_scene_t *s, const hub_scene_hooks_t *hooks)
{
    memset(s, 0, sizeof(*s));
    s->list = cJSON_CreateArray();
    if (hooks) s->hooks = *hooks;
    s->next_id = 1;
    s->provider = (hub_provider_t){.prefix = PREFIX, .device_count = p_count, .device = p_device,
                                   .state = p_state, .service = p_service, .ctx = s};
}

void hub_scene_free(hub_scene_t *s)
{
    cJSON_Delete(s->list);
    s->list = NULL;
}

bool hub_scene_load_json(hub_scene_t *s, const cJSON *arr)
{
    if (!cJSON_IsArray(arr)) return false;
    cJSON *n = cJSON_CreateArray();
    int next = 1;
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const char *id = str_of(x, "id");
        int num = id_number(id);
        if (num <= 0 || strlen(id) > 8 || check(x) || cJSON_GetArraySize(n) >= HUB_SCENE_MAX) continue;
        bool dup = false;
        const cJSON *y;
        cJSON_ArrayForEach(y, n) dup |= !strcmp(str_of(y, "id"), id);
        if (dup) continue;
        cJSON_AddItemToArray(n, clean(x, id));
        if (num >= next) next = num + 1;
    }
    cJSON_Delete(s->list);
    s->list = n;
    s->next_id = next;
    memset(s->last, 0, sizeof(s->last));
    return true;
}

bool hub_scene_load(hub_scene_t *s, const char *json)
{
    cJSON *a = cJSON_Parse(json);
    bool ok = hub_scene_load_json(s, a);
    cJSON_Delete(a);
    return ok;
}

char *hub_scene_export(const hub_scene_t *s) { return cJSON_PrintUnformatted(s->list); }
const cJSON *hub_scene_list(const hub_scene_t *s) { return s->list; }

const char *hub_scene_put(hub_scene_t *s, const cJSON *def, char *id_out, size_t id_len)
{
    const char *why = check(def);
    if (why) return why;
    const char *id = str_of(def, "id");
    int pos = -1;
    if (id && !find(s, id, &pos)) return "no such scene";
    char nid[16];
    if (!id) {
        if (cJSON_GetArraySize(s->list) >= HUB_SCENE_MAX) return "too many scenes";
        snprintf(nid, sizeof(nid), "s%d", s->next_id++);
    } else {
        snprintf(nid, sizeof(nid), "%s", id);
    }
    cJSON *c = clean(def, nid);
    if (pos >= 0) cJSON_ReplaceItemInArray(s->list, pos, c);
    else cJSON_AddItemToArray(s->list, c);
    save(s);
    if (id_out) snprintf(id_out, id_len, "%s", nid);
    return NULL;
}

bool hub_scene_delete(hub_scene_t *s, const char *id)
{
    int pos;
    if (!find(s, id, &pos)) return false;
    cJSON_DeleteItemFromArray(s->list, pos);
    if (pos < HUB_SCENE_MAX) {
        memmove(&s->last[pos], &s->last[pos + 1], sizeof(s->last[0]) * (size_t)(HUB_SCENE_MAX - pos - 1));
        s->last[HUB_SCENE_MAX - 1] = 0;
    }
    save(s);
    return true;
}

cJSON *hub_scene_status_json(hub_scene_t *s)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(o, "scenes");
    const cJSON *d;
    int i = 0;
    cJSON_ArrayForEach(d, s->list)
    {
        cJSON *x = cJSON_Duplicate(d, true);
        char eid[HUB_ID_LEN];
        entity_id_of(d, eid, sizeof(eid));
        cJSON_AddStringToObject(x, "entity_id", eid);
        if (i < HUB_SCENE_MAX && s->last[i] > 1700000000) cJSON_AddNumberToObject(x, "last_activated", (double)s->last[i]);
        cJSON_AddItemToArray(arr, x);
        i++;
    }
    return o;
}
