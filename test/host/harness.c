#include "harness.h"
#include "zw_mqtt.h"
#include "zw_fullbackup.h"

#include <stdio.h>
#include <string.h>

static int port_write(void *ctx, const uint8_t *data, size_t len)
{
    harness_t *h = ctx;
    h->sim.now = h->now;
    sim_host_write(&h->sim, data, len);
    return 0;
}

static void on_event(void *ctx, const zw_event_t *ev)
{
    harness_t *h = ctx;
    if (h->hook) h->hook(h->hook_ctx, ev);
    if (h->verbose && ev->text) printf("    [%6u] %s\n", h->now, ev->text);
    if (h->n_events >= H_MAX_EVENTS) return;
    h_event_t *e = &h->events[h->n_events++];
    memset(e, 0, sizeof(*e));
    e->type = ev->type;
    e->node_id = ev->node_id;
    if (ev->text) snprintf(e->text, sizeof(e->text), "%s", ev->text);
    if (ev->value) {
        e->value = *ev->value;
        e->has_value = true;
    }
}

static void load_nodes(void *ctx, zw_ctrl_t *c, uint32_t home_id)
{
    harness_t *h = ctx;
    if (h->pending_full) {
        h->full_loaded = zw_fullbackup_load(c, h->pending_full, home_id);
        if (h->full_loaded >= 0) return;
    }
    if (h->store_home != home_id) return;
    for (int i = 0; i < h->n_store; i++) {
        zw_ctrl_restore_node(c, &h->store[i]);
        for (int k = 0; k < h->n_vstore; k++) {
            if (h->vstore_id[k] == h->store[i].id) zw_ctrl_restore_values(c, h->vstore_id[k], h->vstore[k], h->vstore_count[k]);
        }
        for (int k = 0; k < h->n_radio; k++)
            if (h->radio_id[k] == h->store[i].id) zw_ctrl_restore_radio(c, h->radio_id[k], &h->radio[k]);
    }
    zw_rules_load(c, h->rstore, (uint8_t)h->n_rstore); /* the firmware keeps rules in the registry */
}

static void save_rules(void *ctx, uint32_t home_id, const zw_rule_t *r, uint8_t count)
{
    harness_t *h = ctx;
    h->rule_saves++;
    memcpy(h->rstore, r, sizeof(*r) * count);
    h->n_rstore = count;
}

static void save_radio(void *ctx, uint32_t home_id, uint16_t id, const zw_radio_snap_t *r)
{
    harness_t *h = ctx;
    h->radio_saves++;
    int k = 0;
    while (k < h->n_radio && h->radio_id[k] != id) k++;
    if (k == h->n_radio) {
        if (k >= H_MAX_STORE) return;
        h->n_radio++;
    }
    h->radio_id[k] = id;
    h->radio[k] = *r;
}

static void save_values(void *ctx, uint32_t home_id, uint16_t id, const zw_value_t *v, uint8_t count)
{
    harness_t *h = ctx;
    h->value_saves++;
    int k = 0;
    while (k < h->n_vstore && h->vstore_id[k] != id) k++;
    if (k == h->n_vstore) {
        if (k >= H_MAX_STORE) return;
        h->n_vstore++;
    }
    h->vstore_id[k] = id;
    memcpy(h->vstore[k], v, sizeof(zw_value_t) * count);
    h->vstore_count[k] = count;
}

static void save_node(void *ctx, uint32_t home_id, const zw_node_info_t *info)
{
    harness_t *h = ctx;
    h->saves++;
    if (h->store_home != home_id) {
        h->store_home = home_id;
        h->n_store = 0;
    }
    for (int i = 0; i < h->n_store; i++) {
        if (h->store[i].id == info->id) {
            h->store[i] = *info;
            return;
        }
    }
    if (h->n_store < H_MAX_STORE) h->store[h->n_store++] = *info;
}

static void delete_node(void *ctx, uint32_t home_id, uint16_t id)
{
    harness_t *h = ctx;
    h->deletes++;
    for (int i = 0; i < h->n_store; i++) {
        if (h->store[i].id == id) {
            memmove(&h->store[i], &h->store[i + 1], sizeof(h->store[0]) * (size_t)(h->n_store - i - 1));
            h->n_store--;
            return;
        }
    }
}

