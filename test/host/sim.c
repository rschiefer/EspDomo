#include "sim.h"

#include <stdio.h>
#include <string.h>

#include "testing.h"
#include "zw_defs.h"

/* Real ZST39 responses (test/fixtures/zst39_startup_queries.json). */
static const char *CAPS_HEX =
    "01 3c 02 7a 00 04 06 10 f6 87 3e 88 cf 2b c0 5f e3 d7 fd e0 97 0f 00 80 00 80 86 80 ba 0d 00 "
    "70 00 00 ee 7f c0 00 00 00";
static const char *SETUP_SUPPORTED_HEX = "01 ff 9f 80 37 80 00 00 00 80 00 00 00 00 00 00 00 80 00";

void sim_init(sim_t *s)
{
    memset(s, 0, sizeof(*s));
    zw_parser_init(&s->parser);
    s->home_id = 0x1A2B3C4D;
    s->node_id_type = 1;
    s->region = RF_REGION_US;
    s->next_node_id = 2;
    s->next_lr_id = 256;
    s->nvm_size = sizeof(s->nvm);
    for (size_t i = 0; i < sizeof(s->nvm); i++) s->nvm[i] = (uint8_t)(i * 7 + 3);
}

static void push_raw(sim_t *s, const uint8_t *d, size_t len, uint32_t delay)
{
    if (s->n_out >= SIM_MAX_OUT) return;
    /* time-ordered insert, stable for equal times */
    uint32_t at = s->now + delay;
    int pos = s->n_out;
    while (pos > 0 && (int32_t)(s->out[pos - 1].at - at) > 0) pos--;
    memmove(&s->out[pos + 1], &s->out[pos], sizeof(s->out[0]) * (size_t)(s->n_out - pos));
    s->n_out++;
    sim_out_t *o = &s->out[pos];
    o->at = at;
    o->len = (uint16_t)len;
    memcpy(o->data, d, len);
}

static void push_frame(sim_t *s, uint8_t type, uint8_t func, const uint8_t *pl, size_t len,
                       uint32_t delay)
{
    uint8_t buf[ZW_MAX_FRAME];
    size_t n = zw_frame_encode(type, func, pl, len, buf, sizeof(buf));
    push_raw(s, buf, n, delay);
}

size_t sim_pop_due(sim_t *s, uint8_t *buf, size_t cap)
{
    if (s->n_out == 0 || (int32_t)(s->now - s->out[0].at) < 0) return 0;
    size_t n = s->out[0].len < cap ? s->out[0].len : cap;
    memcpy(buf, s->out[0].data, n);
    memmove(&s->out[0], &s->out[1], sizeof(s->out[0]) * (size_t)(s->n_out - 1));
    s->n_out--;
    return n;
}

uint32_t sim_next_due(const sim_t *s)
{
    return s->n_out ? s->out[0].at : UINT32_MAX;
}

static size_t put_id(sim_t *s, uint8_t *b, uint16_t id)
{
    if (s->node_id_type == 2) {
        b[0] = (uint8_t)(id >> 8);
        b[1] = (uint8_t)id;
        return 2;
    }
    b[0] = (uint8_t)id;
    return 1;
}

static size_t get_id(sim_t *s, const uint8_t *b, uint16_t *id)
{
    if (s->node_id_type == 2) {
        *id = (uint16_t)(b[0] << 8 | b[1]);
        return 2;
    }
    *id = b[0];
    return 1;
}

sim_node_t *sim_node(sim_t *s, uint16_t id)
{
    for (int i = 0; i < s->n_nodes; i++) {
        if (s->nodes[i].in_network && s->nodes[i].id == id) return &s->nodes[i];
    }
    return NULL;
}

static uint8_t cc_version(const sim_node_t *n, uint8_t cc)
{
    for (int i = 0; i < n->n_ccs; i++) {
        if (n->ccs[i] == cc) return n->versions[i];
    }
    /* CCs only endpoints have: the device still reports their (node-wide) version */
    for (int e = 0; e < n->ep_count; e++) {
        for (int i = 0; i < n->ep[e].n_ccs; i++) {
            if (n->ep[e].ccs[i] == cc) return 3;
        }
    }
    return 0;
}

static sim_node_t *new_node(sim_t *s, uint16_t id)
{
    sim_node_t *n = &s->nodes[s->n_nodes++];
    memset(n, 0, sizeof(*n));
    n->id = id;
    n->in_network = id != 0;
    n->listening = true;
    n->basic = 0x04;
    n->manuf = 0x027A;
    if (id >= s->next_node_id) s->next_node_id = (uint16_t)(id + 1);
    return n;
}

static void add_cc(sim_node_t *n, uint8_t cc, uint8_t ver)
{
    n->ccs[n->n_ccs] = cc;
    n->versions[n->n_ccs] = ver;
    n->n_ccs++;
}

sim_node_t *sim_add_switch(sim_t *s, uint16_t id)
{
    sim_node_t *n = new_node(s, id);
    n->generic = 0x10;
    n->specific = 0x01;
    n->ptype = 0x0003;
    n->pid = 0x0087;
    add_cc(n, CC_ZWAVEPLUS_INFO, 2);
    add_cc(n, CC_SWITCH_BINARY, 2);
    add_cc(n, CC_ASSOCIATION, 2);
    add_cc(n, CC_MANUFACTURER_SPECIFIC, 2);
    add_cc(n, CC_VERSION, 3);
    add_cc(n, CC_SUPERVISION, 1);
    add_cc(n, CC_CONFIGURATION, 4);
    add_cc(n, CC_BASIC, 2);
    return n;
}

sim_node_t *sim_add_dimmer(sim_t *s, uint16_t id)
{
    sim_node_t *n = new_node(s, id);
    n->generic = 0x11;
    n->specific = 0x01;
    n->ptype = 0x0004;
    n->pid = 0x0088;
    add_cc(n, CC_ZWAVEPLUS_INFO, 2);
    add_cc(n, CC_SWITCH_MULTILEVEL, 4);
    add_cc(n, CC_ASSOCIATION, 2);
    add_cc(n, CC_MANUFACTURER_SPECIFIC, 2);
    add_cc(n, CC_VERSION, 3);
    add_cc(n, CC_CENTRAL_SCENE, 3);
    return n;
}

sim_node_t *sim_add_sensor(sim_t *s, uint16_t id)
{
    sim_node_t *n = new_node(s, id);
    n->listening = false;
    n->generic = 0x07;
    n->specific = 0x01;
    n->ptype = 0x0201;
    n->pid = 0x000B;
    n->temp_x10 = 215;
    n->humidity = 40;
    n->battery = 87;
    n->wakeup_iv = 43200;
    add_cc(n, CC_ZWAVEPLUS_INFO, 2);
    add_cc(n, CC_SENSOR_MULTILEVEL, 11);
    add_cc(n, CC_NOTIFICATION, 8);
    add_cc(n, CC_BATTERY, 1);
    add_cc(n, CC_WAKE_UP, 2);
    add_cc(n, CC_ASSOCIATION, 2);
    add_cc(n, CC_MANUFACTURER_SPECIFIC, 2);
    add_cc(n, CC_VERSION, 3);
    return n;
}

