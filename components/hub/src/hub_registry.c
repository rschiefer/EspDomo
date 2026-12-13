/* User settings for devices / entities / areas. See hub_registry.h. */
#include "hub_registry.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"

static cJSON *new_root(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "v", 1);
    cJSON_AddArrayToObject(o, "areas");
    cJSON_AddObjectToObject(o, "devices");
    cJSON_AddObjectToObject(o, "entities");
    return o;
}

static void save(hub_registry_t *r)
{
    if (!r->save) return;
    char *s = cJSON_PrintUnformatted(r->root);
    if (s) r->save(r->ctx, s);
    free(s);
}

void hub_registry_init(hub_registry_t *r, void (*savefn)(void *ctx, const char *json), void *ctx)
{
    r->root = new_root();
    r->save = savefn;
    r->ctx = ctx;
}

void hub_registry_free(hub_registry_t *r)
{
    cJSON_Delete(r->root);
    r->root = NULL;
}

const cJSON *hub_registry_root(const hub_registry_t *r) { return r->root; }

static bool text_ok(const cJSON *x, size_t max)
{
    return cJSON_IsString(x) && strlen(x->valuestring) < max;
}

/* checks a whole registry and copies only what is well-formed */
bool hub_registry_load_json(hub_registry_t *r, const cJSON *in)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(in, "v");
    if (!cJSON_IsObject(in) || !cJSON_IsNumber(v) || v->valueint != 1) return false;
    cJSON *root = new_root();
    cJSON *areas = cJSON_GetObjectItem(root, "areas");
    const cJSON *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(in, "areas"))
    {
        if (text_ok(x, HUB_AREA_LEN) && x->valuestring[0] && cJSON_GetArraySize(areas) < HUB_MAX_AREAS) {
            cJSON_AddItemToArray(areas, cJSON_CreateString(x->valuestring));
        }
    }
    int n = 0;
    static const char *const keys[] = {"devices", "entities"};
    for (int k = 0; k < 2; k++) {
        cJSON *dst = cJSON_GetObjectItem(root, keys[k]);
        cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(in, keys[k]))
        {
            if (!cJSON_IsObject(x) || !x->string || strlen(x->string) >= HUB_ID_LEN || n >= HUB_MAX_OVERRIDES) continue;
            cJSON *o = cJSON_CreateObject();
            static const struct {
                const char *key;
                size_t max;
            } F[] = {{"device", HUB_ID_LEN}, {"name", HUB_NAME_LEN}, {"area", HUB_AREA_LEN}, {"device_class", 24}};
            for (size_t f = 0; f < sizeof(F) / sizeof(F[0]); f++) {
                const cJSON *s = cJSON_GetObjectItemCaseSensitive(x, F[f].key);
                if (text_ok(s, F[f].max) && s->valuestring[0]) cJSON_AddStringToObject(o, F[f].key, s->valuestring);
            }
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(x, "hidden"))) cJSON_AddTrueToObject(o, "hidden");
            if (k == 1 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(x, "favorite"))) cJSON_AddTrueToObject(o, "favorite");
            if (o->child) {
                cJSON_AddItemToObject(dst, x->string, o);
                n++;
            } else {
                cJSON_Delete(o);
            }
        }
    }
    cJSON_Delete(r->root);
    r->root = root;
    return true;
}

bool hub_registry_load(hub_registry_t *r, const char *json)
{
    cJSON *in = json ? cJSON_Parse(json) : NULL;
    bool ok = in && hub_registry_load_json(r, in);
    cJSON_Delete(in);
    return ok;
}

char *hub_registry_export(const hub_registry_t *r) { return cJSON_PrintUnformatted(r->root); }

const cJSON *hub_registry_device(const hub_registry_t *r, const char *id)
{
    return cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItem(r->root, "devices"), id);
}

const cJSON *hub_registry_entity(const hub_registry_t *r, const char *id)
{
    return cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItem(r->root, "entities"), id);
}

/* ---- areas ---- */

int hub_registry_area_count(const hub_registry_t *r) { return cJSON_GetArraySize(cJSON_GetObjectItem(r->root, "areas")); }

