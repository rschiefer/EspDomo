/* hub_alarm: arming, entry delay, triggering the sirens, the PIN. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_alarm.h"
#include "testing.h"

static char calls[1024], saved[2048];
static int changes;

static hub_result_t a_call(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    size_t n = strlen(calls);
    snprintf(calls + n, sizeof(calls) - n, "%s %s;", id, svc);
    return HUB_OK;
}
static void a_save(void *ctx, const char *j) { snprintf(saved, sizeof(saved), "%s", j); }
static void a_changed(void *ctx, const char *id) { changes++; }
static const hub_alarm_hooks_t HOOKS = {.call = a_call, .save = a_save, .changed = a_changed};

static const char *cfg(hub_alarm_t *a, const char *json)
{
    cJSON *c = cJSON_Parse(json);
    const char *r = hub_alarm_configure(a, c);
    cJSON_Delete(c);
    return r;
}
static hub_result_t svc(hub_alarm_t *a, const char *s, const char *data)
{
    cJSON *d = data ? cJSON_Parse(data) : NULL;
    hub_result_t r = a->provider.service(a->provider.ctx, "alarm_panel_state", s, d);
    cJSON_Delete(d);
    return r;
}
static const char *st(hub_alarm_t *a)
{
    static char b[32];
    if (!a->provider.state(a->provider.ctx, "alarm_panel_state", b, sizeof(b), NULL)) return "-";
    return b;
}

#define SETUP \
    "{\"enabled\":true,\"pin\":\"1234\",\"arm_delay_s\":30,\"entry_delay_s\":20,\"trigger_s\":60," \
    "\"sirens\":[\"siren1\"],\"sensors\":{\"armed_away\":[\"door\",\"motion\"],\"armed_home\":[\"door\"],\"armed_night\":[\"door\"]}}"

TEST(alarm_arm_trip_disarm)
{
    hub_alarm_t a;
    hub_alarm_init(&a, &HOOKS);
    CHECK_EQ(a.provider.device_count(a.provider.ctx), 0); /* off until enabled */
    CHECK(cfg(&a, SETUP) == NULL);
    CHECK_EQ(a.provider.device_count(a.provider.ctx), 1);
    hub_device_t d;
    hub_entity_t e[1];
    CHECK_EQ(a.provider.device(a.provider.ctx, 0, &d, e, 1), 1);
    CHECK_STR(e[0].domain, "alarm_control_panel");
    uint32_t t = 100;
    hub_alarm_tick(&a, t);
    CHECK_STR(st(&a), "disarmed");
    /* arm away: no code needed to arm; the exit delay; a door opening meanwhile doesn't count */
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_arm_away", NULL), HUB_OK);
    CHECK_STR(st(&a), "arming");
    hub_alarm_on_state(&a, "door", "on");
    hub_alarm_tick(&a, t + 29);
    CHECK_STR(st(&a), "arming");
    hub_alarm_tick(&a, t + 30);
    CHECK_STR(st(&a), "armed_away");
    CHECK(strstr(saved, "\"state\":\"armed_away\"") != NULL);
    /* an unwatched sensor, a sensor closing: nothing */
    hub_alarm_on_state(&a, "window", "on");
    hub_alarm_on_state(&a, "door", "off");
    CHECK_STR(st(&a), "armed_away");
    /* motion: the entry delay, then the sirens */
    calls[0] = 0;
    hub_alarm_on_state(&a, "motion", "on");
    CHECK_STR(st(&a), "pending");
    cJSON *attrs = cJSON_CreateObject();
    char b[32];
    hub_alarm_tick(&a, t + 35);
    CHECK(a.provider.state(a.provider.ctx, "alarm_panel_state", b, sizeof(b), attrs));
    CHECK_EQ((int)cJSON_GetObjectItem(attrs, "remaining")->valuedouble, 15);
    CHECK_STR(cJSON_GetObjectItem(attrs, "changed_by")->valuestring, "motion");
    CHECK_STR(cJSON_GetObjectItem(attrs, "code_format")->valuestring, "number");
    cJSON_Delete(attrs);
    CHECK_STR(calls, "");
    hub_alarm_tick(&a, t + 50);
    CHECK_STR(st(&a), "triggered");
    CHECK_STR(calls, "siren1 homeassistant.turn_on;");
    /* triggered isn't saved: after a restart it is armed again */
    CHECK(strstr(saved, "\"state\":\"armed_away\"") != NULL);
    /* runs out: sirens off, back to armed */
    calls[0] = 0;
    hub_alarm_tick(&a, t + 110);
    CHECK_STR(st(&a), "armed_away");
    CHECK_STR(calls, "siren1 homeassistant.turn_off;");
    /* trip again, disarm in the entry delay: wrong code, then the right one */
    hub_alarm_on_state(&a, "door", "on");
    CHECK_STR(st(&a), "pending");
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_disarm", "{\"code\":\"9999\"}"), HUB_ERR_INVALID);
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_disarm", NULL), HUB_ERR_INVALID);
    CHECK_STR(st(&a), "pending");
    calls[0] = 0;
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_disarm", "{\"code\":1234}"), HUB_OK);
    CHECK_STR(st(&a), "disarmed");
    CHECK_STR(calls, ""); /* the sirens never went on */
    hub_alarm_tick(&a, t + 200);
    CHECK_STR(st(&a), "disarmed");
    hub_alarm_free(&a);
}

