#include "hub_helper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#define PREFIX "helper_"
#define MAX_DURATION (7 * 24 * 3600)
#define VALID_AFTER  1700000000 /* Unix seconds before this: the clock isn't set yet */

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}
static double num_of(const cJSON *o, const char *k, double def)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(x) ? x->valuedouble : def;
}
static void set_str(cJSON *o, const char *k, const char *v)
{
    cJSON_DeleteItemFromObjectCaseSensitive(o, k);
    cJSON_AddStringToObject(o, k, v);
}
static void set_num(cJSON *o, const char *k, double v)
{
    cJSON_DeleteItemFromObjectCaseSensitive(o, k);
    cJSON_AddNumberToObject(o, k, v);
}

static void save(hub_helper_t *h)
{
    if (!h->hooks.save) return;
    char *s = cJSON_PrintUnformatted(h->list);
    if (s) h->hooks.save(h->hooks.ctx, s);
    cJSON_free(s);
}

static cJSON *find(const hub_helper_t *h, const char *id, int *pos)
{
    int i = 0;
    cJSON *x;
    cJSON_ArrayForEach(x, h->list)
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

/* "helper_h2_state" -> the definition */
static cJSON *find_uid(const hub_helper_t *h, const char *uid)
{
    if (!uid || strncmp(uid, PREFIX, strlen(PREFIX))) return NULL;
    char id[24];
    snprintf(id, sizeof(id), "%s", uid + strlen(PREFIX));
    char *us = strstr(id, "_state");
    if (!us || us[6]) return NULL;
    *us = 0;
    return find(h, id, NULL);
}

static void entity_id_of(const cJSON *def, char *out, size_t len)
{
    snprintf(out, len, PREFIX "%s_state", str_of(def, "id"));
}

static bool option_ok(const cJSON *def, const char *o)
{
    const cJSON *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(def, "options")) if (o && !strcmp(x->valuestring, o)) return true;
    return false;
}

static const char *check(const cJSON *d)
{
    if (!cJSON_IsObject(d)) return "expected an object";
    const char *name = str_of(d, "name"), *type = str_of(d, "type");
    if (!name || !*name || strlen(name) >= HUB_NAME_LEN) return "name required (up to 47 characters)";
    if (!type || (strcmp(type, "input_boolean") && strcmp(type, "input_select") && strcmp(type, "timer")))
        return "type must be input_boolean, input_select or timer";
    if (!strcmp(type, "input_select")) {
        const cJSON *o = cJSON_GetObjectItemCaseSensitive(d, "options"), *x, *y;
        int n = cJSON_GetArraySize(o);
        if (!cJSON_IsArray(o) || n < 2 || n > HUB_HELPER_MAX_OPTIONS) return "a select needs 2 to 10 options";
        cJSON_ArrayForEach(x, o)
        {
            if (!cJSON_IsString(x) || !*x->valuestring || strlen(x->valuestring) > 31) return "options are names of up to 31 characters";
            if (!strcmp(x->valuestring, "unavailable") || !strcmp(x->valuestring, "unknown")) return "that option name is reserved";
            for (y = x->next; y; y = y->next)
                if (cJSON_IsString(y) && !strcmp(y->valuestring, x->valuestring)) return "an option is listed twice";
        }
    }
    if (!strcmp(type, "timer")) {
        double s = num_of(d, "duration_s", -1);
        if (s < 1 || s > MAX_DURATION || s != (int)s) return "a timer needs duration_s: whole seconds, 1 s to 7 days";
    }
    return NULL;
}

