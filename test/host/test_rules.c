#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "harness.h"
#include "testing.h"
#include "zw_api.h"
#include "zw_defs.h"

static harness_t H;

static harness_t *setup_net(sim_node_t **sw, sim_node_t **dim, sim_node_t **sensor)
{
    h_init(&H);
    *sw = sim_add_switch(&H.sim, 2);
    *sensor = sim_add_sensor(&H.sim, 3);
    *dim = sim_add_dimmer(&H.sim, 4);
    h_start_ready(&H);
    h_run(&H, 8000);
    sim_wake_up(&H.sim, *sensor);
    h_run(&H, 10000);
    return &H;
}

static zw_rule_t rule(uint16_t tn, uint8_t tcc, uint8_t tprop, zw_rule_op_t op, int32_t milli, uint32_t for_s,
                      uint16_t an, uint8_t acc, int32_t av)
{
    zw_rule_t r = {.enabled = 1, .t_node = tn, .t_cc = tcc, .t_prop = tprop, .t_op = (uint8_t)op,
                   .t_milli = milli, .for_s = for_s, .a_node = an, .a_cc = acc, .a_value = av};
    return r;
}

TEST(rules_switch_drives_dimmer)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    zw_rule_t on = rule(2, CC_SWITCH_BINARY, 0, ZW_OP_EQ, 1000, 0, 4, CC_SWITCH_MULTILEVEL, 50);
    zw_rule_t off = rule(2, CC_SWITCH_BINARY, 0, ZW_OP_EQ, 0, 0, 4, CC_SWITCH_MULTILEVEL, 0);
    CHECK_EQ(zw_rule_put(&h->ctrl, &on), 1);
    CHECK_EQ(zw_rule_put(&h->ctrl, &off), 2);
    CHECK_EQ(h->rule_saves, 2);
    sim_local_toggle(&h->sim, sw); /* on */
    h_run(h, 2000);
    CHECK_EQ(dim->level, 50);
    sim_local_toggle(&h->sim, sw); /* off */
    h_run(h, 2000);
    CHECK_EQ(dim->level, 0);
    const zw_rule_state_t *st;
    zw_rule_get(&h->ctrl, 1, &st);
    CHECK_EQ(st->fired, 1);
    /* disabled rules don't fire */
    on.id = 1;
    on.enabled = 0;
    zw_rule_put(&h->ctrl, &on);
    sim_local_toggle(&h->sim, sw);
    h_run(h, 2000);
    CHECK_EQ(dim->level, 0);
    h_deinit(h);
}

TEST(rules_for_duration_and_cancel)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    /* temperature (precision 1) above 25.0 for 30 s -> switch on */
    zw_rule_t r = rule(3, CC_SENSOR_MULTILEVEL, 1, ZW_OP_GT, 25000, 30, 2, CC_SWITCH_BINARY, 1);
    zw_rule_put(&h->ctrl, &r);
    const uint8_t hot[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x01, 0x04}; /* 26.0 */
    const uint8_t cool[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x00, 0xF0}; /* 24.0 */
    sim_send_report(&h->sim, sen, 0, hot, sizeof(hot));
    h_run(h, 20000);
    CHECK_EQ(sw->sw, 0);
    sim_send_report(&h->sim, sen, 0, cool, sizeof(cool)); /* breaks the condition */
    h_run(h, 20000);
    CHECK_EQ(sw->sw, 0);
    sim_send_report(&h->sim, sen, 0, hot, sizeof(hot));
    h_run(h, 29000);
    CHECK_EQ(sw->sw, 0);
    h_run(h, 3000);
    CHECK_EQ(sw->sw, 0xFF);
    /* still hot: no re-fire (edge-triggered) */
    sw->sw = 0;
    const uint8_t hotter[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x01, 0x10};
    sim_send_report(&h->sim, sen, 0, hotter, sizeof(hotter));
    h_run(h, 40000);
    CHECK_EQ(sw->sw, 0);
    h_deinit(h);
}

