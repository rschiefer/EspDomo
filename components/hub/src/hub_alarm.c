#include "hub_alarm.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#define DEVICE_ID "alarm_panel"
#define ENTITY_ID "alarm_panel_state"
#define BAD_CODES_MAX 5
#define LOCK_S        60

/* Home Assistant's alarm_control_panel supported_features */
#define ARM_HOME  1
#define ARM_AWAY  2
#define ARM_NIGHT 4
#define TRIGGER   8

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}
static int int_of(const cJSON *o, const char *k, int def)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(x) ? (int)x->valuedouble : def;
}
static bool enabled(const hub_alarm_t *a) { return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(a->cfg, "enabled")); }
static bool is_armed(const char *st) { return !strncmp(st, "armed_", 6); }

static void save(hub_alarm_t *a)
{
    if (!a->hooks.save) return;
    char *s = hub_alarm_export(a);
    if (s) a->hooks.save(a->hooks.ctx, s);
    cJSON_free(s);
}

static void set_state(hub_alarm_t *a, const char *st, const char *by)
{
    bool persist = strcmp(st, "arming") && strcmp(st, "pending") && strcmp(st, "triggered");
    if (by) snprintf(a->changed_by, sizeof(a->changed_by), "%s", by);
    if (!strcmp(a->state, st)) return;
    snprintf(a->state, sizeof(a->state), "%s", st);
    if (persist) save(a); /* the in-between states come back as the armed one */
    if (a->hooks.changed) a->hooks.changed(a->hooks.ctx, ENTITY_ID);
}

static void sirens(hub_alarm_t *a, bool on)
{
    const cJSON *s;
    cJSON_ArrayForEach(s, cJSON_GetObjectItemCaseSensitive(a->cfg, "sirens"))
    {
        if (cJSON_IsString(s) && a->hooks.call)
            a->hooks.call(a->hooks.ctx, s->valuestring, on ? "homeassistant.turn_on" : "homeassistant.turn_off", NULL);
    }
}

/* ---- settings ---- */

static bool pin_ok(const char *p)
{
    size_t n = strlen(p);
    if (n < 4 || n > 10) return false;
    for (; *p; p++)
        if (!isdigit((unsigned char)*p)) return false;
    return true;
}

static const char *check_ids(const cJSON *arr, int max, const char *what)
{
    if (!arr) return NULL;
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) > max) return what;
    const cJSON *x;
    cJSON_ArrayForEach(x, arr) if (!cJSON_IsString(x) || !*x->valuestring || strlen(x->valuestring) >= HUB_ID_LEN) return what;
    return NULL;
}

static void put_num(cJSON *o, const char *k, double v)
{
    cJSON_DeleteItemFromObjectCaseSensitive(o, k);
    cJSON_AddNumberToObject(o, k, v);
}
static void put_item(cJSON *o, const char *k, const cJSON *v)
{
    cJSON_DeleteItemFromObjectCaseSensitive(o, k);
    cJSON_AddItemToObject(o, k, cJSON_Duplicate(v, true));
}

