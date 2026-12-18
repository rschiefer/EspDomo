/* Controller integration tests against the simulated stick. */
#include "harness.h"
#include "testing.h"
#include "zw_api.h"
#include "zw_defs.h"
#include "zw_internal.h"

static harness_t H; /* big: keep off the stack */

static harness_t *setup(void)
{
    h_init(&H);
    return &H;
}

TEST(ctrl_startup_empty_network)
{
    harness_t *h = setup();
    CHECK(h_start_ready(h));
    zw_ctrl_t *c = &h->ctrl;
    CHECK_STR(c->info.version, "Z-Wave 7.23");
    CHECK_EQ(c->info.library_type, 7);
    CHECK_EQ(c->info.manufacturer_id, 0x027A);
    CHECK_EQ(c->info.home_id, 0x1A2B3C4D);
    CHECK_EQ(c->info.node_id, 1);
    CHECK_EQ(c->info.node_id_type, 2); /* switched to 16-bit */
    CHECK_EQ(h->sim.node_id_type, 2);
    CHECK_EQ(c->info.rf_region, RF_REGION_US);
    CHECK_EQ(c->info.chip_type, 0x08);
    CHECK(ctrl_func_supported(c, FUNC_GET_LR_NODES));
    CHECK_EQ(c->node_count, 0);
    CHECK_EQ(h->sim.func_count[FUNC_GET_LR_NODES], 1);
    CHECK(h->sim.host_acks >= 8);
    h_deinit(h);
}

TEST(ctrl_startup_with_existing_nodes)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    zw_ctrl_t *c = &h->ctrl;
    CHECK_EQ(c->node_count, 2);
    zw_node_t *sw = zw_ctrl_node(c, 2);
    zw_node_t *se = zw_ctrl_node(c, 3);
    CHECK(sw && se);
    if (!sw || !se) return;
    CHECK(!zw_node_is_sleeping(sw));
    CHECK(zw_node_is_sleeping(se));
    /* switch gets fully interviewed; sensor waits for wake-up */
    h_run(h, 5000);
    CHECK_EQ(sw->info.state, ZW_NODE_READY);
    CHECK(zw_node_has_cc(sw, 0, CC_SWITCH_BINARY));
    CHECK_EQ(sw->info.manufacturer_id, 0x027A);
    CHECK_EQ(sw->info.product_id, 0x0087);
    CHECK_EQ(zw_node_cc_version(sw, CC_SWITCH_BINARY), 2);
    CHECK_EQ(zw_node_cc_version(sw, CC_CONFIGURATION), 4);
    CHECK_EQ(sw->info.app_major, 1);
    CHECK_EQ(sw->info.zwplus_version, 2);
    CHECK(zw_node_value(sw, 0, CC_SWITCH_BINARY, 0, 0) != NULL);
    sim_node_t *ssw = sim_node(&h->sim, 2);
    CHECK_EQ(ssw->n_lifeline, 1);
    CHECK_EQ(ssw->lifeline[0], 1);
    CHECK_EQ(se->info.state, ZW_NODE_INTERVIEWING);
    CHECK_EQ(se->status, ZW_STATUS_ASLEEP);
    CHECK(h->saves >= 1);
    h_deinit(h);
}

TEST(ctrl_sleeping_node_interview_on_wakeup)
{
    harness_t *h = setup();
    h->verbose = getenv("VERBOSE") != NULL;
    sim_node_t *s = sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 2000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 3);
    CHECK(n && n->info.state == ZW_NODE_INTERVIEWING);
    if (!n) return;
    CHECK_EQ(s->rx_count, 0);
    sim_wake_up(&h->sim, s);
    h_run(h, 10000);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK(zw_node_has_cc(n, 0, CC_SENSOR_MULTILEVEL));
    CHECK_EQ(zw_node_cc_version(n, CC_SENSOR_MULTILEVEL), 11);
    const zw_value_t *t = zw_node_value(n, 0, CC_SENSOR_MULTILEVEL, 1, 0);
    CHECK(t && t->value == 215 && t->precision == 1);
    const zw_value_t *hum = zw_node_value(n, 0, CC_SENSOR_MULTILEVEL, 5, 0);
    CHECK(hum && hum->value == 40);
    const zw_value_t *b = zw_node_value(n, 0, CC_BATTERY, 0, 0);
    CHECK(b && b->value == 87);
    CHECK_EQ(s->wakeup_dest, 1);
    CHECK_EQ(s->wakeup_iv, 43200);
    CHECK_EQ(n->info.wakeup_interval, 43200);
    CHECK_EQ(s->nmi_count, 1);
    CHECK(!s->awake);
    CHECK_EQ(n->status, ZW_STATUS_ASLEEP);
    h_deinit(h);
}

TEST(ctrl_inclusion_switch)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    CHECK(h_start_ready(h));
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_INCLUDING);
    h_run(h, 500);
    CHECK(h_has_text(h, "inclusion: ready"));
    sim_press_button(&h->sim, s);
    h_run(h, 2000);
    CHECK(h_has_text(h, "inclusion: device found"));
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(s->id, 2);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n != NULL);
    if (!n) return;
    CHECK_EQ(h_count_events(h, ZW_EVT_NODE_ADDED, 2), 1);
    h_run(h, 5000);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK_EQ(n->status, ZW_STATUS_ALIVE);
    CHECK_EQ(h->n_store, 1);
    CHECK_EQ(h->store[0].id, 2);
    /* the stop with callback + the final stop without */
    CHECK(h->sim.func_count[FUNC_ADD_NODE] >= 3);
    h_deinit(h);
}

TEST(ctrl_inclusion_timeout)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    s->incl_ignore = true; /* still paired with another controller */
    CHECK(h_start_ready(h));
    zw_ctrl_start_inclusion(&h->ctrl);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_NONE);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 61000);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_TIMEOUT);
    CHECK(h_has_text(h, "inclusion timed out: no device answered"));
    CHECK(h_has_text(h, "Remove device first"));
    CHECK(h_has_text(h, "stick's region (USA)"));
    CHECK(!h_has_text(h, "device found")); /* the stick never heard it */
    CHECK(!h->sim.adding);
    CHECK_EQ(h->ctrl.node_count, 0);
    h_deinit(h);
}

/* Stop pressed just as the device's button: the stick's add callbacks cross our stop and the
 * add finishes anyway, so the node it now holds is registered. */
TEST(ctrl_inclusion_stop_as_device_pressed)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    CHECK(h_start_ready(h));
    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    CHECK_EQ(zw_ctrl_stop_inclusion(&h->ctrl), ZW_OK); /* before NODE_FOUND arrives */
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_STOPPED);
    int stops = h->sim.add_stops;
    h_run(h, 100); /* NODE_FOUND */
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_STOPPING);
    CHECK(h_has_text(h, "already adding a device"));
    h_run(h, 2000); /* ADDING_END_NODE, PROTOCOL_DONE, stop with callback, DONE */
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_ADDED);
    CHECK(h->sim.add_stops > stops); /* stop sent after PROTOCOL_DONE */
    CHECK_EQ(h_count_events(h, ZW_EVT_NODE_ADDED, 2), 1);
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n && n->info.state == ZW_NODE_READY);
    /* long after the stop, stray add callbacks are ignored */
    h_run(h, ZW_INCL_GRACE_MS);
    const uint8_t pl[] = {h->sim.add_cb, ADD_STATUS_NODE_FOUND, 0, 0};
    sim_push_request(&h->sim, FUNC_ADD_NODE, pl, sizeof(pl), 5);
    h_run(h, 100);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    h_deinit(h);
}

/* Same race at the 60 s timeout; and a late FAILED/READY never re-enters add mode. */
TEST(ctrl_inclusion_timeout_as_device_pressed)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    CHECK(h_start_ready(h));
    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 100);
    uint32_t left = h->ctrl.incl_deadline - h->now;
    h_run(h, left - 5);
    sim_press_button(&h->sim, s);
    h_run(h, 6); /* timeout fires before NODE_FOUND */
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_TIMEOUT);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_ADDED);
    CHECK(zw_ctrl_node(&h->ctrl, 2) != NULL);
    CHECK_EQ(h_count_events(h, ZW_EVT_NODE_ADDED, 2), 1);

    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 100);
    zw_ctrl_stop_inclusion(&h->ctrl);
    const uint8_t pl[] = {h->sim.add_cb, ADD_STATUS_FAILED, 0, 0};
    sim_push_request(&h->sim, FUNC_ADD_NODE, pl, sizeof(pl), 5);
    h_run(h, 100);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_STOPPED);
    h_deinit(h);
}

