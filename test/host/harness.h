/* Controller + simulated stick wired together on a virtual clock. */
#pragma once

#include "sim.h"
#include "zw_ctrl.h"

#define H_MAX_EVENTS 512
#define H_MAX_STORE 16

typedef struct {
    zw_event_type_t type;
    uint16_t node_id;
    char text[160];
    zw_value_t value;
    bool has_value;
} h_event_t;

typedef struct {
    zw_ctrl_t ctrl;
    sim_t sim;
    uint32_t now;
    h_event_t events[H_MAX_EVENTS];
    int n_events;
    /* fake persistent store */
    uint32_t store_home;
    zw_node_info_t store[H_MAX_STORE];
    int n_store;
    int saves, deletes, recovers;
    uint16_t vstore_id[H_MAX_STORE];
    zw_value_t vstore[H_MAX_STORE][ZW_MAX_VALUES];
    uint8_t vstore_count[H_MAX_STORE];
    int n_vstore, value_saves;
    uint16_t radio_id[H_MAX_STORE];
    zw_radio_snap_t radio[H_MAX_STORE];
    int n_radio, radio_saves;
    zw_rule_t rstore[ZW_MAX_RULES];
    int n_rstore, rule_saves;
    /* node_deleting hook: last node seen and how many of its values HA discovery exposed */
    int deleting_calls;
    uint16_t deleting_id;
    int deleting_topics;
    bool verbose;
    int prov_saves, prov_saved_count, key_saves;
    uint8_t key_saved_mask;
    /* a one-file backup being restored: load_nodes takes the records from it (as the firmware) */
    struct cJSON *pending_full;
    int full_loaded;
    /* optional extra listener for controller events (e.g. the hub entity bridge) */
    void (*hook)(void *ctx, const zw_event_t *ev);
    void *hook_ctx;
} harness_t;

void h_init(harness_t *h);
void h_deinit(harness_t *h);
void h_start(harness_t *h);
/* Advance virtual time by ms, delivering traffic both ways. */
void h_run(harness_t *h, uint32_t ms);
/* Run until controller ready (max 30 s). */
bool h_start_ready(harness_t *h);
int h_count_events(const harness_t *h, zw_event_type_t type, uint16_t node_id);
bool h_has_text(const harness_t *h, const char *needle);
void h_clear_events(harness_t *h);
/* Give the controller S2 keys (fixed test keys, all five slots) and seed it. */
void h_s2_keys(harness_t *h);
