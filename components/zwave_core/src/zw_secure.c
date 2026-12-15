/*
 * Security 2 on the controller: which frames go encrypted, decrypting what arrives, nonce
 * requests, the bootstrap (key exchange) after a device joins, and SmartStart.
 *
 * Bootstrap (we are the including controller):
 *   KEX Get -> its KEX Report (what it asks for) -> KEX Set (what we grant) -> its public key ->
 *   our public key -> [PIN typed by the user, for the authenticated classes] -> temporary key
 *   from ECDH -> its KEX Set echo (encrypted) -> our KEX Report echo -> for each key: its Network
 *   Key Get -> our Network Key Report -> its Network Key Verify (under the new key) -> our
 *   Transfer End -> ... -> its Transfer End: done.
 * Every step has a deadline; when one passes, or the device cancels, it stays included without
 * security (as Z-Wave allows) and the interview runs as for any device.
 */
#include <stdio.h>
#include <string.h>

#include "zw_internal.h"

#define BOOT_STEP_MS 10000u   /* TA1..TA5: each answer within 10 s */
#define BOOT_PIN_MS 240000u   /* TAI2: the user has 4 minutes for the PIN */
#define BOOT_ECHO_MS 30000u   /* the device repeats its KEX Set echo for a while */
#define S2_RESEND_WINDOW_MS 3000u

static void sec_sync(zw_ctrl_t *c) { zw_s2_set_network(&c->s2, c->info.home_id, c->info.node_id); }

/* ------------------------------------------------------------------------- */
/* keys                                                                       */

void zw_ctrl_s2_seed(zw_ctrl_t *c, const uint8_t entropy[32])
{
    zw_s2_reseed(&c->s2, entropy);
    c->s2_ready = true;
}

void zw_ctrl_s2_set_keys(zw_ctrl_t *c, const uint8_t pnk[S2_KEY_COUNT][16], uint8_t mask)
{
    c->s2_key_mask = 0;
    for (int i = 0; i < S2_KEY_COUNT; i++) {
        if (!(mask & (1u << i))) continue;
        memcpy(c->s2_pnk[i], pnk[i], 16);
        zw_s2_set_key(&c->s2, (zw_s2_slot_t)i, pnk[i]);
        c->s2_key_mask |= (uint8_t)(1u << i);
    }
}

static bool have_key(const zw_ctrl_t *c, zw_s2_slot_t sl) { return sl < S2_KEY_COUNT && (c->s2_key_mask & (1u << sl)); }

const char *zw_s2_class_names(uint8_t classes, char *buf, size_t size)
{
    buf[0] = 0;
    size_t k = 0;
    if (classes & S2_CLASS_ACCESS) k += (size_t)snprintf(buf + k, size - k, "%sS2 Access Control", k ? ", " : "");
    if (k < size && (classes & S2_CLASS_AUTH)) k += (size_t)snprintf(buf + k, size - k, "%sS2 Authenticated", k ? ", " : "");
    if (k < size && (classes & S2_CLASS_UNAUTH)) k += (size_t)snprintf(buf + k, size - k, "%sS2 Unauthenticated", k ? ", " : "");
    if (k < size && (classes & S2_CLASS_S0)) snprintf(buf + k, size - k, "%sS0", k ? ", " : "");
    return buf;
}

/* ------------------------------------------------------------------------- */
/* sending                                                                    */

static bool has(const uint8_t *list, uint8_t n, uint8_t cc)
{
    for (uint8_t i = 0; i < n; i++)
        if (list[i] == cc) return true;
    return false;
}

zw_s2_slot_t sec_tx_slot(zw_ctrl_t *c, const zw_node_t *n, uint8_t sec, const uint8_t *data, uint8_t len)
{
    if (sec == ZW_CMD_SEC_PLAIN) return S2_KEY_NONE;
    if (sec == ZW_CMD_SEC_TEMP) return S2_KEY_TEMP;
    if (!n->info.s2_granted) return S2_KEY_NONE;
    zw_s2_slot_t sl = zw_s2_highest_slot(n->info.id, n->info.s2_granted);
    if (!have_key(c, sl)) return S2_KEY_NONE;
    /* S2 devices must take everything they support securely too, and Long Range ones take
     * nothing else: so all of it goes encrypted, except a ping (No Operation) and Transport
     * Service (which carries S2 frames, never the other way round) */
    uint8_t cc = len ? data[0] : 0;
    if (!len || cc == 0x00 || cc == CC_TRANSPORT_SERVICE) return S2_KEY_NONE;
    return sl;
}