/* Stop pressed after the stick found the device: the add still completes. */
TEST(ctrl_inclusion_stop_while_adding)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    CHECK(h_start_ready(h));
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 100); /* NODE_FOUND */
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_ADDING);
    CHECK_EQ(zw_ctrl_stop_inclusion(&h->ctrl), ZW_OK);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_STOPPING);
    CHECK(h_has_text(h, "stopping"));
    h_run(h, 2000); /* ADDING_END_NODE, PROTOCOL_DONE, stop with callback, DONE */
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_ADDED);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n != NULL);
    CHECK_EQ(h_count_events(h, ZW_EVT_NODE_ADDED, 2), 1);
    h_run(h, 5000);
    CHECK(n && n->info.state == ZW_NODE_READY);
    h_deinit(h);
}

/* Stop during adding, and the stick never reports the end: the node still gets registered. */
TEST(ctrl_inclusion_stop_while_adding_no_done)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    s->incl_delay_ms = 30000; /* PROTOCOL_DONE far beyond the stopping wait */
    CHECK(h_start_ready(h));
    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 500); /* NODE_FOUND + ADDING_END_NODE */
    CHECK_EQ(h->ctrl.incl_node_id, 2);
    zw_ctrl_stop_inclusion(&h->ctrl);
    h_run(h, ZW_INCL_STOPPING_MS + 500);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK(h_has_text(h, "adding it anyway"));
    CHECK(zw_ctrl_node(&h->ctrl, 2) != NULL);
    h_run(h, 30000); /* the late PROTOCOL_DONE is ignored */
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h_count_events(h, ZW_EVT_NODE_ADDED, 2), 1);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n && n->info.state == ZW_NODE_READY);
    h_deinit(h);
}

/* A slow device outlasting the adding deadline is not lost. */
TEST(ctrl_inclusion_slow_device)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    s->incl_delay_ms = ZW_ADDING_TIMEOUT_MS + 5000;
    CHECK(h_start_ready(h));
    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, ZW_ADDING_TIMEOUT_MS + 1000);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK(h_has_text(h, "adding it anyway"));
    CHECK(zw_ctrl_node(&h->ctrl, 2) != NULL);
    CHECK(!h->sim.adding);
    h_run(h, 10000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n && n->info.state == ZW_NODE_READY);
    h_deinit(h);
}

TEST(ctrl_inclusion_failed)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    s->incl_fail = true;
    CHECK(h_start_ready(h));
    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_FAILED);
    CHECK(h_has_text(h, "inclusion failed"));
    CHECK(!h->sim.adding);
    CHECK_EQ(h->ctrl.node_count, 0);
    h_deinit(h);
}

TEST(ctrl_inclusion_not_primary)
{
    harness_t *h = setup();
    h->sim.not_primary = true;
    CHECK(h_start_ready(h));
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    h_run(h, 500);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_NOT_PRIMARY);
    CHECK(h_has_text(h, "not the primary controller"));
    CHECK_EQ(zw_ctrl_start_exclusion(&h->ctrl), ZW_OK);
    h_run(h, 500);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK(h_has_text(h, "exclusion refused"));
    h_deinit(h);
}

TEST(ctrl_inclusion_controller_and_lost_node_found)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    s->is_controller = true;
    s->incl_no_found = true;
    CHECK(h_start_ready(h));
    zw_ctrl_start_inclusion(&h->ctrl);
    uint32_t started = h->now;
    h_run(h, 50000);
    sim_press_button(&h->sim, s);
    h_run(h, 400); /* ADDING_END_NODE without NODE_FOUND */
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_ADDING);
    CHECK((int32_t)(h->ctrl.incl_deadline - (started + ZW_INCLUSION_TIMEOUT_MS)) > 0); /* deadline moved */
    CHECK(h_has_text(h, "adding controller 2"));
    h_run(h, 2000);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK(zw_ctrl_node(&h->ctrl, 2) != NULL);
    h_deinit(h);
}

TEST(ctrl_inclusion_unknown_status_logged)
{
    harness_t *h = setup();
    CHECK(h_start_ready(h));
    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 500);
    const uint8_t pl[] = {h->sim.add_cb, 0x42, 0, 0};
    sim_push_request(&h->sim, FUNC_ADD_NODE, pl, sizeof(pl), 5);
    h_run(h, 100);
    CHECK(h_has_text(h, "unexpected status 0x42"));
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_INCLUDING);
    zw_ctrl_stop_inclusion(&h->ctrl);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_STOPPED);
    h_deinit(h);
}

/* Node traffic waits while a device is being added, then goes out. */
TEST(ctrl_inclusion_pauses_node_traffic)
{
    harness_t *h = setup();
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 100);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_ADDING);
    int sends = h->sim.func_count[FUNC_SEND_DATA];
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 100);
    CHECK_EQ(h->sim.func_count[FUNC_SEND_DATA], sends);
    h_run(h, 2000);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(sw->sw, 0xFF);
    h_deinit(h);
}

TEST(ctrl_inclusion_requires_ready_and_idle)
{
    harness_t *h = setup();
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_ERR_INVALID);
    CHECK(h_start_ready(h));
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    CHECK_EQ(zw_ctrl_start_exclusion(&h->ctrl), ZW_ERR_INVALID);
    CHECK_EQ(zw_ctrl_stop_inclusion(&h->ctrl), ZW_OK);
    h_run(h, 100);
    CHECK(!h->sim.adding);
    CHECK_EQ(zw_ctrl_start_exclusion(&h->ctrl), ZW_OK);
    h_deinit(h);
}

/* The 60 s window counts from the stick's READY, not from when the start request was queued. */
TEST(ctrl_inclusion_window_from_ready)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    CHECK_EQ(zw_ctrl_heal_node(&h->ctrl, 2), ZW_OK); /* holds the stick for ~3 s */
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    uint32_t queued = h->now;
    while (!h_has_text(h, "inclusion: ready") && h->now - queued < 10000) h_run(h, 100);
    CHECK(h->now - queued >= 2500);
    h_run(h, ZW_INCLUSION_TIMEOUT_MS - 1500); /* past queued + 60 s, within ready + 60 s */
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_INCLUDING);
    sim_press_button(&h->sim, s);
    h_run(h, 2000);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_ADDED);
    CHECK(zw_ctrl_node(&h->ctrl, 3) != NULL);
    h_deinit(h);
}

/* A sensor that sends a report before the add ends is registered once, not added, deleted, re-added. */
TEST(ctrl_inclusion_early_report_not_added_twice)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_sensor(&h->sim, 0);
    s->incl_delay_ms = 3000;
    CHECK(h_start_ready(h));
    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 600); /* ADDING_END_NODE: id 2 known, PROTOCOL_DONE still 3 s away */
    CHECK_EQ(h->ctrl.incl_node_id, 2);
    sim_wake_up(&h->sim, s);
    h_run(h, 200);
    CHECK(zw_ctrl_node(&h->ctrl, 2) == NULL); /* not auto-discovered */
    h_run(h, 5000);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_ADDED);
    CHECK(zw_ctrl_node(&h->ctrl, 2) != NULL);
    CHECK_EQ(h_count_events(h, ZW_EVT_NODE_ADDED, 2), 1);
    CHECK_EQ(h->deleting_calls, 0);
    CHECK_EQ(h->deletes, 0);
    h_deinit(h);
}

/* Add device during a network heal: the heal pauses, so no neighbor update reaches the stick
 * while it is in add mode (it would hold up the stop), then carries on. */
