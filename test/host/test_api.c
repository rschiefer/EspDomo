#include "cJSON.h"
#include "harness.h"
#include "testing.h"
#include "zw_api.h"
#include "zw_entity.h"
#include "hub_registry.h"
#include "hub_auto.h"
#include "zw_defs.h"
#include "zw_internal.h"

static harness_t H;
static zw_event_log_t LOG;

static void sys_status(void *ctx, cJSON *o) { cJSON_AddStringToObject(o, "fw", "test"); }

static int sys_request(void *ctx, const char *method, const char *path, cJSON *body, char **out)
{
    *out = strdup("{\"rebooting\":true}");
    return 200;
}

static zw_api_t API = {.events = &LOG, .sys_status = sys_status, .sys_request = sys_request};

/* event hook that also feeds the log (like the firmware does) */
static void (*s_prev_event)(void *, const zw_event_t *);
static void log_event(void *ctx, const zw_event_t *ev)
{
    zw_event_log_push(&LOG, ev, 0);
    s_prev_event(ctx, ev);
}

static harness_t *setup(void)
{
    h_init(&H);
    zw_event_log_init(&LOG);
    s_prev_event = H.ctrl.hooks.event;
    H.ctrl.hooks.event = log_event;
    return &H;
}

static cJSON *call(harness_t *h, const char *method, const char *path, const char *body, int *status)
{
    char *out = NULL;
    *status = zw_api_handle(&h->ctrl, &API, method, path, body, &out);
    cJSON *j = cJSON_Parse(out);
    free(out);
    return j;
}

TEST(api_status_and_nodes)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    int st;
    cJSON *j = call(h, "GET", "/api/status", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON *ct = cJSON_GetObjectItem(j, "controller");
    CHECK_STR(cJSON_GetObjectItem(ct, "state")->valuestring, "ready");
    CHECK_STR(cJSON_GetObjectItem(ct, "home_id")->valuestring, "1a2b3c4d");
    CHECK_STR(cJSON_GetObjectItem(ct, "version")->valuestring, "Z-Wave 7.23");
    CHECK_STR(cJSON_GetObjectItem(ct, "region_name")->valuestring, "USA");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "system"), "fw")->valuestring, "test");
    cJSON_Delete(j);

    j = call(h, "GET", "/api/nodes", NULL, &st);
    CHECK_EQ(st, 200);
    CHECK_EQ(cJSON_GetArraySize(j), 2);
    cJSON *n2 = cJSON_GetArrayItem(j, 0);
    CHECK_EQ(cJSON_GetObjectItem(n2, "id")->valueint, 2);
    CHECK_STR(cJSON_GetObjectItem(n2, "state")->valuestring, "ready");
    CHECK_STR(cJSON_GetObjectItem(n2, "device_class")->valuestring, "Binary Switch");
    cJSON *vals = cJSON_GetObjectItem(n2, "values");
    CHECK(cJSON_GetArraySize(vals) >= 1);
    cJSON *v = cJSON_GetArrayItem(vals, 0);
    CHECK_STR(cJSON_GetObjectItem(v, "display")->valuestring, "off");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(v, "writable")));
    cJSON *n3 = cJSON_GetArrayItem(j, 1);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(n3, "sleeping")));
    CHECK_STR(cJSON_GetObjectItem(n3, "interview_stage")->valuestring, "node info");
    cJSON_Delete(j);
    h_deinit(h);
}

/* signal: the stick's transmit report (route, ACK RSSI, noise) and its background noise */
TEST(api_signal)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_add_switch(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 8000);
    int st;
    cJSON *j = call(h, "GET", "/api/status", NULL, &st);
    cJSON *nz = cJSON_GetObjectItem(cJSON_GetObjectItem(j, "controller"), "noise_dbm");
    CHECK(cJSON_IsArray(nz) && cJSON_GetArraySize(nz) == 3);
    CHECK_EQ(cJSON_GetArrayItem(nz, 0)->valueint, -102);
    CHECK(cJSON_IsNull(cJSON_GetArrayItem(nz, 2)));
    cJSON_Delete(j);

    j = call(h, "GET", "/api/nodes", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON *r2 = cJSON_GetObjectItem(cJSON_GetArrayItem(j, 0), "radio");
    CHECK_EQ(cJSON_GetObjectItem(r2, "ack_rssi_dbm")->valueint, -71);
    CHECK_EQ(cJSON_GetObjectItem(r2, "noise_dbm")->valueint, -101);
    cJSON *rt = cJSON_GetObjectItem(r2, "route");
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(rt, "via")), 0);
    CHECK_STR(cJSON_GetObjectItem(rt, "speed")->valuestring, "100k");
    cJSON *rt4 = cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetArrayItem(j, 1), "radio"), "route");
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(rt4, "via")), 1);
    CHECK_EQ(cJSON_GetArrayItem(cJSON_GetObjectItem(rt4, "via"), 0)->valueint, 3);
    cJSON_Delete(j);
    h_deinit(h);
}

/* neighbours: the stick is asked, one node at a time, which nodes each one hears */
TEST(api_neighbours)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_add_switch(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 30000);
    int st;
    cJSON *j = call(h, "GET", "/api/nodes", NULL, &st);
    CHECK(!cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetArrayItem(j, 0), "radio"), "neighbours"));
    cJSON_Delete(j);
    h_run(h, 3 * 60000);
    j = call(h, "GET", "/api/nodes", NULL, &st);
    cJSON *nb2 = cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetArrayItem(j, 0), "radio"), "neighbours");
    cJSON *nb3 = cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetArrayItem(j, 1), "radio"), "neighbours");
    CHECK(cJSON_IsArray(nb2) && cJSON_GetArraySize(nb2) == 2);
    CHECK_EQ(cJSON_GetArrayItem(nb2, 0)->valueint, 1);
    CHECK_EQ(cJSON_GetArrayItem(nb2, 1)->valueint, 3);
    CHECK(cJSON_IsArray(nb3) && cJSON_GetArraySize(nb3) == 2);
    CHECK_EQ(cJSON_GetArrayItem(nb3, 1)->valueint, 2);
    cJSON_Delete(j);
    h_deinit(h);
}

