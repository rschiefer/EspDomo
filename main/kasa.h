/*
 * TP-Link Kasa Wi-Fi plugs and switches: a hub provider (kasa_model.h) read and switched by the
 * "kasa" task over the home network (TCP 9999, no cloud account).
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "hub_provider.h"

struct cJSON;

/* Loads the saved plugs. Call before zw_driver_start (the provider is handed to it). */
const struct hub_provider *kasa_init(void);
/* Is the plug at this address (or with this MAC, "" = unknown) already added? */
bool kasa_knows(const char *ip, const char *mac);
/* Starts the task (needs the network). */
esp_err_t kasa_start(void);
/* /api/kasa...: returns the HTTP status, *out malloc'd JSON. Called on the web server task. */
int kasa_api(const char *method, const char *path, const char *body, char **out);
/* For the full backup */
struct cJSON *kasa_backup_json(void);
bool kasa_restore_json(const struct cJSON *arr);