TEST(ctrl_heal_pauses_for_inclusion)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_add_dimmer(&h->sim, 3);
    sim_add_switch(&h->sim, 4);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    CHECK(h_start_ready(h));
    h_run(h, 10000);
    CHECK_EQ(zw_ctrl_heal_network(&h->ctrl), ZW_OK);
    h_run(h, 100);
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    CHECK_EQ(zw_ctrl_heal_node(&h->ctrl, 3), ZW_ERR_INVALID);
    h_run(h, 4000); /* heal of 2 ends; 3 waits */
    CHECK(h->ctrl.heal_wait);
    CHECK(h->sim.adding);
    CHECK_EQ(h->sim.heals, 1);
    sim_press_button(&h->sim, s);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_ADDED);
    h_run(h, 30000);
    CHECK_EQ(h->sim.heals_busy, 0);
    CHECK(!h->ctrl.heal_all);
    CHECK(h_has_text(h, "network heal resumed"));
    CHECK(h->sim.heals >= 3);
    CHECK_EQ(h->ctrl.heal_failed, 0);
    /* a heal can't start while add mode is on */
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    CHECK_EQ(zw_ctrl_heal_network(&h->ctrl), ZW_ERR_INVALID);
    zw_ctrl_stop_inclusion(&h->ctrl);
    h_deinit(h);
}

/* A backup during a network heal: no neighbor update runs with the radio off. */
TEST(ctrl_heal_pauses_for_backup)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_add_dimmer(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 10000);
    CHECK_EQ(zw_ctrl_heal_network(&h->ctrl), ZW_OK);
    h_run(h, 100);
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    h_run(h, 20000);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_DONE);
    CHECK_EQ(h->sim.heals_busy, 0);
    CHECK_EQ(h->sim.heals, 2);
    CHECK(!h->ctrl.heal_all);
    CHECK_EQ(h->ctrl.heal_done, 2);
    /* paused, then the stick restarts: the heal is dropped, not left half-running */
    CHECK_EQ(zw_ctrl_heal_network(&h->ctrl), ZW_OK);
    h_run(h, 100);
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    for (int i = 0; i < 500 && !h->ctrl.heal_wait; i++) h_run(h, 10);
    CHECK(h->ctrl.heal_wait);
    zw_ctrl_soft_reset(&h->ctrl);
    CHECK(!h->ctrl.heal_all && !h->ctrl.heal_wait && !h->ctrl.heal_node);
    h_run(h, 5000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    CHECK_EQ(zw_ctrl_heal_network(&h->ctrl), ZW_OK);
    h_deinit(h);
}

TEST(ctrl_exclusion)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    CHECK(zw_ctrl_node(&h->ctrl, 2) != NULL);
    CHECK_EQ(zw_ctrl_start_exclusion(&h->ctrl), ZW_OK);
    h_run(h, 200);
    sim_press_button(&h->sim, s);
    h_run(h, 1000);
    CHECK(zw_ctrl_node(&h->ctrl, 2) == NULL);
    CHECK_EQ(h_count_events(h, ZW_EVT_NODE_REMOVED, 2), 1);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_REMOVED);
    CHECK_EQ(h->n_store, 0);
    /* the platform saw the node (and its values) before it went: MQTT clears HA entities */
    CHECK_EQ(h->deleting_calls, 1);
    CHECK_EQ(h->deleting_id, 2);
    CHECK(h->deleting_topics >= 1);
    h_deinit(h);
}

/* Stop pressed while the stick is already removing the device: the removal still counts. */
TEST(ctrl_exclusion_stop_while_removing)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    CHECK_EQ(zw_ctrl_start_exclusion(&h->ctrl), ZW_OK);
    h_run(h, 200);
    sim_press_button(&h->sim, s);
    h_run(h, 50); /* NODE_FOUND */
    CHECK(h_has_text(h, "exclusion: device found"));
    zw_ctrl_stop_inclusion(&h->ctrl);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_STOPPED);
    h_run(h, 1000); /* REMOVING_END, DONE */
    CHECK(zw_ctrl_node(&h->ctrl, 2) == NULL);
    CHECK_EQ(h_count_events(h, ZW_EVT_NODE_REMOVED, 2), 1);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(h->ctrl.incl_result, ZW_INCL_RES_REMOVED);
    CHECK_EQ(h->ctrl.incl_grace_func, 0);
    h_deinit(h);
}

TEST(ctrl_set_binary_switch)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 1000);
    CHECK_EQ(s->sw, 0xFF);
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 1);
    zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 0, 0);
    h_run(h, 1000);
    CHECK_EQ(s->sw, 0x00);
    CHECK(v && v->value == 0);
    h_deinit(h);
}

/* quick on/off/on: each Set is confirmed before the next frame goes, the last one wins */
TEST(ctrl_supervised_quick_toggle)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 0, 0), ZW_OK);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 0, 0), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(s->sup_gets, 4);
    CHECK_EQ(s->sw, 0x00);
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 0);
    CHECK_EQ(n->q_count, 0);
    CHECK(!h_has_text(h, "not confirmed"));
    h_deinit(h);
}

/* the Set is lost: no confirmation, so it goes once more before the Get reads the result */
TEST(ctrl_supervised_set_lost_is_sent_again)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    s->sup_drop = 1;
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 10000);
    CHECK_EQ(s->sup_gets, 2);
    CHECK_EQ(s->sw, 0xFF);
    CHECK(h_has_text(h, "command not confirmed, sending it again"));
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 1);
    /* lost twice: given up, and the Get still says what it is */
    s->sup_drop = 2;
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 0, 0), ZW_OK);
    h_run(h, 15000);
    CHECK_EQ(s->sup_gets, 4);
    CHECK_EQ(s->sw, 0xFF);
    CHECK(h_has_text(h, "command still not confirmed"));
    CHECK(v && v->value == 1);
    CHECK_EQ(n->q_count, 0);
    h_deinit(h);
}

/* it lists Supervision but won't run commands inside it: that one and later ones go plainly */
TEST(ctrl_supervised_no_support_falls_back)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    s->sup_no_support = true;
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(s->sw, 0xFF);
    CHECK(n->sup_off);
    CHECK(h_has_text(h, "doesn't confirm commands"));
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 0, 0), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(s->sup_gets, 1);
    CHECK_EQ(s->sw, 0x00);
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 0);
    h_deinit(h);
}

/* an outlet of a two-outlet plug: Supervision outside, the endpoint inside */
TEST(ctrl_supervised_endpoint)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_power_strip(&h->sim, 5);
    CHECK(h_start_ready(h));
    h_run(h, 8000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 5);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 5, 2, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(s->sup_gets, 1);
    CHECK_EQ(s->ep[1].sw, 0xFF);
    CHECK_EQ(s->ep[0].sw, 0x00);
    const zw_value_t *v = zw_node_value(n, 2, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 1);
    CHECK(!h_has_text(h, "not confirmed"));
    h_deinit(h);
}

TEST(ctrl_local_toggle_reports_value)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    h->sim.use_bridge_cmd = true; /* real ZST39 is a bridge library */
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    h_clear_events(h);
    sim_local_toggle(&h->sim, s);
    h_run(h, 100);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 1);
    CHECK_EQ(h_count_events(h, ZW_EVT_VALUE, 2), 1);
    h_deinit(h);
}

TEST(ctrl_dimmer_and_central_scene)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_dimmer(&h->sim, 4);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 4);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    zw_ctrl_set_value(&h->ctrl, 4, 0, CC_SWITCH_MULTILEVEL, 0, 42, 0);
    h_run(h, 1000);
    CHECK_EQ(s->level, 42);
    CHECK_EQ(s->last_len, 2); /* last command was the confirming Get */
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_MULTILEVEL, 0, 0);
    CHECK(v && v->value == 42);
    zw_ctrl_set_value(&h->ctrl, 4, 0, CC_SWITCH_MULTILEVEL, 0, 255, 0);
    h_run(h, 1000);
    CHECK_EQ(s->level, 99);
    h_clear_events(h);
    const uint8_t scene[] = {CC_CENTRAL_SCENE, CENTRAL_SCENE_NOTIFICATION, 7, 0x00, 1};
    sim_send_report(&h->sim, s, 0, scene, sizeof(scene));
    sim_send_report(&h->sim, s, 0, scene, sizeof(scene)); /* retransmission: same sequence */
    h_run(h, 100);
    CHECK_EQ(h_count_events(h, ZW_EVT_NOTIFICATION, 4), 1);
    const uint8_t scene2[] = {CC_CENTRAL_SCENE, CENTRAL_SCENE_NOTIFICATION, 8, 0x00, 1};
    sim_send_report(&h->sim, s, 0, scene2, sizeof(scene2));
    h_run(h, 100);
    CHECK_EQ(h_count_events(h, ZW_EVT_NOTIFICATION, 4), 2);
    /* the same number much later is a new press (the remote restarted its counter) */
    h_run(h, 30000);
    sim_send_report(&h->sim, s, 0, scene2, sizeof(scene2));
    h_run(h, 100);
    CHECK_EQ(h_count_events(h, ZW_EVT_NOTIFICATION, 4), 3);
    h_deinit(h);
}