const char *hub_alarm_configure(hub_alarm_t *a, const cJSON *c)
{
    if (!cJSON_IsObject(c)) return "expected an object";
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(c, "enabled"), *car = cJSON_GetObjectItemCaseSensitive(c, "code_arm_required");
    const char *name = str_of(c, "name"), *pin = str_of(c, "pin");
    if (en && !cJSON_IsBool(en)) return "enabled is true or false";
    if (car && !cJSON_IsBool(car)) return "code_arm_required is true or false";
    if (cJSON_GetObjectItemCaseSensitive(c, "name") && (!name || !*name || strlen(name) >= HUB_NAME_LEN)) return "name: up to 47 characters";
    if (cJSON_GetObjectItemCaseSensitive(c, "pin") && (!pin || (*pin && !pin_ok(pin)))) return "the PIN is 4 to 10 digits";
    static const char *const DELAYS[] = {"arm_delay_s", "entry_delay_s", "trigger_s"};
    for (int i = 0; i < 3; i++) {
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(c, DELAYS[i]);
        if (d && (!cJSON_IsNumber(d) || d->valuedouble < (i == 2 ? 10 : 0) || d->valuedouble > (i == 2 ? 3600 : 600)))
            return i == 2 ? "trigger_s is 10 .. 3600 seconds" : "delays are 0 .. 600 seconds";
    }
    const char *why = check_ids(cJSON_GetObjectItemCaseSensitive(c, "sirens"), HUB_ALARM_MAX_SIRENS, "sirens: up to 4 entity ids");
    if (why) return why;
    const cJSON *sen = cJSON_GetObjectItemCaseSensitive(c, "sensors");
    if (sen) {
        if (!cJSON_IsObject(sen)) return "sensors: {\"armed_away\":[...], ...}";
        const cJSON *m;
        cJSON_ArrayForEach(m, sen)
        {
            if (strcmp(m->string, "armed_away") && strcmp(m->string, "armed_home") && strcmp(m->string, "armed_night"))
                return "sensors are for armed_away, armed_home and armed_night";
            if ((why = check_ids(m, HUB_ALARM_MAX_SENSORS, "sensors: up to 24 entity ids per mode"))) return why;
        }
    }
    /* all good: take it */
    if (en) {
        cJSON_DeleteItemFromObjectCaseSensitive(a->cfg, "enabled");
        cJSON_AddBoolToObject(a->cfg, "enabled", cJSON_IsTrue(en));
    }
    if (car) {
        cJSON_DeleteItemFromObjectCaseSensitive(a->cfg, "code_arm_required");
        cJSON_AddBoolToObject(a->cfg, "code_arm_required", cJSON_IsTrue(car));
    }
    if (name) put_item(a->cfg, "name", cJSON_GetObjectItemCaseSensitive(c, "name"));
    if (pin) put_item(a->cfg, "pin", cJSON_GetObjectItemCaseSensitive(c, "pin"));
    for (int i = 0; i < 3; i++) {
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(c, DELAYS[i]);
        if (d) put_num(a->cfg, DELAYS[i], (int)d->valuedouble);
    }
    if (cJSON_GetObjectItemCaseSensitive(c, "sirens")) put_item(a->cfg, "sirens", cJSON_GetObjectItemCaseSensitive(c, "sirens"));
    if (sen) put_item(a->cfg, "sensors", sen);
    if (!enabled(a) && strcmp(a->state, "disarmed")) {
        if (!strcmp(a->state, "triggered")) sirens(a, false);
        set_state(a, "disarmed", "settings");
    }
    save(a);
    if (a->hooks.changed) a->hooks.changed(a->hooks.ctx, ENTITY_ID); /* name or features may have changed */
    return NULL;
}

static void defaults(hub_alarm_t *a)
{
    cJSON_Delete(a->cfg);
    a->cfg = cJSON_CreateObject();
    cJSON_AddBoolToObject(a->cfg, "enabled", false);
    cJSON_AddStringToObject(a->cfg, "name", "Alarm");
    cJSON_AddStringToObject(a->cfg, "pin", "");
    cJSON_AddBoolToObject(a->cfg, "code_arm_required", false);
    cJSON_AddNumberToObject(a->cfg, "arm_delay_s", 60);
    cJSON_AddNumberToObject(a->cfg, "entry_delay_s", 30);
    cJSON_AddNumberToObject(a->cfg, "trigger_s", 180);
    cJSON_AddArrayToObject(a->cfg, "sirens");
    cJSON_AddObjectToObject(a->cfg, "sensors");
}

bool hub_alarm_load_json(hub_alarm_t *a, const cJSON *o)
{
    if (!cJSON_IsObject(o)) return false;
    defaults(a);
    cJSON *c = cJSON_Duplicate(o, true);
    cJSON_DeleteItemFromObjectCaseSensitive(c, "state");
    hub_alarm_hooks_t keep = a->hooks; /* loading isn't a change: no save, no news */
    a->hooks.save = NULL;
    a->hooks.changed = NULL;
    snprintf(a->state, sizeof(a->state), "disarmed");
    bool ok = hub_alarm_configure(a, c) == NULL;
    a->hooks = keep;
    cJSON_Delete(c);
    if (!ok) {
        defaults(a);
        return false;
    }
    const char *st = str_of(o, "state");
    snprintf(a->state, sizeof(a->state), "disarmed");
    if (enabled(a) && st && is_armed(st) && (!strcmp(st, "armed_away") || !strcmp(st, "armed_home") || !strcmp(st, "armed_night"))) {
        snprintf(a->state, sizeof(a->state), "%s", st);
        snprintf(a->armed, sizeof(a->armed), "%s", st);
    }
    return true;
}

bool hub_alarm_load(hub_alarm_t *a, const char *json)
{
    cJSON *o = cJSON_Parse(json);
    bool ok = hub_alarm_load_json(a, o);
    cJSON_Delete(o);
    return ok;
}