sim_node_t *sim_add_power_strip(sim_t *s, uint16_t id)
{
    sim_node_t *n = new_node(s, id);
    n->generic = 0x10;
    n->specific = 0x01;
    n->ptype = 0x0005;
    n->pid = 0x0099;
    add_cc(n, CC_ZWAVEPLUS_INFO, 2);
    add_cc(n, CC_SWITCH_BINARY, 1);
    add_cc(n, CC_MULTI_CHANNEL, 4);
    add_cc(n, CC_SUPERVISION, 1);
    add_cc(n, CC_MULTI_CHANNEL_ASSOCIATION, 3);
    add_cc(n, CC_ASSOCIATION, 2);
    add_cc(n, CC_METER, 3);
    add_cc(n, CC_MANUFACTURER_SPECIFIC, 2);
    add_cc(n, CC_VERSION, 3);
    n->ep_count = 2;
    for (int i = 0; i < 2; i++) {
        n->ep[i].generic = 0x10;
        n->ep[i].specific = 0x01;
        n->ep[i].ccs[0] = CC_SWITCH_BINARY;
        n->ep[i].ccs[1] = CC_METER;
        n->ep[i].n_ccs = 2;
    }
    return n;
}

sim_node_t *sim_add_thermostat(sim_t *s, uint16_t id)
{
    sim_node_t *n = new_node(s, id);
    n->generic = 0x08;
    n->specific = 0x06;
    n->ptype = 0x0006;
    n->pid = 0x0100;
    n->tmode = 1;
    n->tmode_mask = 0x0F;      /* off, heat, cool, auto: no fan-only mode */
    n->fan_mask = 0x03;        /* auto, on */
    n->setpoint_x10[1] = 680; /* 68.0 F */
    n->setpoint_x10[2] = 760;
    n->setpoint_scale = 1;
    add_cc(n, CC_ZWAVEPLUS_INFO, 2);
    add_cc(n, CC_THERMOSTAT_MODE, 3);
    add_cc(n, CC_THERMOSTAT_SETPOINT, 3);
    add_cc(n, CC_THERMOSTAT_OP_STATE, 1);
    add_cc(n, CC_THERMOSTAT_FAN_MODE, 1);
    add_cc(n, CC_THERMOSTAT_FAN_STATE, 1);
    add_cc(n, CC_SENSOR_MULTILEVEL, 5);
    add_cc(n, CC_MANUFACTURER_SPECIFIC, 2);
    add_cc(n, CC_VERSION, 3);
    add_cc(n, CC_ASSOCIATION, 2);
    n->temp_x10 = 700;
    return n;
}

sim_node_t *sim_add_bulb(sim_t *s, uint16_t id)
{
    sim_node_t *n = new_node(s, id);
    n->generic = 0x11;
    n->specific = 0x01;
    n->ptype = 0x0007;
    n->pid = 0x0200;
    add_cc(n, CC_ZWAVEPLUS_INFO, 2);
    add_cc(n, CC_SWITCH_MULTILEVEL, 4);
    add_cc(n, CC_COLOR_SWITCH, 3);
    add_cc(n, CC_INDICATOR, 3);
    add_cc(n, CC_ASSOCIATION_GRP_INFO, 3);
    add_cc(n, CC_MANUFACTURER_SPECIFIC, 2);
    add_cc(n, CC_VERSION, 3);
    add_cc(n, CC_ASSOCIATION, 2);
    n->color[0] = 255;
    return n;
}

/* CCs a securely included device still takes without encryption */
static bool plain_ok(uint8_t cc)
{
    return cc == CC_SECURITY_2 || cc == 0x5E /* Z-Wave Plus Info */ || cc == 0x55 /* Transport Service */;
}

/* ...and what it actually answers when it comes plain */
static bool plain_rx_ok(const sim_node_t *n, uint8_t cc)
{
    if (n->s2.strict) return cc == CC_SECURITY_2 || cc == 0x55;
    return plain_ok(cc);
}

static size_t build_nif(const sim_node_t *n, uint8_t *b)
{
    b[0] = n->basic;
    b[1] = n->generic;
    b[2] = n->specific;
    size_t k = 3;
    for (int i = 0; i < n->n_ccs; i++)
        if (!n->s2.joined || plain_ok(n->ccs[i])) b[k++] = n->ccs[i];
    return k;
}

static void s2_send(sim_t *s, sim_node_t *n, zw_s2_slot_t slot, const uint8_t *plain, uint8_t len, uint32_t delay);

/* Put a frame from node to host on the wire (ApplicationCommandHandler or bridge variant). */
static void deliver_raw(sim_t *s, sim_node_t *n, const uint8_t *full, uint8_t fl, uint32_t delay)
{
    uint8_t pl[128];
    size_t k = 0;
    pl[k++] = 0x00; /* rx status */
    if (s->use_bridge_cmd) {
        k += put_id(s, pl + k, 1); /* destination: controller */
    }
    k += put_id(s, pl + k, n->id);
    pl[k++] = fl;
    memcpy(pl + k, full, fl);
    k += fl;
    if (s->use_bridge_cmd) pl[k++] = 0x00; /* multicast mask len */
    pl[k++] = 0xC4;                        /* rssi */
    push_frame(s, ZW_TYPE_REQ, s->use_bridge_cmd ? FUNC_BRIDGE_APPLICATION_CMD : FUNC_APPLICATION_COMMAND,
               pl, k, delay);
}

/* A command from node to host: Multi Channel wrapped for an endpoint, then encrypted when the
 * device is securely included (except the few CCs it keeps plain). */
static void deliver(sim_t *s, sim_node_t *n, uint8_t ep, const uint8_t *cmd, uint8_t len, uint32_t delay)
{
    uint8_t full[64];
    uint8_t fl = 0;
    if (ep > 0) {
        full[0] = CC_MULTI_CHANNEL;
        full[1] = MC_CMD_ENCAP;
        full[2] = ep;
        full[3] = 0;
        fl = 4;
    }
    memcpy(full + fl, cmd, len);
    fl = (uint8_t)(fl + len);
    if (n->s2.joined && !plain_ok(full[0])) {
        s2_send(s, n, zw_s2_highest_slot(n->id, n->s2.joined), full, fl, delay);
        return;
    }
    deliver_raw(s, n, full, fl, delay);
}

/* ---- Security 2, device side ---- */

static void s2_sync(sim_t *s, sim_node_t *n) { zw_s2_set_network(&n->s2.st, s->home_id, n->id); }

static void s2_send(sim_t *s, sim_node_t *n, zw_s2_slot_t slot, const uint8_t *plain, uint8_t len, uint32_t delay)
{
    sim_s2_t *x = &n->s2;
    uint8_t out[96];
    s2_sync(s, n);
    int r = x->n_pend ? S2_NEED_NONCE : zw_s2_encap(&x->st, 1, slot, plain, len, out, sizeof(out));
    memcpy(x->last, plain, len);
    x->last_len = len;
    x->last_slot = (uint8_t)slot;
    x->last_resent = false;
    if (r > 0) {
        deliver_raw(s, n, out, (uint8_t)r, delay);
        return;
    }
    if (r != S2_NEED_NONCE || x->n_pend >= 4) return;
    memcpy(x->pend[x->n_pend], plain, len);
    x->pend_len[x->n_pend] = len;
    x->pend_slot[x->n_pend] = (uint8_t)slot;
    if (x->n_pend++ == 0) {
        size_t k = zw_s2_nonce_get(&x->st, 1, out, sizeof(out));
        x->nonce_gets++;
        deliver_raw(s, n, out, (uint8_t)k, delay);
    }
}

static void s2_flush(sim_t *s, sim_node_t *n, uint32_t delay)
{
    sim_s2_t *x = &n->s2;
    int cnt = x->n_pend;
    x->n_pend = 0;
    for (int i = 0; i < cnt; i++) {
        uint8_t out[96];
        int r = zw_s2_encap(&x->st, 1, (zw_s2_slot_t)x->pend_slot[i], x->pend[i], x->pend_len[i], out, sizeof(out));
        if (r > 0) deliver_raw(s, n, out, (uint8_t)r, delay + (uint32_t)i * 5);
    }
    if (!cnt && x->last_len && !x->last_resent) {
        /* the host lost the SPAN: what it couldn't read goes again, once */
        uint8_t out[96];
        x->last_resent = true;
        int r = zw_s2_encap(&x->st, 1, (zw_s2_slot_t)x->last_slot, x->last, x->last_len, out, sizeof(out));
        if (r > 0) {
            x->resends++;
            deliver_raw(s, n, out, (uint8_t)r, delay);
        }
    }
}

