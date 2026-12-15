/*
 * JSON REST API over the controller, transport-agnostic (used by the HTTP server and
 * the serial console). Must run in the controller's thread.
 *
 *   GET  /api/status                      controller + system info
 *   GET  /api/nodes                       all nodes with values
 *   GET  /api/nodes/{id}
 *   POST /api/nodes/{id}/set              {"ep":0,"cc":37,"value":1[,"prop":3,"size":1]}
 *   POST /api/nodes/{id}/refresh | interview | ping | remove-failed | heal
 *   POST /api/network/heal
 *   POST /api/nodes/{id}/name             {"name":"Lamp","location":"Kitchen"}
 *   POST /api/nodes/{id}/raw              {"ep":0,"data":"2502"}
 *   POST /api/inclusion/start | /api/inclusion/stop | /api/exclusion/start
 *   POST /api/controller/soft-reset
 *   POST /api/controller/region           {"region":1}
 *   GET  /api/events?since=N              event log since sequence N
 *   GET  /api/rules                       automation rules
 *   POST /api/rules                       add/replace {"id"?,"name","enabled",
 *          "trigger":{"node","ep","cc","prop","op":"changes|eq|ne|gt|lt|ge|le","value","for_s"},
 *          "action":{"node","ep","cc","prop","value","size"?}}
 *   POST /api/rules/{id}/delete | run | enable | disable
 *   anything else under /api/system/...   forwarded to the app hook
 */
#pragma once

#include <stdint.h>

#include "hub_provider.h"
#include "zw_ctrl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZW_EVENT_LOG_LEN 96
#define ZW_EVENT_TEXT_LEN 120

typedef struct {
    uint32_t seq;
    uint32_t time_s;
    uint8_t type;
    uint16_t node_id;
    bool has_value;
    zw_value_t value;
    char text[ZW_EVENT_TEXT_LEN];
} zw_event_rec_t;

typedef struct {
    zw_event_rec_t recs[ZW_EVENT_LOG_LEN];
    uint32_t next_seq; /* seq of the next event; first event is 1 */
} zw_event_log_t;

void zw_event_log_init(zw_event_log_t *log);
void zw_event_log_push(zw_event_log_t *log, const zw_event_t *ev, uint32_t time_s);

struct cJSON;

struct zw_hub_feed;
struct hub_registry;
struct hub_auto;
struct hub_group;
struct hub_helper;
struct hub_scene;
struct hub_alarm;
struct hub_history;
struct hub_stats;
struct hub_watch;

typedef struct {
    zw_event_log_t *events;
    struct zw_hub_feed *hub; /* change feed for GET /api/hub/changes, NULL = none (zw_entity.h) */
    struct hub_registry *registry; /* user's names / areas / hidden (hub_registry.h), NULL = none */
    struct hub_auto *autos;        /* entity automations (hub_auto.h), NULL = none */
    struct hub_group *groups;      /* device groups (hub_group.h), NULL = none */
    struct hub_helper *helpers;    /* helpers (hub_helper.h), NULL = none */
    struct hub_scene *scenes;      /* scenes (hub_scene.h), NULL = none */
    struct hub_alarm *alarm;       /* the alarm panel (hub_alarm.h), NULL = none */
    struct hub_history *history;   /* state history (hub_history.h), NULL = none */
    struct hub_stats *stats;       /* long-term statistics (hub_stats.h), NULL = none */
    struct hub_watch *watch;       /* low battery / not responding alerts (hub_watch.h), NULL = none */
    /* GET / POST /api/hub/energy: returns the HTTP status and sets *out. NULL = none */
    int (*energy_request)(void *ctx, const char *method, const char *query, const struct cJSON *body, char **out);
    const struct hub_provider *const *providers; /* other providers (hub_provider.h) */
    int provider_count;
    /* Adds system fields (uptime, heap, wifi, firmware) to the status object. */
    void (*sys_status)(void *ctx, struct cJSON *obj);
    /* Handles /api/system/...; returns HTTP status and sets *out (malloc'd JSON). */
    int (*sys_request)(void *ctx, const char *method, const char *path, struct cJSON *body, char **out);
    /* A service without an entity (notify.notify): /api/hub/services/<d>/<s> with no entity_id.
     * NULL = none. */
    hub_result_t (*free_service)(void *ctx, const char *service, const struct cJSON *data);
    /* goes up when notifications change: sent as "notify" in /api/hub/changes. NULL = none */
    unsigned (*notify_seq)(void);
    void *ctx;
} zw_api_t;

/* Returns the HTTP status code; *out is a malloc'd JSON string the caller frees. */
int zw_api_handle(zw_ctrl_t *c, const zw_api_t *api, const char *method, const char *path,
                  const char *body, char **out);

/* Human readable helpers (also used by the UI via JSON). */
const char *zw_value_label(const zw_value_t *v, char *buf, size_t len);
const char *zw_value_unit(const zw_value_t *v);
const char *zw_generic_class_name(uint8_t generic);
/* Formats value with precision: "21.5" */
void zw_value_format(const zw_value_t *v, char *buf, size_t len);

#ifdef __cplusplus
}
#endif
