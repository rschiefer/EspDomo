/* Security 2 and SmartStart on the controller, against simulated S2 devices. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "testing.h"
#include "zw_defs.h"
#include "zw_internal.h"

static harness_t H; /* big: keep off the stack */

static harness_t *setup_keys(bool keys)
{
    h_init(&H);
    if (keys) h_s2_keys(&H);
    return &H;
}

static void pin_text(const sim_node_t *s, char out[8]) { snprintf(out, 8, "%05u", sim_s2_pin(s)); }

/* add a device through Add device mode; returns its controller node */
static zw_node_t *add_device(harness_t *h, sim_node_t *s)
{
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 3000);
    return zw_ctrl_node(&h->ctrl, s->id);
}

TEST(sec_inclusion_with_pin)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH | S2_CLASS_UNAUTH);
    CHECK(h_start_ready(h));
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    CHECK_EQ(h->ctrl.boot.state, ZW_BOOT_PIN);
    CHECK(h_has_text(h, "enter the device's 5-digit PIN"));
    CHECK(h_has_text(h, "granting S2 Authenticated, S2 Unauthenticated"));
    char dsk[48], shown[48];
    zw_dsk_to_str(s->s2.pub, dsk);
    zw_ctrl_s2_prompt_dsk(&h->ctrl, shown);
    CHECK(strncmp(shown, "xxxxx-", 6) == 0);
    CHECK_STR(shown + 6, dsk + 6);
    CHECK_EQ(zw_ctrl_s2_pin(&h->ctrl, "12"), ZW_ERR_INVALID); /* not a PIN */
    char pin[8];
    pin_text(s, pin);
    CHECK_EQ(zw_ctrl_s2_pin(&h->ctrl, pin), ZW_OK);
    h_run(h, 8000);
    CHECK_EQ(h->ctrl.boot.state, ZW_BOOT_IDLE);
    CHECK_EQ(h->ctrl.boot.result, ZW_BOOT_RES_OK);
    CHECK_EQ(n->info.s2_granted, S2_CLASS_AUTH | S2_CLASS_UNAUTH);
    CHECK_EQ(s->s2.joined, S2_CLASS_AUTH | S2_CLASS_UNAUTH);
    CHECK(h_has_text(h, "securely included (S2 Authenticated, S2 Unauthenticated)"));
    CHECK(memcmp(n->info.dsk, s->s2.pub, 16) == 0);
    /* the interview ran encrypted: it learned the secure CCs */
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK(n->info.sec_flags & ZW_SEC_LIST);
    CHECK(zw_node_has_cc(n, 0, CC_SWITCH_BINARY));
    CHECK_EQ(s->s2.plain_ignored, 0);
    CHECK(s->s2.secure_rx > 3);
    /* control and reports, encrypted */
    CHECK_EQ(zw_ctrl_set_value(&h->ctrl, s->id, 0, CC_SWITCH_BINARY, 0, 1, 0), ZW_OK);
    h_run(h, 2000);
    CHECK_EQ(s->sw, 0xFF);
    sim_local_toggle(&h->sim, s);
    h_run(h, 1000);
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 0);
    CHECK_EQ(s->s2.plain_ignored, 0);
    CHECK_EQ(n->s2_rx_fail, 0u);
    /* stored with the record */
    bool stored = false;
    for (int i = 0; i < h->n_store; i++)
        if (h->store[i].id == s->id) stored = h->store[i].s2_granted == (S2_CLASS_AUTH | S2_CLASS_UNAUTH);
    CHECK(stored);
    h_deinit(h);
}

TEST(sec_inclusion_pin_given_first)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_ACCESS);
    CHECK(h_start_ready(h));
    char pin[8];
    pin_text(s, pin);
    CHECK_EQ(zw_ctrl_s2_preset(&h->ctrl, "abc"), ZW_ERR_INVALID);
    CHECK_EQ(zw_ctrl_s2_preset(&h->ctrl, pin), ZW_OK);
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    h_run(h, 8000);
    CHECK(!h_has_text(h, "enter the device's 5-digit PIN"));
    CHECK_EQ(n->info.s2_granted, S2_CLASS_ACCESS);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    zw_ctrl_set_value(&h->ctrl, s->id, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 2000);
    CHECK_EQ(s->sw, 0xFF);
    h_deinit(h);
}