static void s2_next_key(sim_t *s, sim_node_t *n, uint32_t delay)
{
    sim_s2_t *x = &n->s2;
    if (x->keys_left) {
        uint8_t k = (uint8_t)(x->keys_left & -x->keys_left); /* lowest first */
        const uint8_t get[] = {CC_SECURITY_2, S2_NET_KEY_GET, k};
        s2_send(s, n, S2_KEY_TEMP, get, sizeof(get), delay);
        return;
    }
    const uint8_t end[] = {CC_SECURITY_2, S2_TRANSFER_END, 0x01};
    s2_send(s, n, S2_KEY_TEMP, end, sizeof(end), delay);
    x->joined = x->held;
    x->join = SIM_JOIN_DONE;
}

static void node_handle(sim_t *s, sim_node_t *n, uint8_t ep, const uint8_t *d, uint8_t len, uint32_t delay);

/* S2 commands that came encrypted */
static void s2_secure_s2(sim_t *s, sim_node_t *n, const uint8_t *d, size_t len, zw_s2_slot_t used, uint32_t delay)
{
    sim_s2_t *x = &n->s2;
    uint8_t cmd = d[1];
    if (cmd == S2_KEX_REPORT && x->join == SIM_JOIN_ECHO && used == S2_KEY_TEMP && len >= 6) {
        x->last_echo_keys = d[5];
        if (!(d[2] & 0x01) || d[5] != x->request) {
            const uint8_t f[] = {CC_SECURITY_2, S2_KEX_FAIL, KEX_FAIL_AUTH};
            s2_send(s, n, S2_KEY_TEMP, f, sizeof(f), delay);
            x->join = SIM_JOIN_IDLE;
            return;
        }
        x->keys_left = x->granted;
        x->held = 0;
        x->join = SIM_JOIN_KEYS;
        s2_next_key(s, n, delay);
        return;
    }
    if (cmd == S2_NET_KEY_REPORT && x->join == SIM_JOIN_KEYS && used == S2_KEY_TEMP && len >= 19) {
        uint8_t k = d[2];
        zw_s2_slot_t sl = zw_s2_slot_for(n->id, k);
        if (sl == S2_KEY_NONE) return;
        zw_s2_set_key(&x->st, sl, d + 3);
        x->keys_left &= (uint8_t)~k;
        x->held |= k;
        zw_s2_reset_span(&x->st, 1);
        const uint8_t v[] = {CC_SECURITY_2, S2_NET_KEY_VERIFY};
        s2_send(s, n, sl, v, sizeof(v), delay);
        return;
    }
    if (cmd == S2_TRANSFER_END && x->join == SIM_JOIN_KEYS && used == S2_KEY_TEMP && len >= 3) {
        if (d[2] & 0x02) s2_next_key(s, n, delay);
        return;
    }
    if (cmd == S2_CMDS_SUPPORTED_GET && x->joined && used != S2_KEY_TEMP) {
        uint8_t r[48] = {CC_SECURITY_2, S2_CMDS_SUPPORTED_REPORT};
        uint8_t k = 2;
        for (int i = 0; i < n->n_ccs && k < sizeof(r); i++)
            if (!plain_ok(n->ccs[i])) r[k++] = n->ccs[i];
        s2_send(s, n, used, r, k, delay);
        return;
    }
}

static void s2_handle(sim_t *s, sim_node_t *n, const uint8_t *d, uint8_t len, uint32_t delay)
{
    sim_s2_t *x = &n->s2;
    if (!x->on || len < 2) return;
    s2_sync(s, n);
    uint8_t b[96];
    switch (d[1]) {
    case S2_NONCE_GET: {
        size_t k = zw_s2_nonce_report(&x->st, 1, b, sizeof(b));
        if (k) deliver_raw(s, n, b, (uint8_t)k, delay);
        break;
    }
    case S2_NONCE_REPORT:
        if (zw_s2_on_nonce_report(&x->st, 1, d, len)) s2_flush(s, n, delay);
        break;
    case S2_MSG_ENCAP: {
        zw_s2_slot_t cands[S2_KEY_COUNT + 1];
        int nc = 0;
        if (x->st.temp_peer == 1 && x->join != SIM_JOIN_IDLE && x->join != SIM_JOIN_DONE) cands[nc++] = S2_KEY_TEMP;
        for (int sl = S2_KEY_LR_ACCESS; sl >= 0; sl--)
            if (zw_s2_has_key(&x->st, (zw_s2_slot_t)sl)) cands[nc++] = (zw_s2_slot_t)sl;
        if (x->join == SIM_JOIN_DONE && x->st.temp_peer == 1) cands[nc++] = S2_KEY_TEMP; /* its last bootstrap frames */
        uint8_t plain[64];
        size_t pl = 0;
        zw_s2_slot_t used = S2_KEY_NONE;
        int r = nc ? zw_s2_decap(&x->st, 1, d, len, cands, nc, plain, sizeof(plain), &pl, &used) : S2_NO_SPAN;
        if (r == S2_OK) {
            x->secure_rx++;
            if (pl >= 2 && plain[0] == CC_SECURITY_2) {
                s2_secure_s2(s, n, plain, pl, used, delay);
            } else if (pl >= 1 && used != S2_KEY_TEMP) {
                x->rx_secure = true;
                node_handle(s, n, 0, plain, (uint8_t)pl, delay);
                x->rx_secure = false;
            }
        } else if (r == S2_NO_SPAN || r == S2_AUTH_FAILED) {
            x->decrypt_fail++;
            size_t k = zw_s2_nonce_report(&x->st, 1, b, sizeof(b));
            if (k) deliver_raw(s, n, b, (uint8_t)k, delay);
        }
        break;
    }
    case S2_KEX_GET:
        if (x->joined) break;
        b[0] = CC_SECURITY_2; b[1] = S2_KEX_REPORT; b[2] = 0x00; b[3] = 0x02; b[4] = 0x01; b[5] = x->request;
        deliver_raw(s, n, b, 6, delay);
        break;
    case S2_KEX_SET:
        if (x->joined || len < 6) break;
        if (x->kex_fail) {
            b[0] = CC_SECURITY_2; b[1] = S2_KEX_FAIL; b[2] = x->kex_fail;
            deliver_raw(s, n, b, 3, delay);
            break;
        }
        if (x->silent_after_kex_set) {
            n->unreachable = true;
            break;
        }
        x->granted = d[5];
        b[0] = CC_SECURITY_2; b[1] = S2_PUBKEY_REPORT; b[2] = 0x00;
        memcpy(b + 3, x->pub, 32);
        if (x->granted & (S2_CLASS_AUTH | S2_CLASS_ACCESS)) b[3] = b[4] = 0; /* the user types these (PIN) */
        deliver_raw(s, n, b, 35, delay);
        x->join = SIM_JOIN_PUB;
        break;
    case S2_PUBKEY_REPORT: {
        if (x->join != SIM_JOIN_PUB || len < 35) break;
        uint8_t secret[32];
        zw_x25519(secret, x->priv, d + 3);
        zw_s2_set_temp(&x->st, 1, secret, d + 3, x->pub);
        x->join = SIM_JOIN_ECHO;
        const uint8_t echo[] = {CC_SECURITY_2, S2_KEX_SET, 0x01, 0x02, 0x01, x->granted};
        s2_send(s, n, S2_KEY_TEMP, echo, sizeof(echo), delay + 100);
        break;
    }
    case S2_KEX_FAIL:
        x->join = SIM_JOIN_IDLE;
        zw_s2_clear_temp(&x->st);
        break;
    default:
        break;
    }
}