TEST(rules_central_scene_every_press)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    zw_rule_t r = rule(4, CC_CENTRAL_SCENE, 1, ZW_OP_EQ, 0, 0, 2, CC_SWITCH_BINARY, 1);
    zw_rule_put(&h->ctrl, &r);
    for (uint8_t seq = 1; seq <= 3; seq++) {
        const uint8_t press[] = {CC_CENTRAL_SCENE, CENTRAL_SCENE_NOTIFICATION, seq, 0x00, 1};
        sim_send_report(&h->sim, dim, 0, press, sizeof(press));
        h_run(h, 1500);
    }
    const zw_rule_state_t *st;
    zw_rule_get(&h->ctrl, 1, &st);
    CHECK_EQ(st->fired, 3);
    /* other scene: no */
    const uint8_t other[] = {CC_CENTRAL_SCENE, CENTRAL_SCENE_NOTIFICATION, 9, 0x00, 2};
    sim_send_report(&h->sim, dim, 0, other, sizeof(other));
    h_run(h, 1500);
    CHECK_EQ(st->fired, 3);
    h_deinit(h);
}

/* A plug reports W, V and kWh as the same meter type (prop), told apart by scale (prop2): a
 * "W above 100" rule must not see the voltage reports. */
TEST(rules_meter_trigger_matches_scale)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    const uint8_t w5[] = {CC_METER, METER_REPORT, 1 << 5 | 1, 0 << 5 | 2 << 3 | 1, 5};
    const uint8_t w120[] = {CC_METER, METER_REPORT, 1 << 5 | 1, 0 << 5 | 2 << 3 | 1, 120};
    const uint8_t v120[] = {CC_METER, METER_REPORT, 1 << 5 | 1, 0 << 5 | 4 << 3 | 1, 120};
    sim_send_report(&h->sim, sw, 0, v120, sizeof(v120));
    sim_send_report(&h->sim, sw, 0, w5, sizeof(w5));
    h_run(h, 500);
    zw_rule_t r = rule(2, CC_METER, 1, ZW_OP_GT, 100000, 0, 4, CC_SWITCH_MULTILEVEL, 50);
    r.t_has_prop2 = 1;
    r.t_prop2 = 2; /* W */
    uint8_t id = zw_rule_put(&h->ctrl, &r);
    CHECK(id != 0);
    const zw_rule_state_t *st;
    zw_rule_get(&h->ctrl, id, &st);
    CHECK(!st->last); /* seeded from the W value (5), not V (120) */
    sim_send_report(&h->sim, sw, 0, v120, sizeof(v120));
    h_run(h, 500);
    CHECK_EQ(st->fired, 0);
    sim_send_report(&h->sim, sw, 0, w120, sizeof(w120));
    h_run(h, 1500);
    CHECK_EQ(st->fired, 1);
    CHECK_EQ(dim->level, 50);
    for (int i = 0; i < 3; i++) {
        sim_send_report(&h->sim, sw, 0, w5, sizeof(w5));
        sim_send_report(&h->sim, sw, 0, v120, sizeof(v120));
        h_run(h, 500);
    }
    CHECK_EQ(st->fired, 1);
    h_deinit(h);
}

static cJSON *call(harness_t *h, const char *method, const char *path, const char *body, int *st)
{
    char *out = NULL;
    *st = zw_api_handle(&h->ctrl, NULL, method, path, body, &out);
    cJSON *j = cJSON_Parse(out);
    free(out);
    return j;
}

TEST(rules_api_and_reload)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    int st;
    cJSON *j = call(h, "POST", "/api/rules",
                    "{\"name\":\"Hall\",\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"eq\",\"value\":1},"
                    "\"action\":{\"node\":4,\"cc\":38,\"value\":70}}", &st);
    CHECK_EQ(st, 200);
    CHECK_EQ(cJSON_GetObjectItem(j, "id")->valueint, 1);
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "trigger"), "op")->valuestring, "eq");
    cJSON_Delete(j);
    j = call(h, "POST", "/api/rules", "{\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"bogus\"},\"action\":{}}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/rules/1/run", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 2000);
    CHECK_EQ(dim->level, 70);
    j = call(h, "GET", "/api/rules", NULL, &st);
    CHECK_EQ(cJSON_GetArraySize(j), 1);
    CHECK_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(j, 0), "fired")->valueint, 1);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/rules/1/disable", NULL, &st);
    cJSON_Delete(j);
    CHECK_EQ(h->rstore[0].enabled, 0);

    /* reload from the store (what the firmware does at boot) */
    zw_rules_load(&h->ctrl, h->rstore, (uint8_t)h->n_rstore);
    CHECK_EQ(h->ctrl.rule_count, 1);
    CHECK_STR(h->ctrl.rules[0].name, "Hall");
    j = call(h, "POST", "/api/rules/1/delete", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    CHECK_EQ(h->n_rstore, 0);
    j = call(h, "POST", "/api/rules/1/delete", NULL, &st);
    CHECK_EQ(st, 404);
    cJSON_Delete(j);
    h_deinit(h);
}