const char *hub_registry_area(const hub_registry_t *r, int i)
{
    const cJSON *x = cJSON_GetArrayItem(cJSON_GetObjectItem(r->root, "areas"), i);
    return x ? x->valuestring : NULL;
}

static int area_index(const hub_registry_t *r, const char *name)
{
    int n = hub_registry_area_count(r);
    for (int i = 0; i < n; i++) {
        if (!strcasecmp(hub_registry_area(r, i), name)) return i;
    }
    return -1;
}

bool hub_registry_has_area(const hub_registry_t *r, const char *name) { return name && area_index(r, name) >= 0; }

static bool area_name_ok(const char *name)
{
    if (!name) return false;
    size_t l = strlen(name);
    if (!l || l >= HUB_AREA_LEN || name[0] == ' ' || name[l - 1] == ' ') return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        if (*p < 0x20) return false;
    }
    return true;
}

static hub_result_t add_area(hub_registry_t *r, const char *name)
{
    if (!area_name_ok(name)) return HUB_ERR_INVALID;
    if (area_index(r, name) >= 0) return HUB_OK;
    if (hub_registry_area_count(r) >= HUB_MAX_AREAS) return HUB_ERR_BUSY;
    cJSON_AddItemToArray(cJSON_GetObjectItem(r->root, "areas"), cJSON_CreateString(name));
    return HUB_OK;
}

hub_result_t hub_registry_order_areas(hub_registry_t *r, const cJSON *names)
{
    if (!cJSON_IsArray(names)) return HUB_ERR_INVALID;
    const cJSON *x;
    cJSON_ArrayForEach(x, names) if (!cJSON_IsString(x)) return HUB_ERR_INVALID;
    cJSON *old = cJSON_GetObjectItem(r->root, "areas");
    cJSON *n = cJSON_CreateArray();
    /* the given ones first, in that order (known areas only, once each), then the rest as they were */
    cJSON_ArrayForEach(x, names)
    {
        int i = area_index(r, x->valuestring);
        if (i < 0) continue;
        const char *a = hub_registry_area(r, i);
        bool dup = false;
        const cJSON *y;
        cJSON_ArrayForEach(y, n) dup |= !strcasecmp(y->valuestring, a);
        if (!dup) cJSON_AddItemToArray(n, cJSON_CreateString(a));
    }
    cJSON_ArrayForEach(x, old)
    {
        bool dup = false;
        const cJSON *y;
        cJSON_ArrayForEach(y, n) dup |= !strcasecmp(y->valuestring, x->valuestring);
        if (!dup) cJSON_AddItemToArray(n, cJSON_CreateString(x->valuestring));
    }
    cJSON_ReplaceItemInObjectCaseSensitive(r->root, "areas", n);
    save(r);
    return HUB_OK;
}

bool hub_registry_entity_favorite(const hub_registry_t *r, const hub_entity_t *e)
{
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(hub_registry_entity(r, e->unique_id), "favorite"));
}

hub_result_t hub_registry_add_area(hub_registry_t *r, const char *name)
{
    if (!area_name_ok(name)) return HUB_ERR_INVALID;
    if (area_index(r, name) >= 0) return HUB_OK;
    hub_result_t res = add_area(r, name);
    if (res == HUB_OK) save(r);
    return res;
}

/* set every "area" that equals from (case-insensitively) to `to` (NULL = remove it) */
static void retarget(hub_registry_t *r, const char *from, const char *to)
{
    static const char *const keys[] = {"devices", "entities"};
    for (int k = 0; k < 2; k++) {
        cJSON *map = cJSON_GetObjectItem(r->root, keys[k]);
        cJSON *x = map ? map->child : NULL;
        while (x) {
            cJSON *next = x->next;
            const cJSON *a = cJSON_GetObjectItemCaseSensitive(x, "area");
            if (cJSON_IsString(a) && !strcasecmp(a->valuestring, from)) {
                if (to) {
                    cJSON_ReplaceItemInObjectCaseSensitive(x, "area", cJSON_CreateString(to));
                } else {
                    cJSON_DeleteItemFromObjectCaseSensitive(x, "area");
                    /* nothing left but the device link: no settings any more */
                    bool empty = !x->child || (!x->child->next && !strcmp(x->child->string, "device"));
                    if (empty) cJSON_Delete(cJSON_DetachItemViaPointer(map, x));
                }
            }
            x = next;
        }
    }
}

