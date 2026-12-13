/* hub_auto: entity automations, with fake entities and service calls. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_auto.h"
#include "testing.h"

typedef struct {
    char calls[16][256];
    int n_calls;
    int saves;
    char logs[8][160];
    int n_logs;
    char door[16];     /* state of "door" for conditions */
    double temp;       /* state of "temp" */
} fake_t;

static fake_t F;

static hub_result_t f_call(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    fake_t *f = ctx;
    if (f->n_calls < 16) {
        char *d = data ? cJSON_PrintUnformatted(data) : NULL;
        snprintf(f->calls[f->n_calls++], sizeof(f->calls[0]), "%s %s%s%s", svc, id, d ? " " : "", d ? d : "");
        free(d);
    }
    return strcmp(id, "broken") ? HUB_OK : HUB_ERR_NOT_FOUND;
}

static bool f_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    fake_t *f = ctx;
    if (!strcmp(id, "door")) snprintf(st, len, "%s", f->door);
    else if (!strcmp(id, "temp")) snprintf(st, len, "%.1f", f->temp);
    else return false;
    return true;
}

static void f_save(void *ctx, const char *json) { ((fake_t *)ctx)->saves++; }
static void f_log(void *ctx, const char *t)
{
    fake_t *f = ctx;
    if (f->n_logs < 8) snprintf(f->logs[f->n_logs++], sizeof(f->logs[0]), "%s", t);
}

static hub_auto_t A;
static uint32_t T;

static void setup(void)
{
    memset(&F, 0, sizeof(F));
    snprintf(F.door, sizeof(F.door), "off");
    hub_auto_hooks_t h = {.call = f_call, .state = f_state, .save = f_save, .log = f_log, .ctx = &F};
    hub_auto_init(&A, &h);
    T = 1000;
    hub_auto_tick(&A, T, 1765500000, 0, -1); /* the firmware ticks from the start */
}

static const char *put(const char *json)
{
    static char id[16];
    cJSON *d = cJSON_Parse(json);
    const char *why = hub_auto_put(&A, d, id, sizeof(id));
    cJSON_Delete(d);
    return why ? why : id;
}

static void st(const char *id, const char *state) { hub_auto_on_state(&A, id, state, NULL); }
static void tick(uint32_t ms) { T += ms; hub_auto_tick(&A, T, 1765500000, 0, -1); }

TEST(hub_auto_state_trigger_conditions_delay)
{
    setup();
    CHECK_STR(put("{\"name\":\"Door alarm\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"door\",\"to\":\"on\"}],"
                  "\"actions\":[{\"service\":\"siren.turn_on\",\"entity_id\":\"siren\"},{\"delay_s\":30},"
                  "{\"service\":\"siren.turn_off\",\"entity_id\":\"siren\"}]}"), "a1");
    CHECK_EQ(F.saves, 1);
    /* the first state seen only seeds */
    st("door", "on");
    CHECK_EQ(F.n_calls, 0);
    st("door", "off");
    st("door", "on");
    CHECK_EQ(F.n_calls, 1);
    CHECK_STR(F.calls[0], "siren.turn_on siren");
    /* while it waits in the delay a new trigger is ignored */
    st("door", "off");
    st("door", "on");
    CHECK_EQ(F.n_calls, 1);
    tick(29000);
    CHECK_EQ(F.n_calls, 1);
    tick(1500);
    CHECK_EQ(F.n_calls, 2);
    CHECK_STR(F.calls[1], "siren.turn_off siren");
    /* the same state again (attributes unchanged) is no change */
    st("door", "on");
    CHECK_EQ(F.n_calls, 2);
    cJSON *s = hub_auto_status_json(&A);
    const cJSON *a = cJSON_GetArrayItem(cJSON_GetObjectItem(s, "automations"), 0);
    CHECK(cJSON_GetObjectItem(a, "last_triggered")->valuedouble == 1765500000);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(a, "running")));
    cJSON_Delete(s);

    /* a condition: only while "temp" is below 10 */
    CHECK_STR(put("{\"name\":\"Cold door\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"door\",\"from\":\"on\",\"to\":\"off\"}],"
                  "\"conditions\":[{\"type\":\"numeric\",\"entity_id\":\"temp\",\"below\":10}],"
                  "\"actions\":[{\"service\":\"light.turn_on\",\"entity_id\":\"lamp\",\"data\":{\"brightness_pct\":30}}]}"), "a2");
    F.temp = 20;
    st("door", "off");
    CHECK_EQ(F.n_calls, 2);
    F.temp = 5;
    st("door", "on");
    st("door", "off");
    CHECK_STR(F.calls[F.n_calls - 1], "light.turn_on lamp {\"brightness_pct\":30}");

    /* disabled: nothing; run by hand: actions without conditions */
    int n = F.n_calls;
    CHECK(hub_auto_enable(&A, "a2", false));
    st("door", "on");
    st("door", "off");
    CHECK_EQ(F.n_calls, n);
    CHECK(hub_auto_run(&A, "a2"));
    CHECK_EQ(F.n_calls, n + 1);
    /* a failing call is logged */
    CHECK_STR(put("{\"name\":\"Bad\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"door\"}],"
                  "\"actions\":[{\"service\":\"switch.turn_on\",\"entity_id\":\"broken\"}]}"), "a3");
    st("door", "on");
    CHECK(F.n_logs > 0 && strstr(F.logs[F.n_logs - 1], "failed") != NULL);
    CHECK(hub_auto_delete(&A, "a1"));
    CHECK(!hub_auto_delete(&A, "a1"));
    CHECK_EQ(cJSON_GetArraySize(hub_auto_list(&A)), 2);
    hub_auto_free(&A);
}

