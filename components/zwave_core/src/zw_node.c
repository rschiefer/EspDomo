/*
 * Per-node command queue.
 *
 * Each node has a FIFO of commands. One command per node is in flight at a time:
 * SendData -> (optional) wait for the expected report -> done -> next.
 * Sleeping nodes hold their queue until they wake up (Wake Up Notification or NIF);
 * when the queue drains while awake we send Wake Up No More Information.
 */
#include <string.h>
#include <time.h>

#include "zw_internal.h"

static inline bool time_reached(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

bool zw_node_is_sleeping(const zw_node_t *n)
{
    /* listening bit = 0x80 of capability; FLiRS (frequently listening) = security bits 0x60 */
    bool listening = n->info.capability & 0x80;
    bool flirs = n->info.security & 0x60;
    if (listening || flirs) return false;
    /* Before protocol info is known, treat as awake-capable (don't block the queue). */
    return n->info.capability != 0 || zw_node_has_cc(n, 0, CC_WAKE_UP);
}

bool zw_node_has_cc(const zw_node_t *n, uint8_t endpoint, uint8_t cc)
{
    if (endpoint == 0) {
        for (int i = 0; i < n->info.cc_count; i++) {
            if (n->info.ccs[i] == cc) return true;
        }
        return false;
    }
    if (endpoint > n->info.ep_count || endpoint > ZW_MAX_ENDPOINTS) return false;
    const zw_endpoint_t *ep = &n->info.ep[endpoint - 1];
    for (int i = 0; i < ep->cc_count; i++) {
        if (ep->ccs[i] == cc) return true;
    }
    return false;
}

uint8_t zw_node_cc_version(const zw_node_t *n, uint8_t cc)
{
    for (int i = 0; i < n->info.cc_count; i++) {
        if (n->info.ccs[i] == cc) return n->info.cc_versions[i] ? n->info.cc_versions[i] : 1;
    }
    for (int i = 0; i < n->info.ep_only_count && i < ZW_MAX_EP_ONLY_CCS; i++) {
        if (n->info.ep_only_ccs[i] == cc) return n->info.ep_only_versions[i] ? n->info.ep_only_versions[i] : 1;
    }
    return 0;
}

const zw_value_t *zw_node_value(const zw_node_t *n, uint8_t ep, uint8_t cc, uint8_t prop, uint8_t prop2)
{
    for (int i = 0; i < n->value_count; i++) {
        const zw_value_t *v = &n->values[i];
        if (v->endpoint == ep && v->cc == cc && v->prop == prop && v->prop2 == prop2) return v;
    }
    return NULL;
}

void node_apply_nif(zw_ctrl_t *c, zw_node_t *n, const uint8_t *nif, size_t len)
{
    if (len < 3) return;
    n->info.basic = nif[0];
    n->info.generic = nif[1];
    n->info.specific = nif[2];
    uint8_t ccs[ZW_MAX_CCS], vers[ZW_MAX_CCS];
    uint8_t count = 0;
    for (size_t i = 3; i < len && count < ZW_MAX_CCS; i++) {
        uint8_t cc = nif[i];
        if (cc == CC_MARK) break;              /* controlled CCs follow */
        if (cc >= 0xF1) { i++; continue; }      /* extended (2-byte) CC: not supported */
        bool dup = false;
        for (int k = 0; k < count; k++) dup |= ccs[k] == cc;
        if (dup) continue;
        ccs[count] = cc;
        vers[count] = zw_node_cc_version(n, cc);
        if (vers[count] == 1 && zw_node_has_cc(n, 0, cc)) {
            /* keep an explicitly discovered version 1 */
        }
        count++;
    }
    /* a securely included device lists only its plain CCs: keep the encrypted ones */
    for (uint8_t i = 0; i < n->info.sec_cc_count && count < ZW_MAX_CCS; i++) {
        uint8_t cc = n->info.sec_ccs[i];
        bool dup = false;
        for (int k = 0; k < count; k++) dup |= ccs[k] == cc;
        if (dup) continue;
        ccs[count] = cc;
        vers[count] = zw_node_cc_version(n, cc);
        count++;
    }
    memcpy(n->info.ccs, ccs, count);
    memcpy(n->info.cc_versions, vers, count);
    n->info.cc_count = count;
    (void)c;
}

void node_set_status(zw_ctrl_t *c, zw_node_t *n, zw_node_status_t st)
{
    if (n->status == st) return;
    n->status = st;
    ctrl_emit(c, ZW_EVT_NODE_UPDATED, n->info.id, NULL, "node %u is %s", n->info.id,
              zw_node_status_str(st));
}

void node_seen(zw_ctrl_t *c, zw_node_t *n)
{
    n->last_seen = zw_ctrl_uptime_s(c);
    n->failed_tx = 0;
    if (zw_node_is_sleeping(n)) {
        if (n->status == ZW_STATUS_DEAD || n->status == ZW_STATUS_UNKNOWN) {
            node_set_status(c, n, n->awake ? ZW_STATUS_AWAKE : ZW_STATUS_ASLEEP);
        }
    } else if (n->status != ZW_STATUS_ALIVE) {
        node_set_status(c, n, ZW_STATUS_ALIVE);
    }
}

void node_set_awake(zw_ctrl_t *c, zw_node_t *n, bool awake)
{
    n->awake = awake;
    if (zw_node_is_sleeping(n)) {
        node_set_status(c, n, awake ? ZW_STATUS_AWAKE : ZW_STATUS_ASLEEP);
    }
    if (awake) {
        /* Resume an interview that was waiting for this node to wake up. */
        if (n->info.state != ZW_NODE_READY && n->q_count == 0 && !n->in_flight) {
            interview_start(c, n, n->interview_stage);
        }
        node_kick(c, n);
    }
}

/* ------------------------------------------------------------------------- */

/* first in line: the commands behind it wait */
static void push_front(zw_node_t *n, const zw_cmd_t *cmd)
{
    if (n->q_count >= ZW_NODE_QUEUE_LEN) return;
    n->q_head = (uint8_t)((n->q_head + ZW_NODE_QUEUE_LEN - 1) % ZW_NODE_QUEUE_LEN);
    n->queue[n->q_head] = *cmd;
    n->q_count++;
}

#define SUP_SUCCESS 0xFF
#define SUP_WORKING 0x01
#define SUP_FAIL 0x02
#define SUP_NO_SUPPORT 0x00
#define SUP_NONE 0xFE

/* A supervised Set finished: done, refused, not understood, or unanswered */
static void supervised_done(zw_ctrl_t *c, zw_node_t *n, zw_cmd_t *cmd, zw_cmd_result_t res)
{
    uint8_t status = n->sup_status;
    n->sup_status = SUP_NONE;
    if (res == ZW_CMD_OK) {
        if (status == SUP_NO_SUPPORT) {
            /* it won't run commands sent this way: this one and the rest go plainly */
            n->sup_off = true;
            ctrl_log(c, n->info.id, "node %u: it doesn't confirm commands, sending them plainly", n->info.id);
            zw_cmd_t plain = *cmd;
            plain.len = cmd->data[3] <= cmd->len - 4 ? cmd->data[3] : (uint8_t)(cmd->len - 4);
            memmove(plain.data, cmd->data + 4, plain.len);
            plain.expect_cc = plain.expect_cmd = 0;
            plain.timeout_ms = 0;
            push_front(n, &plain);
        } else if (status == SUP_FAIL) {
            ctrl_log(c, n->info.id, "node %u: it couldn't carry out the command", n->info.id);
        }
        return;
    }
    if (cmd->tries == 0) {
        /* lost on the way (or its answer was): once more, as a new session */
        ctrl_log(c, n->info.id, "node %u: command not confirmed, sending it again", n->info.id);
        zw_cmd_t again = *cmd;
        again.tries = 1;
        n->sup_tx = (uint8_t)((n->sup_tx + 1) & 0x3F);
        again.data[2] = n->sup_tx;
        push_front(n, &again);
    } else {
        ctrl_log(c, n->info.id, "node %u: command still not confirmed", n->info.id);
    }
}

static void complete_head(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res)
{
    if (n->q_count == 0) return;
    zw_cmd_t cmd = n->queue[n->q_head];
    n->q_head = (uint8_t)((n->q_head + 1) % ZW_NODE_QUEUE_LEN);
    n->q_count--;
    n->in_flight = false;
    n->waiting_report = false;
    if (cmd.kind == ZW_CMD_KIND_SEND && cmd.expect_cc == CC_SUPERVISION && cmd.len >= 4 &&
        cmd.data[0] == CC_SUPERVISION && cmd.data[1] == SUPERVISION_GET && res != ZW_CMD_ABORTED)
        supervised_done(c, n, &cmd, res);
    if (cmd.done) cmd.done(c, n, res, cmd.arg);
}

static bool send_data_ok(const zw_frame_t *res) { return res->len >= 1 && res->payload[0] != 0; }

/* The most a SendData carries for a mesh node (the stick's frame limit). */
#define ZW_MAX_SEND_DATA 46

/* SendData payload: [node id, length, command, tx options, callback id]. With a key slot the
 * command (and its Multi Channel wrapper) goes inside an S2 frame. Returns the payload length,
 * or a negative zw_s2_err_t (S2_NEED_NONCE: get the node's nonce first). */
static int build_send_data_sec(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len,
                               zw_s2_slot_t slot, uint8_t *out)
{
    uint8_t plain[ZW_MAX_CMD_LEN + 4];
    size_t pl = 0;
    if (ep > 0) {
        plain[pl++] = CC_MULTI_CHANNEL;
        plain[pl++] = MC_CMD_ENCAP;
        plain[pl++] = 0x00; /* source endpoint */
        plain[pl++] = ep;
    }
    memcpy(&plain[pl], data, len);
    pl += len;
    size_t k = put_node_id(c, out, n->info.id);
    uint8_t *lenp = &out[k++];
    if (slot != S2_KEY_NONE) {
        int r = sec_wrap(c, n, slot, plain, pl, &out[k], ZW_MAX_SEND_DATA);
        if (r < 0) return r;
        k += (size_t)r;
        *lenp = (uint8_t)r;
    } else {
        memcpy(&out[k], plain, pl);
        k += pl;
        *lenp = (uint8_t)pl;
    }
    out[k++] = TX_OPTIONS_DEFAULT;
    out[k++] = 0; /* callback id (stamped by engine) */
    return (int)k;
}

static size_t build_send_data(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data,
                              uint8_t len, uint8_t *out)
{
    int k = build_send_data_sec(c, n, ep, data, len, S2_KEY_NONE, out);
    return k > 0 ? (size_t)k : 0;
}

/* The transmit report after [callback id, status, time x2] (sticks that give one):
 * [4] repeaters, [5] ACK RSSI, [6..9] repeaters' ACK RSSI, [10] ACK channel, [11] TX channel,
 * [12] route scheme, [13..16] repeater ids, [17] speed, [18] attempts, [19..20] failed link,
 * [21] TX power, [22] noise floor. RSSI 125..127 are codes, not readings. */
int64_t unix_now(void)
{
    time_t t = time(NULL);
    return t > 1600000000 ? (int64_t)t : 0; /* 0 until the clock is set */
}

#define RADIO_FIRST_SAVE_MS 60000u
#define RADIO_SAVE_EVERY_MS (6u * 3600u * 1000u)

/* new readings: persist them, soon the first time since start, then now and then */
void node_radio_changed(zw_ctrl_t *c, zw_node_t *n)
{
    n->radio_restored = false;
    if (!c->hooks.save_radio || n->radio_dirty) return;
    n->radio_dirty = true;
    n->radio_save_at = c->now + (n->radio_saved ? RADIO_SAVE_EVERY_MS : RADIO_FIRST_SAVE_MS);
}

void node_radio_snap(const zw_node_t *n, zw_radio_snap_t *r)
{
    memset(r, 0, sizeof(*r));
    r->version = ZW_RADIO_VERSION;
    if (n->rssi_valid) {
        r->flags |= ZW_RADIO_RSSI;
        r->rssi = n->rssi;
        r->rssi_min = n->rssi_min;
        r->rssi_max = n->rssi_max;
        r->rssi_avg4 = n->rssi_avg4;
    }
    if (n->ack_rssi_valid) r->flags |= ZW_RADIO_ACK, r->ack_rssi = n->ack_rssi;
    if (n->noise_valid) r->flags |= ZW_RADIO_NOISE, r->noise = n->noise;
    if (n->route_valid) {
        r->flags |= ZW_RADIO_ROUTE;
        r->route_hops = n->route_hops;
        memcpy(r->route, n->route, sizeof(r->route));
        r->route_speed = n->route_speed;
        r->route_attempts = n->route_attempts;
    }
    r->rx_at = n->rx_at;
    r->tx_at = n->tx_at;
}

void node_save_radio(zw_ctrl_t *c, zw_node_t *n)
{
    if (!n->radio_dirty) return;
    n->radio_dirty = false;
    n->radio_saved = true;
    if (!c->hooks.save_radio || !c->info.home_id) return;
    zw_radio_snap_t r;
    node_radio_snap(n, &r);
    c->hooks.save_radio(c->hooks.ctx, c->info.home_id, n->info.id, &r);
}

static void tx_report(zw_node_t *n, const uint8_t *p, size_t len)
{
    if (len < 19) return;
    n->tx_at = unix_now();
    n->route_valid = true;
    n->route_hops = p[4] > 4 ? 4 : p[4];
    for (int i = 0; i < 4; i++) n->route[i] = i < n->route_hops ? p[13 + i] : 0;
    n->route_speed = p[17] & 0x07;
    n->route_attempts = p[18];
    int a = (int8_t)p[5];
    n->ack_rssi_valid = a < 125;
    if (n->ack_rssi_valid) n->ack_rssi = (int8_t)a;
    if (len >= 23) {
        int nf = (int8_t)p[22];
        n->noise_valid = nf < 125;
        if (n->noise_valid) n->noise = (int8_t)nf;
    }
}

static void send_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_send_slot_t *slot = ctx;
    zw_ctrl_t *c = slot->c;
    zw_node_t *n = zw_ctrl_node(c, slot->node_id);
    if (!n || !n->in_flight || n->send_seq != slot->seq || n->waiting_report) return;
    if (st == ZW_ERR_ABORTED) return; /* node_abort_all handles the queue */

    uint8_t tx_status = (st == ZW_OK && cb && cb->len >= 2) ? cb->payload[1] : 0xFF;
    if (tx_status == TX_STATUS_OK) {
        n->tx_ok++;
        if (cb->len >= 4) n->last_tx_ms = (uint32_t)(cb->payload[2] << 8 | cb->payload[3]) * 10u;
        tx_report(n, cb->payload, cb->len);
        node_radio_changed(c, n);
    } else {
        n->tx_failed++;
    }
    if (tx_status == TX_STATUS_OK) {
        node_seen(c, n);
        zw_cmd_t *cmd = &n->queue[n->q_head];
        if (sec_tx_slot(c, n, cmd->sec, cmd->data, cmd->len) != S2_KEY_NONE) {
            /* it may answer with a Nonce Report if it couldn't decrypt: then it goes again once */
            memcpy(n->s2_last, cmd->data, cmd->len);
            n->s2_last_len = cmd->len;
            n->s2_last_ep = cmd->endpoint;
            n->s2_last_sec = cmd->sec;
            n->s2_last_at = c->now;
            n->s2_last_retried = false;
        }
        if (cmd->expect_cc) {
            n->waiting_report = true;
            n->report_deadline = c->now + (cmd->timeout_ms ? cmd->timeout_ms : ZW_REPORT_TIMEOUT_MS);
        } else {
            complete_head(c, n, ZW_CMD_OK);
            node_kick(c, n);
        }
        return;
    }

    if (zw_node_is_sleeping(n)) {
        /* It went back to sleep: keep the command for the next wake-up. */
        ctrl_log(c, n->info.id, "node %u: tx failed (%s/0x%02x), assuming asleep", n->info.id,
                 zw_status_str(st), tx_status);
        n->in_flight = false;
        node_set_awake(c, n, false);
        return;
    }
    n->failed_tx++;
    ctrl_log(c, n->info.id, "node %u: tx failed (%s, tx status 0x%02x)", n->info.id,
             zw_status_str(st), tx_status);
    if (n->failed_tx >= ZW_DEAD_AFTER_FAILURES) {
        node_set_status(c, n, ZW_STATUS_DEAD);
    }
    complete_head(c, n, ZW_CMD_TX_FAILED);
    node_kick(c, n);
}

