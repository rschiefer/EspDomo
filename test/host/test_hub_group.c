/* hub_group: device groups over any provider's entities. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_group.h"
#include "testing.h"

/* a tiny fake world: 4 entities with states */
static struct { const char *id; char st[16]; } W[] = {
    {"zw_door1", "off"}, {"zw_door2", "off"}, {"zw_lamp", "off"}, {"zw_blind", "closed"},
    {"phone_a", "home"}, {"phone_b", "not_home"}};
static char calls[512];
static int changes;
static char changed_id[64];

static bool w_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    for (size_t i = 0; i < sizeof(W) / sizeof(W[0]); i++)
        if (!strcmp(W[i].id, id)) return snprintf(st, len, "%s", W[i].st), true;
    return false;
}
static hub_result_t w_call(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    char *d = data ? cJSON_PrintUnformatted(data) : NULL;
    size_t n = strlen(calls);
    snprintf(calls + n, sizeof(calls) - n, "%s %s %s;", id, svc, d ? d : "-");
    cJSON_free(d);
    return w_state(ctx, id, (char[16]){0}, 16, NULL) ? HUB_OK : HUB_ERR_NOT_FOUND;
}
static void w_changed(void *ctx, const char *id)
{
    changes++;
    snprintf(changed_id, sizeof(changed_id), "%s", id);
}
static void set(const char *id, const char *st)
{
    for (size_t i = 0; i < sizeof(W) / sizeof(W[0]); i++)
        if (!strcmp(W[i].id, id)) snprintf(W[i].st, sizeof(W[i].st), "%s", st);
}

static const char *put(hub_group_t *g, const char *json, char *id)
{
    cJSON *d = cJSON_Parse(json);
    const char *r = hub_group_put(g, d, id, 16);
    cJSON_Delete(d);
    return r;
}