TEST(hub_auto_numeric_for_and_attribute)
{
    setup();
    CHECK_STR(put("{\"name\":\"Hot\",\"triggers\":[{\"type\":\"numeric\",\"entity_id\":\"temp\",\"above\":25,\"for_s\":60}],"
                  "\"actions\":[{\"service\":\"fan.turn_on\",\"entity_id\":\"fan\"}]}"), "a1");
    st("temp", "20");
    st("temp", "26");
    tick(30000);
    st("temp", "24"); /* dropped back before a minute: no fire */
    tick(40000);
    CHECK_EQ(F.n_calls, 0);
    st("temp", "27");
    tick(30000);
    st("temp", "28"); /* still above: the wait continues */
    tick(31000);
    CHECK_EQ(F.n_calls, 1);
    st("temp", "29");
    tick(70000);
    CHECK_EQ(F.n_calls, 1); /* staying above doesn't repeat */

    /* an attribute: climate current_temperature */
    CHECK_STR(put("{\"name\":\"Heat\",\"triggers\":[{\"type\":\"numeric\",\"entity_id\":\"tstat\",\"attribute\":\"current_temperature\",\"below\":18}],"
                  "\"actions\":[{\"service\":\"climate.set_hvac_mode\",\"entity_id\":\"tstat\",\"data\":{\"hvac_mode\":\"heat\"}}]}"), "a2");
    cJSON *a = cJSON_Parse("{\"current_temperature\":19}");
    hub_auto_on_state(&A, "tstat", "off", a);
    cJSON_Delete(a);
    a = cJSON_Parse("{\"current_temperature\":17.5}");
    hub_auto_on_state(&A, "tstat", "off", a);
    cJSON_Delete(a);
    CHECK_EQ(F.n_calls, 2);
    CHECK_STR(F.calls[1], "climate.set_hvac_mode tstat {\"hvac_mode\":\"heat\"}");
    hub_auto_free(&A);
}

TEST(hub_auto_time_and_events)
{
    setup();
    CHECK_STR(put("{\"name\":\"Morning\",\"triggers\":[{\"type\":\"time\",\"at\":\"07:30\",\"days\":[1,2,3,4,5]}],"
                  "\"actions\":[{\"service\":\"light.turn_on\",\"entity_id\":\"lamp\"}]}"), "a1");
    CHECK_STR(put("{\"name\":\"Night door\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"door\",\"to\":\"on\"}],"
                  "\"conditions\":[{\"type\":\"time\",\"after\":\"22:00\",\"before\":\"06:00\"}],"
                  "\"actions\":[{\"service\":\"siren.turn_on\",\"entity_id\":\"siren\"}]}"), "a2");
    CHECK_STR(put("{\"name\":\"Button\",\"triggers\":[{\"type\":\"event\",\"entity_id\":\"remote\",\"event_type\":\"pressed_2x\"}],"
                  "\"actions\":[{\"service\":\"switch.toggle\",\"entity_id\":\"plug\"}]}"), "a3");
    /* local day 20437 = Monday 2025-12-15 */
    int32_t mon = 20437;
    hub_auto_tick(&A, T, 0, mon, 7 * 60 + 30); /* first reading arms: no fire at boot */
    CHECK_EQ(F.n_calls, 0);
    hub_auto_tick(&A, T, 0, mon + 1, 7 * 60 + 29);
    hub_auto_tick(&A, T, 0, mon + 1, 7 * 60 + 31); /* 07:30 skipped: caught up */
    CHECK_EQ(F.n_calls, 1);
    hub_auto_tick(&A, T, 0, mon + 5, 7 * 60 + 29); /* Saturday */
    hub_auto_tick(&A, T, 0, mon + 5, 7 * 60 + 30);
    CHECK_EQ(F.n_calls, 1);

    /* time window across midnight */
    st("door", "off");
    hub_auto_tick(&A, T, 0, mon + 6, 21 * 60);
    st("door", "on");
    CHECK_EQ(F.n_calls, 1);
    st("door", "off");
    hub_auto_tick(&A, T, 0, mon + 7, 2 * 60);
    st("door", "on");
    CHECK_EQ(F.n_calls, 2);
    CHECK_STR(F.calls[1], "siren.turn_on siren");

    hub_auto_on_event(&A, "remote", "pressed", NULL);
    CHECK_EQ(F.n_calls, 2);
    hub_auto_on_event(&A, "remote", "pressed_2x", NULL);
    CHECK_EQ(F.n_calls, 3);
    hub_auto_free(&A);
}