static void nif_req_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_send_slot_t *slot = ctx;
    zw_ctrl_t *c = slot->c;
    zw_node_t *n = zw_ctrl_node(c, slot->node_id);
    if (!n || !n->in_flight || n->send_seq != slot->seq || st == ZW_ERR_ABORTED) return;
    if (n->waiting_report) return; /* NIF already arrived */
    if (st != ZW_OK) {
        complete_head(c, n, ZW_CMD_TX_FAILED);
        node_kick(c, n);
        return;
    }
    n->waiting_report = true;
    n->report_deadline = c->now + ZW_NIF_TIMEOUT_MS;
}

void interview_on_nif(zw_ctrl_t *c, zw_node_t *n, bool ok)
{
    if (n->q_count && n->in_flight && n->queue[n->q_head].kind == ZW_CMD_KIND_NIF) {
        complete_head(c, n, ok ? ZW_CMD_OK : ZW_CMD_TX_FAILED);
        node_kick(c, n);
    }
}

void node_check_report(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, uint8_t cc, uint8_t cmd)
{
    if (!n->q_count || !n->in_flight) return;
    zw_cmd_t *q = &n->queue[n->q_head];
    if (q->kind != ZW_CMD_KIND_SEND || !q->expect_cc) return;
    if (q->expect_cc != cc || q->expect_cmd != cmd || q->endpoint != ep) return;
    /* Report may race ahead of the SendData callback: accept it either way. */
    complete_head(c, n, ZW_CMD_OK);
    node_kick(c, n);
}