TEST(ctrl_multichannel_power_strip)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_power_strip(&h->sim, 5);
    CHECK(h_start_ready(h));
    h_run(h, 8000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 5);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK_EQ(n->info.ep_count, 2);
    CHECK(zw_node_has_cc(n, 1, CC_SWITCH_BINARY));
    CHECK(zw_node_has_cc(n, 2, CC_METER));
    CHECK(s->lifeline_mc); /* endpoint-addressed lifeline */
    CHECK(zw_node_value(n, 1, CC_SWITCH_BINARY, 0, 0) != NULL);
    CHECK(zw_node_value(n, 2, CC_SWITCH_BINARY, 0, 0) != NULL);
    /* endpoint meter (via the Meter Supported query at the endpoint) */
    const zw_value_t *m = zw_node_value(n, 1, CC_METER, 1, 0);
    CHECK(m && m->value == 56789 && m->precision == 2);
    zw_ctrl_set_value(&h->ctrl, 5, 2, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 1000);
    CHECK_EQ(s->ep[1].sw, 0xFF);
    CHECK_EQ(s->ep[0].sw, 0x00);
    const zw_value_t *v2 = zw_node_value(n, 2, CC_SWITCH_BINARY, 0, 0);
    CHECK(v2 && v2->value == 1);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 5, 3, CC_SWITCH_BINARY, 0, 1, 0), ZW_ERR_INVALID);
    h_deinit(h);
}

TEST(ctrl_supervision_get_is_answered)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    const uint8_t notif[] = {CC_NOTIFICATION, NOTIFICATION_REPORT, 0, 0, 0, 0xFF, 0x07, 0x08, 0x00};
    sim_send_supervised(&h->sim, s, notif, sizeof(notif), 0x05);
    h_run(h, 200);
    CHECK(s->supervision_used);
    CHECK_EQ(s->last_cmd[0], CC_SUPERVISION);
    CHECK_EQ(s->last_cmd[2], 0x05);
    CHECK_EQ(s->last_cmd[3], 0xFF);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    const zw_value_t *v = zw_node_value(n, 0, CC_NOTIFICATION, 7, 0);
    CHECK(v && v->value == 8);
    /* same session again (device missed our report): answered, not applied twice */
    h_clear_events(h);
    sim_send_supervised(&h->sim, s, notif, sizeof(notif), 0x05);
    h_run(h, 200);
    CHECK_EQ(h_count_events(h, ZW_EVT_NOTIFICATION, 2), 0);
    CHECK_EQ(s->last_cmd[2], 0x05);
    /* same session 30 s later: the device restarted its counter (battery change), a new event */
    h_run(h, 30000);
    sim_send_supervised(&h->sim, s, notif, sizeof(notif), 0x05);
    h_run(h, 200);
    CHECK_EQ(h_count_events(h, ZW_EVT_NOTIFICATION, 2), 1);
    h_deinit(h);
}

TEST(ctrl_sleeping_node_queues_commands_until_wakeup)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    sim_wake_up(&h->sim, s);
    h_run(h, 10000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 3);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK(!s->awake);
    int rx_before = s->rx_count;
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 3, 0, CC_WAKE_UP, 0, 1800, 0), ZW_OK);
    h_run(h, 5000);
    CHECK_EQ(s->rx_count, rx_before); /* held */
    CHECK_EQ(n->q_count, 1);
    sim_wake_up(&h->sim, s);
    h_run(h, 2000);
    CHECK_EQ(s->wakeup_iv, 1800);
    CHECK_EQ(s->nmi_count, 2);
    CHECK_EQ(n->q_count, 0);
    h_deinit(h);
}

TEST(ctrl_dead_node_and_remove_failed)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    s->unreachable = true;
    for (int i = 0; i < 3; i++) {
        zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0);
        h_run(h, 2000);
    }
    CHECK_EQ(n->status, ZW_STATUS_DEAD);
    CHECK_EQ(zw_ctrl_remove_failed(&h->ctrl, 2), ZW_OK);
    h_run(h, 1000);
    CHECK(zw_ctrl_node(&h->ctrl, 2) == NULL);
    CHECK_EQ(h_count_events(h, ZW_EVT_NODE_REMOVED, 2), 1);
    h_deinit(h);
}

TEST(ctrl_dead_node_recovers_when_heard)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    s->unreachable = true;
    zw_ctrl_ping(&h->ctrl, 2);
    h_run(h, 2000);
    CHECK_EQ(n->status, ZW_STATUS_DEAD);
    s->unreachable = false;
    sim_local_toggle(&h->sim, s);
    h_run(h, 100);
    CHECK_EQ(n->status, ZW_STATUS_ALIVE);
    h_deinit(h);
}

TEST(ctrl_registry_restored_after_restart)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_ctrl_set_name(&h->ctrl, 2, "Lamp", "Living room");
    CHECK_EQ(h->n_store, 1);
    int vgets_before = h->sim.func_count[FUNC_SEND_DATA];

    /* simulate reboot: new controller object, same store and stick */
    zw_ctrl_deinit(&h->ctrl);
    zw_port_t port = h->ctrl.engine.port;
    zw_ctrl_hooks_t hooks = h->ctrl.hooks;
    zw_ctrl_init(&h->ctrl, &port, &hooks);
    h->sim.node_id_type = 1; /* stick also restarted */
    CHECK(h_start_ready(h));
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n != NULL);
    if (!n) return;
    CHECK_EQ(n->info.state, ZW_NODE_READY); /* no re-interview */
    CHECK_STR(n->info.name, "Lamp");
    CHECK_STR(n->info.location, "Living room");
    h_run(h, 2000);
    /* only value refresh traffic, not a full interview */
    CHECK(h->sim.func_count[FUNC_SEND_DATA] - vgets_before <= 2);
    CHECK(zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0) != NULL);
    h_deinit(h);
}

TEST(ctrl_registry_dropped_for_other_home_id)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    h->store_home = 0x11111111;
    h->n_store = 1;
    memset(&h->store[0], 0, sizeof(h->store[0]));
    h->store[0].id = 9;
    h->store[0].state = ZW_NODE_READY;
    CHECK(h_start_ready(h));
    CHECK(zw_ctrl_node(&h->ctrl, 9) == NULL);
    CHECK(zw_ctrl_node(&h->ctrl, 2) != NULL);
    h_deinit(h);
}

TEST(ctrl_stale_registry_node_removed)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    h->store_home = 0x1A2B3C4D;
    h->n_store = 1;
    memset(&h->store[0], 0, sizeof(h->store[0]));
    h->store[0].id = 7; /* not in controller anymore */
    CHECK(h_start_ready(h));
    CHECK(zw_ctrl_node(&h->ctrl, 7) == NULL);
    CHECK_EQ(h->deletes, 1);
    h_deinit(h);
}

TEST(ctrl_unknown_node_is_discovered)
{
    harness_t *h = setup();
    CHECK(h_start_ready(h));
    sim_node_t *s = sim_add_switch(&h->sim, 6); /* included elsewhere */
    sim_local_toggle(&h->sim, s);
    h_run(h, 6000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 6);
    CHECK(n != NULL);
    if (n) CHECK_EQ(n->info.state, ZW_NODE_READY);
    h_deinit(h);
}

