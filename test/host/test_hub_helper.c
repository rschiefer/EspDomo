/* hub_helper: input_boolean, input_select and timer helpers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_helper.h"
#include "testing.h"

static int changes, events, saves;
static char last_changed[64], last_event[64], saved[2048];

static void h_save(void *ctx, const char *json) { saves++; snprintf(saved, sizeof(saved), "%s", json); }
static void h_changed(void *ctx, const char *id) { changes++; snprintf(last_changed, sizeof(last_changed), "%s", id); }
static void h_event(void *ctx, const char *id, const char *type)
{
    events++;
    snprintf(last_event, sizeof(last_event), "%s %s", id, type);
}
static const hub_helper_hooks_t HOOKS = {.save = h_save, .changed = h_changed, .event = h_event};

static const char *put(hub_helper_t *h, const char *json, char *id)
{
    cJSON *d = cJSON_Parse(json);
    const char *r = hub_helper_put(h, d, id, 16);
    cJSON_Delete(d);
    return r;
}
static hub_result_t svc(hub_helper_t *h, const char *uid, const char *s, const char *data)
{
    cJSON *d = data ? cJSON_Parse(data) : NULL;
    hub_result_t r = h->provider.service(h->provider.ctx, uid, s, d);
    cJSON_Delete(d);
    return r;
}
static const char *state(hub_helper_t *h, const char *uid)
{
    static char st[48];
    if (!h->provider.state(h->provider.ctx, uid, st, sizeof(st), NULL)) return "-";
    return st;
}

TEST(helper_boolean_and_select)
{
    hub_helper_t h;
    hub_helper_init(&h, &HOOKS);
    char id[16];
    CHECK(put(&h, "{\"name\":\"Guest mode\",\"type\":\"input_boolean\"}", id) == NULL);
    CHECK_STR(id, "h1");
    CHECK(put(&h, "{\"name\":\"House mode\",\"type\":\"input_select\",\"options\":[\"Home\",\"Away\",\"Night\",\"Vacation\"]}", id) == NULL);
    CHECK_STR(id, "h2");
    hub_device_t d;
    hub_entity_t e[2];
    CHECK_EQ(h.provider.device_count(h.provider.ctx), 2);
    CHECK_EQ(h.provider.device(h.provider.ctx, 1, &d, e, 2), 1);
    CHECK_STR(d.id, "helper_h2");
    CHECK_STR(e[0].unique_id, "helper_h2_state");
    CHECK_STR(e[0].domain, "input_select");
    CHECK(!d.tracked);

    CHECK_STR(state(&h, "helper_h1_state"), "off");
    changes = 0;
    CHECK_EQ(svc(&h, "helper_h1_state", "input_boolean.turn_on", NULL), HUB_OK);
    CHECK_STR(state(&h, "helper_h1_state"), "on");
    CHECK_EQ(changes, 1);
    CHECK_STR(last_changed, "helper_h1_state");
    CHECK_EQ(svc(&h, "helper_h1_state", "input_boolean.turn_on", NULL), HUB_OK);
    CHECK_EQ(changes, 1); /* no change, no news */
    CHECK_EQ(svc(&h, "helper_h1_state", "homeassistant.toggle", NULL), HUB_OK);
    CHECK_STR(state(&h, "helper_h1_state"), "off");
    CHECK_EQ(svc(&h, "helper_h1_state", "light.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);

    CHECK_STR(state(&h, "helper_h2_state"), "Home");
    CHECK_EQ(svc(&h, "helper_h2_state", "input_select.select_option", "{\"option\":\"Night\"}"), HUB_OK);
    CHECK_STR(state(&h, "helper_h2_state"), "Night");
    CHECK_EQ(svc(&h, "helper_h2_state", "input_select.select_option", "{\"option\":\"Party\"}"), HUB_ERR_INVALID);
    CHECK_EQ(svc(&h, "helper_h2_state", "input_select.select_next", NULL), HUB_OK);
    CHECK_STR(state(&h, "helper_h2_state"), "Vacation");
    CHECK_EQ(svc(&h, "helper_h2_state", "input_select.select_next", NULL), HUB_OK);
    CHECK_STR(state(&h, "helper_h2_state"), "Home");
    CHECK_EQ(svc(&h, "helper_h2_state", "input_select.select_previous", NULL), HUB_OK);
    CHECK_STR(state(&h, "helper_h2_state"), "Vacation");
    cJSON *attrs = cJSON_CreateObject();
    char st[48];
    CHECK(h.provider.state(h.provider.ctx, "helper_h2_state", st, sizeof(st), attrs));
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(attrs, "options")), 4);
    cJSON_Delete(attrs);

    /* states survive a restart */
    hub_helper_t r;
    hub_helper_init(&r, NULL);
    CHECK(hub_helper_load(&r, saved));
    CHECK_STR(state(&r, "helper_h2_state"), "Vacation");
    char nid[16];
    CHECK(put(&r, "{\"name\":\"x\",\"type\":\"input_boolean\"}", nid) == NULL);
    CHECK_STR(nid, "h3");
    /* editing keeps the state when it still fits, else the first option */
    CHECK(put(&r, "{\"id\":\"h2\",\"name\":\"Mode\",\"type\":\"input_select\",\"options\":[\"Home\",\"Vacation\"]}", nid) == NULL);
    CHECK_STR(state(&r, "helper_h2_state"), "Vacation");
    CHECK(put(&r, "{\"id\":\"h2\",\"name\":\"Mode\",\"type\":\"input_select\",\"options\":[\"Day\",\"Night\"]}", nid) == NULL);
    CHECK_STR(state(&r, "helper_h2_state"), "Day");
    CHECK(hub_helper_delete(&r, "h2"));
    CHECK(!hub_helper_delete(&r, "h2"));
    CHECK_STR(state(&r, "helper_h2_state"), "-");
    hub_helper_free(&r);
    hub_helper_free(&h);
}