/* "No More Information" delivered: its transmit report is the one signal reading a sleeping node
 * gives when it has nothing to send. Only the readings are taken: status and retries stay as they are. */
static void nmi_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    (void)res;
    zw_send_slot_t *slot = ctx;
    zw_node_t *n = zw_ctrl_node(slot->c, slot->node_id);
    if (!n || st != ZW_OK || !cb || cb->len < 2 || cb->payload[1] != TX_STATUS_OK) return;
    tx_report(n, cb->payload, cb->len);
    node_radio_changed(slot->c, n);
}

static void send_nmi(zw_ctrl_t *c, zw_node_t *n)
{
    static const uint8_t nmi[] = {CC_WAKE_UP, WAKEUP_NO_MORE_INFO};
    zw_request_t req;
    zw_request_init(&req, FUNC_SEND_DATA);
    int k = build_send_data_sec(c, n, 0, nmi, sizeof(nmi), sec_tx_slot(c, n, ZW_CMD_SEC_AUTO, nmi, sizeof(nmi)), req.payload);
    if (k <= 0) k = (int)build_send_data(c, n, 0, nmi, sizeof(nmi), req.payload); /* no SPAN: plain */
    req.len = (uint8_t)k;
    req.cb_id_offset = (int16_t)(req.len - 1);
    req.expect_callback = true;
    req.callback_timeout_ms = SEND_DATA_CALLBACK_TIMEOUT_MS;
    req.done = nmi_done;
    if (ctrl_submit_slot(c, &req, n->info.id, 0, true) != ZW_OK)
        node_send_direct(c, n, 0, nmi, sizeof(nmi)); /* the queue is full: as before, no report */
    n->awake = false;
    node_set_status(c, n, ZW_STATUS_ASLEEP);
}