int sec_wrap(zw_ctrl_t *c, zw_node_t *n, zw_s2_slot_t slot, const uint8_t *plain, size_t plen, uint8_t *out,
             size_t max)
{
    sec_sync(c);
    return zw_s2_encap(&c->s2, n->info.id, slot, plain, plen, out, max);
}

static void send_plain(zw_ctrl_t *c, zw_node_t *n, const uint8_t *d, uint8_t len)
{
    node_send_direct_sec(c, n, 0, d, len, ZW_CMD_SEC_PLAIN);
}

static void send_nonce_report(zw_ctrl_t *c, zw_node_t *n)
{
    uint8_t b[24];
    sec_sync(c);
    size_t k = zw_s2_nonce_report(&c->s2, n->info.id, b, sizeof(b));
    if (k) send_plain(c, n, b, (uint8_t)k);
}

size_t sec_nonce_get(zw_ctrl_t *c, zw_node_t *n, uint8_t *out, size_t max)
{
    sec_sync(c);
    return zw_s2_nonce_get(&c->s2, n->info.id, out, max);
}

/* queue a bootstrap command (no report expected: the state machine waits for the answer) */
static void boot_send(zw_ctrl_t *c, zw_node_t *n, const uint8_t *d, uint8_t len, uint8_t sec)
{
    node_send_ex(c, n, 0, d, len, 0, 0, NULL, NULL, sec);
}

/* ------------------------------------------------------------------------- */
/* bootstrap                                                                  */

bool sec_boot_active(const zw_ctrl_t *c, uint16_t id) { return c->boot.state != ZW_BOOT_IDLE && c->boot.node == id; }

bool sec_boot_wants(const zw_ctrl_t *c, const zw_node_t *n)
{
    if (!c->s2_key_mask) return false;
    if (c->incl_prov >= 0) return true; /* SmartStart devices are always S2 */
    return has(n->info.ccs, n->info.cc_count, CC_SECURITY_2);
}

static void boot_end(zw_ctrl_t *c, bool ok, const char *why)
{
    zw_s2_boot_t *b = &c->boot;
    uint16_t id = b->node;
    zw_node_t *n = zw_ctrl_node(c, id);
    zw_s2_clear_temp(&c->s2);
    zw_s2_reset_span(&c->s2, id);
    uint8_t granted = ok ? (uint8_t)(b->granted & ~b->pending) : 0;
    b->result = ok ? ZW_BOOT_RES_OK : ZW_BOOT_RES_FAILED;
    b->result_node = id;
    b->result_granted = granted;
    snprintf(b->why, sizeof(b->why), "%s", why ? why : "");
    b->state = ZW_BOOT_IDLE;
    zw_wipe(b->priv, sizeof(b->priv));
    if (c->incl_prov >= 0 && c->incl_prov < c->prov_count) {
        zw_prov_t *e = &c->prov[c->incl_prov];
        e->node_id = id;
        zw_node_t *nn = zw_ctrl_node(c, id);
        if (ok && nn && !nn->info.name[0] && e->name[0]) {
            snprintf(nn->info.name, sizeof(nn->info.name), "%s", e->name); /* the name it was listed under */
            ctrl_save_node(c, nn);
        }
        if (c->hooks.save_prov) c->hooks.save_prov(c->hooks.ctx, c->prov, c->prov_count);
    }
    c->incl_prov = -1;
    char names[64];
    if (ok) {
        ctrl_log(c, id, "node %u: securely included (%s)", id, zw_s2_class_names(granted, names, sizeof(names)));
    } else {
        ctrl_log(c, id, "node %u: included WITHOUT security: %s", id, why ? why : "the key exchange failed");
    }
    if (n) {
        n->info.s2_granted = granted;
        n->info.sec_flags = (uint8_t)(ZW_SEC_KNOWN | (ok ? ZW_SEC_DSK : ZW_SEC_FAILED));
        n->info.sec_cc_count = 0;
        if (ok) memcpy(n->info.dsk, b->node_pub, 16);
        ctrl_save_node(c, n);
        ctrl_emit(c, ZW_EVT_NODE_UPDATED, id, NULL, "node %u: security %s", id, ok ? "set up" : "not set up");
        interview_start(c, n, IV_PROTOCOL_INFO);
    }
    sec_smart_listen(c);
}