TEST(rules_scene_activation)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    /* scene 3 from a remote (value 3): dimmer to 60, every press */
    zw_rule_t r = rule(2, CC_SCENE_ACTIVATION, 0, ZW_OP_EQ, 3000, 0, 4, CC_SWITCH_MULTILEVEL, 60);
    CHECK_EQ(zw_rule_put(&h->ctrl, &r), 1);
    const uint8_t s3[] = {CC_SCENE_ACTIVATION, SCENE_ACTIVATION_SET, 3, 0};
    const uint8_t s4[] = {CC_SCENE_ACTIVATION, SCENE_ACTIVATION_SET, 4, 0};
    sim_send_report(&h->sim, sw, 0, s3, sizeof(s3));
    h_run(h, 2000);
    CHECK_EQ(dim->level, 60);
    const zw_value_t *v = zw_node_value(zw_ctrl_node(&h->ctrl, 2), 0, CC_SCENE_ACTIVATION, 0, 0);
    CHECK(v && v->value == 3);
    sim_send_report(&h->sim, sw, 0, s3, sizeof(s3)); /* same scene again: fires again */
    h_run(h, 2000);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 2);
    sim_send_report(&h->sim, sw, 0, s4, sizeof(s4));
    h_run(h, 2000);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 2);
    h_deinit(h);
}

