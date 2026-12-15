/*
 * One-file backup of the whole hub, as JSON:
 *
 *   {"format": "espdomo-backup", "version": 1, "home_id": "1a2b3c4d",
 *    "stick": {"version": "Z-Wave 7.23", "size": 40960, "nvm": "<base64>"},
 *    "node_info": {"version": N, "size": S},
 *    "nodes": [{"id": 2, "info": "<base64 zw_node_info_t>"}, ...],
 *    "settings": {names, rooms and automations: the /api/export document},
 *    "platform": {...}}          (added by the firmware: time zone, MQTT...)
 *
 * Restoring it onto a stick (the same one, or a spare with the same Z-Wave firmware) writes the
 * NVM, and when the controller restarts with that Home ID the device records and automations
 * come back from the file instead of from flash, so devices need no new interview.
 *
 * Device records are stored as the raw zw_node_info_t; a file from a firmware with another
 * layout (node_info version/size) still restores the stick, names and automations, and the
 * devices are interviewed again.
 *
 * All calls run in the controller (driver) task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zw_ctrl.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define ZW_FULLBACKUP_FORMAT  "espdomo-backup"
#define ZW_FULLBACKUP_VERSION 1

/* The document for this controller and an NVM image of its stick (nvm_len bytes). */
struct cJSON *zw_fullbackup_export(const zw_ctrl_t *c, const uint8_t *nvm, size_t nvm_len);

/* Check a document before restoring it: format, version, Home ID, that the stick runs the same
 * Z-Wave firmware as the one it was taken from, and the NVM image. On success returns NULL and
 * *nvm (malloc'd, caller frees) / *nvm_len / *home_id; otherwise a reason for the user. */
const char *zw_fullbackup_check(const zw_ctrl_t *c, const struct cJSON *doc, uint8_t **nvm, size_t *nvm_len,
                                uint32_t *home_id);

/* The network a document is for (false: none, e.g. a settings-only file) and whether it carries
 * a stick image. */
bool zw_fullbackup_home(const struct cJSON *doc, uint32_t *home_id, bool *has_stick);

/* From the load_nodes hook, instead of the flash registry, once a restore has restarted the
 * controller: when doc is for home_id, restores the device records (if their layout matches),
 * names and automations, and saves them through the hooks. Returns the number of device
 * records restored, or -1 if doc is for another network (load from flash as usual). */
int zw_fullbackup_load(zw_ctrl_t *c, const struct cJSON *doc, uint32_t home_id);

/* base64 (standard alphabet, padded). encode returns a malloc'd string; decode returns
 * malloc'd bytes and their count, or NULL on bad input. */
char *zw_base64_encode(const uint8_t *data, size_t len);
uint8_t *zw_base64_decode(const char *s, size_t *len);

#ifdef __cplusplus
}
#endif