hub_result_t hub_registry_rename_area(hub_registry_t *r, const char *from, const char *to)
{
    if (!from || !area_name_ok(to)) return HUB_ERR_INVALID;
    int i = area_index(r, from);
    if (i < 0) return HUB_ERR_NOT_FOUND;
    int j = area_index(r, to);
    cJSON *areas = cJSON_GetObjectItem(r->root, "areas");
    if (j >= 0 && j != i) {
        cJSON_DeleteItemFromArray(areas, i); /* merging into an existing area */
    } else {
        cJSON_ReplaceItemInArray(areas, i, cJSON_CreateString(to));
    }
    retarget(r, from, to);
    save(r);
    return HUB_OK;
}

hub_result_t hub_registry_delete_area(hub_registry_t *r, const char *name)
{
    int i = name ? area_index(r, name) : -1;
    if (i < 0) return HUB_ERR_NOT_FOUND;
    char copy[HUB_AREA_LEN];
    strncpy(copy, hub_registry_area(r, i), sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = 0;
    cJSON_DeleteItemFromArray(cJSON_GetObjectItem(r->root, "areas"), i);
    retarget(r, copy, NULL);
    save(r);
    return HUB_OK;
}

/* ---- device / entity settings ---- */

static int override_count(const hub_registry_t *r)
{
    return cJSON_GetArraySize(cJSON_GetObjectItem(r->root, "devices")) +
           cJSON_GetArraySize(cJSON_GetObjectItem(r->root, "entities"));
}

/* fields: the keys allowed and their max lengths ("hidden" is a bool) */
static hub_result_t update(hub_registry_t *r, const char *map_key, const char *id, const char *device_id,
                           const cJSON *patch, bool entity)
{
    if (!id || !*id || strlen(id) >= HUB_ID_LEN || !cJSON_IsObject(patch)) return HUB_ERR_INVALID;
    static const struct {
        const char *key;
        size_t max;
        bool entity_only;
    } F[] = {{"name", HUB_NAME_LEN, false}, {"area", HUB_AREA_LEN, false}, {"device_class", 24, true}};
    /* check everything first: a bad field changes nothing */
    bool any = false;
    for (const cJSON *x = patch->child; x; x = x->next) {
        bool known = false;
        for (size_t f = 0; f < sizeof(F) / sizeof(F[0]); f++) {
            if (strcmp(x->string, F[f].key) || (F[f].entity_only && !entity)) continue;
            known = true;
            if (!cJSON_IsNull(x) && !text_ok(x, F[f].max)) return HUB_ERR_INVALID;
            if (!strcmp(x->string, "area") && cJSON_IsString(x) && x->valuestring[0] && !area_name_ok(x->valuestring)) {
                return HUB_ERR_INVALID;
            }
            if (!strcmp(x->string, "device_class") && cJSON_IsString(x)) {
                for (const char *p = x->valuestring; *p; p++) {
                    if (!((*p >= 'a' && *p <= 'z') || *p == '_')) return HUB_ERR_INVALID;
                }
            }
        }
        if (entity && (!strcmp(x->string, "hidden") || !strcmp(x->string, "favorite"))) {
            if (!cJSON_IsBool(x) && !cJSON_IsNull(x)) return HUB_ERR_INVALID;
            known = true;
        }
        if (!strcmp(x->string, "entity_id") || !strcmp(x->string, "device_id")) known = true; /* echoed back: ignore */
        if (!known) return HUB_ERR_INVALID;
        any = true;
    }
    if (!any) return HUB_OK;
    cJSON *map = cJSON_GetObjectItem(r->root, map_key);
    cJSON *o = cJSON_GetObjectItemCaseSensitive(map, id);
    bool fresh = !o;
    if (fresh) {
        if (override_count(r) >= HUB_MAX_OVERRIDES) return HUB_ERR_BUSY;
        o = cJSON_CreateObject();
    }
    const cJSON *area = cJSON_GetObjectItemCaseSensitive(patch, "area");
    if (cJSON_IsString(area) && area->valuestring[0] && add_area(r, area->valuestring) != HUB_OK) {
        if (fresh) cJSON_Delete(o);
        return HUB_ERR_BUSY; /* too many areas */
    }
    for (const cJSON *x = patch->child; x; x = x->next) {
        if (!strcmp(x->string, "entity_id") || !strcmp(x->string, "device_id")) continue;
        cJSON_DeleteItemFromObjectCaseSensitive(o, x->string);
        if (cJSON_IsTrue(x)) {
            cJSON_AddTrueToObject(o, x->string);
        } else if (cJSON_IsString(x) && x->valuestring[0]) {
            const char *val = x->valuestring;
            if (!strcmp(x->string, "area")) val = hub_registry_area(r, area_index(r, val)); /* the area's own spelling */
            cJSON_AddStringToObject(o, x->string, val);
        }
    }
    cJSON_DeleteItemFromObjectCaseSensitive(o, "device");
    bool settings = o->child != NULL;
    if (settings && device_id && *device_id && strlen(device_id) < HUB_ID_LEN) {
        cJSON_AddStringToObject(o, "device", device_id);
    }
    if (fresh) {
        if (settings) cJSON_AddItemToObject(map, id, o);
        else cJSON_Delete(o);
    } else if (!settings) {
        cJSON_DeleteItemFromObjectCaseSensitive(map, id); /* everything back to the provider's */
    }
    save(r);
    return HUB_OK;
}

hub_result_t hub_registry_update_device(hub_registry_t *r, const char *device_id, const cJSON *patch)
{
    return update(r, "devices", device_id, NULL, patch, false);
}

hub_result_t hub_registry_update_entity(hub_registry_t *r, const char *entity_id, const char *device_id,
                                        const cJSON *patch)
{
    return update(r, "entities", entity_id, device_id, patch, true);
}

void hub_registry_forget_device(hub_registry_t *r, const char *device_id)
{
    if (!device_id) return;
    bool changed = false;
    cJSON *devs = cJSON_GetObjectItem(r->root, "devices");
    if (cJSON_GetObjectItemCaseSensitive(devs, device_id)) {
        cJSON_DeleteItemFromObjectCaseSensitive(devs, device_id);
        changed = true;
    }
    cJSON *ents = cJSON_GetObjectItem(r->root, "entities");
    cJSON *x = ents ? ents->child : NULL;
    while (x) {
        cJSON *next = x->next;
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(x, "device");
        if (cJSON_IsString(d) && !strcmp(d->valuestring, device_id)) {
            cJSON_Delete(cJSON_DetachItemViaPointer(ents, x));
            changed = true;
        }
        x = next;
    }
    if (changed) save(r);
}

/* ---- effective values ---- */

static const char *field(const cJSON *o, const char *key)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

const char *hub_registry_device_name(const hub_registry_t *r, const hub_device_t *d)
{
    const char *s = field(hub_registry_device(r, d->id), "name");
    return s ? s : d->name;
}

const char *hub_registry_device_area(const hub_registry_t *r, const hub_device_t *d)
{
    const char *s = field(hub_registry_device(r, d->id), "area");
    if (s) return s;
    if (!d->area[0]) return NULL;
    int i = area_index(r, d->area); /* the provider's suggestion, spelled as the area is */
    return i >= 0 ? hub_registry_area(r, i) : d->area;
}

const char *hub_registry_entity_name(const hub_registry_t *r, const hub_entity_t *e)
{
    const char *s = field(hub_registry_entity(r, e->unique_id), "name");
    return s ? s : e->name;
}

const char *hub_registry_entity_class(const hub_registry_t *r, const hub_entity_t *e)
{
    const char *s = field(hub_registry_entity(r, e->unique_id), "device_class");
    return s ? s : e->device_class;
}

const char *hub_registry_entity_area(const hub_registry_t *r, const hub_entity_t *e, const hub_device_t *d)
{
    const char *s = field(hub_registry_entity(r, e->unique_id), "area");
    return s ? s : d ? hub_registry_device_area(r, d) : NULL;
}

bool hub_registry_entity_hidden(const hub_registry_t *r, const hub_entity_t *e)
{
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(hub_registry_entity(r, e->unique_id), "hidden"));
}