TEST(sec_inclusion_whole_dsk_given_first)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    char dsk[48];
    zw_dsk_to_str(s->s2.pub, dsk);
    CHECK_EQ(zw_ctrl_s2_preset(&h->ctrl, dsk), ZW_OK);
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    h_run(h, 8000);
    CHECK_EQ(n->info.s2_granted, S2_CLASS_AUTH);
    h_deinit(h);
}

/* the code of another device: refused before any key is sent */
TEST(sec_inclusion_wrong_dsk_given_first)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    uint8_t other[16];
    memcpy(other, s->s2.pub, 16);
    other[9] ^= 1;
    char dsk[48];
    zw_dsk_to_str(other, dsk);
    CHECK_EQ(zw_ctrl_s2_preset(&h->ctrl, dsk), ZW_OK);
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    h_run(h, 8000);
    CHECK_EQ(h->ctrl.boot.result, ZW_BOOT_RES_FAILED);
    CHECK(h_has_text(h, "DSK differs"));
    CHECK_EQ(n->info.s2_granted, 0);
    CHECK_EQ(s->s2.held, 0);
    h_deinit(h);
}

TEST(sec_inclusion_unauthenticated_needs_no_pin)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_UNAUTH);
    CHECK(h_start_ready(h));
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    h_run(h, 8000);
    CHECK(!h_has_text(h, "PIN"));
    CHECK_EQ(n->info.s2_granted, S2_CLASS_UNAUTH);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    h_deinit(h);
}

/* a wrong PIN: the temporary keys differ, the device's echo can't be read */
TEST(sec_inclusion_wrong_pin)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    char pin[8];
    snprintf(pin, sizeof(pin), "%05u", (unsigned)(sim_s2_pin(s) ^ 1));
    CHECK_EQ(zw_ctrl_s2_pin(&h->ctrl, pin), ZW_OK);
    h_run(h, 8000);
    CHECK_EQ(h->ctrl.boot.result, ZW_BOOT_RES_FAILED);
    CHECK(h_has_text(h, "the PIN didn't match the device"));
    CHECK(h_has_text(h, "included WITHOUT security"));
    CHECK_EQ(n->info.s2_granted, 0);
    CHECK(n->info.sec_flags & ZW_SEC_FAILED);
    CHECK_EQ(s->s2.joined, 0);
    CHECK_EQ(s->s2.join, SIM_JOIN_IDLE); /* it got the KEX Fail */
    /* it still works, plain */
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    zw_ctrl_set_value(&h->ctrl, s->id, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 2000);
    CHECK_EQ(s->sw, 0xFF);
    h_deinit(h);
}

TEST(sec_inclusion_pin_timeout_and_cancel)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    CHECK_EQ(h->ctrl.boot.state, ZW_BOOT_PIN);
    h_run(h, 200000);
    CHECK_EQ(h->ctrl.boot.state, ZW_BOOT_PIN); /* 4 minutes */
    h_run(h, 45000);
    CHECK_EQ(h->ctrl.boot.state, ZW_BOOT_IDLE);
    CHECK(h_has_text(h, "no PIN was entered in time"));
    CHECK_EQ(n->info.s2_granted, 0);
    CHECK_EQ(zw_ctrl_s2_pin(&h->ctrl, "12345"), ZW_ERR_INVALID); /* too late */
    CHECK_EQ(zw_ctrl_s2_cancel(&h->ctrl), ZW_ERR_INVALID);
    h_deinit(h);

    h = setup_keys(true);
    s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    n = add_device(h, s);
    CHECK_EQ(h->ctrl.boot.state, ZW_BOOT_PIN);
    CHECK_EQ(zw_ctrl_s2_cancel(&h->ctrl), ZW_OK);
    h_run(h, 5000);
    CHECK(h_has_text(h, "cancelled"));
    CHECK_EQ(s->s2.join, SIM_JOIN_IDLE);
    CHECK(n && n->info.state == ZW_NODE_READY);
    h_deinit(h);
}

TEST(sec_inclusion_device_refuses)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    s->s2.kex_fail = KEX_FAIL_KEY;
    CHECK(h_start_ready(h));
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    h_run(h, 5000);
    CHECK(h_has_text(h, "the device stopped the key exchange: no common security level"));
    CHECK_EQ(n->info.s2_granted, 0);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    h_deinit(h);
}

