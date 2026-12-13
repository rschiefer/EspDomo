/* hub_scene: scenes turn into each entity's own service calls. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_scene.h"
#include "testing.h"

static char calls[2048], saved[4096], changed[64];
static int64_t now_s = 1800000000;
static const char *fail_id;

static hub_result_t s_call(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    char *d = data ? cJSON_PrintUnformatted(data) : NULL;
    size_t n = strlen(calls);
    snprintf(calls + n, sizeof(calls) - n, "%s %s %s;", id, svc, d ? d : "-");
    cJSON_free(d);
    return fail_id && !strcmp(fail_id, id) ? HUB_ERR_NOT_FOUND : HUB_OK;
}
static void s_save(void *ctx, const char *j) { snprintf(saved, sizeof(saved), "%s", j); }
static void s_changed(void *ctx, const char *id) { snprintf(changed, sizeof(changed), "%s", id); }
static int64_t s_now(void *ctx) { return now_s; }
static const hub_scene_hooks_t HOOKS = {.call = s_call, .save = s_save, .changed = s_changed, .now = s_now};

static const char *put(hub_scene_t *s, const char *json, char *id)
{
    cJSON *d = cJSON_Parse(json);
    const char *r = hub_scene_put(s, d, id, 16);
    cJSON_Delete(d);
    return r;
}

TEST(scene_turn_on)
{
    hub_scene_t s;
    hub_scene_init(&s, &HOOKS);
    char id[16];
    const char *why = put(&s, "{\"name\":\"Movie\",\"entities\":["
        "{\"entity_id\":\"dim\",\"domain\":\"light\",\"state\":\"on\",\"brightness\":60,\"junk\":1},"
        "{\"entity_id\":\"bulb\",\"domain\":\"light\",\"state\":\"on\",\"color_temp_kelvin\":2700},"
        "{\"entity_id\":\"lamp\",\"domain\":\"light\",\"state\":\"off\"},"
        "{\"entity_id\":\"plug\",\"domain\":\"switch\",\"state\":\"off\"},"
        "{\"entity_id\":\"blind\",\"domain\":\"cover\",\"state\":\"open\",\"position\":30},"
        "{\"entity_id\":\"shade\",\"domain\":\"cover\",\"state\":\"closed\"},"
        "{\"entity_id\":\"stat\",\"domain\":\"climate\",\"state\":\"heat\",\"temperature\":20.5},"
        "{\"entity_id\":\"mode\",\"domain\":\"input_select\",\"state\":\"Night\"},"
        "{\"entity_id\":\"fan\",\"domain\":\"fan\",\"state\":\"on\",\"percentage\":40},"
        "{\"entity_id\":\"num\",\"domain\":\"number\",\"state\":\"7\"},"
        "{\"entity_id\":\"guest\",\"domain\":\"input_boolean\",\"state\":\"on\"}]}", id);
    CHECK(why == NULL);
    if (why) printf("%s\n", why);
    CHECK_STR(id, "s1");
    CHECK(strstr(saved, "junk") == NULL);
    hub_device_t d;
    hub_entity_t e[2];
    CHECK_EQ(s.provider.device(s.provider.ctx, 0, &d, e, 2), 1);
    CHECK_STR(e[0].domain, "scene");
    CHECK_STR(e[0].unique_id, "scene_s1_state");
    char st[48];
    CHECK(s.provider.state(s.provider.ctx, "scene_s1_state", st, sizeof(st), NULL));
    CHECK_STR(st, "unknown");
    calls[0] = 0;
    CHECK_EQ(s.provider.service(s.provider.ctx, "scene_s1_state", "scene.turn_on", NULL), HUB_OK);
    CHECK_STR(calls,
              "dim light.turn_on {\"brightness\":60};"
              "bulb light.turn_on {\"color_temp_kelvin\":2700};"
              "lamp light.turn_off -;"
              "plug switch.turn_off -;"
              "blind cover.set_cover_position {\"position\":30};"
              "shade cover.close_cover -;"
              "stat climate.set_hvac_mode {\"hvac_mode\":\"heat\"};"
              "stat climate.set_temperature {\"temperature\":20.5};"
              "mode input_select.select_option {\"option\":\"Night\"};"
              "fan fan.set_percentage {\"percentage\":40};"
              "num number.set_value {\"value\":7};"
              "guest input_boolean.turn_on -;");
    CHECK_STR(changed, "scene_s1_state");
    CHECK(s.provider.state(s.provider.ctx, "scene_s1_state", st, sizeof(st), NULL));
    CHECK_STR(st, "2027-01-15T08:00:00Z");
    CHECK_EQ(s.provider.service(s.provider.ctx, "scene_s1_state", "light.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(s.provider.service(s.provider.ctx, "scene_s9_state", "scene.turn_on", NULL), HUB_ERR_NOT_FOUND);
    /* one entity gone: the rest still set, the failure counted */
    fail_id = "plug";
    int failed = -1;
    CHECK_EQ(hub_scene_activate(&s, "s1", &failed), HUB_OK);
    CHECK_EQ(failed, 1);
    fail_id = NULL;
    cJSON *j = hub_scene_status_json(&s);
    const cJSON *x = cJSON_GetArrayItem(cJSON_GetObjectItem(j, "scenes"), 0);
    CHECK_STR(cJSON_GetObjectItem(x, "entity_id")->valuestring, "scene_s1_state");
    CHECK_EQ((int64_t)cJSON_GetObjectItem(x, "last_activated")->valuedouble, now_s);
    cJSON_Delete(j);
    /* save and load */
    hub_scene_t r;
    hub_scene_init(&r, NULL);
    CHECK(hub_scene_load(&r, saved));
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(cJSON_GetArrayItem(hub_scene_list(&r), 0), "entities")), 11);
    CHECK(put(&r, "{\"name\":\"b\",\"entities\":[{\"entity_id\":\"x\",\"domain\":\"switch\",\"state\":\"on\"}]}", id) == NULL);
    CHECK_STR(id, "s2");
    CHECK(hub_scene_delete(&r, "s1"));
    CHECK(!hub_scene_delete(&r, "s1"));
    hub_scene_free(&r);
    hub_scene_free(&s);
}

