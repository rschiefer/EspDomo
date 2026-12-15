/* hub_watch: low battery and not-responding alerts (hub_watch.h). */
#include "hub_watch.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

void hub_watch_init(hub_watch_t *w)
{
    memset(w, 0, sizeof(*w));
    w->battery = w->offline = true;
    w->low_pct = 20;
    w->grace_s = 600;
}

static const char *str(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}
static bool is(const char *a, const char *b) { return a && b && !strcmp(a, b); }

static hub_watch_dev_t *find(hub_watch_t *w, const char *id, bool add)
{
    for (int i = 0; i < w->n; i++)
        if (!strcmp(w->dev[i].id, id)) return &w->dev[i];
    if (!add || w->n == HUB_WATCH_MAX || strlen(id) >= HUB_ID_LEN) return NULL;
    hub_watch_dev_t *d = &w->dev[w->n++];
    memset(d, 0, sizeof(*d));
    snprintf(d->id, sizeof(d->id), "%s", id);
    return d;
}

/* a device other devices hang off (the Z-Wave stick, a bridge) */
static bool is_hub(const cJSON *devices, const char *id)
{
    const cJSON *d;
    cJSON_ArrayForEach(d, devices) if (is(str(d, "via_device"), id)) return true;
    return false;
}

/* 1 responding, 0 not, -1 can't tell */
static int responding(const cJSON *d)
{
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(d, "responding");
    if (cJSON_IsBool(r)) return cJSON_IsTrue(r);
    int main = 0, gone = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(d, "entities"))
    {
        const char *st = str(e, "state");
        if (!st || str(e, "entity_category")) continue;
        main++;
        gone += !strcmp(st, "unavailable");
    }
    return main ? gone < main : -1;
}

/* the battery: *level (NAN if none or unknown), *flag (-1 none, 0 ok, 1 low) */
static bool battery(const cJSON *d, double *level, int *flag)
{
    *level = NAN;
    *flag = -1;
    bool any = false;
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(d, "entities"))
    {
        if (!is(str(e, "device_class"), "battery")) continue;
        const char *dom = str(e, "domain"), *st = str(e, "state");
        if (is(dom, "sensor") && isnan(*level)) {
            any = true;
            char *end;
            double v = st ? strtod(st, &end) : NAN;
            if (st && end != st && !*end) *level = v;
        } else if (is(dom, "binary_sensor") && *flag < 0) {
            any = true;
            if (is(st, "on")) *flag = 1;
            else if (is(st, "off")) *flag = 0;
        }
    }
    return any;
}

static void say(hub_watch_t *w, hub_watch_kind_t k, const char *id, const char *title, const char *msg)
{
    if (w->alert) w->alert(w->ctx, k, id, title, msg);
}

void hub_watch_scan(hub_watch_t *w, const cJSON *devices, int64_t now)
{
    for (int i = 0; i < w->n; i++) w->dev[i].seen = false;
    const cJSON *d;
    cJSON_ArrayForEach(d, devices)
    {
        const char *id = str(d, "id"), *name = str(d, "name");
        if (!id || !strncmp(id, "group_", 6) || is_hub(devices, id)) continue;
        if (!name || !*name) name = id;
        hub_watch_dev_t *x = find(w, id, false);
        double level;
        int flag;
        bool has_batt = battery(d, &level, &flag);
        int resp = responding(d);
        if (!x && !has_batt && resp < 0) continue;
        if (!x && !(x = find(w, id, true))) continue;
        x->seen = true;
        char msg[160];

        /* batteries */
        bool low = flag == 1 || (!isnan(level) && level <= w->low_pct);
        bool ok = flag != 1 && !isnan(level) ? level > w->low_pct + 10 : flag == 0;
        if (!w->battery || !has_batt) {
            if (x->said & HUB_WATCH_SAID_LOW) x->said &= ~HUB_WATCH_SAID_LOW, w->dirty = true;
        } else if (low && !(x->said & HUB_WATCH_SAID_LOW)) {
            if (!isnan(level)) snprintf(msg, sizeof(msg), "%s: battery at %.0f%%. Time to replace it.", name, level);
            else snprintf(msg, sizeof(msg), "%s: battery low. Time to replace it.", name);
            x->said |= HUB_WATCH_SAID_LOW;
            w->dirty = true;
            say(w, HUB_WATCH_LOW_BATTERY, id, "Low battery", msg);
        } else if (ok && (x->said & HUB_WATCH_SAID_LOW)) {
            if (!isnan(level)) snprintf(msg, sizeof(msg), "%s: battery now %.0f%%.", name, level);
            else snprintf(msg, sizeof(msg), "%s: battery OK again.", name);
            x->said &= ~HUB_WATCH_SAID_LOW;
            w->dirty = true;
            say(w, HUB_WATCH_BATTERY_OK, id, "Battery replaced", msg);
        }

        /* responding */
        if (resp == 0) {
            if (!x->down_since) x->down_since = now;
        } else if (resp == 1) {
            x->down_since = 0;
        }
        if (!w->offline) {
            if (x->said & HUB_WATCH_SAID_DOWN) x->said &= ~HUB_WATCH_SAID_DOWN, w->dirty = true;
        } else if (resp == 0 && !(x->said & HUB_WATCH_SAID_DOWN) && now - x->down_since >= w->grace_s) {
            snprintf(msg, sizeof(msg), "%s is not responding.", name);
            x->said |= HUB_WATCH_SAID_DOWN;
            w->dirty = true;
            say(w, HUB_WATCH_DOWN, id, "Device not responding", msg);
        } else if (resp == 1 && (x->said & HUB_WATCH_SAID_DOWN)) {
            snprintf(msg, sizeof(msg), "%s is responding again.", name);
            x->said &= ~HUB_WATCH_SAID_DOWN;
            w->dirty = true;
            say(w, HUB_WATCH_UP, id, "Device back", msg);
        }
    }
    /* devices that are gone (removed): forget them */
    for (int i = 0; i < w->n;) {
        if (w->dev[i].seen) {
            i++;
            continue;
        }
        if (w->dev[i].said) w->dirty = true;
        w->dev[i] = w->dev[--w->n];
    }
}