void sim_s2_enable(sim_t *s, sim_node_t *n, uint8_t classes)
{
    sim_s2_t *x = &n->s2;
    x->on = true;
    x->request = classes;
    uint8_t seed[32];
    for (int i = 0; i < 32; i++) seed[i] = (uint8_t)(0xA5 ^ (i * 29) ^ (int)(n - s->nodes) * 71);
    memcpy(x->priv, seed, 32);
    zw_x25519_base(x->pub, x->priv);
    seed[0] ^= 0x5A;
    zw_s2_init(&x->st, seed);
    bool have = false;
    for (int i = 0; i < n->n_ccs; i++)
        if (n->ccs[i] == CC_SECURITY_2) have = true;
    if (!have) add_cc(n, CC_SECURITY_2, 1);
}

void sim_s2_dsk(const sim_node_t *n, uint8_t dsk[16]) { memcpy(dsk, n->s2.pub, 16); }
uint16_t sim_s2_pin(const sim_node_t *n) { return (uint16_t)(n->s2.pub[0] << 8 | n->s2.pub[1]); }

bool sim_smart_start_request(sim_t *s, sim_node_t *n)
{
    if (!s->smart_listen || n->in_network) return false;
    uint8_t pl[64];
    size_t k = 0;
    pl[k++] = n->s2.lr ? UPDATE_SMART_START_LR_HOME_ID : UPDATE_SMART_START_HOME_ID;
    k += put_id(s, pl + k, 0);
    pl[k++] = 0; /* rx status */
    zw_dsk_nwi_home_id(n->s2.pub, pl + k);
    k += 4;
    size_t nl = build_nif(n, pl + k + 1);
    pl[k] = (uint8_t)nl;
    k += 1 + nl;
    push_frame(s, ZW_TYPE_REQ, FUNC_APPLICATION_UPDATE, pl, k, 10);
    return true;
}

void sim_send_report(sim_t *s, sim_node_t *n, uint8_t ep, const uint8_t *cmd, uint8_t len)
{
    deliver(s, n, ep, cmd, len, 5);
}

void sim_send_supervised(sim_t *s, sim_node_t *n, const uint8_t *cmd, uint8_t len, uint8_t session)
{
    uint8_t b[64] = {CC_SUPERVISION, SUPERVISION_GET, session, len};
    memcpy(b + 4, cmd, len);
    deliver(s, n, 0, b, (uint8_t)(len + 4), 5);
}