TEST(api_node_detail_and_set)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    int st;
    cJSON *j = call(h, "GET", "/api/nodes/2", NULL, &st);
    CHECK_EQ(st, 200);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(j, "command_classes")) >= 5);
    CHECK_STR(cJSON_GetObjectItem(j, "firmware")->valuestring, "1.4");
    CHECK_STR(cJSON_GetObjectItem(j, "manufacturer")->valuestring, "Zooz");
    CHECK_STR(cJSON_GetObjectItem(j, "manufacturer_id")->valuestring, "0x027a");
    cJSON_Delete(j);

    j = call(h, "POST", "/api/nodes/2/set", "{\"cc\":37,\"value\":1}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 1000);
    CHECK_EQ(s->sw, 0xFF);

    j = call(h, "POST", "/api/nodes/2/name", "{\"name\":\"Lamp\",\"location\":\"Den\"}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    j = call(h, "GET", "/api/nodes/2", NULL, &st);
    CHECK_STR(cJSON_GetObjectItem(j, "name")->valuestring, "Lamp");
    cJSON_Delete(j);

    /* out of range: 400, never truncated into another command class or parameter */
    int sends = h->sim.func_count[FUNC_SEND_DATA];
    static const char *const bad[] = {
        "{\"cc\":293,\"value\":1}", "{\"cc\":0,\"value\":1}", "{\"cc\":37,\"ep\":128,\"value\":1}",
        "{\"cc\":112,\"prop\":256,\"size\":1,\"value\":1}", "{\"cc\":112,\"prop\":5,\"size\":260,\"value\":1}",
        "{\"cc\":112,\"prop\":5,\"size\":4,\"value\":3000000000}", "{\"cc\":37,\"value\":-1e300}",
        "{\"cc\":112,\"prop\":5,\"size\":1,\"value\":300}", "{\"cc\":112,\"prop\":5,\"size\":1,\"value\":-129}",
        "{\"cc\":112,\"prop\":5,\"size\":2,\"value\":65536}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        j = call(h, "POST", "/api/nodes/2/set", bad[i], &st);
        CHECK_EQ(st, 400);
        cJSON_Delete(j);
    }
    h_run(h, 500);
    CHECK_EQ(h->sim.func_count[FUNC_SEND_DATA], sends);
    j = call(h, "POST", "/api/nodes/2/set", "{\"cc\":112,\"prop\":5,\"size\":4,\"value\":-2147483648}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/nodes/2/set", "{\"cc\":112,\"prop\":5,\"size\":1,\"value\":255}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/nodes/2/raw", "{\"data\":\"2501 00\",\"ep\":256}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);

    /* a long name with umlauts is cut on a character boundary (31 bytes max) */
    j = call(h, "POST", "/api/nodes/2/name", "{\"name\":\"K\u00fcchenlicht \u00fcber der Arbeitsfl\u00e4che\"}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    const zw_node_t *nn = zw_ctrl_node(&h->ctrl, 2);
    CHECK(nn && !strcmp(nn->info.name, "K\xc3\xbc" "chenlicht \xc3\xbc" "ber der Arbeitsf"));
    j = call(h, "POST", "/api/nodes/2/name", "{\"name\":\"Kitchen light over the worktop\u00e4\"}", &st);
    cJSON_Delete(j);
    CHECK(nn && !strcmp(nn->info.name, "Kitchen light over the worktop")); /* 31st byte was half of \u00e4 */
    char tiny[4];
    zw_utf8_copy(tiny, sizeof(tiny), "a\xe2\x82\xac"); /* a + euro sign (3 bytes) */
    CHECK_STR(tiny, "a");
    zw_utf8_copy(tiny, sizeof(tiny), "\xe2\x82\xac");
    CHECK_STR(tiny, "\xe2\x82\xac");

    /* hex: byte pairs only, never cut short or skipped over */
    static const char *const bad_raw[] = {
        "{\"data\":\"2g01\"}", "{\"data\":\"-1\"}", "{\"data\":\"0x25\"}", "{\"data\":\"250\"}",
        "{\"data\":\"" "2501000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "\"}", /* 47 bytes */
    };
    h_run(h, 3000); /* earlier sets and their follow-up gets are done */
    sends = h->sim.func_count[FUNC_SEND_DATA];
    for (size_t i = 0; i < sizeof(bad_raw) / sizeof(bad_raw[0]); i++) {
        j = call(h, "POST", "/api/nodes/2/raw", bad_raw[i], &st);
        CHECK_EQ(st, 400);
        cJSON_Delete(j);
    }
    h_run(h, 500);
    CHECK_EQ(h->sim.func_count[FUNC_SEND_DATA], sends);
    j = call(h, "POST", "/api/nodes/2/raw", "{\"data\":\"2501 00\"}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 1000);
    CHECK_EQ(s->sw, 0x00);
    h_deinit(h);
}

TEST(api_errors)
{
    harness_t *h = setup();
    CHECK(h_start_ready(h));
    int st;
    cJSON *j = call(h, "GET", "/api/nodes/9", NULL, &st);
    CHECK_EQ(st, 404);
    cJSON_Delete(j);
    j = call(h, "GET", "/api/nope", NULL, &st);
    CHECK_EQ(st, 404);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/nodes/abc/set", "{}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/inclusion/start", "{not json", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/controller/region", "{}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    /* never wrapped onto another region (256 would be Europe) */
    static const char *const bad_region[] = {"{\"region\":256}", "{\"region\":255}", "{\"region\":10}"};
    for (size_t i = 0; i < sizeof(bad_region) / sizeof(bad_region[0]); i++) {
        j = call(h, "POST", "/api/controller/region", bad_region[i], &st);
        CHECK_EQ(st, 400);
        cJSON_Delete(j);
    }
    CHECK_EQ(h->sim.func_count[FUNC_SERIAL_API_SETUP] > 0, 1);
    int setups = h->sim.func_count[FUNC_SERIAL_API_SETUP];
    h_run(h, 500);
    CHECK_EQ(h->sim.func_count[FUNC_SERIAL_API_SETUP], setups);

    /* rules: ids and trigger fields out of range are refused, not truncated */
    static const char *const bad_rule[] = {
        "{\"trigger\":{\"node\":65538,\"cc\":37,\"op\":\"eq\",\"value\":1},\"action\":{\"node\":2,\"cc\":37,\"value\":0}}",
        "{\"trigger\":{\"node\":2,\"ep\":256,\"cc\":37,\"op\":\"eq\",\"value\":1},\"action\":{\"node\":2,\"cc\":37,\"value\":0}}",
        "{\"trigger\":{\"node\":2,\"cc\":293,\"op\":\"eq\",\"value\":1},\"action\":{\"node\":2,\"cc\":37,\"value\":0}}",
        "{\"trigger\":{\"node\":2,\"cc\":49,\"prop\":-1,\"op\":\"gt\",\"value\":1},\"action\":{\"node\":2,\"cc\":37,\"value\":0}}",
        "{\"id\":256,\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"eq\",\"value\":1},\"action\":{\"node\":2,\"cc\":37,\"value\":0}}",
        "{\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"eq\",\"value\":1},\"action\":{\"node\":2,\"cc\":112,\"size\":1,\"value\":300}}",
    };
    for (size_t i = 0; i < sizeof(bad_rule) / sizeof(bad_rule[0]); i++) {
        j = call(h, "POST", "/api/rules", bad_rule[i], &st);
        CHECK_EQ(st, 400);
        cJSON_Delete(j);
    }
    CHECK_EQ(h->ctrl.rule_count, 0);

    /* "for" over 7 days: a 400 that says so (not "table full") */
    j = call(h, "POST", "/api/rules",
             "{\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"eq\",\"value\":1,\"for_s\":700000},"
             "\"action\":{\"node\":2,\"cc\":37,\"value\":0}}", &st);
    CHECK_EQ(st, 400);
    CHECK(strstr(cJSON_GetObjectItem(j, "error")->valuestring, "604800") != NULL);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/import",
             "{\"home_id\":\"1a2b3c4d\",\"rules\":[{\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"eq\","
             "\"value\":1,\"for_s\":700000},\"action\":{\"node\":2,\"cc\":37,\"value\":0}}]}", &st);
    CHECK_EQ(st, 400);
    CHECK(strstr(cJSON_GetObjectItem(j, "error")->valuestring, "rule 1: for_s") != NULL);
    cJSON_Delete(j);
    CHECK_EQ(h->ctrl.rule_count, 0);

    /* prop2 (meter scale) round-trips; out of range is refused */
    j = call(h, "POST", "/api/rules",
             "{\"trigger\":{\"node\":2,\"cc\":50,\"prop\":1,\"prop2\":2,\"op\":\"gt\",\"value\":100},"
             "\"action\":{\"node\":2,\"cc\":37,\"value\":0}}", &st);
    CHECK_EQ(st, 200);
    CHECK_EQ(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "trigger"), "prop2")->valueint, 2);
    cJSON_Delete(j);
    CHECK(h->ctrl.rules[0].t_has_prop2 && h->ctrl.rules[0].t_prop2 == 2);
    j = call(h, "POST", "/api/rules",
             "{\"trigger\":{\"node\":2,\"cc\":50,\"prop\":1,\"prop2\":256,\"op\":\"gt\",\"value\":100},"
             "\"action\":{\"node\":2,\"cc\":37,\"value\":0}}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/rules",
             "{\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"eq\",\"value\":1},\"action\":{\"node\":2,\"cc\":37,\"value\":0}}",
             &st);
    CHECK_EQ(st, 200);
    CHECK(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "trigger"), "prop2") == NULL); /* any prop2 */
    cJSON_Delete(j);
    h_deinit(h);
}