/* the Nonce Get went out: the Nonce Report ends the wait (node_s2_nonce), its absence the deadline */
static void nonce_get_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_send_slot_t *slot = ctx;
    zw_ctrl_t *c = slot->c;
    zw_node_t *n = zw_ctrl_node(c, slot->node_id);
    if (!n || !n->in_flight || !n->s2_nonce_wait || n->send_seq != slot->seq || st == ZW_ERR_ABORTED) return;
    uint8_t tx_status = (st == ZW_OK && cb && cb->len >= 2) ? cb->payload[1] : 0xFF;
    if (tx_status == TX_STATUS_OK) return;
    n->s2_nonce_wait = false;
    n->waiting_report = false;
    if (zw_node_is_sleeping(n)) {
        n->in_flight = false;
        node_set_awake(c, n, false);
        return;
    }
    n->tx_failed++;
    ctrl_log(c, n->info.id, "node %u: nonce request not delivered", n->info.id);
    complete_head(c, n, ZW_CMD_TX_FAILED);
    node_kick(c, n);
}

void node_s2_nonce(zw_ctrl_t *c, zw_node_t *n)
{
    if (n->s2_nonce_wait) {
        n->s2_nonce_wait = false;
        n->in_flight = false;
        n->waiting_report = false;
        node_kick(c, n);
        return;
    }
    /* unasked: it couldn't decrypt what we just sent. Once, send it again with a new SPAN. */
    if (n->s2_last_len && !n->s2_last_retried && (uint32_t)(c->now - n->s2_last_at) < 3000u) {
        n->s2_last_retried = true;
        ctrl_log(c, n->info.id, "node %u: it couldn't decrypt, sending again", n->info.id);
        node_send_direct_sec(c, n, n->s2_last_ep, n->s2_last, n->s2_last_len, n->s2_last_sec);
    }
}

