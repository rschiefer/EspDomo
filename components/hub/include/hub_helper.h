/* Helpers (like Home Assistant's input_boolean, input_select and timer): entities that belong to
 * no device, made by the user to hold a bit of state for automations and the dashboard.
 *
 * {"id":"h1", "name":"Guest mode",  "type":"input_boolean"}
 * {"id":"h2", "name":"House mode",  "type":"input_select", "options":["Home","Away","Night","Vacation"]}
 * {"id":"h3", "name":"Porch light", "type":"timer", "duration_s":300}
 *
 * input_boolean  "on" / "off"; input_boolean.turn_on / turn_off / toggle
 * input_select   one of its options; input_select.select_option {"option"}, select_next,
 *                select_previous, select_first, select_last
 * timer          "idle" / "active" / "paused"; timer.start {"duration"?: seconds}, pause,
 *                cancel, finish. When it runs out (or on finish) it goes idle and fires the event
 *                "finished" (an automation's event trigger); cancel goes idle without it.
 *
 * Each helper is a hub device "helper_<id>" with one entity "helper_<id>_state", given to the
 * engine as a provider. States survive a restart (they are saved with the definitions); a timer
 * that ran out while the hub was off finishes at start-up.
 *
 * Not thread-safe: one task (the firmware's driver task) uses it. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_provider.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define HUB_HELPER_MAX         24
#define HUB_HELPER_MAX_OPTIONS 10

typedef struct {
    void (*save)(void *ctx, const char *json);
    /* a helper's state changed (the firmware tells the change feed) */
    void (*changed)(void *ctx, const char *entity_id);
    /* a timer finished */
    void (*event)(void *ctx, const char *entity_id, const char *event_type);
    void *ctx;
} hub_helper_hooks_t;

typedef struct hub_helper {
    struct cJSON *list;   /* array of definitions, each with its "state" (and a timer's times) */
    hub_helper_hooks_t hooks;
    int next_id;
    int64_t now;          /* seconds, from hub_helper_tick */
    hub_provider_t provider; /* prefix "helper_", ctx = this */
} hub_helper_t;

void hub_helper_init(hub_helper_t *h, const hub_helper_hooks_t *hooks);
void hub_helper_free(hub_helper_t *h);
bool hub_helper_load(hub_helper_t *h, const char *json);
bool hub_helper_load_json(hub_helper_t *h, const struct cJSON *arr);
char *hub_helper_export(const hub_helper_t *h);
const struct cJSON *hub_helper_list(const hub_helper_t *h);

/* Add or replace (same "id"; keeps its state when that still fits). NULL on success with *id_out
 * set, else why not. */
const char *hub_helper_put(hub_helper_t *h, const struct cJSON *def, char *id_out, size_t id_len);
bool hub_helper_delete(hub_helper_t *h, const char *id);
/* {"helpers":[definition + "entity_id"]} */
struct cJSON *hub_helper_status_json(hub_helper_t *h);

/* The time (Unix seconds, or seconds since start before the clock is set: timers started then
 * move along when it is set): runs the timers. Call every second. */
void hub_helper_tick(hub_helper_t *h, int64_t now);

#ifdef __cplusplus
}
#endif