/* Stick not connected (no Home ID yet): rules can't be saved, so they are refused rather than
 * stored under Home ID 0, which would wipe the real network's registry. */
TEST(api_rules_refused_without_home_id)
{
    harness_t *h = setup();
    int st;
    cJSON *j = call(h, "POST", "/api/rules",
                    "{\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"eq\",\"value\":1},"
                    "\"action\":{\"node\":2,\"cc\":37,\"value\":0}}", &st);
    CHECK_EQ(st, 409);
    CHECK(strstr(cJSON_GetObjectItem(j, "error")->valuestring, "not connected") != NULL);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/import", "{\"home_id\":\"00000000\",\"force\":true,\"rules\":[]}", &st);
    CHECK_EQ(st, 409);
    cJSON_Delete(j);
    j = call(h, "GET", "/api/rules", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    CHECK_EQ(h->rule_saves, 0);
    CHECK_EQ(h->ctrl.rule_count, 0);
    h_deinit(h);
}

/* Add device while the radio is off for a backup: a 409 that says why, not just "invalid". */
TEST(api_inclusion_refused_during_backup)
{
    harness_t *h = setup();
    CHECK(h_start_ready(h));
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    int st;
    cJSON *j = call(h, "POST", "/api/inclusion/start", NULL, &st);
    CHECK_EQ(st, 409);
    CHECK(strstr(cJSON_GetObjectItem(j, "error")->valuestring, "backup") != NULL);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/exclusion/start", NULL, &st);
    CHECK_EQ(st, 409);
    CHECK(strstr(cJSON_GetObjectItem(j, "error")->valuestring, "backup") != NULL);
    cJSON_Delete(j);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_DONE);
    j = call(h, "POST", "/api/inclusion/start", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/exclusion/start", NULL, &st);
    CHECK_EQ(st, 409);
    CHECK(strstr(cJSON_GetObjectItem(j, "error")->valuestring, "already running") != NULL);
    cJSON_Delete(j);
    zw_ctrl_stop_inclusion(&h->ctrl);
    h_deinit(h);
}

TEST(api_inclusion_flow_and_events)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_sensor(&h->sim, 0);
    CHECK(h_start_ready(h));
    int st;
    cJSON *j = call(h, "POST", "/api/inclusion/start", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/inclusion/start", NULL, &st);
    CHECK_EQ(st, 409); /* already including */
    cJSON_Delete(j);
    h_run(h, 300);
    /* the countdown comes from the controller's deadline (restarted by the stick's READY) */
    j = call(h, "GET", "/api/status", NULL, &st);
    cJSON *ct = cJSON_GetObjectItem(j, "controller");
    CHECK_EQ(cJSON_GetObjectItem(ct, "inclusion_left_s")->valueint, 60);
    cJSON_Delete(j);
    h_run(h, 20000);
    zw_ctrl_poll(&h->ctrl, h->now); /* the driver polls at least once a second */
    j = call(h, "GET", "/api/status", NULL, &st);
    ct = cJSON_GetObjectItem(j, "controller");
    CHECK_EQ(cJSON_GetObjectItem(ct, "inclusion_left_s")->valueint, 40);
    cJSON_Delete(j);
    sim_press_button(&h->sim, s);
    h_run(h, 10000);
    j = call(h, "GET", "/api/status", NULL, &st);
    ct = cJSON_GetObjectItem(j, "controller");
    CHECK(cJSON_GetObjectItem(ct, "inclusion_left_s") == NULL); /* idle */
    CHECK_STR(cJSON_GetObjectItem(ct, "inclusion")->valuestring, "idle");
    CHECK_STR(cJSON_GetObjectItem(ct, "inclusion_result")->valuestring, "added");
    cJSON_Delete(j);
    j = call(h, "GET", "/api/nodes/2", NULL, &st);
    CHECK_EQ(st, 200);
    CHECK_STR(cJSON_GetObjectItem(j, "state")->valuestring, "ready");
    /* temperature 21.5 C formatted */
    cJSON *vals = cJSON_GetObjectItem(j, "values");
    bool found = false;
    cJSON *v;
    cJSON_ArrayForEach(v, vals)
    {
        if (cJSON_GetObjectItem(v, "cc")->valueint == CC_SENSOR_MULTILEVEL &&
            cJSON_GetObjectItem(v, "prop")->valueint == 1) {
            CHECK_STR(cJSON_GetObjectItem(v, "display")->valuestring, "21.5 °C");
            CHECK_STR(cJSON_GetObjectItem(v, "label")->valuestring, "Temperature");
            found = true;
        }
    }
    CHECK(found);
    cJSON_Delete(j);

    j = call(h, "GET", "/api/events?since=0", NULL, &st);
    CHECK_EQ(st, 200);
    int n_ev = cJSON_GetArraySize(cJSON_GetObjectItem(j, "events"));
    CHECK(n_ev > 5);
    int next = cJSON_GetObjectItem(j, "next")->valueint;
    cJSON_Delete(j);
    char path[64];
    snprintf(path, sizeof(path), "/api/events?since=%d", next);
    j = call(h, "GET", path, NULL, &st);
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(j, "events")), 0);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/system/reboot", NULL, &st);
    CHECK_EQ(st, 200);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(j, "rebooting")));
    cJSON_Delete(j);
    h_deinit(h);
}

