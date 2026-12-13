/* Entity automations. See hub_auto.h. */
#include "hub_auto.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#define CLOCK_CATCH_UP_MIN 90

static void logf_(hub_auto_t *a, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void logf_(hub_auto_t *a, const char *fmt, ...)
{
    if (!a->hooks.log) return;
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    a->hooks.log(a->hooks.ctx, buf);
}

static void save(hub_auto_t *a)
{
    if (!a->hooks.save) return;
    char *s = cJSON_PrintUnformatted(a->list);
    if (s) a->hooks.save(a->hooks.ctx, s);
    free(s);
}

static void reset_run(hub_auto_run_t *r)
{
    memset(r, 0, sizeof(*r));
    r->next_action = -1;
}

void hub_auto_init(hub_auto_t *a, const hub_auto_hooks_t *hooks)
{
    memset(a, 0, sizeof(*a));
    if (hooks) a->hooks = *hooks;
    a->list = cJSON_CreateArray();
    a->last = cJSON_CreateObject();
    a->clock_key = -1;
    a->sunrise = a->sunset = -1;
    a->next_id = 1;
    for (int i = 0; i < HUB_AUTO_MAX; i++) reset_run(&a->run[i]);
}

void hub_auto_free(hub_auto_t *a)
{
    cJSON_Delete(a->list);
    cJSON_Delete(a->last);
    a->list = a->last = NULL;
}

const cJSON *hub_auto_list(const hub_auto_t *a) { return a->list; }
char *hub_auto_export(const hub_auto_t *a) { return cJSON_PrintUnformatted(a->list); }

/* ------------------------------------------------------------------------- */
/* validation                                                                 */

static const char *str(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

static bool num(const cJSON *o, const char *k, double *out)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    if (!cJSON_IsNumber(x) || !isfinite(x->valuedouble)) return false;
    if (out) *out = x->valuedouble;
    return true;
}

static int parse_hhmm(const char *s)
{
    int h, m;
    char end;
    if (!s || sscanf(s, "%d:%d%c", &h, &m, &end) != 2 || h < 0 || h > 23 || m < 0 || m > 59) return -1;
    return h * 60 + m;
}

static bool id_ok(const char *s) { return s && *s && strlen(s) < HUB_ID_LEN; }

/* days: list of 0..6 (0 = Sunday), optional; empty = every day */
static const char *check_days(const cJSON *o)
{
    const cJSON *d = cJSON_GetObjectItemCaseSensitive(o, "days");
    if (!d) return NULL;
    if (!cJSON_IsArray(d) || cJSON_GetArraySize(d) > 7) return "days must be a list of 0 (Sunday) .. 6";
    const cJSON *x;
    cJSON_ArrayForEach(x, d)
    {
        if (!cJSON_IsNumber(x) || x->valueint < 0 || x->valueint > 6) return "days must be a list of 0 (Sunday) .. 6";
    }
    return NULL;
}

static const char *check_for(const cJSON *o)
{
    double f;
    if (cJSON_GetObjectItemCaseSensitive(o, "for_s") && (!num(o, "for_s", &f) || f < 0 || f > HUB_AUTO_MAX_FOR_S)) {
        return "for_s must be 0 .. 604800";
    }
    return NULL;
}

static const char *check_numeric(const cJSON *o)
{
    bool above = num(o, "above", NULL), below = num(o, "below", NULL);
    if (!above && !below) return "a numeric trigger or condition needs above and/or below";
    double lo, hi;
    if (above && below && num(o, "above", &lo) && num(o, "below", &hi) && lo >= hi) return "above must be less than below";
    const char *attr = str(o, "attribute");
    if (cJSON_GetObjectItemCaseSensitive(o, "attribute") && (!attr || !*attr || strlen(attr) > 32)) return "bad attribute";
    return NULL;
}

static const char *check_trigger(const cJSON *t)
{
    const char *type = str(t, "type");
    if (!type) return "every trigger needs a type";
    if (!strcmp(type, "time")) {
        if (parse_hhmm(str(t, "at")) < 0) return "a time trigger needs \"at\": \"HH:MM\"";
        return check_days(t);
    }
    if (!strcmp(type, "sun")) {
        const char *ev = str(t, "event");
        if (!ev || (strcmp(ev, "sunrise") && strcmp(ev, "sunset"))) return "a sun trigger needs \"event\": sunrise or sunset";
        double off;
        if (cJSON_GetObjectItemCaseSensitive(t, "offset_min") && (!num(t, "offset_min", &off) || off < -180 || off > 180))
            return "offset_min must be -180 .. 180";
        return check_days(t);
    }
    if (!id_ok(str(t, "entity_id"))) return "the trigger needs an entity_id";
    if (!strcmp(type, "state")) {
        const cJSON *to = cJSON_GetObjectItemCaseSensitive(t, "to"), *from = cJSON_GetObjectItemCaseSensitive(t, "from");
        if ((to && !cJSON_IsString(to)) || (from && !cJSON_IsString(from))) return "from / to must be text";
        if ((to && strlen(to->valuestring) > 40) || (from && strlen(from->valuestring) > 40)) return "from / to too long";
        return check_for(t);
    }
    if (!strcmp(type, "numeric")) {
        const char *e = check_numeric(t);
        return e ? e : check_for(t);
    }
    if (!strcmp(type, "event")) {
        const cJSON *et = cJSON_GetObjectItemCaseSensitive(t, "event_type");
        if (et && (!cJSON_IsString(et) || strlen(et->valuestring) > 32)) return "bad event_type";
        return NULL;
    }
    return "trigger type must be state, numeric, event, time or sun";
}

static const char *check_condition(const cJSON *c)
{
    const char *type = str(c, "type");
    if (!type) return "every condition needs a type";
    if (!strcmp(type, "time")) {
        bool af = cJSON_GetObjectItemCaseSensitive(c, "after") != NULL, bf = cJSON_GetObjectItemCaseSensitive(c, "before") != NULL;
        if ((af && parse_hhmm(str(c, "after")) < 0) || (bf && parse_hhmm(str(c, "before")) < 0)) return "after / before must be \"HH:MM\"";
        if (!af && !bf && !cJSON_GetObjectItemCaseSensitive(c, "days")) return "a time condition needs after, before or days";
        return check_days(c);
    }
    if (!strcmp(type, "sun")) {
        const char *s = str(c, "state");
        return s && (!strcmp(s, "up") || !strcmp(s, "down")) ? NULL : "a sun condition needs \"state\": up or down";
    }
    if (!id_ok(str(c, "entity_id"))) return "the condition needs an entity_id";
    if (!strcmp(type, "state")) {
        const char *s = str(c, "state");
        return s && strlen(s) <= 40 ? NULL : "a state condition needs \"state\"";
    }
    if (!strcmp(type, "numeric")) return check_numeric(c);
    return "condition type must be state, numeric, time or sun";
}

static bool is_notify(const char *svc)
{
    return svc && (!strncmp(svc, "notify.", 7) || !strncmp(svc, "persistent_notification.", 24));
}

static const char *check_action(const cJSON *x)
{
    double d;
    if (cJSON_GetObjectItemCaseSensitive(x, "delay_s")) {
        if (!num(x, "delay_s", &d) || d < 0 || d > 24 * 3600) return "delay_s must be 0 .. 86400";
        return NULL;
    }
    const char *svc = str(x, "service");
    if (!svc || !strchr(svc, '.') || strlen(svc) > 48) return "an action needs \"service\": \"domain.service\" or \"delay_s\"";
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(x, "data");
    if (data && !cJSON_IsObject(data)) return "data must be an object";
    if (is_notify(svc)) {
        const char *m = str(data, "message"), *t = str(data, "title");
        if (!m || !*m || strlen(m) > 200) return "a notification needs a message (up to 200 characters)";
        if (t && strlen(t) > 47) return "a notification title is up to 47 characters";
        return NULL;
    }
    if (!id_ok(str(x, "entity_id"))) return "the action needs an entity_id";
    return NULL;
}

static const char *check(const cJSON *def)
{
    if (!cJSON_IsObject(def)) return "not an automation";
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(def, "name");
    if (name && (!cJSON_IsString(name) || strlen(name->valuestring) > 47)) return "name: text up to 47 characters";
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(def, "triggers");
    if (!cJSON_IsArray(t) || cJSON_GetArraySize(t) < 1 || cJSON_GetArraySize(t) > HUB_AUTO_MAX_TRIGGERS) return "1 to 4 triggers";
    const cJSON *x;
    cJSON_ArrayForEach(x, t)
    {
        const char *e = check_trigger(x);
        if (e) return e;
    }
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(def, "conditions");
    if (c && (!cJSON_IsArray(c) || cJSON_GetArraySize(c) > HUB_AUTO_MAX_CONDS)) return "up to 4 conditions";
    cJSON_ArrayForEach(x, c)
    {
        const char *e = check_condition(x);
        if (e) return e;
    }
    const cJSON *ac = cJSON_GetObjectItemCaseSensitive(def, "actions");
    if (!cJSON_IsArray(ac) || cJSON_GetArraySize(ac) < 1 || cJSON_GetArraySize(ac) > HUB_AUTO_MAX_ACTIONS) return "1 to 8 actions";
    cJSON_ArrayForEach(x, ac)
    {
        const char *e = check_action(x);
        if (e) return e;
    }
    return NULL;
}

/* a clean copy with only the fields we know */
static cJSON *normalize(const cJSON *def, const char *id)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", id);
    const char *name = str(def, "name");
    cJSON_AddStringToObject(o, "name", name ? name : "");
    cJSON_AddBoolToObject(o, "enabled", !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(def, "enabled")));
    static const char *const TKEYS[] = {"type", "entity_id", "to", "from", "for_s", "attribute", "above", "below",
                                        "event_type", "at", "days", "event", "offset_min"};
    static const char *const CKEYS[] = {"type", "entity_id", "state", "attribute", "above", "below", "after", "before", "days"};
    static const char *const AKEYS[] = {"service", "entity_id", "data", "delay_s"};
    static const struct {
        const char *list;
        const char *const *keys;
        size_t n;
    } L[] = {{"triggers", TKEYS, 13}, {"conditions", CKEYS, 9}, {"actions", AKEYS, 4}};
    for (size_t l = 0; l < 3; l++) {
        cJSON *dst = cJSON_AddArrayToObject(o, L[l].list);
        const cJSON *x;
        cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(def, L[l].list))
        {
            cJSON *y = cJSON_CreateObject();
            for (size_t k = 0; k < L[l].n; k++) {
                const cJSON *v = cJSON_GetObjectItemCaseSensitive(x, L[l].keys[k]);
                if (v) cJSON_AddItemToObject(y, L[l].keys[k], cJSON_Duplicate(v, true));
            }
            cJSON_AddItemToArray(dst, y);
        }
    }
    return o;
}

