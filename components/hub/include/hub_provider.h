/*
 * Provider-neutral device and entity model, shaped like Home Assistant's.
 *
 * A provider is one radio or bridge: Z-Wave through a USB stick, Zigbee/Thread through an
 * ESP32-C6, Wi-Fi devices... It describes its devices as hub devices and entities, reports
 * their states, and carries out service calls ("light.turn_on" with {"brightness": 128}).
 * The engine (the HA-compatible core, or the MQTT bridge) sees only this model, so every
 * provider looks the same to it.
 *
 * Rules every provider follows:
 *  - ids are stable across reboots and start with the provider's name: "zwave_1a2b3c4d_5";
 *  - device_added is sent again (with the full entity list) whenever the device's entities or
 *    details change; the engine replaces what it had;
 *  - states use Home Assistant's strings ("on", "off", "open", "heat", "unavailable", numbers
 *    as decimal text) and attribute names ("brightness" 0..255, "current_position" 0..100,
 *    "temperature", "hvac_action"...);
 *  - service names and data are Home Assistant's ("cover.set_cover_position" {"position"});
 *  - an unreachable device reports "unavailable" for its entities, except the ones marked
 *    available_when_dead (its diagnostics);
 *  - all calls into a provider happen on the provider's own task; sink callbacks are made from
 *    it too, so a sink that hands work to another task must copy what it needs.
 *
 * Plain C, usable from C++.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define HUB_ID_LEN   64
#define HUB_NAME_LEN 48

typedef struct {
    char id[HUB_ID_LEN];
    char name[HUB_NAME_LEN];
    char manufacturer[32];
    char model[64];
    char sw_version[16];
    char area[32];               /* suggested area, "" = none */
    char via_device[HUB_ID_LEN]; /* the gateway device it is reached through, "" = none */
    /* whether the device answers: only when tracked (not for groups or phones) */
    bool tracked;
    bool responding;
    int64_t last_seen;           /* Unix seconds of its last answer, 0 = not since the hub started */
} hub_device_t;

typedef struct {
    char unique_id[HUB_ID_LEN];
    char device_id[HUB_ID_LEN];
    char name[HUB_NAME_LEN];
    /* static strings, NULL = none */
    const char *domain; /* "switch" "light" "cover" "fan" "climate" "sensor" "binary_sensor"
                         * "event" "button" "number" "select" "lock" */
    const char *device_class;
    const char *state_class;     /* "measurement", "total_increasing" */
    const char *unit;
    const char *entity_category; /* "config", "diagnostic" */
    uint32_t supported_features; /* Home Assistant's bitmask for the domain (below) */
    bool available_when_dead;
} hub_entity_t;

/* Home Assistant supported_features bits used here */
#define HUB_COVER_OPEN                1
#define HUB_COVER_CLOSE               2
#define HUB_COVER_SET_POSITION        4
#define HUB_COVER_STOP                8
#define HUB_FAN_SET_SPEED             1
#define HUB_FAN_TURN_OFF              16
#define HUB_FAN_TURN_ON               32
#define HUB_CLIMATE_TARGET_TEMP       1
#define HUB_CLIMATE_TARGET_TEMP_RANGE 2
#define HUB_CLIMATE_FAN_MODE          8
#define HUB_CLIMATE_TURN_OFF          128
#define HUB_CLIMATE_TURN_ON           256
#define HUB_SIREN_TURN_ON             1
#define HUB_SIREN_TURN_OFF            2
#define HUB_SIREN_TONES               4
#define HUB_SIREN_VOLUME_SET          8

/* provider -> engine */
typedef struct {
    void (*device_added)(void *ctx, const hub_device_t *dev, const hub_entity_t *entities, int count);
    void (*device_removed)(void *ctx, const char *device_id);
    /* attrs: JSON object or NULL; only valid during the call */
    void (*state)(void *ctx, const char *unique_id, const char *state, const struct cJSON *attrs);
    /* event entities (button presses): event_type is one of the entity's event types */
    void (*event)(void *ctx, const char *unique_id, const char *event_type, const struct cJSON *data);
    void *ctx;
} hub_sink_t;

typedef enum {
    HUB_OK = 0,
    HUB_ERR_NOT_FOUND,     /* no such entity */
    HUB_ERR_NOT_SUPPORTED, /* the entity doesn't do that service */
    HUB_ERR_INVALID,       /* bad service data */
    HUB_ERR_BUSY,          /* the provider can't do it now (queue full, radio off...) */
} hub_result_t;

/* A provider other than Z-Wave (cameras, a C6 radio...), as the hub API and automations see it.
 * Every id it owns (devices and entities) starts with `prefix`. The functions are called on the
 * hub's task; a provider that does its work elsewhere guards its data itself. */
typedef struct hub_provider {
    const char *prefix; /* "cam_" */
    int (*device_count)(void *ctx);
    /* device i (0..count-1) and up to max of its entities; returns the entity count, -1 = none */
    int (*device)(void *ctx, int i, hub_device_t *dev, hub_entity_t *entities, int max);
    bool (*state)(void *ctx, const char *unique_id, char *state, size_t len, struct cJSON *attrs);
    hub_result_t (*service)(void *ctx, const char *unique_id, const char *service, const struct cJSON *data);
    void *ctx;
} hub_provider_t;

/* The provider in list[0..n-1] whose prefix starts id, NULL = none (Z-Wave's). */
static inline const hub_provider_t *hub_provider_for(const hub_provider_t *const *list, int n, const char *id)
{
    for (int i = 0; id && i < n; i++) {
        const char *p = list[i]->prefix, *s = id;
        while (*p && *p == *s) p++, s++;
        if (!*p) return list[i];
    }
    return NULL;
}

static inline const char *hub_result_str(hub_result_t r)
{
    switch (r) {
    case HUB_OK: return "ok";
    case HUB_ERR_NOT_FOUND: return "entity not found";
    case HUB_ERR_NOT_SUPPORTED: return "service not supported by this entity";
    case HUB_ERR_INVALID: return "invalid service data";
    case HUB_ERR_BUSY: return "busy";
    }
    return "?";
}

#ifdef __cplusplus
}
#endif