TEST(api_event_log_wraps)
{
    zw_event_log_t log;
    zw_event_log_init(&log);
    for (int i = 0; i < 300; i++) {
        zw_event_t ev = {.type = ZW_EVT_LOG, .text = "x"};
        zw_event_log_push(&log, &ev, 0);
    }
    harness_t *h = setup();
    zw_api_t api = {.events = &log};
    char *out = NULL;
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/events?since=5", NULL, &out), 200);
    cJSON *j = cJSON_Parse(out);
    free(out);
    cJSON *arr = cJSON_GetObjectItem(j, "events");
    CHECK_EQ(cJSON_GetArraySize(arr), ZW_EVENT_LOG_LEN);
    CHECK_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(arr, 0), "seq")->valueint, 300 - ZW_EVENT_LOG_LEN + 1);
    CHECK_EQ(cJSON_GetObjectItem(j, "next")->valueint, 300);
    cJSON_Delete(j);
    h_deinit(h);
}

TEST(api_value_format)
{
    zw_value_t v = {.cc = CC_SENSOR_MULTILEVEL, .prop = 1, .value = -55, .precision = 1};
    char buf[32];
    zw_value_format(&v, buf, sizeof(buf));
    CHECK_STR(buf, "-5.5");
    v.value = 5;
    v.precision = 2;
    zw_value_format(&v, buf, sizeof(buf));
    CHECK_STR(buf, "0.05");
    zw_value_t m = {.cc = CC_METER, .prop = 1, .scale = 2};
    CHECK_STR(zw_value_unit(&m), "W");
}

TEST(api_thermostat_set)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_thermostat(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 6000);
    int st;
    cJSON *j = call(h, "POST", "/api/nodes/4/set", "{\"cc\":67,\"prop\":2,\"value\":-15}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/nodes/4/set", "{\"cc\":64,\"value\":3}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/nodes/4/set", "{\"cc\":64}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    h_run(h, 2000);
    CHECK_EQ(s->setpoint_x10[2], -15);
    CHECK_EQ(s->tmode, 3);

    j = call(h, "GET", "/api/nodes/4", NULL, &st);
    cJSON *v;
    int found = 0;
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(j, "values"))
    {
        if (cJSON_GetObjectItem(v, "cc")->valueint == CC_THERMOSTAT_SETPOINT &&
            cJSON_GetObjectItem(v, "prop")->valueint == 2) {
            CHECK_STR(cJSON_GetObjectItem(v, "display")->valuestring, "-1.5 °F");
            CHECK(cJSON_IsTrue(cJSON_GetObjectItem(v, "writable")));
            found++;
        }
        if (cJSON_GetObjectItem(v, "cc")->valueint == CC_THERMOSTAT_MODE && !cJSON_GetObjectItem(v, "prop")->valueint) {
            CHECK_STR(cJSON_GetObjectItem(v, "display")->valuestring, "auto");
            found++;
        }
        if (cJSON_GetObjectItem(v, "cc")->valueint == CC_THERMOSTAT_MODE && cJSON_GetObjectItem(v, "prop")->valueint == 255) {
            CHECK_STR(cJSON_GetObjectItem(v, "display")->valuestring, "off, heat, cool, auto");
            CHECK(cJSON_IsFalse(cJSON_GetObjectItem(v, "writable")));
            found++;
        }
        if (cJSON_GetObjectItem(v, "cc")->valueint == CC_THERMOSTAT_FAN_MODE && !cJSON_GetObjectItem(v, "prop")->valueint) {
            CHECK_STR(cJSON_GetObjectItem(v, "display")->valuestring, "auto");
            CHECK_STR(cJSON_GetObjectItem(v, "label")->valuestring, "Fan mode");
            found++;
        }
    }
    CHECK_EQ(found, 4);
    cJSON_Delete(j);
    h_deinit(h);
}

TEST(api_associations)
{
    harness_t *h = setup();
    sim_add_bulb(&h->sim, 8);
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 10000);
    int st;
    cJSON *j = call(h, "POST", "/api/nodes/8/associations/refresh", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 3000);
    j = call(h, "POST", "/api/nodes/8/associations/add", "{\"group\":2,\"node\":2}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/nodes/8/associations/add", "{\"group\":2}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    h_run(h, 2000);
    j = call(h, "GET", "/api/nodes/8/associations", NULL, &st);
    CHECK_EQ(st, 200);
    CHECK_EQ(cJSON_GetObjectItem(j, "groups")->valueint, 3);
    cJSON *items = cJSON_GetObjectItem(j, "items");
    CHECK_EQ(cJSON_GetArraySize(items), 3);
    cJSON *g2 = cJSON_GetArrayItem(items, 1);
    CHECK_STR(cJSON_GetObjectItem(g2, "name")->valuestring, "On/Off control");
    cJSON *m = cJSON_GetObjectItem(g2, "members");
    CHECK_EQ(cJSON_GetArraySize(m), 1);
    CHECK_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(m, 0), "node")->valueint, 2);
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(items, 0), "name")->valuestring, "Lifeline");
    cJSON_Delete(j);
    /* no association support */
    j = call(h, "POST", "/api/nodes/1/associations/refresh", NULL, &st);
    CHECK(st >= 400);
    cJSON_Delete(j);
    h_deinit(h);
}