TEST(rules_time_of_day)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    int st;
    /* weekdays (Mon..Fri) at 07:30: dimmer to 40 */
    cJSON *j = call(h, "POST", "/api/rules",
                    "{\"name\":\"Wake\",\"trigger\":{\"op\":\"time\",\"at\":\"07:30\",\"days\":[1,2,3,4,5]},"
                    "\"action\":{\"node\":4,\"cc\":38,\"value\":40}}", &st);
    CHECK_EQ(st, 200);
    cJSON *t = cJSON_GetObjectItem(j, "trigger");
    CHECK_STR(cJSON_GetObjectItem(t, "op")->valuestring, "time");
    CHECK_STR(cJSON_GetObjectItem(t, "at")->valuestring, "07:30");
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(t, "days")), 5);
    CHECK(!cJSON_GetObjectItem(t, "node"));
    cJSON_Delete(j);
    CHECK_EQ(h->ctrl.rules[0].t_milli, 450);
    CHECK_EQ(h->ctrl.rules[0].t_prop, 0x3E);
    /* invalid: bad time, no days, day 7 */
    const char *bad[] = {
        "{\"trigger\":{\"op\":\"time\",\"at\":\"24:00\",\"days\":[1]},\"action\":{\"node\":4,\"cc\":38,\"value\":1}}",
        "{\"trigger\":{\"op\":\"time\",\"at\":\"7:30x\",\"days\":[1]},\"action\":{\"node\":4,\"cc\":38,\"value\":1}}",
        "{\"trigger\":{\"op\":\"time\",\"at\":\"07:30\",\"days\":[]},\"action\":{\"node\":4,\"cc\":38,\"value\":1}}",
        "{\"trigger\":{\"op\":\"time\",\"at\":\"07:30\",\"days\":[7]},\"action\":{\"node\":4,\"cc\":38,\"value\":1}}",
        "{\"trigger\":{\"op\":\"time\",\"at\":\"07:30\"},\"action\":{\"node\":4,\"cc\":38,\"value\":1}}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        j = call(h, "POST", "/api/rules", bad[i], &st);
        CHECK_EQ(st, 400);
        cJSON_Delete(j);
    }

    /* days since 1970: MON is a Monday (MON % 7 == 4) */
    const int32_t MON = 20444, SUN = MON - 1;
    /* first reading only arms the clock, even at the rule's minute */
    zw_ctrl_set_clock(&h->ctrl, MON, 450);
    h_run(h, 2000);
    CHECK_EQ(dim->level, 0);
    /* Sunday 07:30: not a selected day */
    zw_ctrl_set_clock(&h->ctrl, SUN + 7, 449);
    zw_ctrl_set_clock(&h->ctrl, SUN + 7, 450);
    h_run(h, 2000);
    CHECK_EQ(dim->level, 0);
    /* Monday 07:29 -> 07:30 fires once, repeated readings of the same minute don't */
    zw_ctrl_set_clock(&h->ctrl, MON + 7, 449);
    zw_ctrl_set_clock(&h->ctrl, MON + 7, 450);
    zw_ctrl_set_clock(&h->ctrl, MON + 7, 450);
    h_run(h, 2000);
    CHECK_EQ(dim->level, 40);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 1);
    /* clock stepped back over 07:30 (DST fall-back, resync): not again the same day */
    zw_ctrl_set_clock(&h->ctrl, MON + 7, 420);
    zw_ctrl_set_clock(&h->ctrl, MON + 7, 450);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 1);
    /* a forward step over 07:30 (DST spring-forward 07:00 -> 08:00) still runs it */
    zw_ctrl_set_clock(&h->ctrl, MON + 8, 420);
    zw_ctrl_set_clock(&h->ctrl, MON + 8, 480);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 2);
    /* catch-up across midnight lands on the right weekday: Fri 23:50 -> Sat 00:20, rule Sat 00:10 */
    cJSON_Delete(call(h, "POST", "/api/rules",
        "{\"trigger\":{\"op\":\"time\",\"at\":\"00:10\",\"days\":[6]},\"action\":{\"node\":4,\"cc\":38,\"value\":5}}", &st));
    zw_ctrl_set_clock(&h->ctrl, MON + 11, 1430);
    zw_ctrl_set_clock(&h->ctrl, MON + 12, 20);
    CHECK_EQ(h->ctrl.rule_state[1].fired, 1);
    /* a big jump only checks the minute it lands on */
    zw_ctrl_set_clock(&h->ctrl, MON + 14, 400);
    zw_ctrl_set_clock(&h->ctrl, MON + 14, 600);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 2);
    /* the stick is restarting (soft reset / USB recovery) at 07:30: run once it is ready again */
    zw_ctrl_set_clock(&h->ctrl, MON + 15, 449);
    h->ctrl.state = ZW_CTRL_STARTING;
    zw_ctrl_set_clock(&h->ctrl, MON + 15, 450);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 2);
    h->ctrl.state = ZW_CTRL_READY;
    zw_ctrl_set_clock(&h->ctrl, MON + 15, 451);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 3);
    CHECK_EQ(h->ctrl.clock_key, (MON + 15) * 1440 + 451);
    h_run(h, 2000);
    /* time rules ignore value changes */
    sim_local_toggle(&h->sim, sw);
    h_run(h, 2000);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 3);
    /* reload keeps it valid */
    zw_rules_load(&h->ctrl, h->rstore, (uint8_t)h->n_rstore);
    CHECK_EQ(h->ctrl.rule_count, 2);
    h_deinit(h);
}

TEST(rules_time_window)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    int st;
    /* switch on -> dimmer 70, only between 20:00 and 06:00 (crosses midnight) */
    cJSON *j = call(h, "POST", "/api/rules",
                    "{\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"changes\"},\"action\":{\"node\":4,\"cc\":38,\"value\":70},"
                    "\"only_between\":[\"20:00\",\"06:00\"]}", &st);
    CHECK_EQ(st, 200);
    cJSON *w = cJSON_GetObjectItem(j, "only_between");
    CHECK(w && !strcmp(cJSON_GetArrayItem(w, 0)->valuestring, "20:00") && !strcmp(cJSON_GetArrayItem(w, 1)->valuestring, "06:00"));
    cJSON_Delete(j);
    j = call(h, "POST", "/api/rules", "{\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"changes\"},\"action\":{\"node\":4,\"cc\":38,\"value\":1},"
                                      "\"only_between\":[\"20:00\",\"20:00\"]}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);

    /* no clock yet: acts */
    sim_local_toggle(&h->sim, sw);
    h_run(h, 2000);
    CHECK_EQ(dim->level, 70);
    zw_ctrl_set_value(&h->ctrl, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0, 0);
    h_run(h, 2000);
    /* noon: skipped */
    zw_ctrl_set_clock(&h->ctrl, 20444, 720);
    sim_local_toggle(&h->sim, sw);
    h_run(h, 2000);
    CHECK_EQ(dim->level, 0);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 1);
    /* 23:00 and 05:59: inside */
    zw_ctrl_set_clock(&h->ctrl, 20444, 1380);
    sim_local_toggle(&h->sim, sw);
    h_run(h, 2000);
    CHECK_EQ(dim->level, 70);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 2);
    zw_ctrl_set_clock(&h->ctrl, 20445, 359);
    sim_local_toggle(&h->sim, sw);
    h_run(h, 2000);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 3);
    /* 06:00: outside again; manual Run still works */
    zw_ctrl_set_clock(&h->ctrl, 20445, 360);
    sim_local_toggle(&h->sim, sw);
    h_run(h, 2000);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 3);
    CHECK_EQ(zw_rule_run(&h->ctrl, 1), ZW_OK);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 4);
    h_deinit(h);
}