static void boot_fail(zw_ctrl_t *c, uint8_t kex_fail, const char *why)
{
    zw_node_t *n = zw_ctrl_node(c, c->boot.node);
    if (kex_fail && n) {
        uint8_t f[] = {CC_SECURITY_2, S2_KEX_FAIL, kex_fail};
        boot_send(c, n, f, sizeof(f), ZW_CMD_SEC_PLAIN);
    }
    boot_end(c, false, why);
}

void sec_boot_start(zw_ctrl_t *c, zw_node_t *n)
{
    zw_s2_boot_t *b = &c->boot;
    sec_sync(c);
    b->state = ZW_BOOT_KEX_REPORT;
    b->node = n->info.id;
    b->deadline = c->now + BOOT_STEP_MS;
    b->granted = b->pending = b->current = 0;
    b->have_dsk = b->have_pin = b->smart_start = false;
    b->allowed = 0;
    b->held_len = 0;
    b->result = ZW_BOOT_RES_NONE;
    b->why[0] = 0;
    if (c->incl_prov >= 0 && c->incl_prov < c->prov_count) {
        const zw_prov_t *e = &c->prov[c->incl_prov];
        b->smart_start = true;
        b->have_dsk = true;
        memcpy(b->dsk, e->dsk, 16);
        b->allowed = e->classes ? e->classes : 0xFF;
    } else if (b->next_set) {
        if (b->next_full) {
            b->have_dsk = true;
            memcpy(b->dsk, b->next_dsk, 16);
        } else {
            b->have_pin = true;
            b->pin = b->next_pin;
        }
    }
    b->next_set = false;
    n->info.s2_granted = 0;
    n->info.sec_flags = 0;
    ctrl_log(c, n->info.id, "node %u: it supports Security 2, starting the key exchange", n->info.id);
    ctrl_emit(c, ZW_EVT_NODE_UPDATED, n->info.id, NULL, "node %u: key exchange", n->info.id);
    const uint8_t get[] = {CC_SECURITY_2, S2_KEX_GET};
    boot_send(c, n, get, sizeof(get), ZW_CMD_SEC_PLAIN);
}

static void finish_ecdh(zw_ctrl_t *c)
{
    zw_s2_boot_t *b = &c->boot;
    uint8_t secret[32], zero[32] = {0};
    zw_x25519(secret, b->priv, b->node_pub);
    if (zw_ct_equal(secret, zero, 32)) {
        boot_fail(c, KEX_FAIL_CANCEL, "the device sent an invalid public key");
        return;
    }
    zw_s2_set_temp(&c->s2, b->node, secret, b->pub, b->node_pub);
    zw_wipe(secret, sizeof(secret));
    b->state = ZW_BOOT_ECHO;
    b->deadline = c->now + BOOT_ECHO_MS;
}

static const char *kex_fail_text(uint8_t t)
{
    switch (t) {
    case KEX_FAIL_KEY: return "no common security level";
    case KEX_FAIL_SCHEME: return "no common key exchange scheme";
    case KEX_FAIL_CURVES: return "no common curve";
    case KEX_FAIL_DECRYPT: return "it could not decrypt (wrong PIN?)";
    case KEX_FAIL_CANCEL: return "it cancelled";
    case KEX_FAIL_AUTH: return "security levels didn't match";
    case KEX_FAIL_GET: return "it asked for a key it wasn't given";
    case KEX_FAIL_VERIFY: return "key verification failed";
    case KEX_FAIL_REPORT: return "it reported a different key";
    default: return "unknown reason";
    }
}

