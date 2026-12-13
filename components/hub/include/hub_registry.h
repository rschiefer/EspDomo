/* The user's settings for devices and entities, for any provider: names, device classes,
 * areas (rooms), hidden. Like Home Assistant's device / entity / area registries.
 *
 * The provider's own values stay as they are ("original_name"); the registry only stores what the
 * user changed. It is kept as JSON and handed to a save callback after every change.
 *
 *   {"v":1, "areas":["Kitchen", ...],
 *    "devices":  {"<device id>": {"name":"...", "area":"..."}},
 *    "entities": {"<entity id>": {"device":"<device id>", "name":"...", "device_class":"...",
 *                                 "area":"...", "hidden":true, "favorite":true}}}
 *
 * Not thread-safe: use it from one task (the firmware's driver task). */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "hub_provider.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define HUB_AREA_LEN      32
#define HUB_MAX_AREAS     48
#define HUB_MAX_OVERRIDES 512 /* devices + entities with settings */

typedef struct hub_registry {
    struct cJSON *root;
    void (*save)(void *ctx, const char *json); /* NULL = keep in memory only */
    void *ctx;
} hub_registry_t;

void hub_registry_init(hub_registry_t *r, void (*save)(void *ctx, const char *json), void *ctx);
void hub_registry_free(hub_registry_t *r);
/* Replace everything with a saved / exported registry. false (and unchanged) if it isn't one. */
bool hub_registry_load(hub_registry_t *r, const char *json);
bool hub_registry_load_json(hub_registry_t *r, const struct cJSON *obj);
/* The whole registry (for backups); the caller frees. */
char *hub_registry_export(const hub_registry_t *r);
const struct cJSON *hub_registry_root(const hub_registry_t *r);

/* Settings of one device / entity, NULL if the user changed nothing. */
const struct cJSON *hub_registry_device(const hub_registry_t *r, const char *device_id);
const struct cJSON *hub_registry_entity(const hub_registry_t *r, const char *entity_id);

/* Apply a patch: {"name": "...", "area": "..."} for a device; for an entity also
 * "device_class", "hidden" and "favorite". A field set to null or "" goes back to the provider's value.
 * A new area name is added to the area list. */
hub_result_t hub_registry_update_device(hub_registry_t *r, const char *device_id, const struct cJSON *patch);
hub_result_t hub_registry_update_entity(hub_registry_t *r, const char *entity_id, const char *device_id,
                                        const struct cJSON *patch);
/* A device left the network: drop its settings and its entities' settings. */
void hub_registry_forget_device(hub_registry_t *r, const char *device_id);

/* Areas */
int hub_registry_area_count(const hub_registry_t *r);
const char *hub_registry_area(const hub_registry_t *r, int i);
bool hub_registry_has_area(const hub_registry_t *r, const char *name);
hub_result_t hub_registry_add_area(hub_registry_t *r, const char *name);
/* Renames everywhere it is used. */
hub_result_t hub_registry_rename_area(hub_registry_t *r, const char *from, const char *to);
/* Put the areas in this order (names it doesn't list stay, after them). */
hub_result_t hub_registry_order_areas(hub_registry_t *r, const struct cJSON *names);
/* Devices and entities in it lose their area. */
hub_result_t hub_registry_delete_area(hub_registry_t *r, const char *name);

/* Effective values: the user's setting, else the provider's. */
const char *hub_registry_device_name(const hub_registry_t *r, const hub_device_t *d);
const char *hub_registry_device_area(const hub_registry_t *r, const hub_device_t *d);
const char *hub_registry_entity_name(const hub_registry_t *r, const hub_entity_t *e);
const char *hub_registry_entity_class(const hub_registry_t *r, const hub_entity_t *e);
/* entity's own area, else its device's */
const char *hub_registry_entity_area(const hub_registry_t *r, const hub_entity_t *e, const hub_device_t *d);
bool hub_registry_entity_hidden(const hub_registry_t *r, const hub_entity_t *e);
bool hub_registry_entity_favorite(const hub_registry_t *r, const hub_entity_t *e);

#ifdef __cplusplus
}
#endif