static int find(const hub_auto_t *a, const char *id)
{
    int i = 0;
    const cJSON *x;
    cJSON_ArrayForEach(x, a->list)
    {
        const char *xi = str(x, "id");
        if (xi && id && !strcmp(xi, id)) return i;
        i++;
    }
    return -1;
}

static void bump_next_id(hub_auto_t *a, const char *id)
{
    int n;
    if (id && sscanf(id, "a%d", &n) == 1 && n >= a->next_id) a->next_id = n + 1;
}

const char *hub_auto_put(hub_auto_t *a, const cJSON *def, char *id_out, size_t id_len)
{
    const char *why = check(def);
    if (why) return why;
    const char *id = str(def, "id");
    int at = id ? find(a, id) : -1;
    if (id && at < 0) return "no automation with that id";
    char fresh[16];
    if (!id) {
        if (cJSON_GetArraySize(a->list) >= HUB_AUTO_MAX) return "too many automations (32)";
        snprintf(fresh, sizeof(fresh), "a%d", a->next_id++);
        id = fresh;
    }
    cJSON *o = normalize(def, id);
    if (id_out) snprintf(id_out, id_len, "%s", id);
    if (at >= 0) {
        cJSON_ReplaceItemInArray(a->list, at, o);
        int64_t last = a->run[at].last_triggered;
        reset_run(&a->run[at]); /* edited: a run in progress stops */
        a->run[at].last_triggered = last;
    } else {
        cJSON_AddItemToArray(a->list, o);
        reset_run(&a->run[cJSON_GetArraySize(a->list) - 1]);
    }
    save(a);
    return NULL;
}