/* plain S2 commands during the bootstrap: KEX Report, Public Key Report, KEX Fail */
static void boot_on_plain(zw_ctrl_t *c, zw_node_t *n, const uint8_t *d, size_t len)
{
    zw_s2_boot_t *b = &c->boot;
    if (!sec_boot_active(c, n->info.id) || len < 2) return;
    uint8_t cmd = d[1];
    if (cmd == S2_KEX_FAIL) {
        char why[96];
        snprintf(why, sizeof(why), "the device stopped the key exchange: %s", len > 2 ? kex_fail_text(d[2]) : "no reason");
        boot_end(c, false, why);
        return;
    }
    if (cmd == S2_KEX_REPORT && b->state == ZW_BOOT_KEX_REPORT) {
        if (len < 6) return;
        uint8_t flags = d[2], schemes = d[3], curves = d[4], keys = d[5];
        if (flags & 0x01) return boot_fail(c, KEX_FAIL_CANCEL, "unexpected echo in its KEX Report");
        if (!(schemes & 0x02)) return boot_fail(c, KEX_FAIL_SCHEME, "it has no key exchange scheme the hub knows");
        if (!(curves & 0x01)) return boot_fail(c, KEX_FAIL_CURVES, "it has no curve the hub knows");
        memcpy(b->kex, d + 2, 4);
        uint8_t grant = 0;
        static const uint8_t classes[] = {S2_CLASS_UNAUTH, S2_CLASS_AUTH, S2_CLASS_ACCESS};
        for (size_t i = 0; i < sizeof(classes); i++) {
            uint8_t cl = classes[i];
            if (!(keys & cl)) continue;
            if (b->allowed && !(b->allowed & cl)) continue;
            if (!have_key(c, zw_s2_slot_for(n->info.id, cl))) continue;
            grant |= cl;
        }
        if (!grant) {
            return boot_fail(c, KEX_FAIL_KEY, keys & S2_CLASS_S0 ? "it only supports S0 security, which the hub doesn't do"
                                                                 : "it asks for security levels the hub can't give");
        }
        b->granted = b->pending = grant;
        char asked[64], given[64];
        ctrl_log(c, n->info.id, "node %u: asks for %s; granting %s", n->info.id, zw_s2_class_names(keys, asked, sizeof(asked)),
                 zw_s2_class_names(grant, given, sizeof(given)));
        const uint8_t set[] = {CC_SECURITY_2, S2_KEX_SET, 0x00, 0x02, 0x01, grant};
        boot_send(c, n, set, sizeof(set), ZW_CMD_SEC_PLAIN);
        b->state = ZW_BOOT_PUBKEY;
        b->deadline = c->now + BOOT_STEP_MS;
        return;
    }
    if (cmd == S2_PUBKEY_REPORT && b->state == ZW_BOOT_PUBKEY) {
        if (len < 35) return;
        if (d[2] & 0x01) return boot_fail(c, KEX_FAIL_CANCEL, "it claims to be the including controller");
        memcpy(b->node_pub, d + 3, 32);
        zw_s2_random(&c->s2, b->priv, 32);
        zw_x25519_base(b->pub, b->priv);
        uint8_t rep[35] = {CC_SECURITY_2, S2_PUBKEY_REPORT, 0x01};
        memcpy(rep + 3, b->pub, 32);
        boot_send(c, n, rep, sizeof(rep), ZW_CMD_SEC_PLAIN);
        bool need_pin = b->granted & (S2_CLASS_AUTH | S2_CLASS_ACCESS);
        if (b->have_dsk) {
            size_t from = need_pin ? 2 : 0;
            if (!zw_ct_equal(b->node_pub + from, b->dsk + from, 16 - from)) {
                return boot_fail(c, KEX_FAIL_CANCEL, "this is not the device whose code was entered (DSK differs)");
            }
            if (need_pin) memcpy(b->node_pub, b->dsk, 2);
            finish_ecdh(c);
        } else if (need_pin && b->have_pin) {
            b->node_pub[0] = (uint8_t)(b->pin >> 8);
            b->node_pub[1] = (uint8_t)b->pin;
            finish_ecdh(c);
        } else if (need_pin) {
            b->state = ZW_BOOT_PIN;
            b->deadline = c->now + BOOT_PIN_MS;
            char dsk[48];
            zw_ctrl_s2_prompt_dsk(c, dsk);
            ctrl_log(c, n->info.id, "node %u: enter the device's 5-digit PIN (its DSK is %s)", n->info.id, dsk);
            ctrl_emit(c, ZW_EVT_NODE_UPDATED, n->info.id, NULL, "node %u: PIN needed", n->info.id);
        } else {
            finish_ecdh(c);
        }
    }
}