TEST(rules_multiple_actions)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    int st;
    cJSON *j = call(h, "POST", "/api/rules",
                    "{\"name\":\"Night\",\"trigger\":{\"op\":\"time\",\"at\":\"23:00\",\"days\":[0,1,2,3,4,5,6]},"
                    "\"actions\":[{\"node\":2,\"cc\":37,\"value\":255},{\"node\":4,\"cc\":38,\"value\":40}]}", &st);
    CHECK_EQ(st, 200);
    cJSON *acts = cJSON_GetObjectItem(j, "actions");
    CHECK_EQ(cJSON_GetArraySize(acts), 2);
    CHECK_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(acts, 1), "node")->valueint, 4);
    CHECK_EQ(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "action"), "node")->valueint, 2); /* first, for old clients */
    int id = cJSON_GetObjectItem(j, "id")->valueint;
    cJSON_Delete(j);
    CHECK_EQ(h->ctrl.rules[0].extra_count, 1);

    char path[48];
    snprintf(path, sizeof(path), "/api/rules/%d/run", id);
    j = call(h, "POST", path, NULL, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 3000);
    CHECK_EQ(sw->sw, 0xFF);
    CHECK_EQ(dim->level, 40);

    /* the time trigger runs every action too */
    zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 0, 0);
    zw_ctrl_set_value(&h->ctrl, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0, 0);
    h_run(h, 2000);
    zw_ctrl_set_clock(&h->ctrl, 20444, 22 * 60 + 59);
    zw_ctrl_set_clock(&h->ctrl, 20444, 23 * 60);
    h_run(h, 3000);
    CHECK_EQ(sw->sw, 0xFF);
    CHECK_EQ(dim->level, 40);

    /* limits and bad actions */
    const char *bad[] = {
        "\"actions\":[]",
        "\"actions\":[{\"node\":2,\"cc\":37,\"value\":1},{\"node\":2,\"cc\":37,\"value\":1},"
        "{\"node\":2,\"cc\":37,\"value\":1},{\"node\":2,\"cc\":37,\"value\":1},{\"node\":2,\"cc\":37,\"value\":1}]",
        "\"actions\":[{\"node\":2,\"cc\":37,\"value\":1},{\"node\":0,\"cc\":37,\"value\":1}]",
        "\"actions\":[{\"node\":2,\"cc\":37}]",
        "\"actions\":{\"node\":2,\"cc\":37,\"value\":1}",
        "\"action\":{\"node\":2,\"cc\":37,\"value\":1,\"ep\":200}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char body[512];
        snprintf(body, sizeof(body), "{\"trigger\":{\"node\":3,\"cc\":49,\"op\":\"gt\",\"value\":1},%s}", bad[i]);
        j = call(h, "POST", "/api/rules", body, &st);
        CHECK_EQ(st, 400);
        cJSON_Delete(j);
    }
    /* four actions are fine, and survive a save/load round trip */
    j = call(h, "POST", "/api/rules",
             "{\"trigger\":{\"node\":3,\"cc\":49,\"op\":\"gt\",\"value\":1},\"actions\":["
             "{\"node\":2,\"cc\":37,\"value\":1},{\"node\":4,\"cc\":38,\"value\":2},"
             "{\"node\":4,\"cc\":38,\"value\":3},{\"node\":4,\"cc\":38,\"value\":4}]}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    zw_rules_load(&h->ctrl, h->rstore, (uint8_t)h->n_rstore);
    CHECK_EQ(h->ctrl.rule_count, 2);
    CHECK_EQ(h->ctrl.rules[1].extra_count, 3);
    CHECK_EQ(h->ctrl.rules[1].extra[2].value, 4);
    h_deinit(h);
}