void node_kick(zw_ctrl_t *c, zw_node_t *n)
{
    while (n->q_count && !n->in_flight) {
        zw_cmd_t *cmd = &n->queue[n->q_head];
        if (cmd->kind == ZW_CMD_KIND_BARRIER) {
            complete_head(c, n, ZW_CMD_OK);
            continue;
        }
        if (c->state != ZW_CTRL_READY || zw_ctrl_nvm_busy(c)) return;
        /* While a device is being added the stick must get our ADD_NODE_STOP promptly: a
         * SendData can hold the request engine for a minute. Commands wait in the queue. */
        if (c->incl_state == ZW_INCL_ADDING || c->incl_state == ZW_INCL_STOPPING) return;
        bool sleeping = zw_node_is_sleeping(n);
        if (sleeping && !n->awake) return;

        if (c->engine.q_count >= ZW_QUEUE_LEN) return; /* engine queue full: retry on next poll */

        zw_request_t req;
        n->send_seq++;
        if (cmd->kind == ZW_CMD_KIND_NIF) {
            zw_request_init(&req, FUNC_REQUEST_NODE_INFO);
            req.len = (uint8_t)put_node_id(c, req.payload, n->info.id);
            req.response_ok = send_data_ok;
            req.done = nif_req_done;
        } else {
            zw_request_init(&req, FUNC_SEND_DATA);
            zw_s2_slot_t slot = sec_tx_slot(c, n, cmd->sec, cmd->data, cmd->len);
            int k = build_send_data_sec(c, n, cmd->endpoint, cmd->data, cmd->len, slot, req.payload);
            if (k == S2_NEED_NONCE) {
                /* ask for its nonce; the command goes when the Nonce Report comes */
                uint8_t ng[4];
                size_t nl = sec_nonce_get(c, n, ng, sizeof(ng));
                k = build_send_data_sec(c, n, 0, ng, (uint8_t)nl, S2_KEY_NONE, req.payload);
                req.len = (uint8_t)k;
                req.cb_id_offset = (int16_t)(req.len - 1);
                req.expect_callback = true;
                req.callback_timeout_ms = SEND_DATA_CALLBACK_TIMEOUT_MS;
                req.response_ok = send_data_ok;
                req.done = nonce_get_done;
                if (ctrl_submit_slot(c, &req, n->info.id, n->send_seq, true) != ZW_OK) return;
                n->in_flight = true;
                n->waiting_report = true;
                n->s2_nonce_wait = true;
                n->report_deadline = c->now + ZW_REPORT_TIMEOUT_MS;
                continue;
            }
            if (k < 0) {
                ctrl_log(c, n->info.id, "node %u: can't encrypt the command (%s)", n->info.id,
                         k == S2_TOO_BIG ? "too long" : k == S2_NO_KEY ? "no key" : "error");
                complete_head(c, n, ZW_CMD_TX_FAILED);
                continue;
            }
            req.len = (uint8_t)k;
            req.cb_id_offset = (int16_t)(req.len - 1);
            req.expect_callback = true;
            req.callback_timeout_ms = SEND_DATA_CALLBACK_TIMEOUT_MS;
            req.response_ok = send_data_ok;
            req.done = send_done;
        }
        if (ctrl_submit_slot(c, &req, n->info.id, n->send_seq, true) != ZW_OK) return;
        n->in_flight = true;
        n->waiting_report = false;
    }

    if (n->q_count == 0 && !n->in_flight && n->awake && zw_node_is_sleeping(n) &&
        n->info.state == ZW_NODE_READY && c->state == ZW_CTRL_READY) {
        send_nmi(c, n);
    }
}

