/*
 * MQTT mapping (transport-agnostic, runs in the controller thread):
 *
 *   <prefix>/status                              "online" / "offline" (retained, LWT)
 *   <prefix>/node<id>/status                     "online" / "offline" (dead node), retained
 *   <prefix>/node<id>/<ep>_<cc>_<prop>_<prop2>   value, as a decimal number (retained, except
 *                                                key presses; Central Scene = HA event entity)
 *   <prefix>/node<id>/<key>/set                  set it: number, or ON/OFF, or a thermostat
 *                                                mode name or number; setpoints in degrees
 *   <prefix>/node<id>/diag                       {"status","rssi"} (retained)
 *   <prefix>/node<id>/identify|refresh/set       buttons
 *   <discovery>/<component>/<object id>/config   Home Assistant discovery (retained)
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "zw_ctrl.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

/* State topic and payload of a value. */
void zw_mqtt_state_topic(const char *prefix, uint16_t node, const zw_value_t *v, char *buf, size_t len);
void zw_mqtt_state_payload(const zw_value_t *v, char *buf, size_t len);
/* State messages are retained, except key presses (Central Scene, Scene Activation): those are
 * sent only live, so a reconnect doesn't replay the last press. */
bool zw_mqtt_value_retained(const zw_value_t *v);
/* Per-node availability: a dead node is "offline", anything else "online". */
void zw_mqtt_node_status_topic(const char *prefix, uint16_t node, char *buf, size_t len);
const char *zw_mqtt_node_status_payload(const zw_node_t *n);

/* Home Assistant discovery for one value: fills topic and returns the config object (caller
 * deletes), or NULL if the value isn't exposed. */
struct cJSON *zw_mqtt_discovery(const zw_ctrl_t *c, const char *prefix, const char *disc_prefix,
                                const zw_node_t *n, const zw_value_t *v, char *topic, size_t topic_len);

/* Hash of what goes into a discovery config's device block and entity names (name, location,
 * manufacturer/product, app version, endpoint count), never 0: when it changes (rename, finished
 * interview) the node's configs are announced again. Status changes leave it alone. */
uint32_t zw_mqtt_device_signature(const zw_node_t *n);

/* Just the discovery topic of a value; false if the value isn't exposed. Publishing an empty
 * retained message there removes the entity from Home Assistant (node removed). */
bool zw_mqtt_discovery_topic(const zw_ctrl_t *c, const char *disc_prefix, const zw_node_t *n, const zw_value_t *v,
                             char *topic, size_t topic_len);

/* Values the thermostat's climate entity (on its Thermostat Mode value) reads: setpoints,
 * operating state, air temperature. When one first appears, announce the mode value again. */
bool zw_mqtt_climate_input(const zw_value_t *v);
/* The climate entity's own setpoint topics: <prefix>/node<id>/climate<ep>/{target,low,high}, and
 * their payloads for the current mode ("None" where they don't apply). Republish them when the
 * mode or a setpoint changes. Their /set topics go through zw_mqtt_handle_set. */
void zw_mqtt_climate_topic(const char *prefix, uint16_t node, uint8_t ep, const char *which, char *buf, size_t len);
void zw_mqtt_climate_payloads(const zw_node_t *n, uint8_t ep, char *target, char *low, char *high, size_t len);

/* Per-node entities that aren't a value: node status and signal strength (diagnostics, from
 * <prefix>/node<id>/diag), Identify and Refresh buttons (<prefix>/node<id>/<cmd>/set) and a
 * low-battery sensor. Entity i of ZW_MQTT_NODE_EXTRAS: fills topic and returns the config
 * (caller deletes), or NULL if the node doesn't have it (no Indicator, no battery). */
#define ZW_MQTT_NODE_EXTRAS 5
struct cJSON *zw_mqtt_node_extra(const zw_ctrl_t *c, const char *prefix, const char *disc_prefix,
                                 const zw_node_t *n, int i, char *topic, size_t topic_len);
void zw_mqtt_node_diag_topic(const char *prefix, uint16_t node, char *buf, size_t len);
/* {"status": "alive"|"asleep"|"dead"|..., "rssi": dBm or null} */
struct cJSON *zw_mqtt_node_diag(const zw_node_t *n);

/* The controller's own Home Assistant device: diagnostic sensors fed from
 * <prefix>/gateway/state (JSON) and buttons on <prefix>/gateway/<cmd>/set
 * (include, exclude, stop, heal, backup). Entity i of ZW_MQTT_GATEWAY_ENTITIES: fills topic
 * and returns the config (caller deletes), NULL past the end. */
#define ZW_MQTT_GATEWAY_ENTITIES 11
/* the event types of the gateway's Notification event entity, NULL-terminated */
extern const char *const ZW_MQTT_NOTIFY_TYPES[];
struct cJSON *zw_mqtt_gateway_discovery(const zw_ctrl_t *c, const char *prefix, const char *disc_prefix, int i,
                                        const char *sw_version, char *topic, size_t topic_len);
void zw_mqtt_gateway_state_topic(const char *prefix, char *buf, size_t len);
/* {"home_id","nodes","inclusion","healing"}: the platform adds uptime_s, heap_kb, rssi. */
struct cJSON *zw_mqtt_gateway_state(const zw_ctrl_t *c);

/* Handle a message on <prefix>/node<id>/<key>/set or <prefix>/gateway/<cmd>/set. Returns ZW_ERR_INVALID if the topic or
 * payload isn't understood. */
zw_status_t zw_mqtt_handle_set(zw_ctrl_t *c, const char *prefix, const char *topic, const char *payload,
                               size_t payload_len);

#ifdef __cplusplus
}
#endif