TEST(group_binary_any_all_and_changes)
{
    hub_group_t g;
    hub_group_hooks_t h = {.state = w_state, .call = w_call, .changed = w_changed};
    hub_group_init(&g, &h);
    set("zw_door1", "off");
    set("zw_door2", "off");
    char id[16];
    CHECK(put(&g, "{\"name\":\"All doors\",\"type\":\"binary_sensor\",\"device_class\":\"door\",\"members\":[\"zw_door1\",\"zw_door2\"]}", id) == NULL);
    CHECK_STR(id, "g1");
    const hub_provider_t *p = &g.provider;
    CHECK_EQ(p->device_count(p->ctx), 1);
    hub_device_t d;
    hub_entity_t e[2];
    CHECK_EQ(p->device(p->ctx, 0, &d, e, 2), 1);
    CHECK_STR(d.id, "group_g1");
    CHECK_STR(e[0].unique_id, "group_g1_state");
    CHECK_STR(e[0].domain, "binary_sensor");
    CHECK_STR(e[0].device_class, "door");

    char st[16];
    cJSON *a = cJSON_CreateObject();
    CHECK(p->state(p->ctx, "group_g1_state", st, sizeof(st), a));
    CHECK_STR(st, "off");
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(a, "entity_id")), 2);
    cJSON_Delete(a);

    changes = 0;
    set("zw_door1", "on");
    hub_group_on_state(&g, "zw_door1");
    CHECK_EQ(changes, 1);
    CHECK_STR(changed_id, "group_g1_state");
    CHECK(p->state(p->ctx, "group_g1_state", st, sizeof(st), NULL));
    CHECK_STR(st, "on");
    set("zw_door2", "on");
    hub_group_on_state(&g, "zw_door2");
    CHECK_EQ(changes, 1); /* still on: no change */
    hub_group_on_state(&g, "zw_lamp"); /* not a member */
    CHECK_EQ(changes, 1);

    /* all: on only when both are */
    CHECK(put(&g, "{\"id\":\"g1\",\"name\":\"All doors\",\"type\":\"binary_sensor\",\"mode\":\"all\",\"members\":[\"zw_door1\",\"zw_door2\"]}", id) == NULL);
    set("zw_door2", "off");
    hub_group_on_state(&g, "zw_door2");
    CHECK(p->state(p->ctx, "group_g1_state", st, sizeof(st), NULL));
    CHECK_STR(st, "off");
    /* members gone or unavailable: the group too */
    set("zw_door1", "unavailable");
    set("zw_door2", "unavailable");
    CHECK(p->state(p->ctx, "group_g1_state", st, sizeof(st), NULL));
    CHECK_STR(st, "unavailable");
    CHECK_EQ(p->service(p->ctx, "group_g1_state", "binary_sensor.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK(!p->state(p->ctx, "group_g1", st, sizeof(st), NULL));
    CHECK(!p->state(p->ctx, "group_g9_state", st, sizeof(st), NULL));
    hub_group_free(&g);
}

TEST(group_switch_light_cover_services)
{
    hub_group_t g;
    hub_group_hooks_t h = {.state = w_state, .call = w_call, .changed = w_changed};
    hub_group_init(&g, &h);
    set("zw_lamp", "off");
    set("zw_door1", "off");
    char id[16];
    CHECK(put(&g, "{\"name\":\"Stuff\",\"type\":\"switch\",\"members\":[\"zw_lamp\",\"zw_door1\",\"zw_missing\"]}", id) == NULL);
    const hub_provider_t *p = &g.provider;
    calls[0] = 0;
    cJSON *data = cJSON_Parse("{\"entity_id\":\"group_g1_state\"}");
    CHECK_EQ(p->service(p->ctx, "group_g1_state", "switch.turn_on", data), HUB_OK);
    CHECK_STR(calls, "zw_lamp homeassistant.turn_on {};zw_door1 homeassistant.turn_on {};zw_missing homeassistant.turn_on {};");
    calls[0] = 0;
    set("zw_lamp", "on");
    CHECK_EQ(p->service(p->ctx, "group_g1_state", "switch.toggle", data), HUB_OK); /* group is on: all off */
    CHECK(strstr(calls, "zw_lamp homeassistant.turn_off") != NULL);
    cJSON_Delete(data);
    CHECK_EQ(p->service(p->ctx, "group_g1_state", "switch.open_cover", NULL), HUB_ERR_NOT_SUPPORTED);

    CHECK(put(&g, "{\"name\":\"Lights\",\"type\":\"light\",\"members\":[\"zw_lamp\"]}", id) == NULL);
    CHECK_STR(id, "g2");
    calls[0] = 0;
    data = cJSON_Parse("{\"entity_id\":\"group_g2_state\",\"brightness_pct\":40}");
    CHECK_EQ(p->service(p->ctx, "group_g2_state", "light.turn_on", data), HUB_OK);
    CHECK_STR(calls, "zw_lamp light.turn_on {\"brightness_pct\":40};");
    cJSON_Delete(data);

    CHECK(put(&g, "{\"name\":\"Blinds\",\"type\":\"cover\",\"members\":[\"zw_blind\"]}", id) == NULL);
    char st[16];
    CHECK(p->state(p->ctx, "group_g3_state", st, sizeof(st), NULL));
    CHECK_STR(st, "closed");
    calls[0] = 0;
    CHECK_EQ(p->service(p->ctx, "group_g3_state", "cover.open_cover", NULL), HUB_OK);
    CHECK_STR(calls, "zw_blind cover.open_cover {};");
    CHECK_EQ(p->service(p->ctx, "group_g3_state", "cover.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);

    /* only members that don't exist: the error comes back */
    CHECK(put(&g, "{\"name\":\"Ghosts\",\"type\":\"switch\",\"members\":[\"nope\"]}", id) == NULL);
    CHECK_EQ(p->service(p->ctx, "group_g4_state", "switch.turn_on", NULL), HUB_ERR_NOT_FOUND);
    hub_group_free(&g);
}

TEST(group_validation_save_load)
{
    hub_group_t g;
    hub_group_init(&g, NULL);
    char id[16];
    CHECK(put(&g, "{\"type\":\"switch\",\"members\":[\"a\"]}", id) != NULL);                 /* no name */
    CHECK(put(&g, "{\"name\":\"x\",\"type\":\"lock\",\"members\":[\"a\"]}", id) != NULL);   /* type */
    CHECK(put(&g, "{\"name\":\"x\",\"type\":\"switch\",\"members\":[]}", id) != NULL);
    CHECK(put(&g, "{\"name\":\"x\",\"type\":\"switch\",\"members\":[\"a\",\"a\"]}", id) != NULL);
    CHECK(put(&g, "{\"name\":\"x\",\"type\":\"switch\",\"members\":[\"group_g1_state\"]}", id) != NULL);
    CHECK(put(&g, "{\"name\":\"x\",\"type\":\"switch\",\"mode\":\"most\",\"members\":[\"a\"]}", id) != NULL);
    CHECK(put(&g, "{\"id\":\"g7\",\"name\":\"x\",\"type\":\"switch\",\"members\":[\"a\"]}", id) != NULL);
    CHECK(put(&g, "{\"name\":\"A\",\"type\":\"switch\",\"members\":[\"a\"],\"junk\":1}", id) == NULL);
    CHECK(put(&g, "{\"name\":\"B\",\"type\":\"switch\",\"members\":[\"b\"]}", id) == NULL);
    char *s = hub_group_export(&g);
    CHECK(!strstr(s, "junk") && strstr(s, "\"mode\":\"any\""));
    hub_group_t r;
    hub_group_init(&r, NULL);
    CHECK(hub_group_load(&r, s));
    CHECK_EQ(cJSON_GetArraySize(hub_group_list(&r)), 2);
    CHECK(hub_group_delete(&r, "g1"));
    CHECK(!hub_group_delete(&r, "g1"));
    CHECK(put(&r, "{\"name\":\"C\",\"type\":\"switch\",\"members\":[\"c\"]}", id) == NULL);
    CHECK_STR(id, "g3"); /* not reused */
    cJSON *st = hub_group_status_json(&r);
    char *ss = cJSON_PrintUnformatted(st);
    CHECK(strstr(ss, "\"entity_id\":\"group_g2_state\"") && strstr(ss, "\"state\":\"unavailable\""));
    cJSON_free(ss);
    cJSON_Delete(st);
    CHECK(!hub_group_load(&r, "{}"));
    cJSON_free(s);
    hub_group_free(&g);
    hub_group_free(&r);
}

TEST(group_presence_everyone)
{
    hub_group_t g;
    hub_group_hooks_t h = {.state = w_state, .call = w_call, .changed = w_changed};
    hub_group_init(&g, &h);
    set("phone_a", "home");
    set("phone_b", "not_home");
    char id[16];
    CHECK(put(&g, "{\"name\":\"Anyone\",\"type\":\"presence\",\"members\":[\"phone_a\",\"phone_b\"]}", id) == NULL);
    CHECK(put(&g, "{\"name\":\"Everyone\",\"type\":\"presence\",\"mode\":\"all\",\"members\":[\"phone_a\",\"phone_b\"]}", id) == NULL);
    const hub_provider_t *p = &g.provider;
    hub_device_t d;
    hub_entity_t e[2];
    CHECK_EQ(p->device(p->ctx, 0, &d, e, 2), 1);
    CHECK_STR(e[0].domain, "device_tracker");
    char st[16];
    CHECK(p->state(p->ctx, "group_g1_state", st, sizeof(st), NULL));
    CHECK_STR(st, "home");
    CHECK(p->state(p->ctx, "group_g2_state", st, sizeof(st), NULL));
    CHECK_STR(st, "not_home");
    /* the last one leaves: both say away, and both changed */
    changes = 0;
    set("phone_a", "not_home");
    hub_group_on_state(&g, "phone_a");
    CHECK(p->state(p->ctx, "group_g1_state", st, sizeof(st), NULL));
    CHECK_STR(st, "not_home");
    CHECK(changes >= 1);
    set("phone_a", "home");
    set("phone_b", "home");
    hub_group_on_state(&g, "phone_b");
    CHECK(p->state(p->ctx, "group_g2_state", st, sizeof(st), NULL));
    CHECK_STR(st, "home");
    CHECK_EQ(p->service(p->ctx, "group_g1_state", "homeassistant.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    hub_group_free(&g);
}