TEST(hub_auto_validation_and_load)
{
    setup();
    static const char *const bad[] = {
        "{\"triggers\":[],\"actions\":[{\"delay_s\":1}]}",
        "{\"triggers\":[{\"type\":\"state\"}],\"actions\":[{\"delay_s\":1}]}",
        "{\"triggers\":[{\"type\":\"time\",\"at\":\"25:00\"}],\"actions\":[{\"delay_s\":1}]}",
        "{\"triggers\":[{\"type\":\"numeric\",\"entity_id\":\"t\"}],\"actions\":[{\"delay_s\":1}]}",
        "{\"triggers\":[{\"type\":\"numeric\",\"entity_id\":\"t\",\"above\":5,\"below\":2}],\"actions\":[{\"delay_s\":1}]}",
        "{\"triggers\":[{\"type\":\"state\",\"entity_id\":\"d\",\"for_s\":999999}],\"actions\":[{\"delay_s\":1}]}",
        "{\"triggers\":[{\"type\":\"state\",\"entity_id\":\"d\"}],\"actions\":[]}",
        "{\"triggers\":[{\"type\":\"state\",\"entity_id\":\"d\"}],\"actions\":[{\"service\":\"turn_on\",\"entity_id\":\"x\"}]}",
        "{\"triggers\":[{\"type\":\"state\",\"entity_id\":\"d\"}],\"conditions\":[{\"type\":\"time\"}],\"actions\":[{\"delay_s\":1}]}",
        "{\"triggers\":[{\"type\":\"time\",\"at\":\"07:00\",\"days\":[7]}],\"actions\":[{\"delay_s\":1}]}",
        "{\"id\":\"a99\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"d\"}],\"actions\":[{\"delay_s\":1}]}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        cJSON *d = cJSON_Parse(bad[i]);
        CHECK(hub_auto_put(&A, d, NULL, 0) != NULL);
        cJSON_Delete(d);
    }
    CHECK_EQ(F.saves, 0);
    CHECK_STR(put("{\"name\":\"X\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"d\",\"to\":\"on\",\"junk\":1}],"
                  "\"actions\":[{\"delay_s\":1}]}"), "a1");
    /* replace by id keeps the id */
    CHECK_STR(put("{\"id\":\"a1\",\"name\":\"Y\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"d\"}],\"actions\":[{\"delay_s\":2}]}"), "a1");
    char *x = hub_auto_export(&A);
    CHECK(strstr(x, "\"Y\"") && !strstr(x, "junk"));
    hub_auto_t B;
    hub_auto_init(&B, NULL);
    CHECK(hub_auto_load(&B, x));
    CHECK_EQ(cJSON_GetArraySize(hub_auto_list(&B)), 1);
    /* the next new one gets a fresh id */
    cJSON *d = cJSON_Parse("{\"triggers\":[{\"type\":\"state\",\"entity_id\":\"d\"}],\"actions\":[{\"delay_s\":1}]}");
    char id[16];
    CHECK(hub_auto_put(&B, d, id, sizeof(id)) == NULL);
    CHECK_STR(id, "a2");
    cJSON_Delete(d);
    CHECK(!hub_auto_load(&B, "{}"));
    /* bad entries in a saved list are skipped */
    CHECK(hub_auto_load(&B, "[{\"id\":\"a5\",\"triggers\":[],\"actions\":[]},{\"id\":\"a6\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"d\"}],\"actions\":[{\"delay_s\":1}]}]"));
    CHECK_EQ(cJSON_GetArraySize(hub_auto_list(&B)), 1);
    free(x);
    hub_auto_free(&B);
    hub_auto_free(&A);
}