/* Node processes a command; replies are delivered after `delay`. */
static void node_handle(sim_t *s, sim_node_t *n, uint8_t ep, const uint8_t *d, uint8_t len, uint32_t delay)
{
    n->rx_count++;
    if (len <= sizeof(n->last_cmd)) {
        memcpy(n->last_cmd, d, len);
        n->last_len = len;
    }
    if (len < 1) return;
    if (d[0] == CC_SECURITY_2 && ep >= 1 && ep <= n->ep_count) {
        /* an endpoint's secure CC list: only asked encrypted */
        if (n->s2.joined && n->s2.rx_secure && len >= 2 && d[1] == S2_CMDS_SUPPORTED_GET) {
            const sim_ep_t *x = &n->ep[ep - 1];
            uint8_t r[24] = {CC_SECURITY_2, S2_CMDS_SUPPORTED_REPORT};
            uint8_t k = 2;
            for (int i = 0; i < x->n_ccs; i++)
                if (!plain_ok(x->ccs[i])) r[k++] = x->ccs[i];
            deliver(s, n, ep, r, k, delay);
        }
        return;
    }
    if (d[0] == CC_SECURITY_2) {
        s2_handle(s, n, d, len, delay);
        return;
    }
    if (n->s2.joined && !n->s2.rx_secure && !plain_rx_ok(n, d[0])) {
        n->s2.plain_ignored++;
        return;
    }
    uint8_t cc = d[0], cmd = len > 1 ? d[1] : 0;
    uint8_t r[48];
    uint8_t rl = 0;
    sim_ep_t *e = (ep >= 1 && ep <= n->ep_count) ? &n->ep[ep - 1] : NULL;

    switch (cc) {
    case CC_MULTI_CHANNEL:
        if (cmd == MC_CMD_ENCAP && len >= 4) {
            node_handle(s, n, d[3], d + 4, (uint8_t)(len - 4), delay);
            n->rx_count--;
            return;
        }
        if (cmd == MC_EP_GET) {
            r[0] = CC_MULTI_CHANNEL; r[1] = MC_EP_REPORT; r[2] = 0x40; r[3] = n->ep_count; r[4] = 0;
            rl = 5;
        } else if (cmd == MC_CAP_GET && len >= 3 && d[2] >= 1 && d[2] <= n->ep_count) {
            sim_ep_t *x = &n->ep[d[2] - 1];
            r[0] = CC_MULTI_CHANNEL; r[1] = MC_CAP_REPORT; r[2] = d[2]; r[3] = x->generic; r[4] = x->specific;
            rl = 5;
            if (n->s2.joined) {
                /* a secure device lists only what the endpoint takes plain */
                r[rl++] = 0x5E;
                r[rl++] = CC_SECURITY_2;
                for (int i = 0; i < x->n_ccs; i++)
                    if (plain_ok(x->ccs[i]) && x->ccs[i] != CC_SECURITY_2) r[rl++] = x->ccs[i];
            } else {
                memcpy(r + 5, x->ccs, x->n_ccs);
                rl = (uint8_t)(5 + x->n_ccs);
            }
        }
        break;
    case CC_SWITCH_BINARY:
    case CC_BASIC: {
        uint8_t *sw = e ? &e->sw : &n->sw;
        if (cmd == CMD_SET && len >= 3) {
            *sw = d[2] ? 0xFF : 0x00;
            n->config_sets_at_sw = n->config_sets;
        } else if (cmd == CMD_GET) {
            r[0] = cc; r[1] = CMD_REPORT; r[2] = *sw; rl = 3;
            if (cc == CC_SWITCH_BINARY && cc_version(n, cc) >= 2) { r[3] = *sw; r[4] = 0; rl = 5; }
        }
        break;
    }
    case CC_SWITCH_MULTILEVEL:
        if (cmd == CMD_SET && len >= 3) {
            n->level = d[2] == 0xFF ? 99 : d[2];
        } else if (cmd == CMD_GET) {
            r[0] = cc; r[1] = CMD_REPORT; r[2] = n->level; r[3] = n->level; r[4] = 0; rl = 5;
        }
        break;
    case CC_SENSOR_MULTILEVEL:
        if (cmd == 0x01) { /* supported get: temperature(1) + humidity(5) */
            r[0] = cc; r[1] = 0x02; r[2] = 0x11; rl = 3;
        } else if (cmd == SENSOR_ML_GET) {
            uint8_t type = len >= 3 ? d[2] : 1;
            r[0] = cc; r[1] = SENSOR_ML_REPORT;
            if (type == 5) {
                r[2] = 5; r[3] = 0x01; r[4] = n->humidity; rl = 5; /* precision 0, scale 0 (%), size 1 */
            } else {
                /* answers in the scale asked for, like real sensors: 0 °C, 1 °F */
                bool f = len >= 4 && ((d[3] >> 3) & 3) == 1;
                int t = f ? n->temp_x10 * 9 / 5 + 320 : n->temp_x10;
                r[2] = 1; r[3] = f ? 0x2A : 0x22; /* precision 1, scale 0 (C) or 1 (F), size 2 */
                r[4] = (uint8_t)(t >> 8); r[5] = (uint8_t)t; rl = 6;
            }
        }
        break;
    case CC_METER:
        if (cmd == 0x03) { /* supported: electric, kWh(0) + W(2) */
            r[0] = cc; r[1] = 0x04; r[2] = 0x81; r[3] = 0x05; rl = 4;
        } else if (cmd == METER_GET) {
            uint8_t scale = len >= 3 ? (d[2] >> 3) & 7 : 0;
            r[0] = cc; r[1] = METER_REPORT; r[2] = 0x21; /* rate import, electric */
            r[3] = (uint8_t)(0x40 | (scale & 3) << 3 | 4);  /* precision 2, size 4 */
            uint32_t v = scale == 2 ? 1234 : 56789;
            r[4] = (uint8_t)(v >> 24); r[5] = (uint8_t)(v >> 16); r[6] = (uint8_t)(v >> 8); r[7] = (uint8_t)v;
            r[8] = 0; r[9] = 0;
            rl = 10;
        }
        break;
    case CC_BATTERY:
        if (cmd == CMD_GET) { r[0] = cc; r[1] = CMD_REPORT; r[2] = n->battery; rl = 3; }
        break;
    case CC_COLOR_SWITCH:
        if (cmd == COLOR_SUPPORTED_GET) {
            r[0] = cc; r[1] = COLOR_SUPPORTED_REPORT; r[2] = 0x1F; r[3] = 0x00; rl = 4;
        } else if (cmd == COLOR_GET && len >= 3 && d[2] <= 4) {
            r[0] = cc; r[1] = COLOR_REPORT; r[2] = d[2]; r[3] = n->color[d[2]];
            r[4] = n->color[d[2]]; r[5] = 0; rl = 6;
        } else if (cmd == COLOR_SET && len >= 3) {
            uint8_t count = d[2] & 0x1F;
            if (len >= (size_t)3 + 2 * count) {
                for (int i = 0; i < count; i++) {
                    if (d[3 + 2 * i] <= 4) n->color[d[3 + 2 * i]] = d[4 + 2 * i];
                }
                n->color_sets++;
            }
        }
        break;
    case CC_THERMOSTAT_MODE:
        /* like a real one: a mode it doesn't support is ignored */
        if (cmd == CMD_SET && len >= 3 && (d[2] & 0x1F) < 8 && (n->tmode_mask >> (d[2] & 0x1F) & 1)) n->tmode = d[2] & 0x1F;
        else if (cmd == CMD_GET) { r[0] = cc; r[1] = CMD_REPORT; r[2] = n->tmode; rl = 3; }
        else if (cmd == THERMO_SUPPORTED_GET) { r[0] = cc; r[1] = THERMO_SUPPORTED_REPORT; r[2] = n->tmode_mask; rl = 3; }
        break;
    case CC_THERMOSTAT_FAN_MODE:
        if (cmd == CMD_SET && len >= 3 && (d[2] & 0x0F) < 8 && (n->fan_mask >> (d[2] & 0x0F) & 1)) n->fan_mode = d[2] & 0x0F;
        else if (cmd == CMD_GET) { r[0] = cc; r[1] = CMD_REPORT; r[2] = n->fan_mode; rl = 3; }
        else if (cmd == THERMO_SUPPORTED_GET) { r[0] = cc; r[1] = THERMO_SUPPORTED_REPORT; r[2] = n->fan_mask; rl = 3; }
        break;
    case CC_THERMOSTAT_FAN_STATE:
        if (cmd == CMD_GET) { r[0] = cc; r[1] = CMD_REPORT; r[2] = n->fan_mode == 1 || n->tmode ? 1 : 0; rl = 3; }
        break;
    case CC_THERMOSTAT_OP_STATE:
        if (cmd == CMD_GET) { r[0] = cc; r[1] = CMD_REPORT; r[2] = n->tmode == 1 ? 1 : 0; rl = 3; }
        break;
    case CC_THERMOSTAT_SETPOINT:
        if (cmd == CMD_SET && len >= 6 && (d[2] & 0x0F) <= 2) {
            n->setpoint_x10[d[2] & 0x0F] = (int16_t)(d[4] << 8 | d[5]);
            n->setpoint_scale = (d[3] >> 3) & 3;
        } else if (cmd == CMD_GET && len >= 3 && d[2] >= 1 && d[2] <= 2) {
            int16_t v = n->setpoint_x10[d[2]];
            r[0] = cc; r[1] = CMD_REPORT; r[2] = d[2]; r[3] = (uint8_t)(1 << 5 | n->setpoint_scale << 3 | 2);
            r[4] = (uint8_t)(v >> 8); r[5] = (uint8_t)v; rl = 6;
        }
        break;
    case CC_VERSION:
        if (cmd == VERSION_GET) {
            r[0] = cc; r[1] = VERSION_REPORT; r[2] = 0x03; r[3] = 7; r[4] = 18; r[5] = 1; r[6] = 4; rl = 7;
        } else if (cmd == VERSION_CC_GET && len >= 3) {
            r[0] = cc; r[1] = VERSION_CC_REPORT; r[2] = d[2]; r[3] = cc_version(n, d[2]); rl = 4;
        }
        break;
    case CC_MANUFACTURER_SPECIFIC:
        if (cmd == MANUF_GET) {
            r[0] = cc; r[1] = MANUF_REPORT;
            r[2] = (uint8_t)(n->manuf >> 8); r[3] = (uint8_t)n->manuf;
            r[4] = (uint8_t)(n->ptype >> 8); r[5] = (uint8_t)n->ptype;
            r[6] = (uint8_t)(n->pid >> 8); r[7] = (uint8_t)n->pid;
            rl = 8;
        }
        break;
    case CC_ZWAVEPLUS_INFO:
        if (cmd == ZWPLUS_GET) {
            r[0] = cc; r[1] = ZWPLUS_REPORT; r[2] = 2; r[3] = n->listening ? 5 : 6; r[4] = 0;
            r[5] = 0x07; r[6] = 0x00; r[7] = 0x07; r[8] = 0x00; rl = 9;
        }
        break;
    case CC_WAKE_UP:
        if (cmd == WAKEUP_INTERVAL_GET) {
            r[0] = cc; r[1] = WAKEUP_INTERVAL_REPORT;
            r[2] = (uint8_t)(n->wakeup_iv >> 16); r[3] = (uint8_t)(n->wakeup_iv >> 8); r[4] = (uint8_t)n->wakeup_iv;
            r[5] = n->wakeup_dest; rl = 6;
        } else if (cmd == WAKEUP_INTERVAL_SET && len >= 6) {
            n->wakeup_iv = (uint32_t)d[2] << 16 | (uint32_t)d[3] << 8 | d[4];
            n->wakeup_dest = d[5];
        } else if (cmd == WAKEUP_CAPS_GET) {
            /* min 600 s, max 86400 s, default 43200 s, step 600 s */
            const uint8_t caps[] = {cc, WAKEUP_CAPS_REPORT, 0, 0x02, 0x58, 0x01, 0x51, 0x80,
                                    0, 0xA8, 0xC0, 0, 0x02, 0x58};
            memcpy(r, caps, sizeof(caps));
            rl = sizeof(caps);
        } else if (cmd == WAKEUP_NO_MORE_INFO) {
            n->nmi_count++;
            n->awake = false;
        }
        break;
    case CC_ASSOCIATION:
    case CC_MULTI_CHANNEL_ASSOCIATION:
        if ((cmd == ASSOC_SET || cmd == ASSOC_REMOVE) && len >= 3) {
            uint8_t g = d[2];
            if (cmd == ASSOC_REMOVE && (len == 3 || g == 0)) {
                for (int k = 0; k < 3; k++) if (g == 0 || g == k + 1) n->grp_n[k] = 0;
            } else if (g >= 1 && g <= 3) {
                /* plain node ids, then (MCA) a 0x00 marker and node/endpoint pairs */
                bool mc = false;
                for (int i = 3; i < len; i++) {
                    uint8_t node = d[i], ep = 0;
                    if (node == 0x00 && cc == CC_MULTI_CHANNEL_ASSOCIATION && !mc) { mc = true; continue; }
                    if (mc) { if (i + 1 >= len) break; ep = d[++i]; }
                    int at = -1;
                    for (int k = 0; k < n->grp_n[g - 1]; k++)
                        if (n->grp[g - 1][k].node == node && n->grp[g - 1][k].ep == ep && n->grp[g - 1][k].mc == mc) at = k;
                    if (cmd == ASSOC_SET && at < 0 && n->grp_n[g - 1] < 5) {
                        n->grp[g - 1][n->grp_n[g - 1]].node = node;
                        n->grp[g - 1][n->grp_n[g - 1]].ep = ep;
                        n->grp[g - 1][n->grp_n[g - 1]++].mc = mc;
                    } else if (cmd == ASSOC_REMOVE && at >= 0) {
                        n->grp[g - 1][at] = n->grp[g - 1][--n->grp_n[g - 1]];
                    }
                }
            }
            /* group 1 mirrors into the lifeline fields older tests look at */
            n->n_lifeline = 0;
            n->lifeline_mc = false;
            for (int k = 0; k < n->grp_n[0] && n->n_lifeline < 4; k++) {
                n->lifeline[n->n_lifeline++] = n->grp[0][k].node;
                if (n->grp[0][k].mc) n->lifeline_mc = true;
            }
        } else if (cmd == ASSOC_GROUPINGS_GET) {
            r[0] = cc; r[1] = ASSOC_GROUPINGS_REPORT; r[2] = 3; rl = 3;
        } else if (cmd == ASSOC_GET && len >= 3 && d[2] >= 1 && d[2] <= 3) {
            uint8_t g = d[2];
            r[0] = cc; r[1] = ASSOC_REPORT; r[2] = g; r[3] = 5; r[4] = 0; rl = 5;
            for (int k = 0; k < n->grp_n[g - 1]; k++) if (!n->grp[g - 1][k].mc) r[rl++] = n->grp[g - 1][k].node;
            if (cc == CC_MULTI_CHANNEL_ASSOCIATION) {
                bool marker = false;
                for (int k = 0; k < n->grp_n[g - 1]; k++) {
                    if (!n->grp[g - 1][k].mc) continue;
                    if (!marker) { r[rl++] = 0x00; marker = true; }
                    r[rl++] = n->grp[g - 1][k].node;
                    r[rl++] = n->grp[g - 1][k].ep;
                }
            }
        }
        break;
    case CC_ASSOCIATION_GRP_INFO:
        if (cmd == AGI_NAME_GET && len >= 3) {
            static const char *names[] = {"Lifeline", "On/Off control", "Dimmer control"};
            if (d[2] >= 1 && d[2] <= 3) {
                const char *nm = names[d[2] - 1];
                r[0] = cc; r[1] = AGI_NAME_REPORT; r[2] = d[2]; r[3] = (uint8_t)strlen(nm);
                memcpy(r + 4, nm, strlen(nm)); rl = (uint8_t)(4 + strlen(nm));
            }
        }
        break;
    case CC_CONFIGURATION:
        if (cmd == CONFIG_SET && len >= 5 && d[2] < 64) {
            uint8_t sz = d[3] & 7;
            if (sz != 1 && sz != 2 && sz != 4) sz = 1;
            if (len >= 4 + sz) {
                uint32_t x = d[4] & 0x80 ? 0xFFFFFFFFu : 0;
                for (int i = 0; i < sz; i++) x = (x << 8) | d[4 + i];
                n->config[d[2]] = (int32_t)x;
                n->config_size[d[2]] = sz;
                n->config_sets++;
            }
        } else if (cmd == CONFIG_GET && len >= 3 && d[2] < 64) {
            uint8_t sz = n->config_size[d[2]] ? n->config_size[d[2]] : 1;
            int32_t x = n->config[d[2]];
            r[0] = cc; r[1] = CONFIG_REPORT; r[2] = d[2]; r[3] = sz;
            for (int i = 0; i < sz; i++) r[4 + i] = (uint8_t)(x >> (8 * (sz - 1 - i)));
            rl = (uint8_t)(4 + sz);
        }
        break;
    case CC_SUPERVISION:
        if (cmd == SUPERVISION_REPORT) n->supervision_used = true;
        if (cmd == SUPERVISION_GET && len >= 4) {
            n->sup_gets++;
            if (n->sup_drop > 0) { n->sup_drop--; break; }
            uint8_t il = d[3] <= len - 4 ? d[3] : (uint8_t)(len - 4);
            if (!n->sup_no_support) {
                node_handle(s, n, ep, d + 4, il, delay);
                n->rx_count--;
            }
            r[0] = CC_SUPERVISION; r[1] = SUPERVISION_REPORT; r[2] = d[2] & 0x3F;
            r[3] = n->sup_no_support ? 0x00 : 0xFF; r[4] = 0; rl = 5;
        }
        break;
    default:
        break;
    }
    if (rl) deliver(s, n, ep, r, rl, delay);
}

