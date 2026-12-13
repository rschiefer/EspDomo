/* Notifications (like Home Assistant's persistent notifications and notify service).
 *
 * The newest HUB_NOTIFY_MAX notifications, each with an id, time, title, message and whether it
 * was read. Automations make them with notify.* actions; the dashboard shows them under a bell
 * and the firmware can also push them to a phone (ntfy or a web hook) and MQTT.
 *
 * Not thread-safe: the firmware guards it with a lock. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define HUB_NOTIFY_MAX       30
#define HUB_NOTIFY_TITLE_LEN 48
#define HUB_NOTIFY_MSG_LEN   201

typedef struct {
    uint32_t id;
    int64_t t; /* unix time, 0 = no clock */
    bool read;
    char title[HUB_NOTIFY_TITLE_LEN];
    char message[HUB_NOTIFY_MSG_LEN];
} hub_note_t;

typedef struct hub_notify {
    hub_note_t n[HUB_NOTIFY_MAX]; /* oldest first */
    int count;
    uint32_t next_id;
    uint32_t seq; /* goes up on every change, for the dashboard to notice */
} hub_notify_t;

void hub_notify_init(hub_notify_t *n);
/* Adds one (dropping the oldest when full); returns it. An empty title becomes "EspDomo". */
const hub_note_t *hub_notify_add(hub_notify_t *n, const char *title, const char *message, int64_t t);
bool hub_notify_dismiss(hub_notify_t *n, uint32_t id);
void hub_notify_clear(hub_notify_t *n);
void hub_notify_mark_read(hub_notify_t *n);
int hub_notify_unread(const hub_notify_t *n);

/* {"seq", "unread", "notifications": [{"id","t","title","message","read"}, ...] newest first} */
struct cJSON *hub_notify_json(const hub_notify_t *n);
/* The list for saving: [{"id","t","title","message","read"}, ...] oldest first. Caller frees. */
char *hub_notify_export(const hub_notify_t *n);
/* Back from hub_notify_export (bad entries skipped). */
bool hub_notify_load(hub_notify_t *n, const char *json);

/* Text with {{automation}}, {{entity}}, {{state}} and {{time}} filled in (unknown ones are kept,
 * NULL values become ""). Always terminated; cut to fit. */
void hub_notify_fill(char *out, size_t len, const char *tmpl, const char *automation, const char *entity,
                     const char *state, const char *time);

#ifdef __cplusplus
}
#endif