TEST(api_export_import)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_add_dimmer(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 8000);
    zw_ctrl_set_name(&h->ctrl, 2, "Lamp", "Den");
    int st;
    cJSON_Delete(call(h, "POST", "/api/rules",
                      "{\"name\":\"A\",\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"eq\",\"value\":1},"
                      "\"action\":{\"node\":4,\"cc\":38,\"value\":50}}", &st));
    cJSON_Delete(call(h, "POST", "/api/rules",
                      "{\"name\":\"B\",\"trigger\":{\"op\":\"time\",\"at\":\"06:00\",\"days\":[0,6]},"
                      "\"action\":{\"node\":2,\"cc\":37,\"value\":0}}", &st));
    char *exp = NULL;
    CHECK_EQ(zw_api_handle(&h->ctrl, &API, "GET", "/api/export", NULL, &exp), 200);
    cJSON *e = cJSON_Parse(exp);
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(e, "nodes")), 1);
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(e, "rules")), 2);

    /* wipe, then import restores names and rules (saved once) */
    zw_ctrl_set_name(&h->ctrl, 2, "", "");
    cJSON_Delete(call(h, "POST", "/api/rules/1/delete", NULL, &st));
    cJSON_Delete(call(h, "POST", "/api/rules/2/delete", NULL, &st));
    cJSON *j = call(h, "POST", "/api/import", exp, &st);
    CHECK_EQ(st, 200);
    CHECK_EQ(cJSON_GetObjectItem(j, "names")->valueint, 1);
    CHECK_EQ(cJSON_GetObjectItem(j, "rules")->valueint, 2);
    cJSON_Delete(j);
    CHECK_STR(zw_ctrl_node(&h->ctrl, 2)->info.name, "Lamp");
    CHECK_STR(zw_ctrl_node(&h->ctrl, 2)->info.location, "Den");
    CHECK_EQ(h->ctrl.rule_count, 2);
    CHECK_EQ(h->n_rstore, 2);
    CHECK_EQ(h->ctrl.rules[1].t_op, ZW_OP_TIME);

    /* other network: refused unless forced */
    cJSON_ReplaceItemInObject(e, "home_id", cJSON_CreateString("12345678"));
    char *other = cJSON_PrintUnformatted(e);
    j = call(h, "POST", "/api/import", other, &st);
    CHECK_EQ(st, 409);
    cJSON_Delete(j);
    /* a bad rule: nothing imported */
    cJSON_ReplaceItemInObject(e, "home_id", cJSON_CreateString("1a2b3c4d"));
    cJSON_AddItemToArray(cJSON_GetObjectItem(e, "rules"), cJSON_Parse("{\"trigger\":{\"op\":\"bogus\"}}"));
    char *bad = cJSON_PrintUnformatted(e);
    zw_ctrl_set_name(&h->ctrl, 2, "Changed", NULL);
    j = call(h, "POST", "/api/import", bad, &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    CHECK_STR(zw_ctrl_node(&h->ctrl, 2)->info.name, "Changed");
    free(bad);
    free(other);
    free(exp);
    cJSON_Delete(e);
    h_deinit(h);
}

/* Time zones: POSIX strings newlib understands; IANA names (silently UTC on the ESP) refused. */
TEST(api_tz_valid)
{
    static const char *const good[] = {"EST5EDT,M3.2.0,M11.1.0", "MST7", "HST10", "GMT0BST,M3.5.0/1,M10.5.0",
                                       "CET-1CEST,M3.5.0,M10.5.0/3", "EET-2EEST,M3.5.0/3,M10.5.0/4",
                                       "AEST-10AEDT,M10.1.0,M4.1.0/3", "UTC0", "<+03>-3", "IST-5:30"};
    static const char *const bad[] = {"Europe/Berlin", "America/New_York", "UTC", "CET", "-1", "<+03",
                                      "EST 5", "AB5", "ABCDEFGHIJK5", ""};
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) CHECK(zw_tz_valid(good[i]));
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) CHECK(!zw_tz_valid(bad[i]));
    CHECK(!zw_tz_valid(NULL));
}

/* No restart (reboot, WiFi change) while the stick's memory is being read or written. */
TEST(api_reboot_refused_during_backup)
{
    harness_t *h = setup();
    CHECK(h_start_ready(h));
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    int st;
    cJSON *j = call(h, "POST", "/api/system/reboot", NULL, &st);
    CHECK_EQ(st, 409);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/system/wifi", "{\"ssid\":\"x\"}", &st);
    CHECK_EQ(st, 409);
    cJSON_Delete(j);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_DONE);
    j = call(h, "POST", "/api/system/reboot", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_deinit(h);
}

static cJSON *find_value(cJSON *node, int cc)
{
    cJSON *v;
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(node, "values")) {
        if (cJSON_GetObjectItem(v, "cc")->valueint == cc) return v;
    }
    return NULL;
}

/* Sensors that send Basic Set on their Lifeline must not get a writable "Level" control; a
 * device that only has Basic does. */
TEST(api_basic_writable_only_for_actuators)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n != NULL);
    if (!n) return;
    /* a notification-only door sensor */
    n->info.generic = 0x07;
    n->info.cc_count = 2;
    n->info.ccs[0] = CC_BASIC;
    n->info.ccs[1] = CC_NOTIFICATION;
    static const uint8_t open[] = {CC_BASIC, 0x01, 0xFF};
    sim_send_report(&h->sim, s, 0, open, sizeof(open));
    h_run(h, 500);
    int st;
    cJSON *j = call(h, "GET", "/api/nodes/2", NULL, &st);
    cJSON *v = find_value(j, CC_BASIC);
    CHECK(v != NULL);
    if (v) {
        CHECK_EQ(cJSON_GetObjectItem(v, "value")->valueint, 99);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItem(v, "writable")));
    }
    cJSON_Delete(j);
    /* the same with a non-sensor class: Notification alone still marks it a sensor */
    n->info.generic = 0x10;
    j = call(h, "GET", "/api/nodes/2", NULL, &st);
    v = find_value(j, CC_BASIC);
    CHECK(v && cJSON_IsFalse(cJSON_GetObjectItem(v, "writable")));
    cJSON_Delete(j);
    /* a sensor class with only Basic */
    n->info.generic = 0x20;
    n->info.cc_count = 1;
    j = call(h, "GET", "/api/nodes/2", NULL, &st);
    v = find_value(j, CC_BASIC);
    CHECK(v && cJSON_IsFalse(cJSON_GetObjectItem(v, "writable")));
    cJSON_Delete(j);
    /* a listening Basic-only actuator: writable */
    n->info.generic = 0x10;
    j = call(h, "GET", "/api/nodes/2", NULL, &st);
    v = find_value(j, CC_BASIC);
    CHECK(v && cJSON_IsTrue(cJSON_GetObjectItem(v, "writable")));
    cJSON_Delete(j);
    h_deinit(h);
}