/* ---- host frames ---- */

static void handle_host_frame(sim_t *s, const zw_frame_t *f)
{
    const uint8_t *p = f->payload;
    uint8_t pl[128];
    size_t k = 0;
    s->host_frames++;
    s->func_count[f->func_id]++;

    switch (f->func_id) {
    case FUNC_GET_SERIAL_API_CAPS:
        k = hex2bin(CAPS_HEX, pl, sizeof(pl));
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, k, 3);
        break;
    case FUNC_GET_VERSION:
        memcpy(pl, "Z-Wave 7.23\0\x07", 13);
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 13, 3);
        break;
    case FUNC_SERIAL_API_SETUP:
        if (f->len < 1) break;
        pl[0] = p[0];
        if (p[0] == SETUP_GET_SUPPORTED) {
            k = hex2bin(SETUP_SUPPORTED_HEX, pl, sizeof(pl));
        } else if (p[0] == SETUP_SET_NODE_ID_TYPE && f->len >= 2) {
            s->node_id_type = p[1] == 2 ? 2 : 1;
            pl[1] = 1;
            k = 2;
        } else if (p[0] == SETUP_SET_TX_STATUS_REPORT) {
            pl[1] = 1;
            k = 2;
        } else if (p[0] == SETUP_GET_RF_REGION) {
            pl[1] = s->region;
            k = 2;
        } else if (p[0] == SETUP_SET_RF_REGION && f->len >= 2) {
            s->region = p[1];
            pl[1] = 1;
            k = 2;
        } else {
            pl[0] = 0;
            k = 1;
        }
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, k, 3);
        break;
    case FUNC_MEMORY_GET_ID:
        pl[0] = (uint8_t)(s->home_id >> 24); pl[1] = (uint8_t)(s->home_id >> 16);
        pl[2] = (uint8_t)(s->home_id >> 8); pl[3] = (uint8_t)s->home_id;
        k = 4 + put_id(s, pl + 4, 1);
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, k, 3);
        break;
    case FUNC_GET_CONTROLLER_CAPS:
        pl[0] = 0x1C;
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 1, 3);
        break;
    case FUNC_GET_INIT_DATA: {
        memset(pl, 0, sizeof(pl));
        pl[0] = 0x0A; pl[1] = 0x08; pl[2] = 29;
        pl[3] |= 1; /* controller */
        for (int i = 0; i < s->n_nodes; i++) {
            sim_node_t *n = &s->nodes[i];
            if (n->in_network && n->id <= 232) pl[3 + (n->id - 1) / 8] |= (uint8_t)(1 << ((n->id - 1) % 8));
        }
        pl[32] = 0x08; pl[33] = 0x00;
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 34, 3);
        break;
    }
    case FUNC_GET_LR_NODES:
        pl[0] = 0; pl[1] = f->len ? p[0] : 0; pl[2] = 0;
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 3, 3);
        break;
    case FUNC_GET_NODE_PROTOCOL_INFO: {
        uint16_t id;
        get_id(s, p, &id);
        sim_node_t *n = sim_node(s, id);
        memset(pl, 0, 6);
        if (n) {
            pl[0] = n->listening ? 0xD3 : 0x53;
            pl[1] = 0x9C;
            pl[2] = 0x01;
            pl[3] = n->basic; pl[4] = n->generic; pl[5] = n->specific;
        }
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 6, 3);
        break;
    }
    case FUNC_REQUEST_NODE_INFO: {
        uint16_t id;
        get_id(s, p, &id);
        sim_node_t *n = sim_node(s, id);
        pl[0] = 1;
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 1, 3);
        if (n && (n->listening || n->awake) && !n->unreachable) {
            k = 0;
            pl[k++] = UPDATE_NODE_INFO_RECEIVED;
            k += put_id(s, pl + k, id);
            size_t nl = build_nif(n, pl + k + 1);
            pl[k] = (uint8_t)nl;
            k += 1 + nl;
            push_frame(s, ZW_TYPE_REQ, FUNC_APPLICATION_UPDATE, pl, k, 40);
        } else {
            pl[0] = UPDATE_NODE_INFO_REQ_FAILED; pl[1] = 0; pl[2] = 0;
            push_frame(s, ZW_TYPE_REQ, FUNC_APPLICATION_UPDATE, pl, 3, 40);
        }
        break;
    }
    case FUNC_REQUEST_NEIGHBOR_UPDATE: {
        uint16_t id;
        size_t o = get_id(s, p, &id);
        uint8_t cb = p[o];
        sim_node_t *n = sim_node(s, id);
        bool ok = n && !n->unreachable && n->listening;
        pl[0] = cb; pl[1] = NEIGHBOR_UPDATE_STARTED;
        push_frame(s, ZW_TYPE_REQ, f->func_id, pl, 2, 20);
        pl[1] = ok ? NEIGHBOR_UPDATE_DONE : NEIGHBOR_UPDATE_FAILED;
        push_frame(s, ZW_TYPE_REQ, f->func_id, pl, 2, 3000); /* takes a while */
        s->heals++;
        if (s->adding || s->removing || s->rf_off) s->heals_busy++;
        break;
    }
    case FUNC_SET_RF_RECEIVE_MODE:
        s->rf_off = f->len >= 1 && p[0] == 0;
        pl[0] = 1;
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 1, 3);
        break;
    case FUNC_NVM_BACKUP_RESTORE: {
        uint8_t op = f->len ? p[0] : 0xEE;
        memset(pl, 0, 4);
        k = 4;
        if (op == NVM_OP_OPEN) {
            s->nvm_open = true;
            pl[2] = (uint8_t)(s->nvm_size >> 8); pl[3] = (uint8_t)s->nvm_size;
        } else if (op == NVM_OP_READ && f->len >= 4 && s->nvm_open) {
            uint16_t off = (uint16_t)(p[2] << 8 | p[3]);
            uint8_t n = p[1];
            if (s->nvm_read_error_once) {
                s->nvm_read_error_once = false;
                pl[0] = 1;
            } else {
                if (off >= s->nvm_size) n = 0;
                else if (off + n > s->nvm_size) n = (uint8_t)(s->nvm_size - off);
                if (n > sizeof(pl) - 4) n = sizeof(pl) - 4;
                memcpy(pl + 4, s->nvm + off, n);
                pl[0] = off + n >= s->nvm_size ? NVM_STATUS_EOF : NVM_STATUS_OK;
                pl[1] = n; pl[2] = (uint8_t)(off >> 8); pl[3] = (uint8_t)off;
                k = 4 + n;
            }
        } else if (op == NVM_OP_WRITE && f->len >= 4 && s->nvm_open) {
            uint16_t off = (uint16_t)(p[2] << 8 | p[3]);
            uint8_t n = p[1];
            if (n > f->len - 4 || off + n > s->nvm_size) {
                pl[0] = 1;
            } else {
                memcpy(s->nvm + off, p + 4, n);
                s->nvm_writes++;
                pl[0] = off + n >= s->nvm_size ? NVM_STATUS_EOF : NVM_STATUS_OK;
                pl[1] = n; pl[2] = (uint8_t)(off >> 8); pl[3] = (uint8_t)off;
            }
        } else if (op == NVM_OP_CLOSE) {
            s->nvm_open = false;
        } else {
            pl[0] = 1;
        }
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, k, 3);
        break;
    }
    case FUNC_SEND_DATA: {
        if (s->rf_off) s->sends_while_rf_off++;
        uint16_t id;
        size_t o = get_id(s, p, &id);
        uint8_t dl = p[o];
        const uint8_t *data = p + o + 1;
        uint8_t cb = p[o + 1 + dl + 1];
        sim_node_t *n = sim_node(s, id);
        pl[0] = 1;
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 1, 3);
        bool reachable = n && !n->unreachable && (n->listening || n->awake);
        if (cb) {
            pl[0] = cb;
            pl[1] = reachable ? TX_STATUS_OK : TX_STATUS_NO_ACK;
            pl[2] = 0; pl[3] = 2;
            /* the transmit report a 700/800 stick adds: direct for node 2, else via node 3 */
            memset(pl + 4, 0, 20);
            bool via = id != 2 && id != 3;
            pl[4] = via ? 1 : 0;                      /* repeaters */
            pl[5] = (uint8_t)(int8_t)(via ? -88 : -71); /* ACK RSSI */
            pl[6] = pl[7] = pl[8] = pl[9] = 127;
            pl[13] = via ? 3 : 0;                     /* first repeater */
            pl[17] = 3;                               /* 100 kbit/s */
            pl[18] = 1;                               /* attempts */
            pl[22] = (uint8_t)(int8_t)-101;           /* noise floor */
            push_frame(s, ZW_TYPE_REQ, f->func_id, pl, 24, 20);
        }
        if (reachable) node_handle(s, n, 0, data, dl, 30);
        break;
    }
    case FUNC_GET_ROUTING_INFO: {
        /* every node hears the stick; nodes 2 and 3 also hear each other */
        uint16_t who = 0;
        get_id(s, p, &who);
        memset(pl, 0, 29);
        pl[0] |= 1;
        if (who == 2) pl[0] |= 1u << 2;
        if (who == 3) pl[0] |= 1u << 1;
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 29, 3);
        break;
    }
    case FUNC_GET_BACKGROUND_RSSI:
        pl[0] = (uint8_t)(int8_t)-102; pl[1] = (uint8_t)(int8_t)-99; pl[2] = 127;
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 3, 3);
        break;
    case FUNC_ADD_NODE:
        if ((p[0] & 0x0F) == ADD_NODE_SMART_START_LISTEN) {
            s->smart_listen = true;
            s->adding = false;
            break;
        }
        if ((p[0] & 0x0F) == ADD_NODE_SMART_START_DSK && f->len >= 10) {
            s->smart_adds++;
            s->smart_listen = false;
            for (int i = 0; i < s->n_nodes; i++) {
                sim_node_t *n = &s->nodes[i];
                uint8_t nwi[4];
                if (n->in_network || !n->s2.on) continue;
                zw_dsk_nwi_home_id(n->s2.pub, nwi);
                if (memcmp(nwi, p + 2, 4)) continue;
                n->s2.lr = (p[0] & ADD_NODE_OPT_LONG_RANGE) != 0;
                s->adding = true;
                s->add_cb = p[1];
                sim_press_button(s, n);
                break;
            }
            break;
        }
        if (p[0] == ADD_NODE_STOP || (p[0] & 0x0F) == ADD_NODE_STOP) {
            s->smart_listen = false;
            s->adding = false;
            s->add_stops++;
            if (f->len >= 2 && p[1]) {
                pl[0] = p[1]; pl[1] = ADD_STATUS_DONE; pl[2] = 0; pl[3] = 0;
                push_frame(s, ZW_TYPE_REQ, f->func_id, pl, 4, 10);
            }
        } else if (s->not_primary) {
            pl[0] = p[1]; pl[1] = ADD_STATUS_NOT_PRIMARY; pl[2] = 0; pl[3] = 0;
            push_frame(s, ZW_TYPE_REQ, f->func_id, pl, 4, 10);
        } else {
            s->adding = true;
            s->smart_listen = false; /* classic add mode replaces SmartStart listening */
            s->add_cb = p[1];
            pl[0] = p[1]; pl[1] = ADD_STATUS_READY; pl[2] = 0; pl[3] = 0;
            push_frame(s, ZW_TYPE_REQ, f->func_id, pl, 4, 10);
        }
        break;
    case FUNC_REMOVE_NODE:
        if ((p[0] & 0x0F) == ADD_NODE_STOP) {
            s->removing = false;
        } else if (s->not_primary) {
            pl[0] = p[1]; pl[1] = REMOVE_STATUS_NOT_PRIMARY; pl[2] = 0; pl[3] = 0;
            push_frame(s, ZW_TYPE_REQ, f->func_id, pl, 4, 10);
        } else {
            s->removing = true;
            s->remove_cb = p[1];
            pl[0] = p[1]; pl[1] = REMOVE_STATUS_READY; pl[2] = 0; pl[3] = 0;
            push_frame(s, ZW_TYPE_REQ, f->func_id, pl, 4, 10);
        }
        break;
    case FUNC_REMOVE_FAILED_NODE: {
        uint16_t id;
        size_t o = get_id(s, p, &id);
        uint8_t cb = p[o];
        sim_node_t *n = sim_node(s, id);
        pl[0] = 0;
        push_frame(s, ZW_TYPE_RES, f->func_id, pl, 1, 3);
        pl[0] = cb;
        if (n && n->unreachable) {
            n->in_network = false;
            pl[1] = 0x01;
        } else {
            pl[1] = 0x00;
        }
        push_frame(s, ZW_TYPE_REQ, f->func_id, pl, 2, 50);
        break;
    }
    case FUNC_SOFT_RESET:
        s->rf_off = false; /* restarts with the radio on and the NVM closed */
        s->nvm_open = false;
        s->soft_resets++;
        pl[0] = 0x00; pl[1] = 0x01; pl[2] = 0x00; pl[3] = 0x02; pl[4] = 0x01; pl[5] = 0x00;
        push_frame(s, ZW_TYPE_REQ, FUNC_SERIAL_API_STARTED, pl, 6, 500);
        break;
    default:
        break;
    }
}

