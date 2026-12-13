/* History of entity states and events (like Home Assistant's history and logbook).
 *
 * Every state change (a new state text, not attribute changes) and every event goes into a
 * ring of records in RAM. The firmware takes the records not yet saved as text lines
 * (hub_history_take_unsaved) and appends them to files; at start it feeds the saved lines back
 * (hub_history_load_line). Line format: "<unix time>\t<kind s|e>\t<entity id>\t<state>\n".
 *
 * Not thread-safe: one task (the firmware's driver task) uses it. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_provider.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define HUB_HIST_MAX_IDS   512
#define HUB_HIST_STATE_LEN 24

typedef struct {
    int64_t t;     /* unix time, 0 = before the clock was set */
    uint16_t id;   /* index into ids */
    uint8_t kind;  /* 's' state, 'e' event */
    char state[HUB_HIST_STATE_LEN];
} hub_hist_rec_t;

typedef struct hub_history {
    hub_hist_rec_t *recs;
    int cap, head, count; /* head: next slot to write */
    char (*ids)[HUB_ID_LEN];
    char (*last)[HUB_HIST_STATE_LEN]; /* last state recorded per id */
    int64_t *changed;                 /* when it took that state (unix time, 0 = unknown) */
    char (*real)[HUB_HIST_STATE_LEN]; /* last state other than unavailable/unknown */
    int64_t *real_t;                  /* when it took that one */
    int nids;
    int unsaved; /* newest records not yet handed out by take_unsaved */
} hub_history_t;

/* cap records (40 bytes each). false = out of memory. */
bool hub_history_init(hub_history_t *h, int cap);
void hub_history_free(hub_history_t *h);

/* A state (recorded only when it differs from the entity's last one) or an event. */
void hub_history_state(hub_history_t *h, const char *entity_id, const char *state, int64_t t);
void hub_history_event(hub_history_t *h, const char *entity_id, const char *event_type, int64_t t);

/* When the entity last changed from one state to another (unix time), 0 = not known (only
 * seen in one state since the hub started, or the change came before the clock was set). */
int64_t hub_history_last_changed(const hub_history_t *h, const char *entity_id);

/* {"entity_id", "before": state at `since` or null, "changes": [[t, "state"], ...] oldest first}
 * at most limit changes (the newest ones). Events come as [t, "state", "event"]. */
struct cJSON *hub_history_entity_json(const hub_history_t *h, const char *entity_id, int64_t since, int limit);
/* {"entries": [[t, "entity_id", "state", "s"|"e"], ...] newest first}, older than `before`
 * (0 = now), at most limit. */
struct cJSON *hub_history_logbook_json(const hub_history_t *h, int64_t before, int limit);

/* The unsaved records as lines into buf (whole lines only); returns the bytes written and marks
 * those records saved. Call again while it returns more. */
size_t hub_history_take_unsaved(hub_history_t *h, char *buf, size_t len);
/* The clock was just set: unsaved records without a time (made since the start) get t. */
void hub_history_stamp(hub_history_t *h, int64_t t);
/* One saved line back in (bad lines are ignored). Doesn't mark it unsaved. */
bool hub_history_load_line(hub_history_t *h, const char *line);

#ifdef __cplusplus
}
#endif
