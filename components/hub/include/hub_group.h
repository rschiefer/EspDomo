/* Device groups (like Home Assistant's groups): several entities shown and used as one.
 *
 * {"id":"g2", "name":"All doors", "type":"binary_sensor", "mode":"any",
 *  "device_class":"door", "members":["zwave_..._2_0_48_0_0", "..."]}
 *
 * type        what the group is (its entity's domain) and what it does:
 *   binary_sensor  on when any member is on ("mode":"all": when all are)
 *   switch         members that turn on/off (switches, lights, sirens, fans): turn_on / turn_off /
 *                  toggle all of them; on when any is on (or all)
 *   light          lights: turn_on (with brightness) / turn_off / toggle all of them
 *   cover          open / close / stop all of them; open when any is open (or all)
 *   presence       phones (device_tracker): "home" when anyone is home ("mode":"all": when
 *                  everyone is), else "not_home"; shown as a device_tracker
 * device_class  optional, for binary_sensor groups (door, motion, ...)
 *
 * Each group is a hub device "group_<id>" with one entity "group_<id>_state", given to the
 * engine as a provider (hub_group_provider). Its state follows its members: the firmware feeds
 * every state change to hub_group_on_state, and the changed hook says when a group's state moved.
 * Groups can't hold groups.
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

#define HUB_GROUP_MAX         24
#define HUB_GROUP_MAX_MEMBERS 16

typedef struct {
    hub_result_t (*call)(void *ctx, const char *entity_id, const char *service, const struct cJSON *data);
    bool (*state)(void *ctx, const char *entity_id, char *state, size_t len, struct cJSON *attrs);
    void (*save)(void *ctx, const char *json);
    /* a group entity's state changed (the firmware tells the change feed) */
    void (*changed)(void *ctx, const char *entity_id);
    void *ctx;
} hub_group_hooks_t;

typedef struct hub_group {
    struct cJSON *list;                 /* array of definitions */
    char last[HUB_GROUP_MAX][16];       /* state last reported per group (by list position) */
    hub_group_hooks_t hooks;
    int next_id;
    hub_provider_t provider;            /* prefix "group_", ctx = this */
} hub_group_t;

void hub_group_init(hub_group_t *g, const hub_group_hooks_t *hooks);
void hub_group_free(hub_group_t *g);
bool hub_group_load(hub_group_t *g, const char *json);
bool hub_group_load_json(hub_group_t *g, const struct cJSON *arr);
char *hub_group_export(const hub_group_t *g);
const struct cJSON *hub_group_list(const hub_group_t *g);

/* Add or replace (same "id"). NULL on success with *id_out set, else why not. */
const char *hub_group_put(hub_group_t *g, const struct cJSON *def, char *id_out, size_t id_len);
bool hub_group_delete(hub_group_t *g, const char *id);
/* {"groups":[definition + "entity_id", "state"]} */
struct cJSON *hub_group_status_json(hub_group_t *g);

/* Every state change of any entity. */
void hub_group_on_state(hub_group_t *g, const char *entity_id);

#ifdef __cplusplus
}
#endif
