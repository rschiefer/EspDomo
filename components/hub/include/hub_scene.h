/* Scenes (like Home Assistant's): the states several entities should be in, set all at once.
 *
 * {"id":"s1", "name":"Movie night", "entities":[
 *    {"entity_id":"zwave_..._4_0_38_0_0", "domain":"light",   "state":"on", "brightness":60},
 *    {"entity_id":"mesh_..._light",       "domain":"light",   "state":"on", "color_temp_kelvin":2700},
 *    {"entity_id":"zwave_..._8_0_38_0_0", "domain":"cover",   "state":"closed", "position":0},
 *    {"entity_id":"helper_h2_state",      "domain":"input_select", "state":"Night"} ]}
 *
 * What each entry becomes when the scene is turned on (the entity's own services):
 *   light          off: light.turn_off; on: light.turn_on with brightness (0..255) and/or
 *                  color_temp_kelvin when given
 *   switch, siren, input_boolean, fan   on / off: <domain>.turn_on / turn_off (a fan's
 *                  percentage: fan.set_percentage)
 *   cover          position: cover.set_cover_position; else open / closed: open_cover / close_cover
 *   climate        climate.set_hvac_mode (the state) and climate.set_temperature when given
 *   input_select   input_select.select_option (the state)
 *   number         number.set_value (the state)
 *   lock           locked / unlocked: lock.lock / lock.unlock
 *
 * Each scene is a hub device "scene_<id>" with one entity "scene_<id>_state" (domain "scene"):
 * scene.turn_on sets it; its state is when it was last turned on (ISO 8601 UTC) or "unknown".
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

#define HUB_SCENE_MAX          24
#define HUB_SCENE_MAX_ENTITIES 32

typedef struct {
    hub_result_t (*call)(void *ctx, const char *entity_id, const char *service, const struct cJSON *data);
    void (*save)(void *ctx, const char *json);
    /* a scene was turned on (its state changed) */
    void (*changed)(void *ctx, const char *entity_id);
    int64_t (*now)(void *ctx); /* Unix seconds, 0 = not known */
    void *ctx;
} hub_scene_hooks_t;

typedef struct hub_scene {
    struct cJSON *list;              /* array of definitions */
    int64_t last[HUB_SCENE_MAX];     /* when each was last turned on (by list position), 0 = not yet */
    hub_scene_hooks_t hooks;
    int next_id;
    hub_provider_t provider;         /* prefix "scene_", ctx = this */
} hub_scene_t;

void hub_scene_init(hub_scene_t *s, const hub_scene_hooks_t *hooks);
void hub_scene_free(hub_scene_t *s);
bool hub_scene_load(hub_scene_t *s, const char *json);
bool hub_scene_load_json(hub_scene_t *s, const struct cJSON *arr);
char *hub_scene_export(const hub_scene_t *s);
const struct cJSON *hub_scene_list(const hub_scene_t *s);

/* Add or replace (same "id"). NULL on success with *id_out set, else why not. */
const char *hub_scene_put(hub_scene_t *s, const struct cJSON *def, char *id_out, size_t id_len);
bool hub_scene_delete(hub_scene_t *s, const char *id);
/* {"scenes":[definition + "entity_id", "last_activated"?]} */
struct cJSON *hub_scene_status_json(hub_scene_t *s);
/* Turn a scene on by its id ("s1"); the number of entries whose service failed in *failed. */
hub_result_t hub_scene_activate(hub_scene_t *s, const char *id, int *failed);

#ifdef __cplusplus
}
#endif