TEST(helper_validation)
{
    hub_helper_t h;
    hub_helper_init(&h, NULL);
    char id[16];
    CHECK(put(&h, "{\"type\":\"input_boolean\"}", id) != NULL);
    CHECK(put(&h, "{\"name\":\"x\",\"type\":\"counter\"}", id) != NULL);
    CHECK(put(&h, "{\"name\":\"x\",\"type\":\"input_select\",\"options\":[\"a\"]}", id) != NULL);
    CHECK(put(&h, "{\"name\":\"x\",\"type\":\"input_select\",\"options\":[\"a\",\"a\"]}", id) != NULL);
    CHECK(put(&h, "{\"name\":\"x\",\"type\":\"input_select\",\"options\":[\"a\",\"unknown\"]}", id) != NULL);
    CHECK(put(&h, "{\"name\":\"x\",\"type\":\"timer\"}", id) != NULL);
    CHECK(put(&h, "{\"name\":\"x\",\"type\":\"timer\",\"duration_s\":0.5}", id) != NULL);
    CHECK(put(&h, "{\"name\":\"x\",\"type\":\"timer\",\"duration_s\":999999999}", id) != NULL);
    CHECK(put(&h, "{\"id\":\"h9\",\"name\":\"x\",\"type\":\"input_boolean\"}", id) != NULL);
    for (int i = 0; i < HUB_HELPER_MAX; i++) CHECK(put(&h, "{\"name\":\"x\",\"type\":\"input_boolean\"}", id) == NULL);
    CHECK(put(&h, "{\"name\":\"x\",\"type\":\"input_boolean\"}", id) != NULL);
    CHECK(!hub_helper_load(&h, "{}"));
    hub_helper_free(&h);
}