bool hub_auto_delete(hub_auto_t *a, const char *id)
{
    int i = find(a, id);
    if (i < 0) return false;
    cJSON_DeleteItemFromArray(a->list, i);
    memmove(&a->run[i], &a->run[i + 1], sizeof(a->run[0]) * (HUB_AUTO_MAX - 1 - i));
    reset_run(&a->run[HUB_AUTO_MAX - 1]);
    save(a);
    return true;
}

bool hub_auto_enable(hub_auto_t *a, const char *id, bool on)
{
    int i = find(a, id);
    if (i < 0) return false;
    cJSON *x = cJSON_GetArrayItem(a->list, i);
    cJSON_ReplaceItemInObjectCaseSensitive(x, "enabled", cJSON_CreateBool(on));
    if (!on) {
        int64_t last = a->run[i].last_triggered;
        reset_run(&a->run[i]);
        a->run[i].last_triggered = last;
    }
    save(a);
    return true;
}

bool hub_auto_load_json(hub_auto_t *a, const cJSON *arr)
{
    if (!cJSON_IsArray(arr)) return false;
    cJSON_Delete(a->list);
    a->list = cJSON_CreateArray();
    for (int i = 0; i < HUB_AUTO_MAX; i++) reset_run(&a->run[i]);
    a->next_id = 1;
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const char *id = str(x, "id");
        if (cJSON_GetArraySize(a->list) >= HUB_AUTO_MAX || check(x)) continue;
        if (!id || strlen(id) > 12 || find(a, id) >= 0) continue;
        cJSON_AddItemToArray(a->list, normalize(x, id));
        bump_next_id(a, id);
    }
    return true;
}