/* S2 commands that came encrypted */
static void on_secure_s2(zw_ctrl_t *c, zw_node_t *n, const uint8_t *d, size_t len, zw_s2_slot_t used)
{
    zw_s2_boot_t *b = &c->boot;
    uint16_t id = n->info.id;
    uint8_t cmd = d[1];
    if (cmd == S2_CMDS_SUPPORTED_REPORT) {
        n->info.sec_cc_count = 0;
        for (size_t i = 2; i < len; i++) {
            uint8_t cc = d[i];
            if (cc == 0xEF) break; /* the controlled CCs follow */
            if (cc >= 0xF1) { i++; continue; } /* extended CC: two bytes, not used here */
            if (n->info.sec_cc_count < ZW_MAX_CCS && !has(n->info.sec_ccs, n->info.sec_cc_count, cc))
                n->info.sec_ccs[n->info.sec_cc_count++] = cc;
        }
        n->info.sec_flags |= ZW_SEC_LIST;
        sec_merge_ccs(n);
        ctrl_save_node(c, n);
        node_check_report(c, n, 0, CC_SECURITY_2, S2_CMDS_SUPPORTED_REPORT);
        return;
    }
    if (cmd == S2_CMDS_SUPPORTED_GET) {
        /* it asks what we take encrypted: nothing beyond what any controller does */
        const uint8_t rep[] = {CC_SECURITY_2, S2_CMDS_SUPPORTED_REPORT};
        node_send_ex(c, n, 0, rep, sizeof(rep), 0, 0, NULL, NULL, ZW_CMD_SEC_AUTO);
        return;
    }
    if (!sec_boot_active(c, id)) return;
    if (cmd == S2_KEX_FAIL) {
        boot_on_plain(c, n, d, len);
        return;
    }
    if (cmd == S2_KEX_SET && b->state == ZW_BOOT_ECHO) {
        if (used != S2_KEY_TEMP || len < 6) return boot_fail(c, KEX_FAIL_AUTH, "the KEX Set echo wasn't under the temporary key");
        if (!(d[2] & 0x01) || (d[2] & 0xFC)) return boot_fail(c, KEX_FAIL_AUTH, "bad KEX Set echo");
        if (d[5] != b->granted) return boot_fail(c, KEX_FAIL_AUTH, "the device echoed other security levels");
        const uint8_t rep[] = {CC_SECURITY_2, S2_KEX_REPORT, (uint8_t)(b->kex[0] | 0x01), b->kex[1], b->kex[2], b->kex[3]};
        boot_send(c, n, rep, sizeof(rep), ZW_CMD_SEC_TEMP);
        b->state = ZW_BOOT_KEYS;
        b->deadline = c->now + BOOT_STEP_MS;
        return;
    }
    if (cmd == S2_NET_KEY_GET && b->state == ZW_BOOT_KEYS) {
        if (used != S2_KEY_TEMP || len < 3) return boot_fail(c, KEX_FAIL_AUTH, "key request not under the temporary key");
        uint8_t k = d[2];
        if (!k || (k & (k - 1)) || !(b->granted & k)) return boot_fail(c, KEX_FAIL_GET, "it asked for a key it wasn't granted");
        zw_s2_slot_t sl = zw_s2_slot_for(id, k);
        if (!have_key(c, sl)) return boot_fail(c, KEX_FAIL_GET, "no such key");
        b->current = k;
        uint8_t rep[19] = {CC_SECURITY_2, S2_NET_KEY_REPORT, k};
        memcpy(rep + 3, c->s2_pnk[sl], 16);
        boot_send(c, n, rep, sizeof(rep), ZW_CMD_SEC_TEMP);
        zw_wipe(rep, sizeof(rep));
        b->state = ZW_BOOT_VERIFY;
        b->deadline = c->now + BOOT_STEP_MS;
        return;
    }
    if (cmd == S2_NET_KEY_VERIFY && b->state == ZW_BOOT_VERIFY) {
        if (used != zw_s2_slot_for(id, b->current)) return boot_fail(c, KEX_FAIL_VERIFY, "it couldn't prove it has the key");
        b->pending &= (uint8_t)~b->current;
        /* back to the temporary key for the rest */
        zw_s2_reset_span(&c->s2, id);
        const uint8_t end[] = {CC_SECURITY_2, S2_TRANSFER_END, 0x02};
        boot_send(c, n, end, sizeof(end), ZW_CMD_SEC_TEMP);
        b->state = ZW_BOOT_KEYS;
        b->deadline = c->now + BOOT_STEP_MS;
        return;
    }
    if (cmd == S2_TRANSFER_END && b->state == ZW_BOOT_KEYS) {
        if (len < 3 || !(d[2] & 0x01)) return boot_fail(c, KEX_FAIL_VERIFY, "it ended the key exchange early");
        if (b->granted == b->pending) return boot_fail(c, 0, "it took none of the keys");
        boot_end(c, true, NULL);
        return;
    }
}