const char *hub_watch_configure(hub_watch_t *w, const cJSON *cfg)
{
    if (!cJSON_IsObject(cfg)) return "settings are an object";
    const cJSON *b = cJSON_GetObjectItemCaseSensitive(cfg, "battery"), *o = cJSON_GetObjectItemCaseSensitive(cfg, "offline"),
                *p = cJSON_GetObjectItemCaseSensitive(cfg, "low_pct"), *g = cJSON_GetObjectItemCaseSensitive(cfg, "grace_s");
    if (b && !cJSON_IsBool(b)) return "battery is true or false";
    if (o && !cJSON_IsBool(o)) return "offline is true or false";
    if (p && (!cJSON_IsNumber(p) || p->valuedouble < 5 || p->valuedouble > 80)) return "low_pct is 5 to 80";
    if (g && (!cJSON_IsNumber(g) || g->valuedouble < 60 || g->valuedouble > 86400)) return "grace_s is 60 to 86400";
    if (b) w->battery = cJSON_IsTrue(b);
    if (o) w->offline = cJSON_IsTrue(o);
    if (p) w->low_pct = p->valueint;
    if (g) w->grace_s = g->valueint;
    w->dirty = true;
    return NULL;
}

static cJSON *settings(const hub_watch_t *w)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "battery", w->battery);
    cJSON_AddBoolToObject(o, "offline", w->offline);
    cJSON_AddNumberToObject(o, "low_pct", w->low_pct);
    cJSON_AddNumberToObject(o, "grace_s", w->grace_s);
    return o;
}

cJSON *hub_watch_json(const hub_watch_t *w)
{
    cJSON *o = settings(w);
    cJSON *a = cJSON_AddArrayToObject(o, "active");
    for (int i = 0; i < w->n; i++) {
        if (!w->dev[i].said) continue;
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "id", w->dev[i].id);
        cJSON_AddBoolToObject(x, "low", w->dev[i].said & HUB_WATCH_SAID_LOW);
        cJSON_AddBoolToObject(x, "down", w->dev[i].said & HUB_WATCH_SAID_DOWN);
        cJSON_AddItemToArray(a, x);
    }
    return o;
}

char *hub_watch_export(const hub_watch_t *w)
{
    cJSON *o = settings(w);
    cJSON *s = cJSON_AddObjectToObject(o, "said");
    for (int i = 0; i < w->n; i++)
        if (w->dev[i].said) cJSON_AddNumberToObject(s, w->dev[i].id, w->dev[i].said);
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return js;
}

bool hub_watch_load(hub_watch_t *w, const char *json)
{
    cJSON *o = json ? cJSON_Parse(json) : NULL;
    if (!o || hub_watch_configure(w, o)) {
        cJSON_Delete(o);
        return false;
    }
    const cJSON *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(o, "said"))
    {
        hub_watch_dev_t *d = cJSON_IsNumber(x) ? find(w, x->string, true) : NULL;
        if (d) d->said = (uint8_t)(x->valueint & (HUB_WATCH_SAID_LOW | HUB_WATCH_SAID_DOWN));
    }
    cJSON_Delete(o);
    w->dirty = false;
    return true;
}