TEST(api_hub_devices_states_services)
{
    harness_t *h = setup();
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_add_dimmer(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    int st;
    cJSON *j = call(h, "GET", "/api/hub/devices", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON *devs = cJSON_GetObjectItem(j, "devices");
    CHECK_EQ(cJSON_GetArraySize(devs), 3); /* gateway + 2 nodes */
    char sid[64], path[128];
    snprintf(sid, sizeof(sid), "zwave_%08lx_2_0_37_0_0", (unsigned long)h->ctrl.info.home_id);
    bool found = false;
    cJSON *d;
    cJSON_ArrayForEach(d, devs)
    {
        cJSON *e;
        cJSON_ArrayForEach(e, cJSON_GetObjectItem(d, "entities"))
        {
            if (!strcmp(cJSON_GetObjectItem(e, "entity_id")->valuestring, sid)) {
                found = true;
                CHECK_STR(cJSON_GetObjectItem(e, "domain")->valuestring, "switch");
                CHECK(cJSON_IsString(cJSON_GetObjectItem(e, "state")));
            }
        }
    }
    CHECK(found);
    cJSON_Delete(j);

    char body[160];
    snprintf(body, sizeof(body), "{\"entity_id\":\"%s\"}", sid);
    j = call(h, "POST", "/api/hub/services/switch/turn_on", body, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 1500);
    CHECK(sw->sw != 0);
    snprintf(path, sizeof(path), "/api/hub/states/%s", sid);
    j = call(h, "GET", path, NULL, &st);
    CHECK_EQ(st, 200);
    CHECK_STR(cJSON_GetObjectItem(j, "state")->valuestring, "on");
    cJSON_Delete(j);

    j = call(h, "POST", "/api/hub/services/light/turn_on", body, &st);
    CHECK_EQ(st, 400); /* a switch is not a light */
    cJSON_Delete(j);
    j = call(h, "POST", "/api/hub/services/switch/turn_on", "{}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/hub/services/switch", body, &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/hub/services/switch/turn_on", "{\"entity_id\":\"zwave_00000001_2_0_37_0_0\"}", &st);
    CHECK_EQ(st, 404);
    cJSON_Delete(j);
    j = call(h, "GET", "/api/hub/states/nope", NULL, &st);
    CHECK_EQ(st, 404);
    cJSON_Delete(j);
    j = call(h, "GET", "/api/hub/whatever", NULL, &st);
    CHECK_EQ(st, 404);
    cJSON_Delete(j);
    h_deinit(h);
}

static zw_hub_feed_t FEED;
static void feed_hook(void *ctx, const zw_event_t *ev) { zw_hub_feed_on_event(ctx, &FEED, ev); }

TEST(api_hub_change_feed)
{
    harness_t *h = setup();
    zw_hub_feed_init(&FEED);
    h->hook = feed_hook;
    h->hook_ctx = &h->ctrl;
    zw_api_t api = API;
    api.hub = &FEED;
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_node_t *dim = sim_add_dimmer(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 20000);

    char *out = NULL;
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/changes?since=0", NULL, &out), 200);
    cJSON *j = cJSON_Parse(out);
    free(out);
    uint32_t seq = (uint32_t)cJSON_GetObjectItem(j, "seq")->valuedouble;
    CHECK(seq > 3);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(j, "resync")));
    int devices = 0;
    cJSON *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(j, "changes"))
    {
        if (!strcmp(cJSON_GetObjectItem(x, "type")->valuestring, "device")) devices++;
    }
    CHECK(devices >= 3); /* controller + 2 nodes */
    cJSON_Delete(j);

    /* a toggle shows up as one state change for the switch */
    sim_local_toggle(&h->sim, sw);
    h_run(h, 500);
    char path[64];
    snprintf(path, sizeof(path), "/api/hub/changes?since=%u", (unsigned)seq);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", path, NULL, &out), 200);
    j = cJSON_Parse(out);
    free(out);
    char sid[64];
    snprintf(sid, sizeof(sid), "zwave_%08lx_2_0_37_0_0", (unsigned long)h->ctrl.info.home_id);
    int hits = 0;
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(j, "changes"))
    {
        cJSON *id = cJSON_GetObjectItem(x, "entity_id");
        if (id && !strcmp(id->valuestring, sid)) {
            hits++;
            CHECK_STR(cJSON_GetObjectItem(x, "state")->valuestring, sw->sw ? "on" : "off");
        }
    }
    CHECK_EQ(hits, 1);
    seq = (uint32_t)cJSON_GetObjectItem(j, "seq")->valuedouble;
    cJSON_Delete(j);

    /* the same state again is not a change */
    const uint8_t rep[] = {CC_SWITCH_BINARY, 0x03, sw->sw};
    sim_send_report(&h->sim, sw, 0, rep, sizeof(rep));
    h_run(h, 300);
    snprintf(path, sizeof(path), "/api/hub/changes?since=%u", (unsigned)seq);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", path, NULL, &out), 200);
    j = cJSON_Parse(out);
    free(out);
    hits = 0;
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(j, "changes"))
    {
        cJSON *id = cJSON_GetObjectItem(x, "entity_id");
        if (id && !strcmp(id->valuestring, sid)) hits++;
    }
    CHECK_EQ(hits, 0);
    cJSON_Delete(j);

    /* scene activation: an event with data */
    const uint8_t sa[] = {CC_SCENE_ACTIVATION, SCENE_ACTIVATION_SET, 3, 0};
    sim_send_report(&h->sim, dim, 0, sa, sizeof(sa));
    h_run(h, 300);
    snprintf(path, sizeof(path), "/api/hub/changes?since=%u", (unsigned)seq);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", path, NULL, &out), 200);
    j = cJSON_Parse(out);
    free(out);
    bool ev = false;
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(j, "changes"))
    {
        if (!strcmp(cJSON_GetObjectItem(x, "type")->valuestring, "event")) {
            ev = true;
            CHECK_STR(cJSON_GetObjectItem(x, "event_type")->valuestring, "activated");
            CHECK_EQ(cJSON_GetObjectItem(cJSON_GetObjectItem(x, "data"), "scene")->valueint, 3);
        }
    }
    CHECK(ev);
    cJSON_Delete(j);

    /* a since from before a restart (ahead of us) asks for a resync */
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/changes?since=999999", NULL, &out), 200);
    j = cJSON_Parse(out);
    free(out);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(j, "resync")));
    cJSON_Delete(j);

    /* lots of changes: the oldest drop out and an old since asks for a resync */
    for (int i = 0; i < ZW_HUB_FEED_LEN + 10; i++) {
        const uint8_t lv[] = {CC_SWITCH_MULTILEVEL, 0x03, (uint8_t)(i % 99)};
        sim_send_report(&h->sim, dim, 0, lv, sizeof(lv));
        h_run(h, 50);
    }
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/changes?since=1", NULL, &out), 200);
    j = cJSON_Parse(out);
    free(out);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(j, "resync")));
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(j, "changes")) <= ZW_HUB_FEED_LEN);
    cJSON_Delete(j);
    h->hook = NULL;
    h_deinit(h);
    for (int i = 0; i < ZW_HUB_FEED_LEN; i++) free(FEED.recs[i].json);
}