bool hub_auto_load(hub_auto_t *a, const char *json)
{
    cJSON *arr = json ? cJSON_Parse(json) : NULL;
    bool ok = arr && hub_auto_load_json(a, arr);
    cJSON_Delete(arr);
    return ok;
}

cJSON *hub_auto_status_json(const hub_auto_t *a)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(o, "automations");
    int i = 0;
    const cJSON *x;
    cJSON_ArrayForEach(x, a->list)
    {
        cJSON *y = cJSON_Duplicate(x, true);
        if (a->run[i].last_triggered) cJSON_AddNumberToObject(y, "last_triggered", (double)a->run[i].last_triggered);
        cJSON_AddBoolToObject(y, "running", a->run[i].next_action >= 0);
        cJSON_AddItemToArray(arr, y);
        i++;
    }
    cJSON_AddBoolToObject(o, "clock", a->clock_key >= 0);
    if (a->sunrise >= 0 && a->sunset >= 0) {
        char b[16];
        snprintf(b, sizeof(b), "%02d:%02d", a->sunrise / 60, a->sunrise % 60);
        cJSON_AddStringToObject(o, "sunrise", b);
        snprintf(b, sizeof(b), "%02d:%02d", a->sunset / 60, a->sunset % 60);
        cJSON_AddStringToObject(o, "sunset", b);
    }
    return o;
}

/* ------------------------------------------------------------------------- */
/* evaluation                                                                 */

static bool get_number(const char *state, const cJSON *attrs, const char *attr, double *out)
{
    if (attr) {
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(attrs, attr);
        if (!cJSON_IsNumber(v)) return false;
        *out = v->valuedouble;
        return true;
    }
    if (!state) return false;
    char *end;
    double d = strtod(state, &end);
    if (end == state || !isfinite(d)) return false;
    *out = d;
    return true;
}

static bool in_range(const cJSON *def, double v)
{
    double lo, hi;
    if (num(def, "above", &lo) && !(v > lo)) return false;
    if (num(def, "below", &hi) && !(v < hi)) return false;
    return true;
}

static int weekday_of(int32_t local_day) { return (int)(((local_day % 7) + 7 + 4) % 7); } /* 1970-01-01: Thursday */

static bool day_ok(const cJSON *def, int wday)
{
    const cJSON *d = cJSON_GetObjectItemCaseSensitive(def, "days");
    if (!d || !cJSON_GetArraySize(d)) return true;
    const cJSON *x;
    cJSON_ArrayForEach(x, d)
    {
        if (x->valueint == wday) return true;
    }
    return false;
}