void node_values_changed(zw_ctrl_t *c, zw_node_t *n)
{
    if (!c->hooks.save_values || !zw_node_is_sleeping(n) || n->values_dirty) return;
    n->values_dirty = true;
    n->values_save_at = c->now + ZW_VALUES_SAVE_DELAY_MS;
}

void node_save_values(zw_ctrl_t *c, zw_node_t *n)
{
    if (!n->values_dirty) return;
    n->values_dirty = false;
    if (c->hooks.save_values) {
        c->hooks.save_values(c->hooks.ctx, c->info.home_id, n->info.id, n->values, n->value_count);
    }
}

void node_poll(zw_ctrl_t *c, zw_node_t *n)
{
    if (n->values_dirty && time_reached(c->now, n->values_save_at)) node_save_values(c, n);
    if (n->radio_dirty && time_reached(c->now, n->radio_save_at)) node_save_radio(c, n);
    if (n->waiting_report && time_reached(c->now, n->report_deadline)) {
        zw_cmd_t *cmd = &n->queue[n->q_head];
        if (n->s2_nonce_wait) {
            n->s2_nonce_wait = false;
            ctrl_log(c, n->info.id, "node %u: no nonce (Security 2) received", n->info.id);
            complete_head(c, n, ZW_CMD_TX_FAILED);
        } else if (cmd->kind == ZW_CMD_KIND_NIF) {
            ctrl_log(c, n->info.id, "node %u: no node info received", n->info.id);
            complete_head(c, n, ZW_CMD_TX_FAILED);
        } else {
            ctrl_log(c, n->info.id, "node %u: no report for %s cmd 0x%02x", n->info.id,
                     zw_cc_name(cmd->expect_cc), cmd->expect_cmd);
            complete_head(c, n, ZW_CMD_NO_REPORT);
        }
        node_kick(c, n);
    }
    /* An interview always has a command or barrier queued (protocol info aside, which is a
     * controller request): an empty queue means a stage could not enqueue (queue was full).
     * Resume it now that there is room. */
    if (n->info.state == ZW_NODE_INTERVIEWING && n->q_count == 0 && !n->in_flight &&
        n->interview_stage != IV_PROTOCOL_INFO && c->state == ZW_CTRL_READY) {
        ctrl_log(c, n->info.id, "node %u: resuming stalled interview", n->info.id);
        interview_start(c, n, n->interview_stage);
    }
}