TEST(api_hub_settings)
{
    harness_t *h = setup();
    hub_registry_t reg;
    hub_registry_init(&reg, NULL, NULL);
    zw_api_t api = API;
    api.registry = &reg;
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    zw_ctrl_node(&h->ctrl, 2)->info.location[0] = 0;
    snprintf(zw_ctrl_node(&h->ctrl, 2)->info.location, sizeof(zw_ctrl_node(&h->ctrl, 2)->info.location), "Main");
    char sid[64], dev[64], path[128], *out = NULL;
    snprintf(sid, sizeof(sid), "zwave_%08lx_2_0_37_0_0", (unsigned long)h->ctrl.info.home_id);
    snprintf(dev, sizeof(dev), "zwave_%08lx_2", (unsigned long)h->ctrl.info.home_id);

    /* the device's location shows as a suggested area */
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/areas", NULL, &out), 200);
    CHECK(strstr(out, "\"Main\"") != NULL);
    free(out);

    snprintf(path, sizeof(path), "/api/hub/entities/%s", sid);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", path, "{\"name\":\"Lamp\",\"area\":\"Den\",\"hidden\":true}", &out), 200);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", path, "{\"color\":1}", &out), 400);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/entities/zwave_00000001_2_0_37_0_0", "{\"name\":\"x\"}", &out), 404);
    free(out);
    snprintf(path, sizeof(path), "/api/hub/devices/%s", dev);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", path, "{\"name\":\"Plug\"}", &out), 200);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/devices/zwave_00000001_9", "{\"name\":\"x\"}", &out), 404);
    free(out);

    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/devices", NULL, &out), 200);
    cJSON *j = cJSON_Parse(out);
    free(out);
    cJSON *d, *found = NULL;
    cJSON_ArrayForEach(d, cJSON_GetObjectItem(j, "devices"))
    {
        if (!strcmp(cJSON_GetObjectItem(d, "id")->valuestring, dev)) found = d;
    }
    CHECK(found != NULL);
    if (found) {
        CHECK_STR(cJSON_GetObjectItem(found, "name")->valuestring, "Plug");
        CHECK_STR(cJSON_GetObjectItem(found, "area")->valuestring, "Main");
        cJSON *e;
        cJSON_ArrayForEach(e, cJSON_GetObjectItem(found, "entities"))
        {
            if (strcmp(cJSON_GetObjectItem(e, "entity_id")->valuestring, sid)) continue;
            CHECK_STR(cJSON_GetObjectItem(e, "name")->valuestring, "Lamp");
            CHECK_STR(cJSON_GetObjectItem(e, "original_name")->valuestring, "Switch");
            CHECK_STR(cJSON_GetObjectItem(e, "area")->valuestring, "Den");
            CHECK(cJSON_IsTrue(cJSON_GetObjectItem(e, "hidden")));
        }
    }
    cJSON_Delete(j);

    /* renaming a suggested-only area makes it real and moves the device with it */
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/areas/rename", "{\"from\":\"Main\",\"to\":\"Hall\"}", &out), 200);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/areas", NULL, &out), 200);
    CHECK(strstr(out, "\"Hall\"") && strstr(out, "\"Den\"") && !strstr(out, "\"Main\""));
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/areas", "{\"name\":\"Garage\"}", &out), 200);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/areas/delete", "{\"name\":\"Den\"}", &out), 200);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/areas/delete", "{\"name\":\"Den\"}", &out), 404);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/areas/rename", "{\"from\":\"Nope\",\"to\":\"X\"}", &out), 404);
    free(out);

    /* no store: settings refused, listing still works */
    CHECK_EQ(zw_api_handle(&h->ctrl, &API, "GET", "/api/hub/areas", NULL, &out), 404);
    free(out);
    hub_registry_free(&reg);
    h_deinit(h);
}

static hub_result_t auto_call(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    return zw_entity_service(ctx, id, svc, data);
}
static bool auto_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    return zw_entity_state(ctx, id, st, len, attrs);
}
static hub_auto_t AUTOS;
static void tap_state(void *ctx, const char *id, const char *st, const cJSON *attrs) { hub_auto_on_state(&AUTOS, id, st, attrs); }
static void tap_event(void *ctx, const char *id, const char *type, const cJSON *data) { hub_auto_on_event(&AUTOS, id, type, data); }

TEST(api_hub_automation_end_to_end)
{
    harness_t *h = setup();
    hub_auto_hooks_t hk = {.call = auto_call, .state = auto_state, .ctx = &h->ctrl};
    hub_auto_init(&AUTOS, &hk);
    hub_sink_t tap = {.state = tap_state, .event = tap_event};
    zw_hub_feed_init(&FEED);
    FEED.tap = &tap;
    h->hook = feed_hook;
    h->hook_ctx = &h->ctrl;
    zw_api_t api = API;
    api.hub = &FEED;
    api.autos = &AUTOS;
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_node_t *dim = sim_add_dimmer(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    hub_auto_tick(&AUTOS, h->now, 0, 0, -1);
    unsigned long home = (unsigned long)h->ctrl.info.home_id;
    char body[512], *out = NULL;
    snprintf(body, sizeof(body),
             "{\"name\":\"Switch drives dimmer\",\"triggers\":[{\"type\":\"state\",\"entity_id\":\"zwave_%08lx_2_0_37_0_0\",\"to\":\"on\"}],"
             "\"actions\":[{\"service\":\"light.turn_on\",\"entity_id\":\"zwave_%08lx_4_0_38_0_0\",\"data\":{\"brightness_pct\":40}}]}",
             home, home);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/automations", body, &out), 200);
    CHECK(out && strstr(out, "\"id\":\"a1\""));
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/automations", "{\"triggers\":[]}", &out), 400);
    free(out);
    if (sw->sw) {
        sim_local_toggle(&h->sim, sw); /* start from off */
        h_run(h, 500);
    }
    CHECK_EQ(dim->level, 0);
    sim_local_toggle(&h->sim, sw);
    h_run(h, 2000);
    CHECK(sw->sw != 0);
    CHECK_EQ(dim->level, 40);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/automations", NULL, &out), 200);
    CHECK(out && strstr(out, "Switch drives dimmer"));
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/automations/a1/disable", NULL, &out), 200);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/automations/a9/run", NULL, &out), 404);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/automations/a1/delete", NULL, &out), 200);
    free(out);
    h->hook = NULL;
    FEED.tap = NULL;
    hub_auto_free(&AUTOS);
    h_deinit(h);
    for (int i = 0; i < ZW_HUB_FEED_LEN; i++) {
        free(FEED.recs[i].json);
        FEED.recs[i].json = NULL;
    }
}

/* another provider (cameras) next to Z-Wave: listed, states, services, settings */
#include "cam_model.h"
TEST(api_hub_other_provider)
{
    harness_t *h = setup();
    hub_registry_t reg;
    hub_registry_init(&reg, NULL, NULL);
    static cam_list_t cams;
    cam_list_init(&cams);
    cJSON *b = cJSON_Parse("{\"name\":\"Den cam\",\"host\":\"10.0.0.5\",\"user\":\"u\",\"pass\":\"secret\"}");
    char id[16];
    CHECK(cam_put(&cams, b, id, sizeof(id)) == NULL);
    cJSON_Delete(b);
    static const hub_provider_t prov = {.prefix = "cam_", .device_count = cam_device_count, .device = cam_device,
                                        .state = cam_state, .service = cam_service, .ctx = &cams};
    static const hub_provider_t *const provs[] = {&prov};
    zw_api_t api = API;
    api.registry = &reg;
    api.providers = provs;
    api.provider_count = 1;
    char *out = NULL;

    /* before the stick is ready: the cameras are still there */
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/devices", NULL, &out), 200);
    CHECK(strstr(out, "\"cam_1_camera\"") && !strstr(out, "secret"));
    free(out);

    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/devices", NULL, &out), 200);
    CHECK(strstr(out, "\"cam_1_camera\"") && strstr(out, "_2_0_37_0_0\""));
    CHECK(strstr(out, "\"state\":\"unknown\"") && strstr(out, "/api/cams/cam_1/snapshot"));
    free(out);

    cam_set_result(&cams.cams[0], true, NULL, 5);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/states/cam_1_camera", NULL, &out), 200);
    CHECK(strstr(out, "\"idle\"") != NULL);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/states/cam_7_camera", NULL, &out), 404);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/services/camera/turn_on", "{\"entity_id\":\"cam_1_camera\"}", &out), 400);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/services/camera/turn_on", "{\"entity_id\":\"cam_3_camera\"}", &out), 404);
    free(out);

    /* names and rooms through the same settings */
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/entities/cam_1_camera", "{\"area\":\"Den\"}", &out), 200);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/devices/cam_1", "{\"name\":\"Den camera\"}", &out), 200);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/devices/cam_2", "{\"name\":\"x\"}", &out), 404);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/entities/cam_1_motion", "{\"name\":\"x\"}", &out), 404);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/devices", NULL, &out), 200);
    CHECK(strstr(out, "\"Den camera\"") && strstr(out, "\"area\":\"Den\""));
    free(out);
    hub_registry_free(&reg);
    h_deinit(h);
}