char *hub_alarm_export(const hub_alarm_t *a)
{
    cJSON *o = cJSON_Duplicate(a->cfg, true);
    /* arming / pending / triggered are saved as the armed state they lead back to */
    const char *st = is_armed(a->state) ? a->state : strcmp(a->state, "disarmed") ? a->armed : "disarmed";
    cJSON_AddStringToObject(o, "state", st);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

static int remaining(const hub_alarm_t *a)
{
    if (strcmp(a->state, "arming") && strcmp(a->state, "pending") && strcmp(a->state, "triggered")) return 0;
    return a->until > a->now ? (int)(a->until - a->now) : 0;
}

cJSON *hub_alarm_status_json(const hub_alarm_t *a)
{
    cJSON *o = cJSON_Duplicate(a->cfg, true);
    const char *pin = str_of(a->cfg, "pin");
    cJSON_DeleteItemFromObjectCaseSensitive(o, "pin");
    cJSON_AddBoolToObject(o, "has_pin", pin && *pin);
    cJSON_AddStringToObject(o, "entity_id", ENTITY_ID);
    cJSON_AddStringToObject(o, "state", a->state);
    if (*a->armed) cJSON_AddStringToObject(o, "armed", a->armed);
    cJSON_AddNumberToObject(o, "remaining_s", remaining(a));
    if (*a->changed_by) cJSON_AddStringToObject(o, "changed_by", a->changed_by);
    return o;
}

/* ---- running ---- */

static bool watched(const hub_alarm_t *a, const char *mode, const char *id)
{
    const cJSON *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(a->cfg, "sensors"), mode))
    {
        if (!strcmp(x->valuestring, id)) return true;
    }
    return false;
}

static void trigger(hub_alarm_t *a, const char *by)
{
    a->until = a->now + (uint32_t)int_of(a->cfg, "trigger_s", 180);
    if (!*a->armed) snprintf(a->armed, sizeof(a->armed), "disarmed");
    set_state(a, "triggered", by);
    sirens(a, true);
}

void hub_alarm_on_state(hub_alarm_t *a, const char *entity_id, const char *state)
{
    if (!enabled(a) || !entity_id || !state || strcmp(state, "on")) return;
    if (!is_armed(a->state) || !watched(a, a->state, entity_id)) return;
    int delay = !strcmp(a->state, "armed_night") ? 0 : int_of(a->cfg, "entry_delay_s", 30);
    if (delay > 0) {
        a->until = a->now + (uint32_t)delay;
        set_state(a, "pending", entity_id);
    } else {
        trigger(a, entity_id);
    }
}

void hub_alarm_tick(hub_alarm_t *a, uint32_t now_s)
{
    a->now = now_s;
    if (a->until > now_s) return;
    if (!strcmp(a->state, "arming")) {
        set_state(a, a->armed, NULL);
    } else if (!strcmp(a->state, "pending")) {
        trigger(a, NULL);
    } else if (!strcmp(a->state, "triggered")) {
        sirens(a, false);
        set_state(a, !strcmp(a->armed, "disarmed") ? "disarmed" : a->armed, NULL);
    }
}

/* ---- provider ---- */

static int p_count(void *ctx) { return enabled(ctx) ? 1 : 0; }

static int p_device(void *ctx, int i, hub_device_t *dev, hub_entity_t *ents, int max)
{
    hub_alarm_t *a = ctx;
    if (i != 0 || !enabled(a)) return -1;
    memset(dev, 0, sizeof(*dev));
    snprintf(dev->id, sizeof(dev->id), DEVICE_ID);
    snprintf(dev->name, sizeof(dev->name), "%s", str_of(a->cfg, "name") ? str_of(a->cfg, "name") : "Alarm");
    snprintf(dev->model, sizeof(dev->model), "Alarm panel");
    if (max < 1) return 0;
    hub_entity_t *e = &ents[0];
    memset(e, 0, sizeof(*e));
    snprintf(e->unique_id, sizeof(e->unique_id), ENTITY_ID);
    snprintf(e->device_id, sizeof(e->device_id), DEVICE_ID);
    snprintf(e->name, sizeof(e->name), "%s", dev->name);
    e->domain = "alarm_control_panel";
    e->supported_features = ARM_HOME | ARM_AWAY | ARM_NIGHT | TRIGGER;
    return 1;
}