TEST(hub_auto_notify_action)
{
    setup();
    /* no entity needed, but a message is */
    CHECK_STR(put("{\"triggers\":[{\"type\":\"state\",\"entity_id\":\"door\",\"to\":\"on\"}],"
                  "\"actions\":[{\"service\":\"notify.notify\",\"data\":{\"title\":\"x\"}}]}"),
              "a notification needs a message (up to 200 characters)");
    CHECK_STR(put("{\"name\":\"Door\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"door\",\"to\":\"on\"}],"
                  "\"actions\":[{\"service\":\"notify.notify\",\"data\":{\"title\":\"Door\",\"message\":\"{{entity}} is {{state}}\"}}]}"),
              "a1");
    st("door", "off");
    st("door", "on");
    CHECK_EQ(F.n_calls, 1);
    /* the call carries what set it off */
    CHECK(strstr(F.calls[0], "notify.notify  {") == F.calls[0]);
    CHECK(strstr(F.calls[0], "\"_automation\":\"Door\"") != NULL);
    CHECK(strstr(F.calls[0], "\"_trigger\":\"door\"") != NULL);
    CHECK(strstr(F.calls[0], "\"_state\":\"on\"") != NULL);
    /* the saved definition keeps only the user's data */
    char *s = hub_auto_export(&A);
    CHECK(s && !strstr(s, "_trigger"));
    free(s);
    hub_auto_free(&A);
}

TEST(hub_auto_sun)
{
    setup();
    CHECK_STR(put("{\"triggers\":[{\"type\":\"sun\",\"event\":\"noon\"}],\"actions\":[{\"delay_s\":1}]}"),
              "a sun trigger needs \"event\": sunrise or sunset");
    CHECK_STR(put("{\"triggers\":[{\"type\":\"sun\",\"event\":\"sunset\",\"offset_min\":500}],\"actions\":[{\"delay_s\":1}]}"),
              "offset_min must be -180 .. 180");
    CHECK_STR(put("{\"name\":\"Dusk\",\"triggers\":[{\"type\":\"sun\",\"event\":\"sunset\",\"offset_min\":-30}],"
                  "\"actions\":[{\"service\":\"light.turn_on\",\"entity_id\":\"lamp\"}]}"), "a1");
    CHECK_STR(put("{\"name\":\"Dark door\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"door\",\"to\":\"on\"}],"
                  "\"conditions\":[{\"type\":\"sun\",\"state\":\"down\"}],"
                  "\"actions\":[{\"service\":\"light.turn_on\",\"entity_id\":\"porch\"}]}"), "a2");
    int32_t mon = 20437;
    /* no location: nothing fires and the condition fails */
    hub_auto_tick(&A, T, 0, mon, 12 * 60);
    hub_auto_tick(&A, T, 0, mon, 18 * 60);
    st("door", "off");
    st("door", "on");
    CHECK_EQ(F.n_calls, 0);
    /* sunrise 07:10, sunset 16:40: the trigger at 16:10 */
    hub_auto_set_sun(&A, 7 * 60 + 10, 16 * 60 + 40);
    hub_auto_tick(&A, T, 0, mon + 1, 16 * 60 + 9);
    CHECK_EQ(F.n_calls, 0);
    hub_auto_tick(&A, T, 0, mon + 1, 16 * 60 + 10);
    CHECK_EQ(F.n_calls, 1);
    CHECK_STR(F.calls[0], "light.turn_on lamp");
    /* the condition: in daylight no, after sunset yes */
    hub_auto_tick(&A, T, 0, mon + 1, 16 * 60 + 39);
    st("door", "off");
    st("door", "on");
    CHECK_EQ(F.n_calls, 1);
    hub_auto_tick(&A, T, 0, mon + 1, 16 * 60 + 40);
    st("door", "off");
    st("door", "on");
    CHECK_EQ(F.n_calls, 2);
    CHECK_STR(F.calls[1], "light.turn_on porch");
    /* the times are in the status */
    cJSON *s = hub_auto_status_json(&A);
    char *j = cJSON_PrintUnformatted(s);
    CHECK(strstr(j, "\"sunrise\":\"07:10\"") && strstr(j, "\"sunset\":\"16:40\""));
    free(j);
    cJSON_Delete(s);
    /* polar: unknown again */
    hub_auto_set_sun(&A, -1, -1);
    hub_auto_tick(&A, T, 0, mon + 2, 16 * 60 + 10);
    CHECK_EQ(F.n_calls, 2);
    hub_auto_free(&A);
}