uint32_t node_next_timeout(const zw_ctrl_t *c, const zw_node_t *n)
{
    uint32_t t = UINT32_MAX;
    if (n->waiting_report) {
        t = time_reached(c->now, n->report_deadline) ? 0 : n->report_deadline - c->now;
    }
    if (n->values_dirty) {
        uint32_t v = time_reached(c->now, n->values_save_at) ? 0 : n->values_save_at - c->now;
        if (v < t) t = v;
    }
    return t;
}

void node_abort_all(zw_ctrl_t *c, zw_node_t *n)
{
    while (n->q_count) {
        complete_head(c, n, ZW_CMD_ABORTED);
    }
    n->in_flight = false;
    n->waiting_report = false;
}

zw_status_t node_enqueue(zw_ctrl_t *c, zw_node_t *n, const zw_cmd_t *cmd)
{
    /* The last slot is kept for a barrier, so an interview stage can always be closed. */
    if (n->q_count >= ZW_NODE_QUEUE_LEN - (cmd->kind == ZW_CMD_KIND_BARRIER ? 0 : 1)) {
        ctrl_log(c, n->info.id, "node %u: command queue full", n->info.id);
        return ZW_ERR_QUEUE_FULL;
    }
    n->queue[(n->q_head + n->q_count) % ZW_NODE_QUEUE_LEN] = *cmd;
    n->q_count++;
    node_kick(c, n);
    return ZW_OK;
}

