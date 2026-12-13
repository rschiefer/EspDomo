/*
 * Tasmota and Shelly Wi-Fi relays: a hub provider (netplug_model.h) read and switched by the
 * "netplug" task over plain HTTP on the home network (no cloud, no keys).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "hub_provider.h"

struct cJSON;

/* Loads the saved devices. Call before zw_driver_start (the provider is handed to it). */
const struct hub_provider *netplug_init(void);
/* Starts the task (needs the network). */
esp_err_t netplug_start(void);
/* Is the device at this address (or with this MAC, "" = unknown) already added? */
bool netplug_knows(const char *ip, const char *mac);
/* Asks the web server at ip what it is (short timeouts; for the network scan, any task that
 * doesn't write flash): "tasmota", "shelly" or NULL, and its own name into name ("" = none). */
const char *netplug_probe(const char *ip, char *name, size_t name_len);
/* /api/plugs...: returns the HTTP status, *out malloc'd JSON. Called on the web server task. */
int netplug_api(const char *method, const char *path, const char *body, char **out);
/* For the full backup */
struct cJSON *netplug_backup_json(void);
bool netplug_restore_json(const struct cJSON *arr);