TEST(helper_timer)
{
    hub_helper_t h;
    hub_helper_init(&h, &HOOKS);
    const int64_t T = 1800000000;
    hub_helper_tick(&h, T);
    char id[16];
    CHECK(put(&h, "{\"name\":\"Porch\",\"type\":\"timer\",\"duration_s\":300}", id) == NULL);
    const char *u = "helper_h1_state";
    CHECK_STR(state(&h, u), "idle");
    events = 0;
    CHECK_EQ(svc(&h, u, "timer.start", NULL), HUB_OK);
    CHECK_STR(state(&h, u), "active");
    hub_helper_tick(&h, T + 100);
    cJSON *attrs = cJSON_CreateObject();
    char st[48];
    CHECK(h.provider.state(h.provider.ctx, u, st, sizeof(st), attrs));
    CHECK_EQ((int)cJSON_GetObjectItem(attrs, "remaining")->valuedouble, 200);
    CHECK_EQ((int)cJSON_GetObjectItem(attrs, "duration")->valuedouble, 300);
    cJSON_Delete(attrs);
    /* pause keeps what's left; start resumes it */
    CHECK_EQ(svc(&h, u, "timer.pause", NULL), HUB_OK);
    CHECK_STR(state(&h, u), "paused");
    hub_helper_tick(&h, T + 1000);
    CHECK_STR(state(&h, u), "paused");
    CHECK_EQ(svc(&h, u, "timer.start", NULL), HUB_OK);
    hub_helper_tick(&h, T + 1199);
    CHECK_STR(state(&h, u), "active");
    CHECK_EQ(events, 0);
    hub_helper_tick(&h, T + 1200);
    CHECK_STR(state(&h, u), "idle");
    CHECK_EQ(events, 1);
    CHECK_STR(last_event, "helper_h1_state finished");
    /* cancel: idle without the event; start with a duration */
    CHECK_EQ(svc(&h, u, "timer.start", "{\"duration\":10}"), HUB_OK);
    CHECK_EQ(svc(&h, u, "timer.cancel", NULL), HUB_OK);
    CHECK_STR(state(&h, u), "idle");
    CHECK_EQ(events, 1);
    CHECK_EQ(svc(&h, u, "timer.start", "{\"duration\":-1}"), HUB_ERR_INVALID);
    CHECK_EQ(svc(&h, u, "timer.start", NULL), HUB_OK);
    CHECK_EQ(svc(&h, u, "timer.finish", NULL), HUB_OK);
    CHECK_EQ(events, 2);
    /* a running timer survives a restart; one that ran out meanwhile finishes at once */
    CHECK_EQ(svc(&h, u, "timer.start", NULL), HUB_OK);
    hub_helper_t r;
    hub_helper_init(&r, &HOOKS);
    CHECK(hub_helper_load(&r, saved));
    CHECK_STR(state(&r, u), "active");
    hub_helper_tick(&r, T + 1300);
    CHECK_STR(state(&r, u), "active");
    hub_helper_tick(&r, T + 1600);
    CHECK_STR(state(&r, u), "idle");
    CHECK_EQ(events, 3);
    hub_helper_free(&r);
    hub_helper_free(&h);
}

TEST(helper_timer_before_clock)
{
    hub_helper_t h;
    hub_helper_init(&h, &HOOKS);
    hub_helper_tick(&h, 20); /* seconds since start: no clock yet */
    char id[16];
    CHECK(put(&h, "{\"name\":\"t\",\"type\":\"timer\",\"duration_s\":60}", id) == NULL);
    CHECK_EQ(svc(&h, "helper_h1_state", "timer.start", NULL), HUB_OK);
    hub_helper_tick(&h, 50);
    events = 0;
    hub_helper_tick(&h, 1800000000); /* the clock is set: 30 s are still left */
    CHECK_STR(state(&h, "helper_h1_state"), "active");
    hub_helper_tick(&h, 1800000029);
    CHECK_EQ(events, 0);
    hub_helper_tick(&h, 1800000030);
    CHECK_EQ(events, 1);
    hub_helper_free(&h);
}
