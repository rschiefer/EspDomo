/*
 * hub_watch: built-in alerts for devices that need looking at.
 *
 * Fed the device list (/api/hub/devices' "devices" array) every minute or so, it calls alert()
 * once when a device's battery goes low and once when a device stops responding (after a grace
 * period), and once more when either is over. What it has already said is kept (export/load),
 * so a restart doesn't repeat it.
 *
 * The rules match the dashboard's "Needs attention":
 *   low battery:     a battery sensor at or below low_pct, or a battery binary_sensor "on";
 *                    over when the level is back above low_pct + 10 (a new battery) and the
 *                    binary_sensor (if any) is off.
 *   not responding:  the device's "responding" false, or (when it has none) all its main
 *                    entities unavailable. Not for hubs other devices hang off, nor groups.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hub_provider.h"

struct cJSON;

#define HUB_WATCH_MAX 96

/* what alert() reports */
typedef enum {
    HUB_WATCH_LOW_BATTERY,
    HUB_WATCH_BATTERY_OK,
    HUB_WATCH_DOWN,
    HUB_WATCH_UP,
} hub_watch_kind_t;

typedef struct {
    char id[HUB_ID_LEN];
    uint8_t said;      /* HUB_WATCH_SAID_* already reported */
    bool seen;         /* in the last scan */
    int64_t down_since; /* 0 = responding (scan time, not saved) */
} hub_watch_dev_t;

#define HUB_WATCH_SAID_LOW  1
#define HUB_WATCH_SAID_DOWN 2

typedef struct hub_watch {
    bool battery;  /* alert on low batteries (default on) */
    bool offline;  /* alert on devices not responding (default on) */
    int low_pct;   /* default 20 */
    int grace_s;   /* how long not responding before saying so (default 600) */
    hub_watch_dev_t dev[HUB_WATCH_MAX];
    int n;
    bool dirty;    /* said changed: save export() */
    /* kind, the device's id and name, a title and message ready for notify */
    void (*alert)(void *ctx, hub_watch_kind_t kind, const char *id, const char *title, const char *message);
    void *ctx;
} hub_watch_t;

void hub_watch_init(hub_watch_t *w);
/* devices: the array of device objects; now: seconds, any steady clock */
void hub_watch_scan(hub_watch_t *w, const struct cJSON *devices, int64_t now);

/* settings {"battery","offline","low_pct","grace_s"}: NULL = ok, else what is wrong */
const char *hub_watch_configure(hub_watch_t *w, const struct cJSON *cfg);
/* settings plus "active": [{"id","low","down"}] for what has been reported and not yet over */
struct cJSON *hub_watch_json(const hub_watch_t *w);

/* settings and what has been said, for NVS; caller frees */
char *hub_watch_export(const hub_watch_t *w);
bool hub_watch_load(hub_watch_t *w, const char *json);