static void node_deleting(void *ctx, const zw_ctrl_t *c, const zw_node_t *n)
{
    harness_t *h = ctx;
    h->deleting_calls++;
    h->deleting_id = n->info.id;
    h->deleting_topics = 0;
    char topic[128];
    for (int i = 0; i < n->value_count; i++) {
        if (zw_mqtt_discovery_topic(c, "homeassistant", n, &n->values[i], topic, sizeof(topic))) {
            h->deleting_topics++;
        }
    }
}

static void save_prov(void *ctx, const zw_prov_t *list, uint8_t count)
{
    harness_t *h = ctx;
    h->prov_saves++;
    h->prov_saved_count = count;
}

static void save_s2_keys(void *ctx, const uint8_t pnk[S2_KEY_COUNT][16], uint8_t mask)
{
    harness_t *h = ctx;
    h->key_saves++;
    h->key_saved_mask = mask;
}

static void recover(void *ctx, int level)
{
    harness_t *h = ctx;
    h->recovers++;
}

void h_init(harness_t *h)
{
    memset(h, 0, sizeof(*h));
    sim_init(&h->sim);
    h->now = 1000;
    h->sim.now = h->now;
    zw_port_t port = {.write = port_write, .ctx = h};
    zw_ctrl_hooks_t hooks = {
        .event = on_event,
        .load_nodes = load_nodes,
        .save_node = save_node,
        .delete_node = delete_node,
        .save_values = save_values,
        .save_radio = save_radio,
        .save_rules = save_rules,
        .recover = recover,
        .node_deleting = node_deleting,
        .save_prov = save_prov,
        .save_s2_keys = save_s2_keys,
        .ctx = h,
    };
    zw_ctrl_init(&h->ctrl, &port, &hooks);
}

void h_deinit(harness_t *h)
{
    zw_ctrl_deinit(&h->ctrl);
}

void h_start(harness_t *h)
{
    zw_ctrl_start(&h->ctrl, h->now);
}

void h_run(harness_t *h, uint32_t ms)
{
    uint32_t end = h->now + ms;
    while ((int32_t)(end - h->now) > 0) {
        h->sim.now = h->now;
        uint8_t buf[ZW_MAX_FRAME];
        size_t n;
        while ((n = sim_pop_due(&h->sim, buf, sizeof(buf))) > 0) {
            zw_ctrl_on_rx(&h->ctrl, buf, n, h->now);
        }
        zw_ctrl_poll(&h->ctrl, h->now);
        /* jump to the next interesting moment */
        uint32_t step = zw_ctrl_next_timeout(&h->ctrl, h->now);
        uint32_t sd = sim_next_due(&h->sim);
        if (sd != UINT32_MAX) {
            uint32_t d = (int32_t)(sd - h->now) > 0 ? sd - h->now : 0;
            if (d < step) step = d;
        }
        if (step == 0) step = 1;
        if (step > end - h->now) step = end - h->now;
        h->now += step;
    }
    h->sim.now = h->now;
}

bool h_start_ready(harness_t *h)
{
    h_start(h);
    for (int i = 0; i < 300 && h->ctrl.state != ZW_CTRL_READY; i++) h_run(h, 100);
    return h->ctrl.state == ZW_CTRL_READY;
}

int h_count_events(const harness_t *h, zw_event_type_t type, uint16_t node_id)
{
    int n = 0;
    for (int i = 0; i < h->n_events; i++) {
        if (h->events[i].type == type && (node_id == 0 || h->events[i].node_id == node_id)) n++;
    }
    return n;
}

bool h_has_text(const harness_t *h, const char *needle)
{
    for (int i = 0; i < h->n_events; i++) {
        if (strstr(h->events[i].text, needle)) return true;
    }
    return false;
}

void h_clear_events(harness_t *h) { h->n_events = 0; }

void h_s2_keys(harness_t *h)
{
    uint8_t seed[32], pnk[S2_KEY_COUNT][16];
    for (int i = 0; i < 32; i++) seed[i] = (uint8_t)(i * 13 + 7);
    for (int k = 0; k < S2_KEY_COUNT; k++)
        for (int i = 0; i < 16; i++) pnk[k][i] = (uint8_t)(0x10 * (k + 1) + i);
    zw_ctrl_s2_seed(&h->ctrl, seed);
    zw_ctrl_s2_set_keys(&h->ctrl, (const uint8_t(*)[16])pnk, 0x1F);
}