TEST(scene_validation)
{
    hub_scene_t s;
    hub_scene_init(&s, NULL);
    char id[16];
    CHECK(put(&s, "{\"name\":\"x\",\"entities\":[]}", id) != NULL);
    CHECK(put(&s, "{\"entities\":[{\"entity_id\":\"a\",\"domain\":\"switch\",\"state\":\"on\"}]}", id) != NULL);
    CHECK(put(&s, "{\"name\":\"x\",\"entities\":[{\"entity_id\":\"a\",\"domain\":\"sensor\",\"state\":\"on\"}]}", id) != NULL);
    CHECK(put(&s, "{\"name\":\"x\",\"entities\":[{\"entity_id\":\"a\",\"domain\":\"switch\",\"state\":\"dim\"}]}", id) != NULL);
    CHECK(put(&s, "{\"name\":\"x\",\"entities\":[{\"entity_id\":\"a\",\"domain\":\"light\",\"state\":\"on\",\"brightness\":300}]}", id) != NULL);
    CHECK(put(&s, "{\"name\":\"x\",\"entities\":[{\"entity_id\":\"a\",\"domain\":\"cover\",\"state\":\"half\"}]}", id) != NULL);
    CHECK(put(&s, "{\"name\":\"x\",\"entities\":[{\"entity_id\":\"a\",\"domain\":\"number\",\"state\":\"abc\"}]}", id) != NULL);
    CHECK(put(&s, "{\"name\":\"x\",\"entities\":[{\"entity_id\":\"scene_s1_state\",\"domain\":\"switch\",\"state\":\"on\"}]}", id) != NULL);
    CHECK(put(&s, "{\"name\":\"x\",\"entities\":[{\"entity_id\":\"a\",\"domain\":\"switch\",\"state\":\"on\"},"
                  "{\"entity_id\":\"a\",\"domain\":\"switch\",\"state\":\"off\"}]}", id) != NULL);
    CHECK(put(&s, "{\"id\":\"s7\",\"name\":\"x\",\"entities\":[{\"entity_id\":\"a\",\"domain\":\"switch\",\"state\":\"on\"}]}", id) != NULL);
    CHECK(!hub_scene_load(&s, "{}"));
    hub_scene_free(&s);
}