TEST(sec_inclusion_device_goes_silent)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_UNAUTH);
    s->s2.silent_after_kex_set = true;
    CHECK(h_start_ready(h));
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    h_run(h, 15000);
    CHECK(h_has_text(h, "the device stopped answering during the key exchange"));
    CHECK_EQ(h->ctrl.boot.state, ZW_BOOT_IDLE);
    h_deinit(h);
}

/* S0-only or none we can give */
TEST(sec_inclusion_only_s0)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_S0);
    CHECK(h_start_ready(h));
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    h_run(h, 5000);
    CHECK(h_has_text(h, "it only supports S0 security"));
    CHECK_EQ(n->info.s2_granted, 0);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    h_deinit(h);
}

/* without keys (not set up) S2 devices join as before */
TEST(sec_no_keys_plain_inclusion)
{
    harness_t *h = setup_keys(false);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    zw_node_t *n = add_device(h, s);
    CHECK(n != NULL);
    if (!n) return;
    h_run(h, 5000);
    CHECK_EQ(s->s2.join, SIM_JOIN_IDLE);
    CHECK(!h_has_text(h, "key exchange"));
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    h_deinit(h);
}

static zw_node_t *secure_switch(harness_t *h, sim_node_t **out)
{
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_UNAUTH);
    *out = s;
    CHECK(h_start_ready(h));
    zw_node_t *n = add_device(h, s);
    h_run(h, 8000);
    CHECK(n && n->info.s2_granted == S2_CLASS_UNAUTH && n->info.state == ZW_NODE_READY);
    return n;
}

/* the device forgot the SPAN (power cut): it answers with a nonce, the hub sends again */
TEST(sec_device_lost_span)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s;
    zw_node_t *n = secure_switch(h, &s);
    if (!n) return;
    memset(s->s2.st.peers, 0, sizeof(s->s2.st.peers));
    int fails = s->s2.decrypt_fail;
    zw_ctrl_set_value(&h->ctrl, s->id, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 3000);
    CHECK(s->s2.decrypt_fail > fails);
    CHECK_EQ(s->sw, 0xFF);
    h_deinit(h);
}

/* the hub forgot it (restart): its report can't be read, the hub asks, it sends again */
TEST(sec_hub_lost_span)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s;
    zw_node_t *n = secure_switch(h, &s);
    if (!n) return;
    memset(h->ctrl.s2.peers, 0, sizeof(h->ctrl.s2.peers));
    sim_local_toggle(&h->sim, s);
    h_run(h, 2000);
    CHECK_EQ(n->s2_rx_fail, 1u);
    CHECK_EQ(s->s2.resends, 1);
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 1);
    h_deinit(h);
}

/* a plain report from a secure device for a secure CC is not believed */
TEST(sec_plain_report_ignored)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s;
    zw_node_t *n = secure_switch(h, &s);
    if (!n) return;
    uint8_t joined = s->s2.joined;
    s->s2.joined = 0; /* make the sim send plain */
    s->sw = 0;
    sim_local_toggle(&h->sim, s);
    s->s2.joined = joined;
    h_run(h, 1000);
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(!v || v->value == 0);
    h_deinit(h);
}

/* an interview again keeps what it was granted */
TEST(sec_reinterview_keeps_keys)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s;
    zw_node_t *n = secure_switch(h, &s);
    if (!n) return;
    CHECK_EQ(zw_ctrl_reinterview(&h->ctrl, s->id), ZW_OK);
    h_run(h, 10000);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK_EQ(n->info.s2_granted, S2_CLASS_UNAUTH);
    CHECK(n->info.sec_flags & ZW_SEC_LIST);
    CHECK_EQ(s->s2.plain_ignored, 0);
    zw_ctrl_set_value(&h->ctrl, s->id, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 2000);
    CHECK_EQ(s->sw, 0xFF);
    h_deinit(h);
}

/* its record lost what it holds: the interview finds out by asking under each key */
TEST(sec_lost_keys_found_by_asking)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s;
    zw_node_t *n = secure_switch(h, &s);
    if (!n) return;
    n->info.s2_granted = 0;
    n->info.sec_flags = 0;
    n->info.sec_cc_count = 0;
    CHECK_EQ(zw_ctrl_reinterview(&h->ctrl, s->id), ZW_OK);
    h_run(h, 60000);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK_EQ(n->info.s2_granted, S2_CLASS_UNAUTH);
    CHECK(h_has_text(h, "answers under its S2 Unauthenticated key"));
    zw_ctrl_set_value(&h->ctrl, s->id, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 2000);
    CHECK_EQ(s->sw, 0xFF);
    h_deinit(h);
}