static bool p_state(void *ctx, const char *uid, char *st, size_t len, cJSON *attrs)
{
    hub_alarm_t *a = ctx;
    if (strcmp(uid, ENTITY_ID) || !enabled(a)) return false;
    snprintf(st, len, "%s", a->state);
    if (attrs) {
        const char *pin = str_of(a->cfg, "pin");
        if (pin && *pin) cJSON_AddStringToObject(attrs, "code_format", "number");
        cJSON_AddBoolToObject(attrs, "code_arm_required", pin && *pin && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(a->cfg, "code_arm_required")));
        if (*a->changed_by) cJSON_AddStringToObject(attrs, "changed_by", a->changed_by);
        if (!strcmp(a->state, "arming") || !strcmp(a->state, "pending") || !strcmp(a->state, "triggered")) {
            cJSON_AddStringToObject(attrs, "next_state", !strcmp(a->state, "pending") ? "triggered" : a->armed);
            cJSON_AddNumberToObject(attrs, "remaining", remaining(a));
        }
    }
    return true;
}

/* the code, when one is needed: HUB_OK, or HUB_ERR_INVALID (wrong / missing / locked out) */
static hub_result_t code_check(hub_alarm_t *a, const cJSON *data, bool needed)
{
    const char *pin = str_of(a->cfg, "pin");
    if (!needed || !pin || !*pin) return HUB_OK;
    if (a->locked_until > a->now) return HUB_ERR_BUSY;
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(data, "code");
    char given[16] = "";
    if (cJSON_IsString(c)) snprintf(given, sizeof(given), "%s", c->valuestring);
    else if (cJSON_IsNumber(c)) snprintf(given, sizeof(given), "%d", (int)c->valuedouble);
    if (!strcmp(given, pin)) {
        a->bad_codes = 0;
        return HUB_OK;
    }
    if (++a->bad_codes >= BAD_CODES_MAX) {
        a->bad_codes = 0;
        a->locked_until = a->now + LOCK_S;
    }
    return HUB_ERR_INVALID;
}

static hub_result_t p_service(void *ctx, const char *uid, const char *svc, const cJSON *data)
{
    hub_alarm_t *a = ctx;
    if (strcmp(uid, ENTITY_ID) || !enabled(a)) return HUB_ERR_NOT_FOUND;
    const char *dot = strchr(svc, '.');
    if (!dot || strncmp(svc, "alarm_control_panel.", 20)) return HUB_ERR_NOT_SUPPORTED;
    const char *name = dot + 1;
    char by[48] = "keypad";
    if (str_of(data, "_automation")) snprintf(by, sizeof(by), "automation %s", str_of(data, "_automation"));
    bool arm_code = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(a->cfg, "code_arm_required"));
    hub_result_t r;
    if (!strcmp(name, "alarm_disarm")) {
        if ((r = code_check(a, data, true)) != HUB_OK) return r;
        if (!strcmp(a->state, "triggered")) sirens(a, false);
        a->armed[0] = 0;
        set_state(a, "disarmed", by);
        return HUB_OK;
    }
    if (!strcmp(name, "alarm_trigger")) {
        trigger(a, by);
        return HUB_OK;
    }
    const char *mode = !strcmp(name, "alarm_arm_away") ? "armed_away" : !strcmp(name, "alarm_arm_home") ? "armed_home"
                     : !strcmp(name, "alarm_arm_night") ? "armed_night" : NULL;
    if (!mode) return HUB_ERR_NOT_SUPPORTED;
    if ((r = code_check(a, data, arm_code)) != HUB_OK) return r;
    if (!strcmp(a->state, "triggered") || !strcmp(a->state, "pending")) return HUB_ERR_BUSY; /* disarm first */
    snprintf(a->armed, sizeof(a->armed), "%s", mode);
    /* from disarmed: the exit delay; changing between armed modes: at once; while arming: the
     * new mode at the end of the same delay */
    if (!strcmp(a->state, "arming")) {
        snprintf(a->changed_by, sizeof(a->changed_by), "%s", by);
        if (a->hooks.changed) a->hooks.changed(a->hooks.ctx, ENTITY_ID);
        return HUB_OK;
    }
    int delay = !strcmp(a->state, "disarmed") ? int_of(a->cfg, "arm_delay_s", 60) : 0;
    if (delay > 0) {
        a->until = a->now + (uint32_t)delay;
        set_state(a, "arming", by);
    } else {
        set_state(a, mode, by);
    }
    return HUB_OK;
}

void hub_alarm_init(hub_alarm_t *a, const hub_alarm_hooks_t *hooks)
{
    memset(a, 0, sizeof(*a));
    if (hooks) a->hooks = *hooks;
    defaults(a);
    snprintf(a->state, sizeof(a->state), "disarmed");
    a->provider = (hub_provider_t){.prefix = "alarm_", .device_count = p_count, .device = p_device,
                                   .state = p_state, .service = p_service, .ctx = a};
}

void hub_alarm_free(hub_alarm_t *a)
{
    cJSON_Delete(a->cfg);
    a->cfg = NULL;
}