/* the keys a frame from this node may be under */
static int rx_candidates(const zw_ctrl_t *c, const zw_node_t *n, zw_s2_slot_t *out)
{
    int k = 0;
    uint16_t id = n->info.id;
    if (sec_boot_active(c, id)) {
        if (c->s2.temp_peer == id) out[k++] = S2_KEY_TEMP;
        if (c->boot.state == ZW_BOOT_VERIFY) out[k++] = zw_s2_slot_for(id, c->boot.current);
        return k;
    }
    /* only its highest key: lower ones are shared with weaker devices (every Unauthenticated
     * device has that key), so a frame under one could be forged in its name */
    zw_s2_slot_t sl = zw_s2_highest_slot(id, n->info.s2_granted);
    if (have_key(c, sl)) out[k++] = sl;
    return k;
}

bool sec_on_command(zw_ctrl_t *c, zw_node_t *n, const uint8_t *cmd, size_t len)
{
    if (len < 2 || cmd[0] != CC_SECURITY_2) return false;
    sec_sync(c);
    uint16_t id = n->info.id;
    switch (cmd[1]) {
    case S2_NONCE_GET:
        if (!n->info.s2_granted && !sec_boot_active(c, id)) return true; /* not ours to secure */
        send_nonce_report(c, n);
        return true;
    case S2_NONCE_REPORT:
        if (zw_s2_on_nonce_report(&c->s2, id, cmd, len)) node_s2_nonce(c, n);
        return true;
    case S2_MSG_ENCAP: {
        if (sec_boot_active(c, id) && c->boot.state == ZW_BOOT_PIN) {
            /* its KEX Set echo, under a key we can only make once the PIN is in: keep the one
             * that starts the SPAN, read it then */
            if (len > 3 && (cmd[3] & 0x01) && len <= sizeof(c->boot.held)) {
                memcpy(c->boot.held, cmd, len);
                c->boot.held_len = (uint8_t)len;
            }
            return true;
        }
        zw_s2_slot_t cands[4];
        int nc = rx_candidates(c, n, cands);
        if (!nc) return true;
        uint8_t plain[ZW_MAX_PAYLOAD];
        size_t pl = 0;
        zw_s2_slot_t used = S2_KEY_NONE;
        int r = zw_s2_decap(&c->s2, id, cmd, len, cands, nc, plain, sizeof(plain), &pl, &used);
        if (r == S2_OK) {
            if (pl >= 2 && plain[0] == CC_SECURITY_2) {
                on_secure_s2(c, n, plain, pl, used);
            } else if (pl >= 1 && used != S2_KEY_TEMP) {
                c->rx_secure = true;
                node_on_command(c, n, 0, plain, pl);
                c->rx_secure = false;
            }
            return true;
        }
        if (r == S2_DUPLICATE || r == S2_MALFORMED || r == S2_TOO_BIG) return true;
        n->s2_rx_fail++;
        if (sec_boot_active(c, id)) {
            if (c->boot.state == ZW_BOOT_ECHO && r == S2_AUTH_FAILED) {
                boot_fail(c, KEX_FAIL_DECRYPT, "the PIN didn't match the device");
                return true;
            }
        }
        /* we lost the SPAN (restart) or it did: give it a new nonce, it sends again */
        send_nonce_report(c, n);
        return true;
    }
    default:
        boot_on_plain(c, n, cmd, len);
        return true;
    }
}

bool sec_plain_ok(const zw_ctrl_t *c, const zw_node_t *n, uint8_t cc)
{
    if (!n->info.s2_granted) return true;
    /* Long Range devices send everything encrypted */
    if (n->info.id < 256 && (n->info.sec_flags & ZW_SEC_LIST)) return !has(n->info.sec_ccs, n->info.sec_cc_count, cc);
    /* before its secure list is known: only what any device sends plain */
    return cc == 0x5E || cc == 0x55 || cc == 0x56 || cc == 0x22 || cc == 0x00;
}

/* after its node info replaced the CC list: the secure ones are still supported */
void sec_merge_ccs(zw_node_t *n)
{
    for (uint8_t i = 0; i < n->info.sec_cc_count && n->info.cc_count < ZW_MAX_CCS; i++) {
        uint8_t cc = n->info.sec_ccs[i];
        if (!has(n->info.ccs, n->info.cc_count, cc)) {
            n->info.cc_versions[n->info.cc_count] = 0;
            n->info.ccs[n->info.cc_count++] = cc;
        }
    }
}

void zw_ctrl_s2_prompt_dsk(const zw_ctrl_t *c, char out[48])
{
    zw_dsk_to_str(c->boot.node_pub, out);
    memcpy(out, "xxxxx", 5);
}