/* an S2-capable device that was added without security: asked once, then left plain */
TEST(sec_probe_finds_plain_device)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    sim_s2_enable(&h->sim, s, S2_CLASS_UNAUTH); /* never bootstrapped: holds no keys */
    CHECK(h_start_ready(h));
    h_run(h, 8000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 2);
    CHECK(n != NULL);
    if (!n) return;
    CHECK_EQ(zw_ctrl_reinterview(&h->ctrl, 2), ZW_OK);
    h_run(h, 60000);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK_EQ(n->info.s2_granted, 0);
    CHECK(n->info.sec_flags & ZW_SEC_KNOWN);
    CHECK(h_has_text(h, "answers under none of our keys"));
    zw_ctrl_set_value(&h->ctrl, 2, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 2000);
    CHECK_EQ(s->sw, 0xFF);
    h_deinit(h);
}

/* ---- SmartStart ---- */

static zw_prov_t entry_for(const sim_node_t *s, uint8_t classes, uint8_t protocol)
{
    zw_prov_t e;
    memset(&e, 0, sizeof(e));
    memcpy(e.dsk, s->s2.pub, 16);
    e.classes = classes;
    e.protocol = protocol;
    e.active = 1;
    snprintf(e.name, sizeof(e.name), "Porch switch");
    return e;
}

TEST(smartstart_mesh)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH | S2_CLASS_UNAUTH);
    s->s2.smart_start = true;
    sim_node_t *stranger = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, stranger, S2_CLASS_UNAUTH);
    CHECK(h_start_ready(h));
    CHECK(!h->sim.smart_listen); /* nothing listed */
    zw_prov_t e = entry_for(s, S2_CLASS_AUTH | S2_CLASS_UNAUTH, 0);
    CHECK_EQ(zw_ctrl_prov_add(&h->ctrl, &e), ZW_OK);
    CHECK_EQ(h->prov_saves, 1);
    h_run(h, 500);
    CHECK(h->sim.smart_listen);
    /* a device not on the list is not added */
    CHECK(sim_smart_start_request(&h->sim, stranger));
    h_run(h, 2000);
    CHECK_EQ(h->sim.smart_adds, 0);
    CHECK(!stranger->in_network);
    CHECK(sim_smart_start_request(&h->sim, s));
    h_run(h, 12000);
    CHECK_EQ(h->sim.smart_adds, 1);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, s->id);
    CHECK(n != NULL);
    if (!n) return;
    CHECK(h_has_text(h, "SmartStart: Porch switch asked to join"));
    CHECK(!h_has_text(h, "enter the device's 5-digit PIN"));
    CHECK_EQ(n->info.s2_granted, S2_CLASS_AUTH | S2_CLASS_UNAUTH);
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK_EQ(h->ctrl.prov[0].node_id, s->id);
    CHECK(h->prov_saves >= 2);
    CHECK(!h->sim.smart_listen); /* everything listed is in */
    zw_ctrl_set_value(&h->ctrl, s->id, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 2000);
    CHECK_EQ(s->sw, 0xFF);
    /* removing the device frees its entry: listening again */
    CHECK_EQ(zw_ctrl_prov_remove(&h->ctrl, e.dsk), ZW_OK);
    CHECK_EQ(h->ctrl.prov_count, 0);
    CHECK_EQ(zw_ctrl_prov_remove(&h->ctrl, e.dsk), ZW_ERR_INVALID);
    h_deinit(h);
}

/* the entry limits what it gets */
TEST(smartstart_entry_limits_classes)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_UNAUTH | S2_CLASS_ACCESS);
    CHECK(h_start_ready(h));
    zw_prov_t e = entry_for(s, S2_CLASS_UNAUTH, 0);
    zw_ctrl_prov_add(&h->ctrl, &e);
    h_run(h, 500);
    sim_smart_start_request(&h->sim, s);
    h_run(h, 12000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, s->id);
    CHECK(n && n->info.s2_granted == S2_CLASS_UNAUTH);
    h_deinit(h);
}