void sim_host_write(sim_t *s, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        zw_frame_t f;
        zw_parse_result_t r = zw_parser_feed(&s->parser, data[i], s->now, &f);
        if (r == ZW_PARSE_ACK) s->host_acks++;
        if (r != ZW_PARSE_FRAME) continue;
        if (s->mute) continue;
        if (s->nak_next > 0) {
            s->nak_next--;
            uint8_t nak = ZW_NAK;
            push_raw(s, &nak, 1, 1);
            continue;
        }
        uint8_t ack = ZW_ACK;
        push_raw(s, &ack, 1, 1);
        handle_host_frame(s, &f);
    }
}

/* ---- device-side actions ---- */

void sim_push_request(sim_t *s, uint8_t func, const uint8_t *pl, size_t len, uint32_t delay)
{
    push_frame(s, ZW_TYPE_REQ, func, pl, len, delay);
}

void sim_press_button(sim_t *s, sim_node_t *n)
{
    uint8_t pl[64];
    size_t k;
    if (s->adding) {
        if (n->incl_ignore) return;
        if (!n->incl_no_found) {
            pl[0] = s->add_cb; pl[1] = ADD_STATUS_NODE_FOUND; pl[2] = 0; pl[3] = 0;
            push_frame(s, ZW_TYPE_REQ, FUNC_ADD_NODE, pl, 4, 10);
        }
        if (n->incl_fail) {
            pl[0] = s->add_cb; pl[1] = ADD_STATUS_FAILED; pl[2] = 0; pl[3] = 0;
            push_frame(s, ZW_TYPE_REQ, FUNC_ADD_NODE, pl, 4, 2000);
            return;
        }
        n->id = n->s2.lr ? s->next_lr_id++ : s->next_node_id++;
        n->in_network = true;
        n->awake = true;
        k = 0;
        pl[k++] = s->add_cb;
        pl[k++] = n->is_controller ? ADD_STATUS_ADDING_CONTROLLER : ADD_STATUS_ADDING_END_NODE;
        k += put_id(s, pl + k, n->id);
        size_t nl = build_nif(n, pl + k + 1);
        pl[k] = (uint8_t)nl;
        k += 1 + nl;
        push_frame(s, ZW_TYPE_REQ, FUNC_ADD_NODE, pl, k, 300);
        k = 0;
        pl[k++] = s->add_cb;
        pl[k++] = ADD_STATUS_PROTOCOL_DONE;
        k += put_id(s, pl + k, n->id);
        pl[k++] = 0;
        push_frame(s, ZW_TYPE_REQ, FUNC_ADD_NODE, pl, k, 800 + n->incl_delay_ms);
    } else if (s->removing) {
        pl[0] = s->remove_cb; pl[1] = REMOVE_STATUS_NODE_FOUND; pl[2] = 0; pl[3] = 0;
        push_frame(s, ZW_TYPE_REQ, FUNC_REMOVE_NODE, pl, 4, 10);
        k = 0;
        pl[k++] = s->remove_cb;
        pl[k++] = REMOVE_STATUS_REMOVING_END;
        k += put_id(s, pl + k, n->in_network ? n->id : 0);
        pl[k++] = 0;
        push_frame(s, ZW_TYPE_REQ, FUNC_REMOVE_NODE, pl, k, 200);
        k = 0;
        pl[k++] = s->remove_cb;
        pl[k++] = REMOVE_STATUS_DONE;
        k += put_id(s, pl + k, n->in_network ? n->id : 0);
        pl[k++] = 0;
        push_frame(s, ZW_TYPE_REQ, FUNC_REMOVE_NODE, pl, k, 400);
        n->in_network = false;
        s->removing = false;
    }
}

void sim_wake_up(sim_t *s, sim_node_t *n)
{
    n->awake = true;
    const uint8_t wun[] = {CC_WAKE_UP, WAKEUP_NOTIFICATION};
    deliver(s, n, 0, wun, 2, 5);
}

void sim_local_toggle(sim_t *s, sim_node_t *n)
{
    n->sw = n->sw ? 0x00 : 0xFF;
    const uint8_t rep[] = {CC_SWITCH_BINARY, CMD_REPORT, n->sw};
    deliver(s, n, 0, rep, 3, 5);
}
