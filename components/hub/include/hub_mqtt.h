/*
 * Every hub entity that isn't Z-Wave's (Kasa / Tuya / Tasmota / Shelly plugs, cameras' motion,
 * the Bluetooth bulb, phones, groups, helpers, scenes, the alarm panel) as Home Assistant MQTT
 * entities: the discovery config, the state message, and a command back into a hub service call.
 * Z-Wave's own are zw_mqtt.h. Plain C, no ESP-IDF.
 *
 * Topics, under the bridge prefix ("zwave"):
 *   <prefix>/hub/<entity id>/state   {"state":"on","attrs":{...}}  (a light: HA's JSON light form)
 *   <prefix>/hub/<entity id>/set     what HA sends: ON / OFF, a JSON light command, an option...
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "hub_provider.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

typedef struct {
    const char *prefix;      /* "zwave" */
    const char *disc_prefix; /* "homeassistant" */
    const char *hub_id;      /* "espdomo_1a2b3c4d": the hub's own HA device (via_device, ids), "" = none */
} hub_mqtt_ctx_t;

/* The HA component an entity becomes ("switch", "light"...), NULL = not bridged */
const char *hub_mqtt_component(const hub_entity_t *e);

/* Discovery config and its topic. name / dev_name / area: the user's (registry) names, NULL = the
 * entity's own. attrs: its current attributes (a light's colour modes, a select's options, a
 * number's range), may be NULL. NULL = not bridged. */
struct cJSON *hub_mqtt_discovery(const hub_mqtt_ctx_t *x, const hub_device_t *d, const hub_entity_t *e,
                                 const char *name, const char *dev_name, const char *area,
                                 const struct cJSON *attrs, char *topic, size_t topic_len);

void hub_mqtt_state_topic(const char *prefix, const char *entity_id, char *buf, size_t len);
/* The state message (caller frees with free()) */
char *hub_mqtt_state_payload(const hub_entity_t *e, const char *state, const struct cJSON *attrs);

/* A second, plain state message some entities need (a device_tracker reads its payload as the
 * zone's name: "home" / "not_home" / "None"); false = none for this entity */
bool hub_mqtt_plain_state(const char *prefix, const hub_entity_t *e, const char *state, char *topic, size_t topic_len,
                          char *payload, size_t payload_len);

/* "<prefix>/hub/<id>/set" -> the entity id; false = not one of these topics */
bool hub_mqtt_command_entity(const char *prefix, const char *topic, char *id, size_t len);
/* What HA sent, as a hub service call: "light.turn_on" and its data (caller deletes).
 * false = not a command this entity takes. */
bool hub_mqtt_command(const hub_entity_t *e, const char *payload, size_t len, char *service, size_t service_len,
                      struct cJSON **data);

#ifdef __cplusplus
}
#endif