static bool conditions_hold(hub_auto_t *a, const cJSON *def)
{
    const cJSON *c;
    cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(def, "conditions"))
    {
        const char *type = str(c, "type");
        if (!strcmp(type, "time")) {
            if (a->clock_key < 0) return false;
            int m = (int)(a->clock_key % 1440);
            int32_t day = a->clock_key / 1440;
            int after = parse_hhmm(str(c, "after")), before = parse_hhmm(str(c, "before"));
            /* a window that crosses midnight belongs to the day it started */
            if (after >= 0 && before >= 0 && after > before && m < before) day--;
            if (!day_ok(c, weekday_of(day))) return false;
            if (after >= 0 && before >= 0) {
                bool in = after <= before ? (m >= after && m < before) : (m >= after || m < before);
                if (!in) return false;
            } else if (after >= 0 && m < after) {
                return false;
            } else if (before >= 0 && m >= before) {
                return false;
            }
            continue;
        }
        if (!strcmp(type, "sun")) {
            if (a->clock_key < 0 || a->sunrise < 0 || a->sunset < 0) return false;
            int m = (int)(a->clock_key % 1440);
            bool up = m >= a->sunrise && m < a->sunset;
            if (up != !strcmp(str(c, "state"), "up")) return false;
            continue;
        }
        char st[48];
        cJSON *attrs = cJSON_CreateObject();
        bool known = a->hooks.state && a->hooks.state(a->hooks.ctx, str(c, "entity_id"), st, sizeof(st), attrs);
        bool ok = false;
        if (known && !strcmp(type, "state")) {
            ok = !strcmp(st, str(c, "state"));
        } else if (known) {
            double v;
            ok = get_number(st, attrs, str(c, "attribute"), &v) && in_range(c, v);
        }
        cJSON_Delete(attrs);
        if (!ok) return false;
    }
    return true;
}

/* do actions until a delay or the end */
static void run_actions(hub_auto_t *a, int i)
{
    hub_auto_run_t *r = &a->run[i];
    const cJSON *def = cJSON_GetArrayItem(a->list, i);
    const cJSON *acts = cJSON_GetObjectItemCaseSensitive(def, "actions");
    int n = cJSON_GetArraySize(acts);
    while (r->next_action >= 0 && r->next_action < n) {
        const cJSON *x = cJSON_GetArrayItem(acts, r->next_action++);
        double d;
        if (num(x, "delay_s", &d)) {
            if (d > 0) {
                r->resume_at = a->now_ms + (uint32_t)(d * 1000);
                if (!r->resume_at) r->resume_at = 1;
                return;
            }
            continue;
        }
        const char *ent = str(x, "entity_id"), *svc = str(x, "service");
        const cJSON *data = cJSON_GetObjectItemCaseSensitive(x, "data");
        cJSON *filled = NULL;
        if (is_notify(svc)) {
            /* what it's about, for the text */
            filled = data ? cJSON_Duplicate(data, true) : cJSON_CreateObject();
            cJSON_AddStringToObject(filled, "_automation", str(def, "name") ? str(def, "name") : "");
            cJSON_AddStringToObject(filled, "_trigger", r->trig_entity);
            cJSON_AddStringToObject(filled, "_state", r->trig_state);
            data = filled;
            if (!ent) ent = "";
        } else if (svc && !strncmp(svc, "alarm_control_panel.", 20)) {
            /* the alarm says what armed / disarmed it */
            filled = data ? cJSON_Duplicate(data, true) : cJSON_CreateObject();
            cJSON_AddStringToObject(filled, "_automation", str(def, "name") ? str(def, "name") : "");
            data = filled;
        }
        hub_result_t res = a->hooks.call ? a->hooks.call(a->hooks.ctx, ent, svc, data) : HUB_ERR_NOT_SUPPORTED;
        cJSON_Delete(filled);
        if (res != HUB_OK) logf_(a, "automation \"%s\": %s on %s failed: %s", str(def, "name"), svc, ent, hub_result_str(res));
    }
    r->next_action = -1;
    r->resume_at = 0;
}

