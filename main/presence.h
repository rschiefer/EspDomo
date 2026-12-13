/*
 * Presence: phones on the home network, home or away (presence_model.h), watched by the
 * "presence" task through ARP (lan.c): nothing to install on the phone.
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "hub_provider.h"

struct cJSON;

/* Loads the saved devices. Call before zw_driver_start (the provider is handed to it). */
const struct hub_provider *presence_init(void);
/* Is the device with this MAC already tracked? */
bool presence_knows(const char *mac);
/* Starts the task (needs the network). */
esp_err_t presence_start(void);
/* /api/presence...: returns the HTTP status, *out malloc'd JSON. Called on the web server task. */
int presence_api(const char *method, const char *path, const char *body, char **out);
/* For the full backup */
struct cJSON *presence_backup_json(void);
bool presence_restore_json(const struct cJSON *arr);