TEST(ctrl_startup_retries_when_stick_silent)
{
    harness_t *h = setup();
    h->sim.mute = true;
    h_start(h);
    h_run(h, 8000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_FAILED);
    h->sim.mute = false;
    h_run(h, 20000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    h_deinit(h);
}

TEST(ctrl_recovery_soft_reset_then_port)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    h->sim.mute = true;
    for (int i = 0; i < 4; i++) {
        zw_ctrl_ping(&h->ctrl, 2);
        h_run(h, 6000);
    }
    CHECK(h_has_text(h, "soft reset"));
    h->sim.mute = false;
    h_run(h, 30000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    h_deinit(h);
}

TEST(ctrl_nak_from_stick_is_retried)
{
    harness_t *h = setup();
    h->sim.nak_next = 2;
    CHECK(h_start_ready(h));
    CHECK_EQ(h->ctrl.engine.stats.rx_nak, 2);
    h_deinit(h);
}

TEST(ctrl_soft_reset_and_region)
{
    harness_t *h = setup();
    CHECK(h_start_ready(h));
    CHECK_EQ(zw_ctrl_set_region(&h->ctrl, RF_REGION_US_LR), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(h->sim.region, RF_REGION_US_LR);
    CHECK_EQ(h->sim.func_count[FUNC_SOFT_RESET], 1);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    CHECK_EQ(h->ctrl.info.rf_region, RF_REGION_US_LR);
    h_deinit(h);
}

TEST(ctrl_reinterview_keeps_name)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_ctrl_set_name(&h->ctrl, 2, "Porch", NULL);
    CHECK_EQ(zw_ctrl_reinterview(&h->ctrl, 2), ZW_OK);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK_EQ(n->info.state, ZW_NODE_INTERVIEWING);
    h_run(h, 5000);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK_STR(n->info.name, "Porch");
    CHECK(zw_node_has_cc(n, 0, CC_SWITCH_BINARY));
    h_deinit(h);
}

TEST(ctrl_configuration_set)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_CONFIGURATION, 3, 7, 1), ZW_OK);
    h_run(h, 1000);
    CHECK_EQ(s->config[3], 7);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    const zw_value_t *v = zw_node_value(n, 0, CC_CONFIGURATION, 3, 0);
    CHECK(v && v->value == 7);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_CONFIGURATION, 3, 7, 3), ZW_ERR_INVALID);
    h_deinit(h);
}

TEST(ctrl_8bit_node_ids_when_setup_unsupported)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    /* Force 8-bit mode as an older stick would be, and redo startup without setup support. */
    zw_ctrl_stop(&h->ctrl);
    h->sim.node_id_type = 1;
    h_start(h);
    /* clobber setup support before the NODE_ID_TYPE step runs */
    h_run(h, 30);
    memset(h->ctrl.info.setup_bitmap, 0, sizeof(h->ctrl.info.setup_bitmap));
    for (int i = 0; i < 100 && h->ctrl.state != ZW_CTRL_READY; i++) h_run(h, 100);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    h_run(h, 3000);
    zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 1000);
    CHECK_EQ(sim_node(&h->sim, 2)->sw, 0xFF);
    h_deinit(h);
}

TEST(ctrl_thermostat)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_thermostat(&h->sim, 7);
    CHECK(h_start_ready(h));
    h_run(h, 6000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 7);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    const zw_value_t *mode = zw_node_value(n, 0, CC_THERMOSTAT_MODE, 0, 0);
    CHECK(mode && mode->value == 1);
    const zw_value_t *heat = zw_node_value(n, 0, CC_THERMOSTAT_SETPOINT, 1, 0);
    CHECK(heat && heat->value == 680 && heat->precision == 1 && heat->scale == 1);
    CHECK(zw_node_value(n, 0, CC_THERMOSTAT_SETPOINT, 2, 0) != NULL);
    CHECK(zw_node_value(n, 0, CC_THERMOSTAT_OP_STATE, 0, 0) != NULL);
    CHECK(zw_node_value(n, 0, CC_BASIC, 0, 0) == NULL);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 7, 0, CC_THERMOSTAT_SETPOINT, 1, 705, 0), ZW_OK);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 7, 0, CC_THERMOSTAT_MODE, 0, 2, 0), ZW_OK);
    h_run(h, 2000);
    CHECK_EQ(s->setpoint_x10[1], 705);
    CHECK_EQ(s->setpoint_scale, 1); /* kept Fahrenheit */
    CHECK_EQ(s->tmode, 2);
    CHECK(heat->value == 705);
    CHECK(mode->value == 2);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 7, 0, CC_THERMOSTAT_SETPOINT, 0, 705, 0), ZW_ERR_INVALID);
    h_deinit(h);
}

TEST(ctrl_nvm_backup)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    /* queue node traffic that must wait until the backup is over */
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_ERR_INVALID); /* already running */
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_ERR_INVALID);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_RUNNING);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_DONE);
    CHECK_EQ(h->ctrl.nvm.size, 1000);
    CHECK_EQ(h->ctrl.nvm.backups, 1);
    CHECK_EQ(h->ctrl.nvm.home_id, h->sim.home_id);
    CHECK(h->ctrl.nvm.buf && memcmp(h->ctrl.nvm.buf, h->sim.nvm, 1000) == 0);
    CHECK(!h->sim.rf_off);
    CHECK(!h->sim.nvm_open);
    CHECK_EQ(h->sim.sends_while_rf_off, 0);
    CHECK_EQ(sim_node(&h->sim, 2)->sw, 0xFF); /* the paused set went out afterwards */
    zw_ctrl_nvm_free(&h->ctrl);
    CHECK(h->ctrl.nvm.buf == NULL);

    /* read error: closes the NVM, turns the radio back on, reports failure */
    h->sim.nvm_read_error_once = true;
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_FAILED);
    CHECK(strstr(h->ctrl.nvm.error, "read error") != NULL);
    CHECK_EQ(h->ctrl.nvm.backups, 1); /* failures don't count */
    CHECK(h->ctrl.nvm.buf == NULL);
    CHECK(!h->sim.rf_off);
    CHECK(!h->sim.nvm_open);

    /* aborted by a soft reset mid-way */
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    h_run(h, 20);
    zw_ctrl_soft_reset(&h->ctrl);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_FAILED);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    h_deinit(h);
}

/* The ESP restarts (or reopens the port) mid-backup: the stick kept its power, with the NVM open
 * and the radio off. Startup turns the radio back on. */
TEST(ctrl_startup_after_cut_backup_turns_radio_on)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    for (int i = 0; i < 100 && !h->sim.nvm_open; i++) h_run(h, 2);
    CHECK(h->sim.rf_off && h->sim.nvm_open);
    zw_ctrl_stop(&h->ctrl);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_FAILED);
    h_start(h);
    for (int i = 0; i < 100 && h->ctrl.state != ZW_CTRL_READY; i++) h_run(h, 100);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    CHECK(!h->sim.rf_off);
    CHECK(!h->sim.nvm_open);
    h_run(h, 3000);
    int off = h->sim.sends_while_rf_off;
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 1000);
    CHECK_EQ(sim_node(&h->sim, 2)->sw, 0xFF);
    CHECK_EQ(h->sim.sends_while_rf_off, off);
    h_deinit(h);
}

/* a sleeping node: its No More Information gives a transmit report; readings outlive a restart */
TEST(ctrl_radio_readings_persisted)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 2000);
    sim_wake_up(&h->sim, s);
    h_run(h, 10000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 3);
    CHECK(n && n->route_valid && n->ack_rssi_valid && n->ack_rssi == -71);
    CHECK(n && n->rssi_valid); /* the wake-up notification itself */
    CHECK(n && n->status == ZW_STATUS_ASLEEP);
    CHECK(s->nmi_count >= 1);
    CHECK_EQ(h->radio_saves, 0); /* batched */
    h_run(h, 61000);
    CHECK_EQ(h->radio_saves, 1);
    CHECK_EQ(h->radio_id[0], 3);

    zw_ctrl_deinit(&h->ctrl);
    zw_port_t port = h->ctrl.engine.port;
    zw_ctrl_hooks_t hooks = h->ctrl.hooks;
    zw_ctrl_init(&h->ctrl, &port, &hooks);
    h->sim.node_id_type = 1;
    CHECK(h_start_ready(h));
    n = zw_ctrl_node(&h->ctrl, 3);
    CHECK(n && n->radio_restored && n->ack_rssi_valid && n->ack_rssi == -71 && n->route_valid && n->rssi_valid);
    h_deinit(h);
}