/* trigger: the entity that set it off (NULL for a time), what: its state, the event or the time */
static void fire(hub_auto_t *a, int i, const char *trigger, const char *what)
{
    const cJSON *def = cJSON_GetArrayItem(a->list, i);
    hub_auto_run_t *r = &a->run[i];
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(def, "enabled"))) return;
    if (r->next_action >= 0) return; /* still running (in a delay) */
    if (!conditions_hold(a, def)) return;
    snprintf(r->trig_entity, sizeof(r->trig_entity), "%s", trigger ? trigger : "");
    snprintf(r->trig_state, sizeof(r->trig_state), "%s", what ? what : "");
    logf_(a, "automation \"%s\" ran (%s)", str(def, "name"), trigger ? trigger : what);
    r->last_triggered = a->epoch;
    r->next_action = 0;
    run_actions(a, i);
}

bool hub_auto_run(hub_auto_t *a, const char *id)
{
    int i = find(a, id);
    if (i < 0) return false;
    hub_auto_run_t *r = &a->run[i];
    if (r->next_action >= 0) return true;
    logf_(a, "automation \"%s\" ran (by hand)", str(cJSON_GetArrayItem(a->list, i), "name"));
    r->trig_entity[0] = 0;
    snprintf(r->trig_state, sizeof(r->trig_state), "by hand");
    r->last_triggered = a->epoch;
    r->next_action = 0;
    run_actions(a, i);
    return true;
}

static double for_ms(const cJSON *t)
{
    double f = 0;
    num(t, "for_s", &f);
    return f * 1000;
}

/* the entity's trigger matched before / now */
static bool state_match(const cJSON *t, const char *st, const cJSON *attrs, const char *prev_st, const cJSON *prev_attrs,
                        bool *was)
{
    const char *type = str(t, "type");
    if (!strcmp(type, "state")) {
        const char *to = str(t, "to"), *from = str(t, "from");
        bool now = !to || !strcmp(st, to);
        /* "from" is about the change: the previous state */
        *was = !to || (prev_st && !strcmp(prev_st, to));
        if (from && (!prev_st || strcmp(prev_st, from))) now = false;
        if (!to && prev_st && !strcmp(prev_st, st)) now = false; /* any change: needs a change */
        if (!to) *was = false;
        return now;
    }
    double v, pv;
    bool now = get_number(st, attrs, str(t, "attribute"), &v) && in_range(t, v);
    *was = prev_st && get_number(prev_st, prev_attrs, str(t, "attribute"), &pv) && in_range(t, pv);
    return now;
}

void hub_auto_on_state(hub_auto_t *a, const char *entity_id, const char *state, const cJSON *attrs)
{
    if (!entity_id || !state) return;
    cJSON *prev = cJSON_GetObjectItemCaseSensitive(a->last, entity_id);
    const char *prev_st = prev ? str(prev, "s") : NULL;
    const cJSON *prev_attrs = prev ? cJSON_GetObjectItemCaseSensitive(prev, "a") : NULL;
    bool same = prev_st && !strcmp(prev_st, state);
    if (same) {
        char *p1 = prev_attrs ? cJSON_PrintUnformatted(prev_attrs) : NULL, *p2 = attrs ? cJSON_PrintUnformatted(attrs) : NULL;
        same = (!p1 && !p2) || (p1 && p2 && !strcmp(p1, p2));
        free(p1);
        free(p2);
        if (same) return; /* nothing changed */
    }
    int i = 0;
    const cJSON *def;
    cJSON_ArrayForEach(def, a->list)
    {
        int k = 0;
        const cJSON *t;
        cJSON_ArrayForEach(t, cJSON_GetObjectItemCaseSensitive(def, "triggers"))
        {
            const char *type = str(t, "type");
            const char *ent = str(t, "entity_id");
            if (ent && !strcmp(ent, entity_id) && (!strcmp(type, "state") || !strcmp(type, "numeric")) && prev_st) {
                bool was = false;
                bool now = state_match(t, state, attrs, prev_st, prev_attrs, &was);
                hub_auto_run_t *r = &a->run[i];
                if (!now) {
                    r->pending[k] = false; /* left the match before for_s was up */
                } else if (!was && !r->pending[k]) {
                    double f = for_ms(t);
                    if (f > 0) {
                        r->pending[k] = true;
                        r->pending_until[k] = a->now_ms + (uint32_t)f;
                    } else {
                        fire(a, i, entity_id, state);
                    }
                }
            }
            if (++k >= HUB_AUTO_MAX_TRIGGERS) break;
        }
        i++;
    }
    /* remember it (first sight only seeds: no trigger after a restart) */
    cJSON *rec = cJSON_CreateObject();
    cJSON_AddStringToObject(rec, "s", state);
    if (attrs && cJSON_GetArraySize(attrs)) cJSON_AddItemToObject(rec, "a", cJSON_Duplicate(attrs, true));
    if (prev) cJSON_ReplaceItemInObjectCaseSensitive(a->last, entity_id, rec);
    else cJSON_AddItemToObject(a->last, entity_id, rec);
}