static bool parse_pin(const char *s, uint16_t *pin)
{
    while (*s == ' ') s++;
    unsigned v = 0;
    int n = 0;
    while (*s >= '0' && *s <= '9' && n < 6) v = v * 10 + (unsigned)(*s++ - '0'), n++;
    while (*s == ' ' || *s == '-') s++;
    if (n != 5 || v > 0xFFFF || *s) return false;
    *pin = (uint16_t)v;
    return true;
}

zw_status_t zw_ctrl_s2_pin(zw_ctrl_t *c, const char *pin)
{
    zw_s2_boot_t *b = &c->boot;
    uint16_t v;
    if (b->state != ZW_BOOT_PIN) return ZW_ERR_INVALID;
    if (!pin || !parse_pin(pin, &v)) {
        uint8_t dsk[16];
        if (!pin || !zw_dsk_parse(pin, dsk)) return ZW_ERR_INVALID;
        v = zw_dsk_pin(dsk);
    }
    b->node_pub[0] = (uint8_t)(v >> 8);
    b->node_pub[1] = (uint8_t)v;
    ctrl_log(c, b->node, "node %u: PIN entered", b->node);
    finish_ecdh(c);
    zw_node_t *n = zw_ctrl_node(c, b->node);
    if (n && b->state == ZW_BOOT_ECHO && b->held_len) {
        uint8_t f[sizeof(b->held)];
        size_t fl = b->held_len;
        memcpy(f, b->held, fl);
        b->held_len = 0;
        sec_on_command(c, n, f, fl);
    }
    return ZW_OK;
}

zw_status_t zw_ctrl_s2_cancel(zw_ctrl_t *c)
{
    if (c->boot.state == ZW_BOOT_IDLE) return ZW_ERR_INVALID;
    boot_fail(c, KEX_FAIL_CANCEL, "cancelled");
    return ZW_OK;
}

zw_status_t zw_ctrl_s2_preset(zw_ctrl_t *c, const char *s)
{
    zw_s2_boot_t *b = &c->boot;
    if (!s || !*s) {
        b->next_set = false;
        return ZW_OK;
    }
    uint16_t pin;
    zw_qr_info_t q;
    if (parse_pin(s, &pin)) {
        b->next_set = true;
        b->next_full = false;
        b->next_pin = pin;
        return ZW_OK;
    }
    if (zw_dsk_parse(s, b->next_dsk)) {
        b->next_set = true;
        b->next_full = true;
        return ZW_OK;
    }
    if (zw_qr_parse(s, &q, NULL)) {
        memcpy(b->next_dsk, q.dsk, 16);
        b->next_set = true;
        b->next_full = true;
        return ZW_OK;
    }
    return ZW_ERR_INVALID;
}

void sec_poll(zw_ctrl_t *c)
{
    zw_s2_boot_t *b = &c->boot;
    if (b->state == ZW_BOOT_IDLE || (int32_t)(c->now - b->deadline) < 0) return;
    if (!zw_ctrl_node(c, b->node)) {
        boot_end(c, false, "the device was removed");
        return;
    }
    boot_fail(c, b->state == ZW_BOOT_PIN ? KEX_FAIL_CANCEL : 0,
              b->state == ZW_BOOT_PIN ? "no PIN was entered in time" : "the device stopped answering during the key exchange");
}

uint32_t sec_next_timeout(const zw_ctrl_t *c)
{
    if (c->boot.state == ZW_BOOT_IDLE) return UINT32_MAX;
    int32_t d = (int32_t)(c->boot.deadline - c->now);
    return d < 0 ? 0 : (uint32_t)d;
}

void sec_on_node_deleted(zw_ctrl_t *c, uint16_t id)
{
    zw_s2_reset_span(&c->s2, id);
    for (int i = 0; i < c->prov_count; i++)
        if (c->prov[i].node_id == id) c->prov[i].node_id = 0;
}

/* ------------------------------------------------------------------------- */
/* SmartStart                                                                 */

static bool smart_wanted(const zw_ctrl_t *c)
{
    if (c->state != ZW_CTRL_READY || c->incl_state != ZW_INCL_IDLE || c->boot.state != ZW_BOOT_IDLE) return false;
    if (zw_ctrl_nvm_busy(c) || !c->s2_key_mask) return false;
    for (int i = 0; i < c->prov_count; i++)
        if (c->prov[i].active && !c->prov[i].node_id) return true;
    return false;
}

