/*
 * Tuya devices on the home network (tuya.c): their discovery broadcasts, heard on UDP 6666 /
 * 6667, say each one's device id, product and protocol version, with no key needed.
 * The ones added (with their local key) are a hub provider, "tuya_<n>" (tuya_model.h):
 *   GET  /api/tuya                {"heard":[{"ip","dev_id","product","version","name"?,"heard_s","added"?}],
 *                                  "devices":[ty_list_json, no keys]}
 *   POST /api/tuya                {"dev_id","key","name"?,"ip"?}: adds one once it answers with that key;
 *                                 {"id", "name"? "key"? "ip"?}: changes one
 *   POST /api/tuya/<id>/delete
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"
#include "esp_err.h"
#include "hub_provider.h"
#include "tuya_proto.h"

const hub_provider_t *tuya_init(void); /* before tuya_start */
esp_err_t tuya_start(void);
cJSON *tuya_backup_json(void); /* with keys */
bool tuya_restore_json(const cJSON *arr);
/* a device added at this address (or whose broadcast came from it) */
bool tuya_knows(const char *ip);
int tuya_api(const char *method, const char *path, const char *body, char **out);
/* what the device at this address said in its broadcast, false = nothing heard */
bool tuya_lookup(const char *ip, tuya_found_t *out);