void hub_auto_on_event(hub_auto_t *a, const char *entity_id, const char *event_type, const cJSON *data)
{
    int i = 0;
    const cJSON *def;
    cJSON_ArrayForEach(def, a->list)
    {
        const cJSON *t;
        cJSON_ArrayForEach(t, cJSON_GetObjectItemCaseSensitive(def, "triggers"))
        {
            const char *et = str(t, "event_type"), *ent = str(t, "entity_id");
            if (!strcmp(str(t, "type"), "event") && ent && !strcmp(ent, entity_id) && (!et || !strcmp(et, event_type))) {
                fire(a, i, entity_id, event_type);
                break;
            }
        }
        i++;
    }
}

static void time_triggers(hub_auto_t *a, int32_t key)
{
    int minute = (int)(key % 1440);
    int wday = weekday_of(key / 1440);
    int i = 0;
    const cJSON *def;
    cJSON_ArrayForEach(def, a->list)
    {
        const cJSON *t;
        cJSON_ArrayForEach(t, cJSON_GetObjectItemCaseSensitive(def, "triggers"))
        {
            if (!strcmp(str(t, "type"), "time") && parse_hhmm(str(t, "at")) == minute && day_ok(t, wday)) {
                fire(a, i, NULL, str(t, "at"));
                break;
            }
            if (!strcmp(str(t, "type"), "sun") && day_ok(t, wday)) {
                const char *ev = str(t, "event");
                int base = !strcmp(ev, "sunrise") ? a->sunrise : a->sunset;
                double off = 0;
                num(t, "offset_min", &off);
                int at = base + (int)off;
                if (base >= 0 && at >= 0 && at < 1440 && at == minute) {
                    fire(a, i, NULL, ev);
                    break;
                }
            }
        }
        i++;
    }
}

void hub_auto_set_sun(hub_auto_t *a, int sunrise, int sunset)
{
    bool ok = sunrise >= 0 && sunrise < 1440 && sunset >= 0 && sunset < 1440;
    a->sunrise = (int16_t)(ok ? sunrise : -1);
    a->sunset = (int16_t)(ok ? sunset : -1);
}

static bool due(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }

void hub_auto_tick(hub_auto_t *a, uint32_t now_ms, int64_t epoch, int32_t local_day, int minute_of_day)
{
    a->now_ms = now_ms;
    a->epoch = epoch;
    /* for_s waits that lasted, delays that ended */
    int n = cJSON_GetArraySize(a->list);
    for (int i = 0; i < n && i < HUB_AUTO_MAX; i++) {
        hub_auto_run_t *r = &a->run[i];
        for (int k = 0; k < HUB_AUTO_MAX_TRIGGERS; k++) {
            if (r->pending[k] && due(now_ms, r->pending_until[k])) {
                r->pending[k] = false;
                const cJSON *t = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(a->list, i), "triggers"), k);
                const char *ent = str(t, "entity_id");
                const cJSON *seen = ent ? cJSON_GetObjectItemCaseSensitive(a->last, ent) : NULL;
                fire(a, i, ent, seen ? str(seen, "s") : "held");
            }
        }
        if (r->next_action >= 0 && r->resume_at && due(now_ms, r->resume_at)) {
            r->resume_at = 0;
            run_actions(a, i);
        }
    }
    /* the clock: once a minute; the first reading only arms it */
    if (local_day < 1 || minute_of_day < 0 || minute_of_day >= 1440) return;
    int32_t key = local_day * 1440 + minute_of_day, prev = a->clock_key;
    if (key == prev) return;
    a->clock_key = key;
    if (prev < 0) return;
    if (key > prev && key - prev <= CLOCK_CATCH_UP_MIN) {
        for (int32_t m = prev + 1; m <= key; m++) {
            a->clock_key = m;
            time_triggers(a, m);
        }
    } else {
        time_triggers(a, key);
    }
}