TEST(rules_time_window_catch_up)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    int st;
    /* 21:59 rule limited to 21:00-22:00; the clock jumps 21:58 -> 22:01: the replayed 21:59 is inside */
    cJSON *j = call(h, "POST", "/api/rules",
                    "{\"trigger\":{\"op\":\"time\",\"at\":\"21:59\",\"days\":[0,1,2,3,4,5,6]},"
                    "\"action\":{\"node\":4,\"cc\":38,\"value\":33},\"only_between\":[\"21:00\",\"22:00\"]}", &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    zw_ctrl_set_clock(&h->ctrl, 20444, 21 * 60 + 58);
    zw_ctrl_set_clock(&h->ctrl, 20444, 22 * 60 + 1);
    CHECK_EQ(h->ctrl.clock_key, 20444 * 1440 + 22 * 60 + 1);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.rule_state[0].fired, 1);
    CHECK_EQ(dim->level, 33);
    h_deinit(h);
}

/* A reboot must not re-run automations: the first reports after startup (the refresh of
 * always-on nodes, a sleeping node repeating its saved value) only seed the edge state. */
TEST(rules_not_refired_after_reboot)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    zw_rule_t a = rule(2, CC_SWITCH_BINARY, 0, ZW_OP_EQ, 1000, 0, 4, CC_SWITCH_MULTILEVEL, 50);
    zw_rule_t b = rule(3, CC_SENSOR_MULTILEVEL, 1, ZW_OP_CHANGES, 0, 0, 4, CC_SWITCH_MULTILEVEL, 70);
    zw_rule_put(&h->ctrl, &a);
    zw_rule_put(&h->ctrl, &b);
    sim_local_toggle(&h->sim, sw); /* on */
    h_run(h, 2000);
    CHECK_EQ(dim->level, 50);
    dim->level = 0; /* turned off by hand */

    /* reboot: same store and stick */
    zw_ctrl_deinit(&h->ctrl);
    zw_port_t port = h->ctrl.engine.port;
    zw_ctrl_hooks_t hooks = h->ctrl.hooks;
    zw_ctrl_init(&h->ctrl, &port, &hooks);
    zw_rules_load(&h->ctrl, h->rstore, (uint8_t)h->n_rstore);
    h->sim.node_id_type = 1;
    h_clear_events(h);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    const zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    const zw_value_t *v = n ? zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0) : NULL;
    CHECK(v && v->value == 1); /* refreshed: still on */
    CHECK_EQ(dim->level, 0);
    /* the sensor repeats its saved temperature */
    const uint8_t same[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x00, 215}; /* 21.5 */
    sim_send_report(&h->sim, sen, 0, same, sizeof(same));
    h_run(h, 2000);
    CHECK_EQ(dim->level, 0);
    CHECK(!h_has_text(h, "rule "));
    CHECK_EQ(h_count_events(h, ZW_EVT_VALUE, 3), 1); /* the UI still hears it */

    /* real changes still fire */
    const uint8_t warmer[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x00, 220};
    sim_send_report(&h->sim, sen, 0, warmer, sizeof(warmer));
    h_run(h, 2000);
    CHECK_EQ(dim->level, 70);
    sim_local_toggle(&h->sim, sw); /* off */
    h_run(h, 2000);
    sim_local_toggle(&h->sim, sw); /* on */
    h_run(h, 2000);
    CHECK_EQ(dim->level, 50);
    h_deinit(h);
}

/* A rule whose condition already holds doesn't fire on the next report: not when created,
 * edited, disabled and enabled again, nor after a reboot where the reading drifted a little. */