TEST(smartstart_long_range)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH | S2_CLASS_UNAUTH);
    s->s2.smart_start = true;
    s->s2.lr = true;
    CHECK(h_start_ready(h));
    /* Long Range has no Unauthenticated key: the entry keeps only what LR can do */
    zw_prov_t e = entry_for(s, S2_CLASS_AUTH | S2_CLASS_UNAUTH, 1);
    zw_ctrl_prov_add(&h->ctrl, &e);
    CHECK_EQ(h->ctrl.prov[0].classes, S2_CLASS_AUTH);
    h_run(h, 500);
    CHECK(sim_smart_start_request(&h->sim, s));
    h_run(h, 12000);
    CHECK(s->id >= 256);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, s->id);
    CHECK(n != NULL);
    if (!n) return;
    CHECK(h_has_text(h, "over Long Range"));
    CHECK_EQ(n->info.s2_granted, S2_CLASS_AUTH);
    CHECK_EQ(s->s2.joined, S2_CLASS_AUTH);
    CHECK(zw_s2_has_key(&s->s2.st, S2_KEY_LR_AUTH));
    CHECK(!zw_s2_has_key(&s->s2.st, S2_KEY_AUTH));
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    zw_ctrl_set_value(&h->ctrl, s->id, 0, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 2000);
    CHECK_EQ(s->sw, 0xFF);
    sim_local_toggle(&h->sim, s);
    h_run(h, 1000);
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 0);
    h_deinit(h);
}

/* Like a real Long Range plug: two outlets, nothing taken plain, and each outlet's
 * switch listed only in its secure list */
TEST(smartstart_long_range_two_outlets)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_power_strip(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    s->s2.smart_start = true;
    s->s2.lr = true;
    s->s2.strict = true;
    CHECK(h_start_ready(h));
    zw_prov_t e = entry_for(s, S2_CLASS_AUTH, 1);
    zw_ctrl_prov_add(&h->ctrl, &e);
    h_run(h, 500);
    CHECK(sim_smart_start_request(&h->sim, s));
    h_run(h, 20000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, s->id);
    CHECK(n != NULL);
    if (!n) return;
    CHECK_EQ(n->info.state, ZW_NODE_READY);
    CHECK_EQ(s->s2.plain_ignored, 0);           /* nothing went plain */
    CHECK(n->info.zwplus_version > 0);          /* Z-Wave Plus Info went encrypted */
    CHECK(strcmp(n->info.name, "Porch switch") == 0); /* named as listed */
    CHECK_EQ(n->info.ep_count, 2);
    CHECK(zw_node_has_cc(n, 1, CC_SWITCH_BINARY)); /* from the endpoint's secure list */
    CHECK(zw_node_has_cc(n, 2, CC_SWITCH_BINARY));
    CHECK(zw_node_value(n, 1, CC_SWITCH_BINARY, 0, 0) != NULL);
    CHECK(zw_node_value(n, 2, CC_SWITCH_BINARY, 0, 0) != NULL);
    zw_ctrl_set_value(&h->ctrl, s->id, 2, CC_SWITCH_BINARY, 0, 1, 0);
    h_run(h, 2000);
    CHECK_EQ(s->ep[1].sw, 0xFF);
    CHECK_EQ(s->ep[0].sw, 0x00);
    /* a plain report in its name is not believed */
    uint8_t joined = s->s2.joined;
    s->s2.joined = 0; /* make the sim send plain */
    const uint8_t fake[] = {CC_SWITCH_BINARY, CMD_REPORT, 0xFF};
    sim_send_report(&h->sim, s, 1, fake, sizeof(fake));
    s->s2.joined = joined;
    h_run(h, 500);
    const zw_value_t *v = zw_node_value(n, 1, CC_SWITCH_BINARY, 0, 0);
    CHECK(v && v->value == 0);
    h_deinit(h);
}

/* a mesh entry doesn't match the same device asking over Long Range */
TEST(smartstart_protocol_must_match)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    s->s2.lr = true;
    CHECK(h_start_ready(h));
    zw_prov_t e = entry_for(s, S2_CLASS_AUTH, 0);
    zw_ctrl_prov_add(&h->ctrl, &e);
    h_run(h, 500);
    sim_smart_start_request(&h->sim, s);
    h_run(h, 3000);
    CHECK_EQ(h->sim.smart_adds, 0);
    h_deinit(h);
}

