/*
 * The Z-Wave provider of the hub model (hub_provider.h): Z-Wave nodes and values as Home
 * Assistant-shaped devices and entities, and HA service calls as Z-Wave commands.
 *
 * Ids (home = Home ID as 8 hex digits):
 *   device   zwave_<home>_<node>             the controller itself: zwave_<home>
 *   entity   zwave_<home>_<node>_<ep>_<cc>_<prop>_<prop2>   one per exposed value
 *            zwave_<home>_<node>_x_<key>     status, rssi, identify, refresh, battery_low
 *            zwave_<home>_gw_<key>           controller: include, exclude, stop, heal, backup
 *
 * The same mapping drives the MQTT discovery in zw_mqtt.c (zw_entity_domain).
 * All calls run in the controller (driver) task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_provider.h"
#include "zw_ctrl.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

/* HA domain of a value, NULL if it isn't exposed as an entity. */
const char *zw_entity_domain(const zw_node_t *n, const zw_value_t *v);
/* HA device class of a sensor / meter / battery value (NULL = none) */
const char *zw_entity_sensor_class(const zw_value_t *v);
/* Does a Notification value (type = prop, event = value) mean "on" for its binary sensor? */
bool zw_entity_notification_on(uint8_t type, int32_t event);
const char *zw_entity_notification_class(uint8_t type);
/* HA device class of a Binary Sensor / Notification value, from its type or the device model */
const char *zw_entity_binary_class(const zw_node_t *n, const zw_value_t *v);

void zw_entity_device(const zw_ctrl_t *c, const zw_node_t *n, hub_device_t *out);
void zw_entity_gateway_device(const zw_ctrl_t *c, hub_device_t *out);

/* A node's entities, at most max; returns how many. */
int zw_entity_list(const zw_ctrl_t *c, const zw_node_t *n, hub_entity_t *out, int max);
int zw_entity_gateway_list(const zw_ctrl_t *c, hub_entity_t *out, int max);
#define ZW_ENTITY_MAX (ZW_MAX_VALUES + 8)

/* Current HA state of an entity into state (and attributes into attrs, if not NULL).
 * Returns false if there is no such entity. */
bool zw_entity_state(const zw_ctrl_t *c, const char *unique_id, char *state, size_t len, struct cJSON *attrs);

/* Carry out a HA service call on an entity ("light.turn_on", data may be NULL). */
hub_result_t zw_entity_service(zw_ctrl_t *c, const char *unique_id, const char *service, const struct cJSON *data);

/* The device an entity belongs to (false if the id isn't one of ours), and whether a device id
 * is one of ours. */
bool zw_entity_device_of(const zw_ctrl_t *c, const char *unique_id, char *device_id, size_t len);
bool zw_entity_device_exists(const zw_ctrl_t *c, const char *device_id);

/* ---- event bridge: controller events -> hub sink ---- */
typedef struct {
    int count;
    uint16_t id[ZW_MAX_NODES];
    uint32_t sig[ZW_MAX_NODES]; /* hash of the entity list last announced */
} zw_entity_bridge_t;

void zw_entity_bridge_init(zw_entity_bridge_t *b);
/* Announce the controller and every node with their states (after the engine connects, or
 * when the controller becomes ready). */
void zw_entity_sync_all(zw_ctrl_t *c, zw_entity_bridge_t *b, const hub_sink_t *sink);
/* Call from the controller's event hook. */
void zw_entity_on_event(zw_ctrl_t *c, zw_entity_bridge_t *b, const hub_sink_t *sink, const zw_event_t *ev);

/* ---- change feed: the bridge's output kept for a hub app to poll (GET /api/hub/changes) ---- */
#define ZW_HUB_FEED_LEN 128

typedef enum { ZW_HUB_STATE = 1, ZW_HUB_EVENT, ZW_HUB_DEVICE, ZW_HUB_DEVICE_REMOVED } zw_hub_change_kind_t;

typedef struct {
    uint32_t seq;
    uint8_t kind;
    char id[HUB_ID_LEN]; /* entity id (state, event) or device id */
    char text[48];       /* state, or event type */
    char *json;          /* attributes / event data, malloc'd, NULL = none */
} zw_hub_change_t;

typedef struct zw_hub_feed {
    zw_hub_change_t recs[ZW_HUB_FEED_LEN];
    uint32_t next_seq; /* first change is 1 */
    zw_entity_bridge_t bridge;
    const hub_sink_t *tap; /* also told every state and event (automations), NULL = none */
} zw_hub_feed_t;

void zw_hub_feed_init(zw_hub_feed_t *f);
/* Call from the controller's event hook (on the controller's task). */
void zw_hub_feed_on_event(zw_ctrl_t *c, zw_hub_feed_t *f, const zw_event_t *ev);
/* {"seq": last, "resync": bool, "changes": [...]} for changes after `since`. resync = some were
 * lost (or since is from before a restart): re-read /api/hub/devices. */
struct cJSON *zw_hub_feed_json(const zw_hub_feed_t *f, uint32_t since);
/* Changes from other providers (hub_provider.h), on the same task as zw_hub_feed_on_event. */
void zw_hub_feed_state(zw_hub_feed_t *f, const char *entity_id, const char *state, const struct cJSON *attrs);
void zw_hub_feed_device(zw_hub_feed_t *f, const char *device_id, bool removed);

#ifdef __cplusplus
}
#endif