/* the known keys, with a state that fits (old: the previous definition, whose state is kept) */
static cJSON *clean(const cJSON *d, const char *id, const cJSON *old)
{
    cJSON *o = cJSON_CreateObject();
    const char *type = str_of(d, "type");
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddStringToObject(o, "name", str_of(d, "name"));
    cJSON_AddStringToObject(o, "type", type);
    const cJSON *src = old && !strcmp(str_of(old, "type"), type) ? old : NULL;
    const char *st = src ? str_of(src, "state") : NULL;
    if (!strcmp(type, "input_boolean")) {
        cJSON_AddStringToObject(o, "state", st && !strcmp(st, "on") ? "on" : "off");
    } else if (!strcmp(type, "input_select")) {
        cJSON_AddItemToObject(o, "options", cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(d, "options"), true));
        cJSON_AddStringToObject(o, "state", option_ok(o, st) ? st : cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(o, "options"), 0)->valuestring);
    } else {
        cJSON_AddNumberToObject(o, "duration_s", (int)num_of(d, "duration_s", 60));
        bool active = st && !strcmp(st, "active"), paused = st && !strcmp(st, "paused");
        cJSON_AddStringToObject(o, "state", active ? "active" : paused ? "paused" : "idle");
        if (active) cJSON_AddNumberToObject(o, "finishes_at", num_of(src, "finishes_at", 0));
        if (active || paused) cJSON_AddNumberToObject(o, "remaining_s", num_of(src, "remaining_s", 0));
    }
    return o;
}

static int id_number(const char *id) { return id && id[0] == 'h' ? atoi(id + 1) : 0; }

static void changed(hub_helper_t *h, const cJSON *d)
{
    char eid[HUB_ID_LEN];
    entity_id_of(d, eid, sizeof(eid));
    if (h->hooks.changed) h->hooks.changed(h->hooks.ctx, eid);
}

/* a timer goes idle; finished = it ran out (the event) rather than was cancelled */
static void timer_idle(hub_helper_t *h, cJSON *d, bool finished)
{
    set_str(d, "state", "idle");
    cJSON_DeleteItemFromObjectCaseSensitive(d, "finishes_at");
    cJSON_DeleteItemFromObjectCaseSensitive(d, "remaining_s");
    save(h);
    changed(h, d);
    if (finished && h->hooks.event) {
        char eid[HUB_ID_LEN];
        entity_id_of(d, eid, sizeof(eid));
        h->hooks.event(h->hooks.ctx, eid, "finished");
    }
}

/* ---- provider ---- */

static int p_count(void *ctx) { return cJSON_GetArraySize(((hub_helper_t *)ctx)->list); }

static int p_device(void *ctx, int i, hub_device_t *dev, hub_entity_t *ents, int max)
{
    hub_helper_t *h = ctx;
    const cJSON *d = cJSON_GetArrayItem(h->list, i);
    if (!d) return -1;
    memset(dev, 0, sizeof(*dev));
    snprintf(dev->id, sizeof(dev->id), PREFIX "%s", str_of(d, "id"));
    snprintf(dev->name, sizeof(dev->name), "%s", str_of(d, "name"));
    snprintf(dev->model, sizeof(dev->model), "Helper");
    if (max < 1) return 0;
    hub_entity_t *e = &ents[0];
    memset(e, 0, sizeof(*e));
    entity_id_of(d, e->unique_id, sizeof(e->unique_id));
    snprintf(e->device_id, sizeof(e->device_id), "%s", dev->id);
    snprintf(e->name, sizeof(e->name), "%s", str_of(d, "name"));
    const char *type = str_of(d, "type");
    e->domain = !strcmp(type, "input_boolean") ? "input_boolean" : !strcmp(type, "input_select") ? "input_select" : "timer";
    return 1;
}

static int remaining(const hub_helper_t *h, const cJSON *d)
{
    const char *st = str_of(d, "state");
    if (!strcmp(st, "active")) {
        int64_t r = (int64_t)num_of(d, "finishes_at", 0) - h->now;
        return r < 0 ? 0 : (int)r;
    }
    if (!strcmp(st, "paused")) return (int)num_of(d, "remaining_s", 0);
    return 0;
}

static bool p_state(void *ctx, const char *uid, char *st, size_t len, cJSON *attrs)
{
    hub_helper_t *h = ctx;
    const cJSON *d = find_uid(h, uid);
    if (!d) return false;
    snprintf(st, len, "%s", str_of(d, "state"));
    if (attrs) {
        const char *type = str_of(d, "type");
        if (!strcmp(type, "input_select")) {
            cJSON_AddItemToObject(attrs, "options", cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(d, "options"), true));
        } else if (!strcmp(type, "timer")) {
            cJSON_AddNumberToObject(attrs, "duration", num_of(d, "duration_s", 0));
            cJSON_AddNumberToObject(attrs, "remaining", remaining(h, d));
            if (!strcmp(str_of(d, "state"), "active")) cJSON_AddNumberToObject(attrs, "finishes_at", num_of(d, "finishes_at", 0));
            cJSON *ev = cJSON_AddArrayToObject(attrs, "event_types"); /* for an automation's event trigger */
            cJSON_AddItemToArray(ev, cJSON_CreateString("finished"));
        }
    }
    return true;
}