/* an inactive entry is ignored; and manual Add device pauses listening */
TEST(smartstart_inactive_and_manual_add)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    zw_prov_t e = entry_for(s, S2_CLASS_AUTH, 0);
    e.active = 0;
    zw_ctrl_prov_add(&h->ctrl, &e);
    h_run(h, 500);
    CHECK(!h->sim.smart_listen);
    e.active = 1;
    zw_ctrl_prov_add(&h->ctrl, &e);
    CHECK_EQ(h->ctrl.prov_count, 1); /* same DSK: updated */
    h_run(h, 500);
    CHECK(h->sim.smart_listen);
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    h_run(h, 500);
    CHECK(!h->sim.smart_listen);
    zw_ctrl_stop_inclusion(&h->ctrl);
    h_run(h, 2000);
    CHECK(h->sim.smart_listen); /* back */
    h_deinit(h);
}

/* ---- web API ---- */

#include "cJSON.h"
#include "zw_api.h"

static zw_api_t API;

static cJSON *call(harness_t *h, const char *method, const char *path, const char *body, int *status)
{
    char *out = NULL;
    *status = zw_api_handle(&h->ctrl, &API, method, path, body, &out);
    cJSON *j = cJSON_Parse(out);
    free(out);
    return j;
}

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : "";
}

/* a Z-Wave QR code for a sim device (version 1 = SmartStart) */
static void make_qr(const sim_node_t *s, uint8_t classes, uint8_t protocols, int version, char *out, size_t size)
{
    char body[200];
    int k = snprintf(body, sizeof(body), "%03u", classes);
    for (int g = 0; g < 8; g++) k += snprintf(body + k, sizeof(body) - (size_t)k, "%05u", (unsigned)(s->s2.pub[2 * g] << 8 | s->s2.pub[2 * g + 1]));
    k += snprintf(body + k, sizeof(body) - (size_t)k, "0220%05u%05u%05u%05u", 0x027Au, 0x0003u, 0x0042u, 0x0102u);
    if (protocols) snprintf(body + k, sizeof(body) - (size_t)k, "0802%02u", protocols);
    uint8_t h[20];
    zw_sha1((const uint8_t *)body, strlen(body), h);
    snprintf(out, size, "90%02d%05u%s", version, (unsigned)(h[0] << 8 | h[1]), body);
}

TEST(sec_api_pin_flow)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    int st;
    cJSON *j = call(h, "POST", "/api/inclusion/start", "{\"code\":\"nonsense\"}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    j = call(h, "POST", "/api/inclusion/pin", "{\"pin\":\"12345\"}", &st);
    CHECK_EQ(st, 409);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/inclusion/start", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 3000);
    j = call(h, "GET", "/api/status", NULL, &st);
    cJSON *sec = cJSON_GetObjectItem(cJSON_GetObjectItem(j, "controller"), "security");
    CHECK_STR(jstr(sec, "bootstrap"), "pin");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(sec, "keys")));
    CHECK(strncmp(jstr(sec, "dsk_hint"), "xxxxx-", 6) == 0);
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(sec, "granting")), 1);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/inclusion/pin", "{\"pin\":\"1234\"}", &st);
    CHECK_EQ(st, 400);
    cJSON_Delete(j);
    char body[64];
    snprintf(body, sizeof(body), "{\"pin\":\"%05u\"}", sim_s2_pin(s));
    j = call(h, "POST", "/api/inclusion/pin", body, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 8000);
    j = call(h, "GET", "/api/status", NULL, &st);
    sec = cJSON_GetObjectItem(cJSON_GetObjectItem(j, "controller"), "security");
    CHECK_STR(jstr(sec, "bootstrap"), "idle");
    cJSON *last = cJSON_GetObjectItem(sec, "last");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(last, "ok")));
    cJSON_Delete(j);
    char path[32];
    snprintf(path, sizeof(path), "/api/nodes/%u", s->id);
    j = call(h, "GET", path, NULL, &st);
    sec = cJSON_GetObjectItem(j, "security");
    CHECK_STR(jstr(sec, "level"), "S2 Authenticated");
    char dsk[48];
    zw_dsk_to_str(s->s2.pub, dsk);
    CHECK_STR(jstr(sec, "dsk"), dsk);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(sec, "secure_command_classes")) > 0);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/inclusion/security/cancel", NULL, &st);
    CHECK_EQ(st, 409);
    cJSON_Delete(j);
    h_deinit(h);
}