TEST(ctrl_sleeping_values_persisted)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_sensor(&h->sim, 3);
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 2000);
    sim_wake_up(&h->sim, s);
    h_run(h, 10000);
    CHECK_EQ(h->value_saves, 0); /* batched */
    h_run(h, 60000);
    CHECK_EQ(h->value_saves, 1);
    CHECK_EQ(h->n_vstore, 1); /* only the sleeping node */
    CHECK_EQ(h->vstore_id[0], 3);
    h_run(h, 120000);
    CHECK_EQ(h->value_saves, 1); /* nothing changed */

    /* a new report, then a reboot before the batch delay: deinit flushes */
    s->temp_x10 = 230;
    uint8_t rep[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x22, 0x00, 230};
    sim_send_report(&h->sim, s, 0, rep, sizeof(rep));
    h_run(h, 1000);
    zw_ctrl_deinit(&h->ctrl);
    CHECK_EQ(h->value_saves, 2);

    zw_port_t port = h->ctrl.engine.port;
    zw_ctrl_hooks_t hooks = h->ctrl.hooks;
    zw_ctrl_init(&h->ctrl, &port, &hooks);
    h->sim.node_id_type = 1;
    CHECK(h_start_ready(h));
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 3);
    CHECK(n != NULL);
    if (!n) return;
    const zw_value_t *t = zw_node_value(n, 0, CC_SENSOR_MULTILEVEL, 1, 0);
    CHECK(t && t->value == 230 && t->restored);
    const zw_value_t *b = zw_node_value(n, 0, CC_BATTERY, 0, 0);
    CHECK(b && b->value == 87 && b->restored);
    /* the next report confirms the value and clears the flag, with an event */
    h_clear_events(h);
    sim_send_report(&h->sim, s, 0, rep, sizeof(rep));
    h_run(h, 1000);
    CHECK(t->value == 230 && !t->restored);
    CHECK_EQ(h_count_events(h, ZW_EVT_VALUE, 3), 1);
    h_deinit(h);
}

/* A sensor set to °F reports in °F by itself; refreshing it must ask in °F too, or the
 * unit flips between °C and °F and Home Assistant reads one as the other. */
TEST(ctrl_sensor_refresh_keeps_reported_scale)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 2000);
    sim_wake_up(&h->sim, s);
    h_run(h, 10000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 3);
    CHECK(n != NULL);
    if (!n) return;
    const zw_value_t *t = zw_node_value(n, 0, CC_SENSOR_MULTILEVEL, 1, 0);
    CHECK(t && t->scale == 0 && t->value == 215); /* nothing known yet: asked in °C */

    uint8_t rep[] = {CC_SENSOR_MULTILEVEL, 0x05, 0x01, 0x2A, 0x02, 0x72}; /* 62.6 °F, on its own */
    sim_send_report(&h->sim, s, 0, rep, sizeof(rep));
    h_run(h, 1000);
    CHECK(t->scale == 1 && t->value == 626);

    CHECK_EQ(zw_ctrl_refresh(&h->ctrl, 3), ZW_OK);
    sim_wake_up(&h->sim, s);
    h_run(h, 10000);
    t = zw_node_value(n, 0, CC_SENSOR_MULTILEVEL, 1, 0);
    CHECK(t && t->scale == 1);   /* still °F */
    CHECK(t && t->value == 707); /* 21.5 °C asked for in °F */
    h_deinit(h);
}

TEST(ctrl_color_bulb)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_bulb(&h->sim, 8);
    CHECK(h_start_ready(h));
    h_run(h, 6000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 8);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    for (uint8_t id = 0; id <= 4; id++) CHECK(zw_node_value(n, 0, CC_COLOR_SWITCH, id, 0) != NULL);
    CHECK(zw_node_value(n, 0, CC_COLOR_SWITCH, 0, 0)->value == 255);
    CHECK(zw_node_value(n, 0, CC_SWITCH_MULTILEVEL, 0, 0) != NULL);

    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 8, 0, CC_COLOR_SWITCH, COLOR_RGB, 0xFF8000, 0), ZW_OK);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 8, 0, CC_COLOR_SWITCH, 0, 10, 0), ZW_OK);
    h_run(h, 2000);
    CHECK_EQ(s->color_sets, 2);
    CHECK_EQ(s->color[2], 0xFF);
    CHECK_EQ(s->color[3], 0x80);
    CHECK_EQ(s->color[4], 0x00);
    CHECK_EQ(s->color[0], 10);
    CHECK(zw_node_value(n, 0, CC_COLOR_SWITCH, 3, 0)->value == 0x80);
    CHECK(zw_node_value(n, 0, CC_COLOR_SWITCH, 0, 0)->value == 10);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 8, 0, CC_COLOR_SWITCH, COLOR_RGB, 0x1000000, 0), ZW_ERR_INVALID);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 8, 0, CC_COLOR_SWITCH, 9, 1, 0), ZW_ERR_INVALID);
    h_deinit(h);
}

TEST(ctrl_meter_rate_type_and_scale2)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    /* import kWh 12.34, export kWh 5.00 (rate type 2), then kVarh via scale 7 + Scale2 1 */
    const uint8_t imp[] = {CC_METER, METER_REPORT, 1 << 5 | 1, 2 << 5 | 0 << 3 | 2, 0x04, 0xD2};
    const uint8_t exp[] = {CC_METER, METER_REPORT, 2 << 5 | 1, 2 << 5 | 0 << 3 | 2, 0x01, 0xF4};
    const uint8_t kvarh[] = {CC_METER, METER_REPORT, 0x80 | 1 << 5 | 1, 0 << 5 | 3 << 3 | 1, 42,
                             0x00, 0x0A, 40, 0x01};
    sim_send_report(&h->sim, s, 0, imp, sizeof(imp));
    sim_send_report(&h->sim, s, 0, exp, sizeof(exp));
    sim_send_report(&h->sim, s, 0, kvarh, sizeof(kvarh));
    h_run(h, 200);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    const zw_value_t *a = zw_node_value(n, 0, CC_METER, 1, 0);
    const zw_value_t *b = zw_node_value(n, 0, CC_METER, 1, 0x80);
    const zw_value_t *k = zw_node_value(n, 0, CC_METER, 1, 9);
    CHECK(a && a->value == 1234);
    CHECK(b && b->value == 500);
    CHECK(k && k->value == 42 && k->scale == 9);
    if (k) CHECK_STR(zw_value_unit(k), "kVarh");
    char buf[48];
    if (b) CHECK_STR(zw_value_label(b, buf, sizeof(buf)), "Electric meter kWh (export)");
    h_deinit(h);
}

TEST(ctrl_wakeup_interval_clamped_to_capabilities)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 2000);
    sim_wake_up(&h->sim, s);
    h_run(h, 10000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 3);
    CHECK_EQ(n->wu_min, 600);
    CHECK_EQ(n->wu_max, 86400);
    CHECK_EQ(n->wu_step, 600);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 3, 0, CC_WAKE_UP, 0, 1000, 0), ZW_OK);
    CHECK_EQ(n->info.wakeup_interval, 600);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 3, 0, CC_WAKE_UP, 0, 999999, 0), ZW_OK);
    CHECK_EQ(n->info.wakeup_interval, 86400);
    sim_wake_up(&h->sim, s);
    h_run(h, 5000);
    CHECK_EQ(s->wakeup_iv, 86400);
    h_deinit(h);
}

TEST(ctrl_heal_network)
{
    harness_t *h = setup();
    sim_add_dimmer(&h->sim, 4);
    sim_add_switch(&h->sim, 2);
    sim_add_sensor(&h->sim, 3); /* sleeping: skipped */
    sim_node_t *strip = sim_add_power_strip(&h->sim, 5);
    CHECK(h_start_ready(h));
    h_run(h, 15000);
    strip->unreachable = true; /* responds STARTED, then FAILED */
    CHECK_EQ(zw_ctrl_heal_node(&h->ctrl, 3), ZW_ERR_INVALID);
    CHECK_EQ(zw_ctrl_heal_network(&h->ctrl), ZW_OK);
    CHECK_EQ(h->ctrl.heal_node, 2);
    CHECK_EQ(zw_ctrl_heal_network(&h->ctrl), ZW_ERR_INVALID); /* already running */
    h_run(h, 1000);
    CHECK_EQ(h->ctrl.heal_node, 2); /* progress callback didn't complete it */
    /* other traffic still flows: commands queue behind the heal in the engine */
    h_run(h, 15000);
    CHECK_EQ(h->sim.heals, 3);
    CHECK(!h->ctrl.heal_all);
    CHECK_EQ(h->ctrl.heal_done, 2);
    CHECK_EQ(h->ctrl.heal_failed, 1);
    CHECK(h_has_text(h, "network heal finished: 2 node(s) updated, 1 failed"));
    CHECK_EQ(zw_ctrl_heal_node(&h->ctrl, 4), ZW_OK);
    h_run(h, 5000);
    CHECK_EQ(h->ctrl.heal_node, 0);
    CHECK_EQ(h->ctrl.heal_done, 3);
    h_deinit(h);
}

