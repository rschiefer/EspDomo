/* The alarm panel (like Home Assistant's manual alarm_control_panel): arm it away, at home or for
 * the night; a watched sensor that opens while armed gives an entry delay to disarm (with the
 * PIN), then the alarm goes off: the sirens turn on for trigger_s, and back to armed.
 *
 * {"enabled":true, "name":"Alarm", "pin":"1234", "code_arm_required":false,
 *  "arm_delay_s":60, "entry_delay_s":30, "trigger_s":180,
 *  "sirens":["zwave_..._siren"],
 *  "sensors":{"armed_away":["door1","door2","motion1"], "armed_home":["door1","door2"],
 *             "armed_night":["door1"]}}
 *
 * States: disarmed, arming (the exit delay), armed_away / armed_home / armed_night, pending
 * (the entry delay), triggered. Services: alarm_control_panel.alarm_arm_away / alarm_arm_home /
 * alarm_arm_night / alarm_disarm / alarm_trigger, with {"code"} when a PIN is set (always to
 * disarm; to arm only with code_arm_required). Five wrong codes lock it for a minute.
 * "Night" arms instantly at the end of the exit delay like the others; its sensors trigger at
 * once (no entry delay: at night the doors aren't the way in).
 *
 * One panel: a hub device "alarm_panel" with the entity "alarm_panel_state". The armed state
 * survives a restart (an alarm going off at the time comes back armed).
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

#define HUB_ALARM_MAX_SENSORS 24
#define HUB_ALARM_MAX_SIRENS  4

typedef struct {
    hub_result_t (*call)(void *ctx, const char *entity_id, const char *service, const struct cJSON *data);
    bool (*state)(void *ctx, const char *entity_id, char *state, size_t len, struct cJSON *attrs);
    void (*save)(void *ctx, const char *json); /* the settings and the armed state */
    void (*changed)(void *ctx, const char *entity_id);
    void *ctx;
} hub_alarm_hooks_t;

typedef struct hub_alarm {
    struct cJSON *cfg;        /* settings (as above), never NULL */
    char state[16];
    char armed[16];           /* the armed state arming leads to / pending and triggered return to */
    char changed_by[48];      /* what last changed it: "keypad", "automation", a sensor's id */
    uint32_t until;           /* seconds (tick time) when the current delay ends */
    uint32_t now;             /* tick time, seconds */
    int bad_codes;
    uint32_t locked_until;
    hub_alarm_hooks_t hooks;
    hub_provider_t provider;  /* prefix "alarm_", ctx = this */
} hub_alarm_t;

void hub_alarm_init(hub_alarm_t *a, const hub_alarm_hooks_t *hooks);
void hub_alarm_free(hub_alarm_t *a);
/* the saved JSON (settings + "state"); false = unreadable (the alarm stays off) */
bool hub_alarm_load(hub_alarm_t *a, const char *json);
bool hub_alarm_load_json(hub_alarm_t *a, const struct cJSON *o);
char *hub_alarm_export(const hub_alarm_t *a);

/* New settings (a partial object changes only what it has; "pin":"" removes the PIN). NULL on
 * success, else why not. */
const char *hub_alarm_configure(hub_alarm_t *a, const struct cJSON *cfg);
/* settings without the PIN ("has_pin" instead) + state, armed, remaining_s */
struct cJSON *hub_alarm_status_json(const hub_alarm_t *a);

/* Every state change of any entity. */
void hub_alarm_on_state(hub_alarm_t *a, const char *entity_id, const char *state);
/* Seconds since start (monotonic), every second: runs the delays. */
void hub_alarm_tick(hub_alarm_t *a, uint32_t now_s);

#ifdef __cplusplus
}
#endif
