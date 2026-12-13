/* Automations on hub entities, for any provider (like Home Assistant's automations).
 *
 * {"id":"a3", "name":"Door alarm", "enabled":true,
 *  "triggers":   [ {"type":"state",   "entity_id":"...", "to":"on", "from":"off", "for_s":0},
 *                  {"type":"numeric", "entity_id":"...", "attribute":"current_temperature",
 *                                     "above":20, "below":25, "for_s":60},
 *                  {"type":"event",   "entity_id":"...", "event_type":"pressed"},
 *                  {"type":"time",    "at":"07:30", "days":[1,2,3,4,5]},      (0 = Sunday)
 *                  {"type":"sun",     "event":"sunset", "offset_min":-30, "days":[...]} ],
 *  "conditions": [ {"type":"state",   "entity_id":"...", "state":"off"},
 *                  {"type":"numeric", "entity_id":"...", "above":..., "below":...},
 *                  {"type":"time",    "after":"22:00", "before":"06:00", "days":[...]},
 *                  {"type":"sun",     "state":"down"} ],                       (up / down)
 *  "actions":    [ {"service":"siren.turn_on", "entity_id":"...", "data":{...}},
 *                  {"service":"notify.notify", "data":{"title":"...", "message":"..."}},
 *                  {"delay_s":30} ]}
 *
 * Notify actions (notify.*, persistent_notification.*) need no entity; the call gets a copy of
 * data with "_automation" (its name), "_trigger" (the entity that set it off, "" for a time)
 * and "_state" (that entity's new state, the event type, or the time) for filling in the text.
 *
 * Any trigger starts the actions when all conditions hold. A state / numeric trigger fires on a
 * change into the match (not on the first state seen after a start), after for_s if given and
 * the match lasted. One run at a time per automation: a trigger while it runs (in a delay) is
 * ignored. Without a set clock, time triggers don't fire and time conditions fail.
 *
 * Not thread-safe: one task (the firmware's driver task) feeds and ticks it. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_provider.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define HUB_AUTO_MAX          32
#define HUB_AUTO_MAX_TRIGGERS 4
#define HUB_AUTO_MAX_CONDS    4
#define HUB_AUTO_MAX_ACTIONS  8
#define HUB_AUTO_MAX_FOR_S    (7 * 24 * 3600)

typedef struct {
    /* call a service on an entity (provider dispatch) */
    hub_result_t (*call)(void *ctx, const char *entity_id, const char *service, const struct cJSON *data);
    /* current state of an entity for conditions; false = unknown entity */
    bool (*state)(void *ctx, const char *entity_id, char *state, size_t len, struct cJSON *attrs);
    void (*save)(void *ctx, const char *json); /* the definitions changed */
    void (*log)(void *ctx, const char *text);  /* what ran, what failed */
    void *ctx;
} hub_auto_hooks_t;

typedef struct {
    uint32_t pending_until[HUB_AUTO_MAX_TRIGGERS]; /* ms, 0 = no for_s wait */
    bool pending[HUB_AUTO_MAX_TRIGGERS];
    int8_t next_action;                            /* running: the action to do next, -1 = idle */
    uint32_t resume_at;                            /* ms: end of a delay */
    int64_t last_triggered;                        /* unix time, 0 = never (or no clock) */
    char trig_entity[HUB_ID_LEN];                  /* what set off the current run */
    char trig_state[24];
} hub_auto_run_t;

typedef struct hub_auto {
    struct cJSON *list;        /* array of definitions */
    struct cJSON *last;        /* entity id -> {"s": state, "a": attributes} seen */
    hub_auto_run_t run[HUB_AUTO_MAX];
    hub_auto_hooks_t hooks;
    uint32_t now_ms;
    int64_t epoch;
    int32_t clock_key;         /* local day * 1440 + minute, -1 = no clock yet */
    int16_t sunrise, sunset;   /* today's, local minute of the day; -1 = not known (no location) */
    int next_id;
} hub_auto_t;

void hub_auto_init(hub_auto_t *a, const hub_auto_hooks_t *hooks);
void hub_auto_free(hub_auto_t *a);
/* Load saved / backed-up definitions (bad ones are skipped). false if it isn't a list. */
bool hub_auto_load(hub_auto_t *a, const char *json);
bool hub_auto_load_json(hub_auto_t *a, const struct cJSON *arr);
char *hub_auto_export(const hub_auto_t *a); /* caller frees */
const struct cJSON *hub_auto_list(const hub_auto_t *a);

/* Add or replace (same "id"). NULL on success with *id_out set (the new id), else why not. */
const char *hub_auto_put(hub_auto_t *a, const struct cJSON *def, char *id_out, size_t id_len);
bool hub_auto_delete(hub_auto_t *a, const char *id);
bool hub_auto_enable(hub_auto_t *a, const char *id, bool on);
/* Run the actions now (skips triggers and conditions). */
bool hub_auto_run(hub_auto_t *a, const char *id);
/* {"automations":[definition + "last_triggered", "running"]} */
struct cJSON *hub_auto_status_json(const hub_auto_t *a);

/* Inputs */
void hub_auto_on_state(hub_auto_t *a, const char *entity_id, const char *state, const struct cJSON *attrs);
void hub_auto_on_event(hub_auto_t *a, const char *entity_id, const char *event_type, const struct cJSON *data);
/* About once a second: time (ms, wrapping), unix time (0 = unknown) and the local clock
 * (local_day = days since 1970-01-01 of the local date, minute 0..1439; local_day < 1 = no clock). */
void hub_auto_tick(hub_auto_t *a, uint32_t now_ms, int64_t epoch, int32_t local_day, int minute_of_day);
/* Today's sunrise and sunset as local minutes of the day (-1 = not known: no location, or the
 * sun doesn't rise / set). Call when the day or the location changes. */
void hub_auto_set_sun(hub_auto_t *a, int sunrise, int sunset);

#ifdef __cplusplus
}
#endif