void sec_smart_listen(zw_ctrl_t *c)
{
    bool want = smart_wanted(c);
    if (want == c->smart_listen) return;
    zw_request_t req;
    zw_request_init(&req, FUNC_ADD_NODE);
    req.payload[0] = want ? (ADD_NODE_SMART_START_LISTEN | ADD_NODE_OPT_NETWORK_WIDE) : ADD_NODE_STOP;
    req.payload[1] = 0;
    req.len = 2;
    req.expect_response = false;
    if (ctrl_submit(c, &req) != ZW_OK) return;
    if (want != c->smart_listen) ctrl_log(c, 0, want ? "SmartStart: listening for listed devices" : "SmartStart: not listening");
    c->smart_listen = want;
}

void sec_smart_update(zw_ctrl_t *c, uint8_t status, const uint8_t *p, size_t len)
{
    /* [status, node id, rx status, NWI home id x4, cc len, basic, generic, specific, ccs] */
    uint16_t id;
    size_t k = get_node_id(c, p + 1, len - 1, &id);
    if (!k || 1 + k + 1 + 4 > len) return;
    const uint8_t *nwi = p + 1 + k + 1;
    bool lr = status == UPDATE_SMART_START_LR_HOME_ID;
    int found = -1;
    for (int i = 0; i < c->prov_count; i++) {
        uint8_t h[4];
        zw_dsk_nwi_home_id(c->prov[i].dsk, h);
        if (memcmp(h, nwi, 4) == 0 && (c->prov[i].protocol == 1) == lr) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        /* someone else's device, or not on our list (or listed for the other radio) */
        static uint32_t last_said;
        if (!last_said || c->now - last_said > 60000u) {
            last_said = c->now ? c->now : 1;
            ctrl_log(c, 0, "SmartStart: heard a device asking to join%s that isn't on the list", lr ? " over Long Range" : "");
        }
        return;
    }
    zw_prov_t *e = &c->prov[found];
    if (!e->active) return;
    if (c->incl_state != ZW_INCL_IDLE || c->boot.state != ZW_BOOT_IDLE) return;
    uint8_t auth[4];
    zw_dsk_auth_home_id(e->dsk, auth);
    if (ctrl_start_smart(c, nwi, auth, lr) == ZW_OK) {
        c->incl_prov = (int8_t)found;
        c->smart_listen = false;
        ctrl_log(c, 0, "SmartStart: %s asked to join%s, adding it", e->name[0] ? e->name : "a listed device",
                 lr ? " over Long Range" : "");
    }
}

static int prov_find(const zw_ctrl_t *c, const uint8_t dsk[16])
{
    for (int i = 0; i < c->prov_count; i++)
        if (memcmp(c->prov[i].dsk, dsk, 16) == 0) return i;
    return -1;
}

zw_status_t zw_ctrl_prov_add(zw_ctrl_t *c, const zw_prov_t *e)
{
    int i = prov_find(c, e->dsk);
    if (i < 0) {
        if (c->prov_count >= ZW_MAX_PROV) return ZW_ERR_QUEUE_FULL;
        i = c->prov_count++;
        c->prov[i] = *e;
        c->prov[i].node_id = 0;
    } else {
        uint16_t node = c->prov[i].node_id;
        c->prov[i] = *e;
        c->prov[i].node_id = node;
    }
    if (c->prov[i].protocol == 1) c->prov[i].classes &= (S2_CLASS_AUTH | S2_CLASS_ACCESS);
    if (c->hooks.save_prov) c->hooks.save_prov(c->hooks.ctx, c->prov, c->prov_count);
    sec_smart_listen(c);
    return ZW_OK;
}

zw_status_t zw_ctrl_prov_remove(zw_ctrl_t *c, const uint8_t dsk[16])
{
    int i = prov_find(c, dsk);
    if (i < 0) return ZW_ERR_INVALID;
    memmove(&c->prov[i], &c->prov[i + 1], (size_t)(c->prov_count - i - 1) * sizeof(zw_prov_t));
    c->prov_count--;
    if (c->hooks.save_prov) c->hooks.save_prov(c->hooks.ctx, c->prov, c->prov_count);
    sec_smart_listen(c);
    return ZW_OK;
}

void zw_ctrl_prov_restore(zw_ctrl_t *c, const zw_prov_t *list, uint8_t count)
{
    if (count > ZW_MAX_PROV) count = ZW_MAX_PROV;
    memcpy(c->prov, list, count * sizeof(zw_prov_t));
    c->prov_count = count;
}