static hub_result_t p_service(void *ctx, const char *uid, const char *svc, const cJSON *data)
{
    hub_helper_t *h = ctx;
    cJSON *d = find_uid(h, uid);
    if (!d) return HUB_ERR_NOT_FOUND;
    const char *type = str_of(d, "type"), *st = str_of(d, "state");
    const char *dot = strchr(svc, '.');
    const char *name = dot ? dot + 1 : svc;
    /* the domain, when given, is the helper's (or homeassistant's, for on/off) */
    if (dot && strncmp(svc, type, (size_t)(dot - svc)) && strncmp(svc, "homeassistant.", 14)) return HUB_ERR_NOT_SUPPORTED;
    char next[32];
    if (!strcmp(type, "input_boolean")) {
        if (!strcmp(name, "turn_on")) snprintf(next, sizeof(next), "on");
        else if (!strcmp(name, "turn_off")) snprintf(next, sizeof(next), "off");
        else if (!strcmp(name, "toggle")) snprintf(next, sizeof(next), "%s", !strcmp(st, "on") ? "off" : "on");
        else return HUB_ERR_NOT_SUPPORTED;
    } else if (!strcmp(type, "input_select")) {
        const cJSON *opts = cJSON_GetObjectItemCaseSensitive(d, "options");
        int n = cJSON_GetArraySize(opts), cur = 0;
        for (int i = 0; i < n; i++)
            if (!strcmp(cJSON_GetArrayItem(opts, i)->valuestring, st)) cur = i;
        int to;
        if (!strcmp(name, "select_option")) {
            const char *o = str_of(data, "option");
            if (!option_ok(d, o)) return HUB_ERR_INVALID;
            snprintf(next, sizeof(next), "%s", o);
            goto set;
        } else if (!strcmp(name, "select_next")) to = (cur + 1) % n;
        else if (!strcmp(name, "select_previous")) to = (cur + n - 1) % n;
        else if (!strcmp(name, "select_first")) to = 0;
        else if (!strcmp(name, "select_last")) to = n - 1;
        else return HUB_ERR_NOT_SUPPORTED;
        snprintf(next, sizeof(next), "%s", cJSON_GetArrayItem(opts, to)->valuestring);
    } else { /* timer */
        if (!strcmp(name, "start")) {
            int secs = (int)num_of(d, "duration_s", 60);
            const cJSON *du = cJSON_GetObjectItemCaseSensitive(data, "duration");
            if (du) {
                if (!cJSON_IsNumber(du) || du->valuedouble < 1 || du->valuedouble > MAX_DURATION) return HUB_ERR_INVALID;
                secs = (int)du->valuedouble;
            } else if (!strcmp(st, "paused")) {
                secs = (int)num_of(d, "remaining_s", secs); /* start resumes a paused timer */
            }
            set_str(d, "state", "active");
            set_num(d, "finishes_at", (double)(h->now + secs));
            set_num(d, "remaining_s", secs);
        } else if (!strcmp(name, "pause")) {
            if (strcmp(st, "active")) return HUB_OK;
            int r = remaining(h, d);
            set_str(d, "state", "paused");
            set_num(d, "remaining_s", r);
            cJSON_DeleteItemFromObjectCaseSensitive(d, "finishes_at");
        } else if (!strcmp(name, "cancel") || !strcmp(name, "finish")) {
            if (!strcmp(st, "idle")) return HUB_OK;
            timer_idle(h, d, !strcmp(name, "finish"));
            return HUB_OK;
        } else {
            return HUB_ERR_NOT_SUPPORTED;
        }
        save(h);
        changed(h, d);
        return HUB_OK;
    }
set:
    if (strcmp(next, st)) {
        set_str(d, "state", next);
        save(h);
        changed(h, d);
    }
    return HUB_OK;
}

/* ---- list ---- */