TEST(ctrl_endpoint_only_cc_versions)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_power_strip(&h->sim, 5);
    /* drop Meter from the root: only the endpoints have it (common on power strips) */
    for (int i = 0; i < s->n_ccs; i++) {
        if (s->ccs[i] == CC_METER) {
            memmove(&s->ccs[i], &s->ccs[i + 1], (size_t)(s->n_ccs - i - 1));
            memmove(&s->versions[i], &s->versions[i + 1], (size_t)(s->n_ccs - i - 1));
            s->n_ccs--;
        }
    }
    CHECK(h_start_ready(h));
    h_run(h, 15000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 5);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK(!zw_node_has_cc(n, 0, CC_METER));
    CHECK_EQ(n->info.ep_only_count, 1);
    CHECK_EQ(zw_node_cc_version(n, CC_METER), 3);
    /* supported query at the endpoints: both kWh and W */
    CHECK(zw_node_value(n, 1, CC_METER, 1, 0) != NULL);
    CHECK(zw_node_value(n, 1, CC_METER, 1, 2) != NULL);
    CHECK(zw_node_value(n, 2, CC_METER, 1, 2) != NULL);
    h_deinit(h);
}

TEST(ctrl_identify)
{
    harness_t *h = setup();
    sim_node_t *b = sim_add_bulb(&h->sim, 8);
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 10000);
    CHECK_EQ(zw_ctrl_identify(&h->ctrl, 2), ZW_ERR_INVALID); /* no Indicator CC */
    CHECK_EQ(zw_ctrl_identify(&h->ctrl, 8), ZW_OK);
    h_run(h, 1000);
    CHECK_EQ(b->last_cmd[0], CC_INDICATOR);
    CHECK_EQ(b->last_cmd[3], 3);    /* three indicator objects */
    CHECK_EQ(b->last_cmd[4], 0x50); /* node identify */
    CHECK_EQ(b->last_len, 13);
    h_deinit(h);
}

TEST(ctrl_associations)
{
    harness_t *h = setup();
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_node_t *ps = sim_add_power_strip(&h->sim, 5);
    sim_add_switch(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 10000);

    /* plain Association: read groups, add node 3, remove it again */
    CHECK_EQ(zw_ctrl_assoc_refresh(&h->ctrl, 2), ZW_OK);
    h_run(h, 2000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK_EQ(n->info.assoc_groups, 3);
    CHECK(!n->assoc_refreshing);
    CHECK(n->assoc[0].valid && n->assoc[1].valid && n->assoc[2].valid);
    CHECK_EQ(n->assoc[0].count, 1); /* lifeline -> controller */
    CHECK_EQ(n->assoc[0].m[0].node, 1);
    CHECK_EQ(n->assoc[0].max, 5);
    CHECK_EQ(n->assoc[1].count, 0);
    CHECK_EQ(zw_ctrl_assoc_change(&h->ctrl, 2, 2, 3, 0, false, true), ZW_OK);
    h_run(h, 2000);
    CHECK_EQ(sw->grp_n[1], 1);
    CHECK_EQ(n->assoc[1].count, 1);
    CHECK_EQ(n->assoc[1].m[0].node, 3);
    /* endpoint targets need Multi Channel Association */
    CHECK_EQ(zw_ctrl_assoc_change(&h->ctrl, 2, 2, 5, 1, false, true), ZW_ERR_INVALID);
    CHECK_EQ(zw_ctrl_assoc_change(&h->ctrl, 2, 4, 3, 0, false, true), ZW_ERR_INVALID); /* no group 4 */
    CHECK_EQ(zw_ctrl_assoc_change(&h->ctrl, 2, 2, 300, 0, false, true), ZW_ERR_INVALID); /* LR id */
    CHECK_EQ(zw_ctrl_assoc_change(&h->ctrl, 2, 2, 3, 0, false, false), ZW_OK);
    h_run(h, 2000);
    CHECK_EQ(sw->grp_n[1], 0);
    CHECK_EQ(n->assoc[1].count, 0);

    /* Multi Channel Association: endpoint-addressed lifeline, endpoint target */
    CHECK_EQ(zw_ctrl_assoc_refresh(&h->ctrl, 5), ZW_OK);
    h_run(h, 2000);
    zw_node_t *p = zw_ctrl_node(&h->ctrl, 5);
    CHECK_EQ(p->assoc[0].count, 1);
    CHECK_EQ(p->assoc[0].m[0].node, 1);
    CHECK_EQ(p->assoc[0].m[0].mc, 1);
    CHECK_EQ(zw_ctrl_assoc_change(&h->ctrl, 5, 3, 5, 2, false, true), ZW_OK);
    h_run(h, 2000);
    CHECK_EQ(p->assoc[2].count, 1);
    CHECK_EQ(p->assoc[2].m[0].ep, 2);
    CHECK_EQ(ps->grp[2][0].ep, 2);
    /* mc form with endpoint 0 removes the endpoint-addressed lifeline */
    CHECK_EQ(zw_ctrl_assoc_change(&h->ctrl, 5, 1, 1, 0, true, false), ZW_OK);
    h_run(h, 2000);
    CHECK_EQ(p->assoc[0].count, 0);
    CHECK_EQ(ps->n_lifeline, 0);
    h_deinit(h);
}

TEST(ctrl_nvm_restore)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_ctrl_set_name(&h->ctrl, 2, "Lamp", NULL);
    uint8_t img[1000];
    for (int i = 0; i < 1000; i++) img[i] = (uint8_t)(i * 13 + 1);

    /* wrong size: refused after open, radio back on, nothing written */
    CHECK_EQ(zw_ctrl_nvm_restore(&h->ctrl, img, 999), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_FAILED);
    CHECK(strstr(h->ctrl.nvm.error, "999") != NULL);
    CHECK_EQ(h->sim.nvm_writes, 0);
    CHECK(!h->sim.rf_off && !h->sim.nvm_open);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    CHECK_EQ(zw_ctrl_nvm_restore(&h->ctrl, img, 10), ZW_ERR_INVALID);

    /* right size: written in chunks, stick reset, controller restarted, nodes reloaded */
    int resets = h->sim.soft_resets;
    CHECK_EQ(zw_ctrl_nvm_restore(&h->ctrl, img, sizeof(img)), ZW_OK);
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_ERR_INVALID); /* busy */
    h_run(h, 3000);
    CHECK(memcmp(h->sim.nvm, img, sizeof(img)) == 0);
    CHECK_EQ(h->sim.nvm_writes, 16); /* 1000 / 64, rounded up */
    CHECK_EQ(h->sim.soft_resets, resets + 1);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_DONE);
    CHECK(h->ctrl.nvm.restore);
    CHECK(h->ctrl.nvm.buf == NULL);
    h_run(h, 10000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    CHECK(!h->sim.rf_off);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n != NULL);
    if (n) CHECK_STR(n->info.name, "Lamp"); /* from the registry */
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 2000);
    CHECK_EQ(sim_node(&h->sim, 2)->sw, 0xFF);
    h_deinit(h);
}

/* Command classes the network uses, plus a few it doesn't, for the fuzzers. */
static const uint8_t FUZZ_CCS[] = {
    CC_BASIC, CC_SWITCH_BINARY, CC_SWITCH_MULTILEVEL, CC_SENSOR_BINARY, CC_SENSOR_MULTILEVEL, CC_METER,
    CC_NOTIFICATION, CC_BATTERY, CC_CENTRAL_SCENE, CC_SCENE_ACTIVATION, CC_CONFIGURATION, CC_WAKE_UP,
    CC_VERSION, CC_MANUFACTURER_SPECIFIC, CC_ZWAVEPLUS_INFO, CC_MULTI_CHANNEL, CC_ASSOCIATION,
    CC_MULTI_CHANNEL_ASSOCIATION, CC_ASSOCIATION_GRP_INFO, CC_THERMOSTAT_MODE, CC_THERMOSTAT_SETPOINT,
    CC_THERMOSTAT_OP_STATE, CC_COLOR_SWITCH, CC_SUPERVISION, CC_CRC16_ENCAP, CC_MULTI_CMD, CC_INDICATOR,
    CC_SECURITY, CC_SECURITY_2, 0x00, 0xFF, 0x9F,
};

