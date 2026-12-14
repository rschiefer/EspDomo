/*
 * MQTT bridge (optional; off until a broker URI is configured). Topics: see zw_mqtt.h.
 * Publishes values and Home Assistant discovery, accepts <prefix>/node<id>/<key>/set.
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "zw_ctrl.h"

struct cJSON;

esp_err_t mqtt_start(void);
/* Save settings and (re)start the client. uri NULL or "" disables MQTT. */
esp_err_t mqtt_configure(const char *uri, const char *user, const char *pass, const char *prefix,
                         bool discovery);
/* The broker on the hub (port 1883, user "espdomo", a password made up once): on, the hub's
 * own client connects to it and Home Assistant can too; off, MQTT is off. */
esp_err_t mqtt_broker_configure(bool on, const char *prefix, bool discovery);
/* What is wrong with these settings (for the user), NULL if nothing. mqtt_configure refuses
 * them with ESP_ERR_INVALID_ARG. */
const char *mqtt_config_problem(const char *uri, const char *user, const char *pass, const char *prefix);
void mqtt_status_json(struct cJSON *o);
/* a notification as JSON to <prefix>/notify (not retained), when connected */
void mqtt_publish_notification(const char *json);
/* Controller event hook: runs in the driver task, never blocks. */
void mqtt_on_event(zw_ctrl_t *c, const zw_event_t *ev);
/* A node is leaving the registry (driver task): clear its retained discovery configs, states
 * and availability, so Home Assistant drops the device. */
void mqtt_on_node_deleting(const zw_ctrl_t *c, const zw_node_t *n);
/* A hub entity's state (any provider; Z-Wave's are skipped, mqtt_on_event has them). Driver task. */
void mqtt_on_hub_state(const char *entity_id, const char *state, const struct cJSON *attrs);