void hub_helper_init(hub_helper_t *h, const hub_helper_hooks_t *hooks)
{
    memset(h, 0, sizeof(*h));
    h->list = cJSON_CreateArray();
    if (hooks) h->hooks = *hooks;
    h->next_id = 1;
    h->provider = (hub_provider_t){.prefix = PREFIX, .device_count = p_count, .device = p_device,
                                   .state = p_state, .service = p_service, .ctx = h};
}

void hub_helper_free(hub_helper_t *h)
{
    cJSON_Delete(h->list);
    h->list = NULL;
}

bool hub_helper_load_json(hub_helper_t *h, const cJSON *arr)
{
    if (!cJSON_IsArray(arr)) return false;
    cJSON *n = cJSON_CreateArray();
    int next = 1;
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const char *id = str_of(x, "id");
        int num = id_number(id);
        if (num <= 0 || strlen(id) > 8 || check(x) || cJSON_GetArraySize(n) >= HUB_HELPER_MAX) continue;
        bool dup = false;
        const cJSON *y;
        cJSON_ArrayForEach(y, n) dup |= !strcmp(str_of(y, "id"), id);
        if (dup) continue;
        cJSON_AddItemToArray(n, clean(x, id, x));
        if (num >= next) next = num + 1;
    }
    cJSON_Delete(h->list);
    h->list = n;
    h->next_id = next;
    return true;
}

bool hub_helper_load(hub_helper_t *h, const char *json)
{
    cJSON *a = cJSON_Parse(json);
    bool ok = hub_helper_load_json(h, a);
    cJSON_Delete(a);
    return ok;
}

char *hub_helper_export(const hub_helper_t *h) { return cJSON_PrintUnformatted(h->list); }
const cJSON *hub_helper_list(const hub_helper_t *h) { return h->list; }

const char *hub_helper_put(hub_helper_t *h, const cJSON *def, char *id_out, size_t id_len)
{
    const char *why = check(def);
    if (why) return why;
    const char *id = str_of(def, "id");
    int pos = -1;
    cJSON *old = id ? find(h, id, &pos) : NULL;
    if (id && !old) return "no such helper";
    char nid[16];
    if (!id) {
        if (cJSON_GetArraySize(h->list) >= HUB_HELPER_MAX) return "too many helpers";
        snprintf(nid, sizeof(nid), "h%d", h->next_id++);
    } else {
        snprintf(nid, sizeof(nid), "%s", id);
    }
    cJSON *c = clean(def, nid, old);
    if (pos >= 0) cJSON_ReplaceItemInArray(h->list, pos, c);
    else cJSON_AddItemToArray(h->list, c);
    save(h);
    if (pos >= 0) changed(h, c);
    if (id_out) snprintf(id_out, id_len, "%s", nid);
    return NULL;
}

bool hub_helper_delete(hub_helper_t *h, const char *id)
{
    int pos;
    if (!find(h, id, &pos)) return false;
    cJSON_DeleteItemFromArray(h->list, pos);
    save(h);
    return true;
}

cJSON *hub_helper_status_json(hub_helper_t *h)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(o, "helpers");
    const cJSON *d;
    cJSON_ArrayForEach(d, h->list)
    {
        cJSON *x = cJSON_Duplicate(d, true);
        char eid[HUB_ID_LEN];
        entity_id_of(d, eid, sizeof(eid));
        cJSON_AddStringToObject(x, "entity_id", eid);
        cJSON_AddItemToArray(arr, x);
    }
    return o;
}

void hub_helper_tick(hub_helper_t *h, int64_t now)
{
    /* the clock being set (SNTP, after start-up): timers started before it move along with it */
    if (h->now && h->now < VALID_AFTER && now >= VALID_AFTER) {
        cJSON *d;
        cJSON_ArrayForEach(d, h->list)
        {
            double f = num_of(d, "finishes_at", 0);
            if (!strcmp(str_of(d, "type"), "timer") && !strcmp(str_of(d, "state"), "active") && f < VALID_AFTER)
                set_num(d, "finishes_at", f + (double)(now - h->now));
        }
    }
    h->now = now;
    cJSON *d;
    cJSON_ArrayForEach(d, h->list)
    {
        if (strcmp(str_of(d, "type"), "timer") || strcmp(str_of(d, "state"), "active")) continue;
        if ((int64_t)num_of(d, "finishes_at", 0) <= now) timer_idle(h, d, true);
    }
}