/* Random application commands from every node and endpoint must never crash, overrun or
 * leave the controller unusable (run under ASan/UBSan). */
TEST(ctrl_fuzz_commands)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_add_sensor(&h->sim, 3);
    sim_add_power_strip(&h->sim, 5);
    sim_add_thermostat(&h->sim, 7);
    sim_add_bulb(&h->sim, 8);
    CHECK(h_start_ready(h));
    h_run(h, 15000);
    srand(4242);
    const uint16_t ids[] = {2, 3, 5, 7, 8};
    for (int i = 0; i < 300000; i++) {
        zw_node_t *n = zw_ctrl_node(&h->ctrl, ids[rand() % 5]);
        uint8_t d[48];
        size_t len = 1 + (size_t)(rand() % (int)sizeof(d));
        for (size_t k = 0; k < len; k++) d[k] = (uint8_t)rand();
        d[0] = FUZZ_CCS[rand() % (int)sizeof(FUZZ_CCS)];
        if (len > 1 && rand() % 2) d[1] = (uint8_t)(rand() % 12); /* plausible command ids */
        node_on_command(&h->ctrl, n, (uint8_t)(rand() % 4), d, len);
        if (i % 1000 == 0) h_run(h, 50); /* let queued sends/timeouts run too */
    }
    h_run(h, 60000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    /* still works */
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(sim_node(&h->sim, 2)->sw, 0xFF);
    h_deinit(h);
}

/* Random well-framed requests from the stick (unsolicited) must be survivable too. */
TEST(ctrl_fuzz_serial_requests)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    srand(777);
    static const uint8_t funcs[] = {FUNC_APPLICATION_COMMAND, FUNC_BRIDGE_APPLICATION_CMD,
                                    FUNC_APPLICATION_UPDATE, FUNC_SEND_DATA, FUNC_ADD_NODE, FUNC_REMOVE_NODE,
                                    FUNC_SERIAL_API_STARTED, FUNC_NVM_BACKUP_RESTORE, FUNC_REQUEST_NEIGHBOR_UPDATE};
    uint32_t now = h->sim.now;
    for (int i = 0; i < 50000; i++) {
        uint8_t pl[64], raw[80];
        size_t len = (size_t)(rand() % 40);
        for (size_t k = 0; k < len; k++) pl[k] = (uint8_t)rand();
        uint8_t func = rand() % 4 ? funcs[rand() % (int)sizeof(funcs)] : (uint8_t)rand();
        if (func == FUNC_SERIAL_API_STARTED) continue; /* a real restart: covered elsewhere */
        size_t n = zw_frame_encode(ZW_TYPE_REQ, func, pl, len, raw, sizeof(raw));
        zw_ctrl_on_rx(&h->ctrl, raw, n, now);
        if (i % 500 == 0) {
            h_run(h, 20);
            now = h->sim.now;
        }
    }
    h_run(h, 60000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(sim_node(&h->sim, 2)->sw, 0xFF);
    h_deinit(h);
}

TEST(ctrl_radio_stats)
{
    harness_t *h = setup();
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n->tx_ok > 0);
    CHECK_EQ(n->last_tx_ms, 20);
    CHECK(n->rssi_valid);
    CHECK_EQ(n->rssi, -60);
    uint32_t rx = n->rx;
    /* bridge frames: RSSI after the multicast mask */
    h->sim.use_bridge_cmd = true;
    n->rssi_valid = false;
    sim_local_toggle(&h->sim, s);
    h_run(h, 1000);
    CHECK_EQ(n->rx, rx + 1);
    CHECK(n->rssi_valid && n->rssi == -60);
    /* failures counted */
    uint32_t failed = n->tx_failed;
    s->unreachable = true;
    zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 5000);
    CHECK(n->tx_failed > failed);
    h_deinit(h);
}

/* A sleeping node that dozes off again before answering the node info request keeps the request
 * for its next wake-up instead of finishing the interview with no command classes. */
TEST(ctrl_sleeping_node_nif_waits_for_next_wakeup)
{
    harness_t *h = setup();
    h->verbose = getenv("VERBOSE") != NULL;
    sim_node_t *s = sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 2000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 3);
    CHECK(n && n->info.state == ZW_NODE_INTERVIEWING);
    if (!n) return;
    CHECK_EQ(n->interview_stage, IV_NODE_INFO);
    CHECK_EQ(n->info.cc_count, 0);
    /* wake-up notification, but asleep again before the request arrives */
    sim_wake_up(&h->sim, s);
    s->awake = false;
    h_run(h, 15000);
    CHECK_EQ(n->info.state, ZW_NODE_INTERVIEWING);
    CHECK_EQ(n->interview_stage, IV_NODE_INFO);
    CHECK(!n->awake);
    CHECK_EQ(n->status, ZW_STATUS_ASLEEP);
    CHECK_EQ(n->q_count, 1);
    CHECK(!h_has_text(h, "continuing without"));
    CHECK(h->sim.func_count[FUNC_REQUEST_NODE_INFO] <= 2);
    sim_wake_up(&h->sim, s);
    h_run(h, 10000);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK(zw_node_has_cc(n, 0, CC_SENSOR_MULTILEVEL));
    CHECK_EQ(s->wakeup_dest, 1);
    h_deinit(h);
}

/* A full node queue at an interview stage (here: commands queued during a re-interview) must not
 * stall the interview: it resumes once the queue has drained. */
TEST(ctrl_interview_resumes_after_full_queue)
{
    harness_t *h = setup();
    h->verbose = getenv("VERBOSE") != NULL;
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK_EQ(zw_ctrl_reinterview(&h->ctrl, 2), ZW_OK);
    int refused = 0;
    for (int i = 0; i < 20; i++) {
        refused += zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, i & 1, 0) != ZW_OK;
    }
    CHECK(refused > 0);
    CHECK_EQ(n->q_count, ZW_NODE_QUEUE_LEN - 1); /* the last slot stays free for a barrier */
    h_run(h, 30000);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK(zw_node_has_cc(n, 0, CC_SWITCH_BINARY));
    CHECK(h_has_text(h, "resuming stalled interview"));
    h_deinit(h);
}

/* While the engine queue is full, nodes waiting to send must not use up the send-slot ring on
 * every poll: once it wrapped, a queued request's completion was matched to the wrong node and
 * its real owner stayed "in flight" for good. */
TEST(ctrl_engine_full_does_not_strand_node)
{
    harness_t *h = setup();
    sim_add_switch(&h->sim, 2);
    sim_add_switch(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 10000);
    zw_ctrl_t *c = &h->ctrl;
    zw_node_t *a = zw_ctrl_node(c, 2), *b = zw_ctrl_node(c, 3);
    CHECK(a && b && a->info.state == ZW_NODE_READY && b->info.state == ZW_NODE_READY);
    h->sim.mute = true; /* stick stops answering: requests pile up */
    zw_request_t filler;
    zw_request_init(&filler, FUNC_GET_VERSION);
    CHECK_EQ(zw_engine_submit(&c->engine, &filler), ZW_OK);
    h_run(h, 1); /* filler now in progress */
    CHECK_EQ(zw_ctrl_set_value(c, 2, 0, CC_SWITCH_BINARY, 0, 1, 1), ZW_OK);
    CHECK(a->in_flight);
    while (c->engine.q_count < ZW_QUEUE_LEN) CHECK_EQ(zw_engine_submit(&c->engine, &filler), ZW_OK);
    CHECK_EQ(zw_ctrl_set_value(c, 3, 0, CC_SWITCH_BINARY, 0, 1, 1), ZW_OK);
    CHECK(!b->in_flight);
    for (int i = 0; i < 3 * ZW_SEND_SLOTS; i++) zw_ctrl_poll(c, h->now);
    h->sim.mute = false;
    h_run(h, 200000);
    CHECK(!a->in_flight);
    CHECK_EQ(a->q_count, 0);
    CHECK(!b->in_flight);
    CHECK_EQ(b->q_count, 0);
    h_deinit(h);
}