TEST(rules_edge_seeded_from_current_value)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    const zw_node_t *sn = zw_ctrl_node(&h->ctrl, 3);
    const zw_value_t *tv = sn ? zw_node_value(sn, 0, CC_SENSOR_MULTILEVEL, 1, 0) : NULL;
    CHECK(tv && tv->value == 215); /* 21.5 */
    zw_rule_t r = rule(3, CC_SENSOR_MULTILEVEL, 1, ZW_OP_GT, 20000, 0, 4, CC_SWITCH_MULTILEVEL, 60);
    uint8_t id = zw_rule_put(&h->ctrl, &r);
    CHECK_EQ(id, 1);
    const uint8_t t216[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x00, 216};
    sim_send_report(&h->sim, sen, 0, t216, sizeof(t216));
    h_run(h, 2000);
    CHECK_EQ(dim->level, 0); /* already above 20 when the rule was made */

    /* below, then above again: a real edge fires */
    const uint8_t t190[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x00, 190};
    const uint8_t t215[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x00, 215};
    sim_send_report(&h->sim, sen, 0, t190, sizeof(t190));
    h_run(h, 1000);
    sim_send_report(&h->sim, sen, 0, t215, sizeof(t215));
    h_run(h, 2000);
    CHECK_EQ(dim->level, 60);
    dim->level = 0;

    /* disable + enable through the API: no re-fire, counters kept */
    int st;
    char *out = NULL;
    st = zw_api_handle(&h->ctrl, NULL, "POST", "/api/rules/1/disable", NULL, &out);
    free(out);
    CHECK_EQ(st, 200);
    out = NULL;
    st = zw_api_handle(&h->ctrl, NULL, "POST", "/api/rules/1/enable", NULL, &out);
    free(out);
    CHECK_EQ(st, 200);
    const zw_rule_state_t *rs;
    zw_rule_get(&h->ctrl, 1, &rs);
    CHECK_EQ(rs->fired, 1);
    const uint8_t t217[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x00, 217};
    sim_send_report(&h->sim, sen, 0, t217, sizeof(t217));
    h_run(h, 2000);
    CHECK_EQ(dim->level, 0);

    /* reboot; the sensor's first report differs slightly from the saved 21.7 */
    zw_ctrl_flush_values(&h->ctrl);
    zw_ctrl_deinit(&h->ctrl);
    zw_port_t port = h->ctrl.engine.port;
    zw_ctrl_hooks_t hooks = h->ctrl.hooks;
    zw_ctrl_init(&h->ctrl, &port, &hooks);
    zw_rules_load(&h->ctrl, h->rstore, (uint8_t)h->n_rstore);
    h->sim.node_id_type = 1;
    h_clear_events(h);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    sn = zw_ctrl_node(&h->ctrl, 3);
    tv = sn ? zw_node_value(sn, 0, CC_SENSOR_MULTILEVEL, 1, 0) : NULL;
    CHECK(tv && tv->restored && tv->value == 217);
    const uint8_t t218[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x00, 218};
    sim_send_report(&h->sim, sen, 0, t218, sizeof(t218));
    h_run(h, 2000);
    CHECK_EQ(dim->level, 0);
    CHECK(!h_has_text(h, "rule "));
    h_deinit(h);
}

/* Restoring a backup of another network drops the old network's rules: they must not act on
 * the new network's devices (or be saved into its registry by the next rule edit). Restoring
 * the same network brings them back from the registry. */
TEST(rules_dropped_after_restoring_other_network)
{
    sim_node_t *sw, *dim, *sen;
    harness_t *h = setup_net(&sw, &dim, &sen);
    zw_rule_t on = rule(2, CC_SWITCH_BINARY, 0, ZW_OP_EQ, 1000, 0, 4, CC_SWITCH_MULTILEVEL, 50);
    CHECK_EQ(zw_rule_put(&h->ctrl, &on), 1);
    static uint8_t img[sizeof(h->sim.nvm)];
    memcpy(img, h->sim.nvm, sizeof(img));

    /* same network: rules come back with the registry */
    CHECK_EQ(zw_ctrl_nvm_restore(&h->ctrl, img, h->sim.nvm_size), ZW_OK);
    h_run(h, 15000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    CHECK_EQ(h->ctrl.rule_count, 1);

    /* another network (different home id) */
    CHECK_EQ(zw_ctrl_nvm_restore(&h->ctrl, img, h->sim.nvm_size), ZW_OK);
    h->sim.home_id ^= 0x00FF00FF;
    h_run(h, 15000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    CHECK_EQ(h->ctrl.info.home_id, h->sim.home_id);
    CHECK_EQ(h->ctrl.rule_count, 0);
    sim_local_toggle(&h->sim, sw);
    h_run(h, 3000);
    CHECK_EQ(sw->sw, 0xFF);
    CHECK_EQ(dim->level, 0);
    h_deinit(h);
}
