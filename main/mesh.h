/*
 * Bluetooth Mesh lights (meshlight_model.h): the hub joins bulbs to its own mesh and controls
 * them with the standard lighting models. Bluetooth comes on when the first light is looked
 * for or added, and stays on from then on.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "hub_provider.h"

struct cJSON;

/* Loads the saved lights. Call before zw_driver_start (the provider is handed to it). */
const struct hub_provider *mesh_init(void);
/* Starts the task; Bluetooth comes on now if there are lights. */
esp_err_t mesh_start(void);
/* /api/mesh...: returns the HTTP status, *out malloc'd JSON. Called on the web server task. */
int mesh_api(const char *method, const char *path, const char *body, char **out);

/* Sharing Bluetooth with the scan (scan.c). Hold the lock while using Bluetooth yourself;
 * while the mesh runs, scan through it instead. */
void mesh_bt_lock(void);
void mesh_bt_unlock(void);
bool mesh_running(void);
typedef void (*mesh_adv_cb_t)(const uint8_t addr_msb[6], bool random, bool connectable, int8_t rssi,
                              const uint8_t *data, int len, void *ctx);
/* Reports ordinary Bluetooth advertisements for ms milliseconds. false if the mesh isn't running. */
bool mesh_ble_scan(mesh_adv_cb_t cb, void *ctx, int ms);
