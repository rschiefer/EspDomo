#include "hub_group.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#define PREFIX "group_"

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

static void save(hub_group_t *g)
{
    if (!g->hooks.save) return;
    char *s = cJSON_PrintUnformatted(g->list);
    if (s) g->hooks.save(g->hooks.ctx, s);
    cJSON_free(s);
}

static bool type_ok(const char *t)
{
    return t && (!strcmp(t, "binary_sensor") || !strcmp(t, "switch") || !strcmp(t, "light") || !strcmp(t, "cover") ||
                 !strcmp(t, "presence"));
}

/* the definition for an id, its position in *pos */
static cJSON *find(const hub_group_t *g, const char *id, int *pos)
{
    int i = 0;
    cJSON *x;
    cJSON_ArrayForEach(x, g->list)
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

/* "group_g2_state" or "group_g2" -> the definition */
static cJSON *find_uid(const hub_group_t *g, const char *uid, bool entity, int *pos)
{
    if (strncmp(uid, PREFIX, strlen(PREFIX))) return NULL;
    char id[24];
    snprintf(id, sizeof(id), "%s", uid + strlen(PREFIX));
    char *us = strstr(id, "_state");
    if (entity) {
        if (!us || us[6]) return NULL;
        *us = 0;
    } else if (us) {
        return NULL;
    }
    return find(g, id, pos);
}

static void entity_id_of(const cJSON *def, char *out, size_t len)
{
    snprintf(out, len, PREFIX "%s_state", str_of(def, "id"));
}

/* checks and normalises a definition; NULL = ok */
static const char *check(const cJSON *d)
{
    if (!cJSON_IsObject(d)) return "expected an object";
    const char *name = str_of(d, "name"), *type = str_of(d, "type"), *mode = str_of(d, "mode");
    if (!name || !*name || strlen(name) >= HUB_NAME_LEN) return "name required (up to 47 characters)";
    if (!type_ok(type)) return "type must be binary_sensor, switch, light, cover or presence";
    if (mode && strcmp(mode, "any") && strcmp(mode, "all")) return "mode must be any or all";
    const char *dc = str_of(d, "device_class");
    if (dc && strlen(dc) > 31) return "device_class too long";
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(d, "members");
    int n = cJSON_GetArraySize(m);
    if (!cJSON_IsArray(m) || n < 1) return "a group needs members";
    if (n > HUB_GROUP_MAX_MEMBERS) return "too many members (16 at most)";
    const cJSON *x, *y;
    cJSON_ArrayForEach(x, m)
    {
        if (!cJSON_IsString(x) || !*x->valuestring || strlen(x->valuestring) >= HUB_ID_LEN) return "members are entity ids";
        if (!strncmp(x->valuestring, PREFIX, strlen(PREFIX))) return "a group can't hold another group";
        for (y = x->next; y; y = y->next)
            if (cJSON_IsString(y) && !strcmp(y->valuestring, x->valuestring)) return "a member is listed twice";
    }
    return NULL;
}

/* only the known keys */
static cJSON *clean(const cJSON *d, const char *id)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddStringToObject(o, "name", str_of(d, "name"));
    cJSON_AddStringToObject(o, "type", str_of(d, "type"));
    cJSON_AddStringToObject(o, "mode", str_of(d, "mode") ? str_of(d, "mode") : "any");
    const char *dc = str_of(d, "device_class");
    if (dc && *dc) cJSON_AddStringToObject(o, "device_class", dc);
    cJSON_AddItemToObject(o, "members", cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(d, "members"), true));
    return o;
}

static int id_number(const char *id)
{
    return id && id[0] == 'g' ? atoi(id + 1) : 0;
}

/* ---- state ---- */

/* the group's state from its members' */
static void compute(hub_group_t *g, const cJSON *def, char *out, size_t len, cJSON *attrs)
{
    const char *type = str_of(def, "type");
    bool all = !strcmp(str_of(def, "mode") ? str_of(def, "mode") : "any", "all");
    bool cover = !strcmp(type, "cover"), presence = !strcmp(type, "presence");
    int on = 0, known = 0, total = 0;
    const cJSON *m;
    cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(def, "members"))
    {
        char st[48];
        total++;
        if (!g->hooks.state || !g->hooks.state(g->hooks.ctx, m->valuestring, st, sizeof(st), NULL)) continue;
        if (!strcmp(st, "unavailable") || !strcmp(st, "unknown")) continue;
        known++;
        if (cover ? (!strcmp(st, "open") || !strcmp(st, "opening")) : presence ? !strcmp(st, "home") : !strcmp(st, "on")) on++;
    }
    const char *yes = cover ? "open" : presence ? "home" : "on", *no = cover ? "closed" : presence ? "not_home" : "off";
    if (!known) snprintf(out, len, "unavailable");
    else snprintf(out, len, "%s", (all ? on == known : on > 0) ? yes : no);
    if (attrs) {
        cJSON_AddItemToObject(attrs, "entity_id", cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(def, "members"), true));
        cJSON_AddNumberToObject(attrs, "members_on", on);
        cJSON_AddNumberToObject(attrs, "members_available", known);
        cJSON_AddNumberToObject(attrs, "members", total);
    }
}

