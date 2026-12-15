/*
 * Notifications: kept on the hub for the dashboard's bell (hub_notify.h), and optionally pushed to
 * a phone (ntfy) or a web hook, and to MQTT (<prefix>/notify) when that is set up.
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

struct cJSON;

esp_err_t notify_init(void);
/* Any task. title may be NULL/"" ("EspDomo"). */
void notify_send(const char *title, const char *message);
/* The same, with the MQTT event type (zw_mqtt.h ZW_MQTT_NOTIFY_TYPES: "low_battery"...) and the
 * device it is about (NULL = none), for Home Assistant automations. */
void notify_send_event(const char *title, const char *message, const char *event_type, const char *device);
/* /api/notify...: returns the HTTP status, *out malloc'd JSON. Called on the web server task. */
int notify_api(const char *method, const char *path, const char *body, char **out);
/* the change counter, for the dashboard to notice new ones (in /api/hub/changes) */
unsigned notify_seq(void);

/* the push settings, for the full backup */
struct cJSON *notify_backup_json(void);
bool notify_restore_json(const struct cJSON *o);
