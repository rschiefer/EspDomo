/*
 * Z-Wave driver task: owns the USB CDC connection to the stick and the zw_ctrl_t.
 * Everything that touches the controller runs in this task; other tasks use
 * zw_driver_call() / zw_driver_api().
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "zw_api.h"
#include "zw_ctrl.h"

typedef void (*zw_driver_fn)(zw_ctrl_t *c, void *arg);

typedef struct {
    void (*sys_status)(void *ctx, struct cJSON *obj);
    int (*sys_request)(void *ctx, const char *method, const char *path, struct cJSON *body, char **out);
} zw_driver_app_hooks_t;

esp_err_t zw_driver_start(const zw_driver_app_hooks_t *app);

/* Run fn in the driver task and wait for it (timeout_ms). */
/* The hub settings registry. Use only on the driver task (inside zw_driver_call). */
struct hub_registry *zw_driver_registry(void);
struct hub_auto *zw_driver_autos(void); /* entity automations: driver task only too */
struct hub_group *zw_driver_groups(void); /* device groups: driver task only too */
struct hub_helper *zw_driver_helpers(void); /* helpers: driver task only too */
struct hub_scene *zw_driver_scenes(void);   /* scenes: driver task only too */
struct hub_alarm *zw_driver_alarm(void);    /* the alarm panel: driver task only too */
struct hub_provider;
/* every provider but Z-Wave (groups, helpers, scenes, alarm, then the app's); driver task only */
int zw_driver_providers(const struct hub_provider *const **list);

/* Providers other than Z-Wave (cameras...): set once, before zw_driver_start. */
struct hub_provider;
void zw_driver_set_providers(const struct hub_provider *const *list, int n);
/* A provider's device changed (from any task but the driver's): the feed gets its entities'
 * states (ZW_PROVIDER_STATES), also a device change (ZW_PROVIDER_DEVICE: re-read the list), or
 * its removal (ZW_PROVIDER_REMOVED: its settings are forgotten too). */
#define ZW_PROVIDER_STATES  0
#define ZW_PROVIDER_DEVICE  1
#define ZW_PROVIDER_REMOVED 2
esp_err_t zw_driver_provider_changed(const char *device_id, int what);
/* the one-file backup's alert settings (hub_watch export) and energy settings; NULL = leave */
bool zw_driver_restore_extras(const struct cJSON *alerts, const struct cJSON *energy);

esp_err_t zw_driver_call(zw_driver_fn fn, void *arg, uint32_t timeout_ms);

/* Queue fn to run in the driver task without waiting (fn owns arg). */
esp_err_t zw_driver_post(zw_driver_fn fn, void *arg);
/* The same, waiting up to timeout_ms for room in the driver's queue (not from the driver task). */
esp_err_t zw_driver_post_wait(zw_driver_fn fn, void *arg, uint32_t timeout_ms);

/* Run an API request in the driver task. Returns HTTP status, *out malloc'd JSON. */
int zw_driver_api(const char *method, const char *path, const char *body, char **out);

void zw_driver_set_trace(bool on);
bool zw_driver_connected(void);
/* Bytes from the stick lost because the receive buffer was full (should stay 0). */
uint32_t zw_driver_rx_dropped(void);