TEST(alarm_night_home_and_restart)
{
    hub_alarm_t a;
    hub_alarm_init(&a, &HOOKS);
    CHECK(cfg(&a, SETUP) == NULL);
    hub_alarm_tick(&a, 10);
    /* home mode watches only the door; motion inside is fine */
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_arm_home", NULL), HUB_OK);
    hub_alarm_tick(&a, 40);
    CHECK_STR(st(&a), "armed_home");
    hub_alarm_on_state(&a, "motion", "on");
    CHECK_STR(st(&a), "armed_home");
    /* switching to night: at once; a door at night: no entry delay */
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_arm_night", NULL), HUB_OK);
    CHECK_STR(st(&a), "armed_night");
    calls[0] = 0;
    hub_alarm_on_state(&a, "door", "on");
    CHECK_STR(st(&a), "triggered");
    CHECK_STR(calls, "siren1 homeassistant.turn_on;");
    /* can't re-arm while it goes off */
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_arm_away", NULL), HUB_ERR_BUSY);
    /* a restart now: armed for the night, nothing sounding */
    hub_alarm_t r;
    hub_alarm_init(&r, &HOOKS);
    calls[0] = 0;
    changes = 0;
    CHECK(hub_alarm_load(&r, saved));
    CHECK_STR(st(&r), "armed_night");
    CHECK_STR(calls, "");
    CHECK_EQ(changes, 0);
    /* status hides the PIN */
    cJSON *j = hub_alarm_status_json(&r);
    CHECK(cJSON_GetObjectItem(j, "pin") == NULL);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(j, "has_pin")));
    cJSON_Delete(j);
    hub_alarm_free(&r);
    hub_alarm_free(&a);
}

TEST(alarm_code_lockout_and_settings)
{
    hub_alarm_t a;
    hub_alarm_init(&a, &HOOKS);
    CHECK(cfg(&a, "{\"enabled\":true,\"pin\":\"2468\",\"code_arm_required\":true,\"arm_delay_s\":0}") == NULL);
    hub_alarm_tick(&a, 1000);
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_arm_away", NULL), HUB_ERR_INVALID);
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_arm_away", "{\"code\":\"2468\"}"), HUB_OK);
    CHECK_STR(st(&a), "armed_away"); /* no exit delay */
    for (int i = 0; i < 5; i++) CHECK_EQ(svc(&a, "alarm_control_panel.alarm_disarm", "{\"code\":\"0000\"}"), HUB_ERR_INVALID);
    /* locked for a minute, even with the right code */
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_disarm", "{\"code\":\"2468\"}"), HUB_ERR_BUSY);
    hub_alarm_tick(&a, 1061);
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_disarm", "{\"code\":\"2468\"}"), HUB_OK);
    /* an automation's name is what changed it */
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_arm_home", "{\"code\":\"2468\",\"_automation\":\"Bedtime\"}"), HUB_OK);
    cJSON *j = hub_alarm_status_json(&a);
    CHECK_STR(cJSON_GetObjectItem(j, "changed_by")->valuestring, "automation Bedtime");
    cJSON_Delete(j);
    /* bad settings change nothing */
    CHECK(cfg(&a, "{\"pin\":\"12\"}") != NULL);
    CHECK(cfg(&a, "{\"pin\":\"12ab\"}") != NULL);
    CHECK(cfg(&a, "{\"entry_delay_s\":-1}") != NULL);
    CHECK(cfg(&a, "{\"trigger_s\":5}") != NULL);
    CHECK(cfg(&a, "{\"sensors\":{\"armed_party\":[\"x\"]}}") != NULL);
    CHECK(cfg(&a, "{\"sirens\":[\"a\",\"b\",\"c\",\"d\",\"e\"]}") != NULL);
    CHECK(cfg(&a, "{\"enabled\":\"yes\"}") != NULL);
    CHECK_STR(st(&a), "armed_home");
    /* removing the PIN; turning it off disarms */
    CHECK(cfg(&a, "{\"pin\":\"\"}") == NULL);
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_disarm", NULL), HUB_OK);
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_arm_away", NULL), HUB_OK);
    CHECK(cfg(&a, "{\"enabled\":false}") == NULL);
    CHECK_STR(st(&a), "-");
    CHECK_STR(a.state, "disarmed");
    CHECK_EQ(svc(&a, "alarm_control_panel.alarm_arm_away", NULL), HUB_ERR_NOT_FOUND);
    CHECK(!hub_alarm_load(&a, "[]"));
    hub_alarm_free(&a);
}