void hub_group_on_state(hub_group_t *g, const char *entity_id)
{
    if (!entity_id || !strncmp(entity_id, PREFIX, strlen(PREFIX))) return;
    int i = 0;
    cJSON *d;
    cJSON_ArrayForEach(d, g->list)
    {
        bool member = false;
        const cJSON *m;
        cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(d, "members")) member |= !strcmp(m->valuestring, entity_id);
        if (member && i < HUB_GROUP_MAX) {
            char st[16];
            compute(g, d, st, sizeof(st), NULL);
            if (strcmp(st, g->last[i])) {
                snprintf(g->last[i], sizeof(g->last[i]), "%s", st);
                char eid[HUB_ID_LEN];
                entity_id_of(d, eid, sizeof(eid));
                if (g->hooks.changed) g->hooks.changed(g->hooks.ctx, eid);
            }
        }
        i++;
    }
}

/* ---- provider ---- */

static int p_count(void *ctx) { return cJSON_GetArraySize(((hub_group_t *)ctx)->list); }

static int p_device(void *ctx, int i, hub_device_t *dev, hub_entity_t *ents, int max)
{
    hub_group_t *g = ctx;
    const cJSON *d = cJSON_GetArrayItem(g->list, i);
    if (!d) return -1;
    memset(dev, 0, sizeof(*dev));
    snprintf(dev->id, sizeof(dev->id), PREFIX "%s", str_of(d, "id"));
    snprintf(dev->name, sizeof(dev->name), "%s", str_of(d, "name"));
    snprintf(dev->model, sizeof(dev->model), "Group");
    if (max < 1) return 0;
    hub_entity_t *e = &ents[0];
    memset(e, 0, sizeof(*e));
    entity_id_of(d, e->unique_id, sizeof(e->unique_id));
    snprintf(e->device_id, sizeof(e->device_id), "%s", dev->id);
    snprintf(e->name, sizeof(e->name), "%s", str_of(d, "name"));
    const char *type = str_of(d, "type");
    /* the domain must be a static string */
    e->domain = !strcmp(type, "binary_sensor") ? "binary_sensor" : !strcmp(type, "light") ? "light"
              : !strcmp(type, "cover") ? "cover" : !strcmp(type, "presence") ? "device_tracker" : "switch";
    /* device_class: the definition's string lives as long as the definition (until a change) */
    e->device_class = str_of(d, "device_class");
    if (!strcmp(type, "cover")) e->supported_features = HUB_COVER_OPEN | HUB_COVER_CLOSE | HUB_COVER_STOP;
    return 1;
}

static bool p_state(void *ctx, const char *uid, char *st, size_t len, cJSON *attrs)
{
    hub_group_t *g = ctx;
    const cJSON *d = find_uid(g, uid, true, NULL);
    if (!d) return false;
    compute(g, d, st, len, attrs);
    return true;
}

static hub_result_t p_service(void *ctx, const char *uid, const char *svc, const cJSON *data)
{
    hub_group_t *g = ctx;
    const cJSON *d = find_uid(g, uid, true, NULL);
    if (!d) return HUB_ERR_NOT_FOUND;
    const char *type = str_of(d, "type");
    const char *dot = strchr(svc, '.');
    const char *name = dot ? dot + 1 : svc;
    if (!strcmp(type, "binary_sensor") || !strcmp(type, "presence")) return HUB_ERR_NOT_SUPPORTED;
    char member_svc[48];
    if (!strcmp(type, "cover")) {
        if (strcmp(name, "open_cover") && strcmp(name, "close_cover") && strcmp(name, "stop_cover")) return HUB_ERR_NOT_SUPPORTED;
        snprintf(member_svc, sizeof(member_svc), "cover.%s", name);
    } else {
        if (strcmp(name, "turn_on") && strcmp(name, "turn_off") && strcmp(name, "toggle")) return HUB_ERR_NOT_SUPPORTED;
        if (!strcmp(name, "toggle")) {
            /* the group decides, so the members end up alike */
            char st[16];
            compute(g, d, st, sizeof(st), NULL);
            name = !strcmp(st, "on") ? "turn_off" : "turn_on";
        }
        snprintf(member_svc, sizeof(member_svc), "%s.%s", !strcmp(type, "light") ? "light" : "homeassistant", name);
    }
    /* the members get the service data without our entity_id */
    cJSON *md = data ? cJSON_Duplicate(data, true) : cJSON_CreateObject();
    cJSON_DeleteItemFromObjectCaseSensitive(md, "entity_id");
    hub_result_t res = HUB_ERR_NOT_FOUND;
    bool any_ok = false;
    const cJSON *m;
    cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(d, "members"))
    {
        hub_result_t r = g->hooks.call ? g->hooks.call(g->hooks.ctx, m->valuestring, member_svc, md) : HUB_ERR_NOT_FOUND;
        if (r == HUB_OK) any_ok = true;
        else res = r;
    }
    cJSON_Delete(md);
    return any_ok ? HUB_OK : res;
}