zw_status_t node_send(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len,
                      uint8_t expect_cc, uint8_t expect_cmd, zw_cmd_done_fn done, void *arg)
{
    return node_send_ex(c, n, ep, data, len, expect_cc, expect_cmd, done, arg, ZW_CMD_SEC_AUTO);
}

zw_status_t node_send_ex(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len,
                         uint8_t expect_cc, uint8_t expect_cmd, zw_cmd_done_fn done, void *arg, uint8_t sec)
{
    if (len > ZW_MAX_CMD_LEN || len == 0) return ZW_ERR_INVALID;
    zw_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = ZW_CMD_KIND_SEND;
    cmd.endpoint = ep;
    cmd.len = len;
    memcpy(cmd.data, data, len);
    cmd.expect_cc = expect_cc;
    cmd.expect_cmd = expect_cmd;
    cmd.done = done;
    cmd.arg = arg;
    cmd.sec = sec;
    return node_enqueue(c, n, &cmd);
}

zw_status_t node_send_supervised(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len)
{
    /* Supervision goes outside Multi Channel: S2 ( Supervision ( Multi Channel ( Set ) ) ) */
    uint8_t mc = ep ? 4 : 0;
    if (!len || 4u + mc + len > ZW_MAX_CMD_LEN) return node_send(c, n, ep, data, len, 0, 0, NULL, NULL);
    zw_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = ZW_CMD_KIND_SEND;
    cmd.endpoint = 0;
    n->sup_tx = (uint8_t)((n->sup_tx + 1) & 0x3F);
    uint8_t k = 0;
    cmd.data[k++] = CC_SUPERVISION;
    cmd.data[k++] = SUPERVISION_GET;
    cmd.data[k++] = n->sup_tx; /* no status updates: one answer */
    cmd.data[k++] = (uint8_t)(mc + len);
    if (ep) {
        cmd.data[k++] = CC_MULTI_CHANNEL;
        cmd.data[k++] = MC_CMD_ENCAP;
        cmd.data[k++] = 0x00;
        cmd.data[k++] = ep;
    }
    memcpy(&cmd.data[k], data, len);
    cmd.len = (uint8_t)(k + len);
    cmd.expect_cc = CC_SUPERVISION;
    cmd.expect_cmd = SUPERVISION_REPORT;
    cmd.timeout_ms = ZW_SUPERVISION_TIMEOUT_MS;
    cmd.sec = ZW_CMD_SEC_AUTO;
    return node_enqueue(c, n, &cmd);
}

zw_status_t node_barrier(zw_ctrl_t *c, zw_node_t *n, zw_cmd_done_fn done, void *arg)
{
    zw_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = ZW_CMD_KIND_BARRIER;
    cmd.done = done;
    cmd.arg = arg;
    return node_enqueue(c, n, &cmd);
}

zw_status_t node_send_direct(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len)
{
    return node_send_direct_sec(c, n, ep, data, len, ZW_CMD_SEC_AUTO);
}

/* Not queued (replies). Encrypted the same way queued commands are; if the SPAN isn't there
 * yet it goes through the queue instead, which asks for the nonce first. */
zw_status_t node_send_direct_sec(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len, uint8_t sec)
{
    zw_request_t req;
    zw_request_init(&req, FUNC_SEND_DATA);
    zw_s2_slot_t slot = sec_tx_slot(c, n, sec, data, len);
    int k = build_send_data_sec(c, n, ep, data, len, slot, req.payload);
    if (k == S2_NEED_NONCE) return node_send_ex(c, n, ep, data, len, 0, 0, NULL, NULL, sec);
    if (k < 0) return ZW_ERR_INVALID;
    req.len = (uint8_t)k;
    /* callback id 0: controller sends no callback */
    return zw_engine_submit(&c->engine, &req);
}

void node_on_command(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, size_t len)
{
    cc_handle(c, n, ep, data, len);
}