TEST(sec_api_code_at_start)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    char qr[200], body[256];
    make_qr(s, S2_CLASS_AUTH, 0, 0, qr, sizeof(qr)); /* version 0: S2 only, for Add device */
    snprintf(body, sizeof(body), "{\"code\":\"%s\"}", qr);
    int st;
    cJSON *j = call(h, "POST", "/api/inclusion/start", body, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 10000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, s->id);
    CHECK(n && n->info.s2_granted == S2_CLASS_AUTH);
    CHECK(!h_has_text(h, "enter the device's 5-digit PIN"));
    h_deinit(h);
}

TEST(sec_api_smartstart_list)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH | S2_CLASS_UNAUTH);
    CHECK(h_start_ready(h));
    h->ctrl.info.rf_region = RF_REGION_US_LR;
    char qr[200], body[300];
    int st;
    /* an S2-only code belongs in Add device */
    make_qr(s, S2_CLASS_AUTH, 0, 0, qr, sizeof(qr));
    snprintf(body, sizeof(body), "{\"code\":\"%s\"}", qr);
    cJSON *j = call(h, "POST", "/api/smartstart", body, &st);
    CHECK_EQ(st, 400);
    CHECK(strstr(jstr(j, "error"), "Add device") != NULL);
    cJSON_Delete(j);
    /* a wrong digit */
    make_qr(s, S2_CLASS_AUTH | S2_CLASS_UNAUTH, 3, 1, qr, sizeof(qr));
    qr[20] = qr[20] == '1' ? '2' : '1';
    snprintf(body, sizeof(body), "{\"code\":\"%s\"}", qr);
    j = call(h, "POST", "/api/smartstart", body, &st);
    CHECK_EQ(st, 400);
    CHECK(strstr(jstr(j, "error"), "checksum") != NULL);
    cJSON_Delete(j);
    /* supports Long Range: listed for Long Range, which keeps only Authenticated */
    make_qr(s, S2_CLASS_AUTH | S2_CLASS_UNAUTH, 3, 1, qr, sizeof(qr));
    snprintf(body, sizeof(body), "{\"code\":\"%s\",\"name\":\"Garage sensor\"}", qr);
    j = call(h, "POST", "/api/smartstart", body, &st);
    CHECK_EQ(st, 200);
    CHECK_STR(jstr(j, "protocol"), "long_range");
    CHECK_STR(jstr(j, "manufacturer_id"), "0x027a");
    {   /* the reply shows the entry as stored */
        cJSON *cl = cJSON_GetObjectItem(j, "classes");
        CHECK(cJSON_IsArray(cl) && cJSON_GetArraySize(cl) == 1);
    }
    cJSON_Delete(j);
    CHECK_EQ(h->ctrl.prov[0].classes, S2_CLASS_AUTH);
    /* the same device again, for the mesh: replaces the entry */
    snprintf(body, sizeof(body), "{\"code\":\"%s\",\"name\":\"Garage sensor\",\"protocol\":\"mesh\"}", qr);
    j = call(h, "POST", "/api/smartstart", body, &st);
    CHECK_EQ(st, 200);
    CHECK_STR(jstr(j, "protocol"), "mesh");
    cJSON_Delete(j);
    CHECK_EQ(h->ctrl.prov_count, 1);
    j = call(h, "GET", "/api/smartstart", NULL, &st);
    CHECK_EQ(st, 200);
    cJSON *list = cJSON_GetObjectItem(j, "devices");
    CHECK_EQ(cJSON_GetArraySize(list), 1);
    cJSON *e = cJSON_GetArrayItem(list, 0);
    CHECK_STR(jstr(e, "name"), "Garage sensor");
    char dsk[48];
    zw_dsk_to_str(s->s2.pub, dsk);
    CHECK_STR(jstr(e, "dsk"), dsk);
    cJSON_Delete(j);
    h_run(h, 500);
    CHECK(h->sim.smart_listen);
    snprintf(body, sizeof(body), "{\"dsk\":\"%s\",\"active\":false}", dsk);
    j = call(h, "POST", "/api/smartstart/active", body, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    h_run(h, 500);
    CHECK(!h->sim.smart_listen);
    snprintf(body, sizeof(body), "{\"dsk\":\"%s\"}", dsk);
    j = call(h, "POST", "/api/smartstart/remove", body, &st);
    CHECK_EQ(st, 200);
    cJSON_Delete(j);
    j = call(h, "POST", "/api/smartstart/remove", body, &st);
    CHECK_EQ(st, 404);
    cJSON_Delete(j);
    /* a DSK typed in */
    snprintf(body, sizeof(body), "{\"code\":\"%s\"}", dsk);
    j = call(h, "POST", "/api/smartstart", body, &st);
    CHECK_EQ(st, 200);
    CHECK_STR(jstr(j, "protocol"), "mesh");
    cJSON_Delete(j);
    /* ... and for Long Range */
    snprintf(body, sizeof(body), "{\"code\":\"%s\",\"protocol\":\"long_range\"}", dsk);
    j = call(h, "POST", "/api/smartstart", body, &st);
    CHECK_EQ(st, 200);
    CHECK_STR(jstr(j, "protocol"), "long_range");
    cJSON_Delete(j);
    CHECK_EQ(h->ctrl.prov[0].protocol, 1);
    CHECK_EQ(h->ctrl.prov[0].classes, S2_CLASS_AUTH | S2_CLASS_ACCESS); /* Long Range: no Unauthenticated */
    h_deinit(h);
}