/* a group over Z-Wave entities: one service drives all, its state follows them into the feed */
#include "hub_group.h"
static hub_group_t GROUPS;
static void group_changed(void *ctx, const char *id)
{
    char st[48];
    cJSON *a = cJSON_CreateObject();
    if (GROUPS.provider.state(&GROUPS, id, st, sizeof(st), a)) zw_hub_feed_state(&FEED, id, st, a);
    cJSON_Delete(a);
}
static void tap_group(void *ctx, const char *id, const char *st, const cJSON *attrs) { hub_group_on_state(&GROUPS, id); }

TEST(api_hub_group_end_to_end)
{
    harness_t *h = setup();
    hub_group_hooks_t gh = {.call = auto_call, .state = auto_state, .changed = group_changed, .ctx = &h->ctrl};
    hub_group_init(&GROUPS, &gh);
    hub_sink_t tap = {.state = tap_group};
    zw_hub_feed_init(&FEED);
    FEED.tap = &tap;
    h->hook = feed_hook;
    h->hook_ctx = &h->ctrl;
    static const hub_provider_t *provs[1];
    provs[0] = &GROUPS.provider;
    zw_api_t api = API;
    api.hub = &FEED;
    api.groups = &GROUPS;
    api.providers = provs;
    api.provider_count = 1;
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_node_t *dim = sim_add_dimmer(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 20000);
    unsigned long home = (unsigned long)h->ctrl.info.home_id;
    char body[512], *out = NULL;
    snprintf(body, sizeof(body), "{\"name\":\"Downstairs\",\"type\":\"switch\",\"members\":"
             "[\"zwave_%08lx_2_0_37_0_0\",\"zwave_%08lx_4_0_38_0_0\"]}", home, home);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/groups", body, &out), 200);
    CHECK(out && strstr(out, "\"id\":\"g1\""));
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/groups", "{\"name\":\"x\",\"type\":\"lock\",\"members\":[\"a\"]}", &out), 400);
    free(out);
    if (sw->sw) {
        sim_local_toggle(&h->sim, sw);
        h_run(h, 500);
    }
    /* it is listed as a device with its entity */
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/devices", NULL, &out), 200);
    CHECK(out && strstr(out, "\"group_g1_state\"") && strstr(out, "\"Downstairs\""));
    free(out);

    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/services/switch/turn_on", "{\"entity_id\":\"group_g1_state\"}", &out), 200);
    free(out);
    h_run(h, 3000);
    CHECK(sw->sw != 0);
    CHECK(dim->level > 0);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/states/group_g1_state", NULL, &out), 200);
    CHECK(out && strstr(out, "\"state\":\"on\"") && strstr(out, "\"members_on\":2"));
    free(out);
    /* the feed carries the group's own change */
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/changes?since=0", NULL, &out), 200);
    CHECK(out && strstr(out, "\"entity_id\":\"group_g1_state\""));
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/services/switch/turn_off", "{\"entity_id\":\"group_g1_state\"}", &out), 200);
    free(out);
    h_run(h, 3000);
    CHECK_EQ(sw->sw, 0);
    CHECK_EQ(dim->level, 0);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/groups", NULL, &out), 200);
    CHECK(out && strstr(out, "\"state\":\"off\""));
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/groups/g1/delete", NULL, &out), 200);
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "POST", "/api/hub/groups/g1/delete", NULL, &out), 404);
    free(out);
    h->hook = NULL;
    FEED.tap = NULL;
    hub_group_free(&GROUPS);
    h_deinit(h);
    for (int i = 0; i < ZW_HUB_FEED_LEN; i++) {
        free(FEED.recs[i].json);
        FEED.recs[i].json = NULL;
    }
}

#include "hub_history.h"
TEST(api_hub_history_routes)
{
    harness_t *h = setup();
    static hub_history_t hist;
    CHECK(hub_history_init(&hist, 50));
    hub_history_state(&hist, "cam_1_motion", "off", 1000);
    hub_history_state(&hist, "cam_1_motion", "on", 2000);
    hub_history_event(&hist, "zwave_1_2_x_scene", "KeyPressed", 2500);
    zw_api_t api = API;
    char *out = NULL;
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/logbook", NULL, &out), 404); /* none */
    free(out);
    api.history = &hist;
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/history/cam_1_motion?since=1500", NULL, &out), 200);
    CHECK_STR(out, "{\"entity_id\":\"cam_1_motion\",\"before\":\"off\",\"changes\":[[2000,\"on\"]]}");
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/logbook?limit=1", NULL, &out), 200);
    CHECK_STR(out, "{\"entries\":[[2500,\"zwave_1_2_x_scene\",\"KeyPressed\",\"e\"]]}");
    free(out);
    CHECK_EQ(zw_api_handle(&h->ctrl, &api, "GET", "/api/hub/logbook?before=2500&limit=9999", NULL, &out), 200);
    CHECK(out && strstr(out, "[2000,\"cam_1_motion\",\"on\",\"s\"]") && !strstr(out, "KeyPressed"));
    free(out);
    hub_history_free(&hist);
    h_deinit(h);
}

TEST(zwave_product_names)
{
    char b[48];
    CHECK_STR(zw_product_name(0x0086, 0x0059, b, sizeof(b)), "Recessed Door Sensor Gen5 (ZW089)");
    CHECK_STR(zw_product_name(0x0086, 0x0050, b, sizeof(b)), "Siren Gen5 (ZW080)");
    CHECK_STR(zw_product_name(0x0086, 0x0070, b, sizeof(b)), "ZW112");
    CHECK(zw_product_name(0x027A, 0x0059, b, sizeof(b)) == NULL);
    CHECK(zw_product_name(0x0086, 0, b, sizeof(b)) == NULL);
}