/* ---- list ---- */

void hub_group_init(hub_group_t *g, const hub_group_hooks_t *hooks)
{
    memset(g, 0, sizeof(*g));
    g->list = cJSON_CreateArray();
    if (hooks) g->hooks = *hooks;
    g->next_id = 1;
    g->provider = (hub_provider_t){.prefix = PREFIX, .device_count = p_count, .device = p_device,
                                   .state = p_state, .service = p_service, .ctx = g};
}

void hub_group_free(hub_group_t *g)
{
    cJSON_Delete(g->list);
    g->list = NULL;
}

bool hub_group_load_json(hub_group_t *g, const cJSON *arr)
{
    if (!cJSON_IsArray(arr)) return false;
    cJSON *n = cJSON_CreateArray();
    int next = 1;
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const char *id = str_of(x, "id");
        int num = id_number(id);
        if (num <= 0 || check(x) || cJSON_GetArraySize(n) >= HUB_GROUP_MAX) continue;
        bool dup = false;
        const cJSON *y;
        cJSON_ArrayForEach(y, n) dup |= !strcmp(str_of(y, "id"), id);
        if (dup) continue;
        cJSON_AddItemToArray(n, clean(x, id));
        if (num >= next) next = num + 1;
    }
    cJSON_Delete(g->list);
    g->list = n;
    g->next_id = next;
    memset(g->last, 0, sizeof(g->last));
    return true;
}

bool hub_group_load(hub_group_t *g, const char *json)
{
    cJSON *a = cJSON_Parse(json);
    bool ok = hub_group_load_json(g, a);
    cJSON_Delete(a);
    return ok;
}

char *hub_group_export(const hub_group_t *g) { return cJSON_PrintUnformatted(g->list); }
const cJSON *hub_group_list(const hub_group_t *g) { return g->list; }

const char *hub_group_put(hub_group_t *g, const cJSON *def, char *id_out, size_t id_len)
{
    const char *why = check(def);
    if (why) return why;
    const char *id = str_of(def, "id");
    int pos = -1;
    if (id && !find(g, id, &pos)) return "no such group";
    char nid[16];
    if (!id) {
        if (cJSON_GetArraySize(g->list) >= HUB_GROUP_MAX) return "too many groups";
        snprintf(nid, sizeof(nid), "g%d", g->next_id++);
        id = nid;
    } else {
        snprintf(nid, sizeof(nid), "%s", id);
        id = nid;
    }
    cJSON *c = clean(def, id);
    if (pos >= 0) {
        cJSON_ReplaceItemInArray(g->list, pos, c);
        if (pos < HUB_GROUP_MAX) g->last[pos][0] = 0;
    } else {
        cJSON_AddItemToArray(g->list, c);
    }
    save(g);
    if (id_out) snprintf(id_out, id_len, "%s", id);
    return NULL;
}

bool hub_group_delete(hub_group_t *g, const char *id)
{
    int pos;
    if (!find(g, id, &pos)) return false;
    cJSON_DeleteItemFromArray(g->list, pos);
    if (pos < HUB_GROUP_MAX)
        memmove(g->last[pos], g->last[pos + 1], sizeof(g->last[0]) * (size_t)(HUB_GROUP_MAX - pos - 1));
    g->last[HUB_GROUP_MAX - 1][0] = 0;
    save(g);
    return true;
}

cJSON *hub_group_status_json(hub_group_t *g)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(o, "groups");
    const cJSON *d;
    cJSON_ArrayForEach(d, g->list)
    {
        cJSON *x = cJSON_Duplicate(d, true);
        char eid[HUB_ID_LEN], st[16];
        entity_id_of(d, eid, sizeof(eid));
        compute(g, d, st, sizeof(st), NULL);
        cJSON_AddStringToObject(x, "entity_id", eid);
        cJSON_AddStringToObject(x, "state", st);
        cJSON_AddItemToArray(arr, x);
    }
    return o;
}