/* no new Add device while the last one waits for its PIN */
TEST(sec_no_new_add_during_bootstrap)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    CHECK(h_start_ready(h));
    add_device(h, s);
    CHECK_EQ(h->ctrl.boot.state, ZW_BOOT_PIN);
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_ERR_INVALID);
    CHECK_EQ(zw_ctrl_start_exclusion(&h->ctrl), ZW_ERR_INVALID);
    int st;
    cJSON *j = call(h, "POST", "/api/inclusion/start", NULL, &st);
    CHECK_EQ(st, 409);
    CHECK(strstr(jstr(j, "error"), "still setting up security") != NULL);
    cJSON_Delete(j);
    zw_ctrl_s2_cancel(&h->ctrl);
    h_run(h, 3000);
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    h_deinit(h);
}

/* a frame "from" a device under a lower key it also holds is refused: every Unauthenticated
 * device knows that key */
TEST(sec_only_the_highest_key_is_believed)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH | S2_CLASS_UNAUTH);
    CHECK(h_start_ready(h));
    char pin[8];
    pin_text(s, pin);
    zw_ctrl_s2_preset(&h->ctrl, pin);
    zw_node_t *n = add_device(h, s);
    h_run(h, 8000);
    CHECK(n && n->info.s2_granted == (S2_CLASS_AUTH | S2_CLASS_UNAUTH) && n->info.state == ZW_NODE_READY);
    if (!n) return;
    /* the sim now sends under its Unauthenticated key */
    uint8_t joined = s->s2.joined;
    s->s2.joined = S2_CLASS_UNAUTH;
    memset(s->s2.st.peers, 0, sizeof(s->s2.st.peers)); /* a fresh SPAN, as an attacker would make */
    s->sw = 0;
    sim_local_toggle(&h->sim, s);
    h_run(h, 2000);
    const zw_value_t *v = zw_node_value(n, 0, CC_SWITCH_BINARY, 0, 0);
    CHECK(!v || v->value == 0);
    CHECK(n->s2_rx_fail >= 1);
    s->s2.joined = joined;
    h_deinit(h);
}

/* a SmartStart QR code typed in Add device: put on the SmartStart list, joins by itself over LR */
TEST(sec_api_smartstart_code_in_add_device)
{
    harness_t *h = setup_keys(true);
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    sim_s2_enable(&h->sim, s, S2_CLASS_AUTH);
    s->s2.lr = true;
    CHECK(h_start_ready(h));
    h->ctrl.info.rf_region = RF_REGION_US_LR;
    char qr[200], body[300];
    make_qr(s, S2_CLASS_AUTH, 3, 1, qr, sizeof(qr));
    snprintf(body, sizeof(body), "{\"code\":\"%s\"}", qr);
    int st;
    cJSON *j = call(h, "POST", "/api/inclusion/start", body, &st);
    CHECK_EQ(st, 200);
    CHECK_STR(jstr(j, "protocol"), "long_range");
    cJSON_Delete(j);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE); /* no classic add */
    h_run(h, 500);
    CHECK(sim_smart_start_request(&h->sim, s));
    h_run(h, 12000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, s->id);
    CHECK(s->id >= 256 && n && n->info.s2_granted == S2_CLASS_AUTH);
    h_deinit(h);
}
