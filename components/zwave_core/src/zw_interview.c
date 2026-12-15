/*
 * Node interview (non-secure).
 *
 * protocol info -> node info (NIF) -> [S2 secure CCs] -> manufacturer -> version -> CC versions -> Z-Wave+ ->
 * endpoints -> endpoint capabilities -> wake-up setup -> lifeline association -> values -> done
 *
 * Each stage enqueues commands on the node queue followed by a barrier whose callback
 * advances to the next stage, so the interview naturally pauses while a sleeping node
 * sleeps and resumes when it wakes. A failed Get doesn't stop the interview.
 */
#include <string.h>

#include "zw_internal.h"
#include "zw_s2.h"

static void run_stage(zw_ctrl_t *c, zw_node_t *n);

const char *zw_interview_stage_str(uint8_t stage)
{
    static const char *names[] = {"protocol info", "node info",  "security", "manufacturer", "version",
                                  "cc versions",   "z-wave+",    "endpoints",    "endpoint caps",
                                  "endpoint cc versions",       "wake up",      "lifeline",
                                  "values",        "done"};
    return stage <= IV_DONE ? names[stage] : "?";
}

static void advance(zw_ctrl_t *c, zw_node_t *n)
{
    n->interview_stage++;
    n->interview_index = 0;
    n->interview_attempts = 0;
    run_stage(c, n);
}

static void barrier_advance(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    uintptr_t stage = (uintptr_t)arg;
    if (res == ZW_CMD_ABORTED || n->info.state != ZW_NODE_INTERVIEWING) return;
    if (n->interview_stage != stage) return;
    advance(c, n);
}

/* The barrier always fits (node_enqueue keeps the last queue slot for it); should anything still
 * fail to enqueue, node_poll resumes the stage once the node's queue has drained. */
static void finish_stage(zw_ctrl_t *c, zw_node_t *n)
{
    node_barrier(c, n, barrier_advance, (void *)(uintptr_t)n->interview_stage);
}

void interview_start(zw_ctrl_t *c, zw_node_t *n, uint8_t stage)
{
    if (stage > IV_DONE) stage = IV_PROTOCOL_INFO;
    n->info.state = ZW_NODE_INTERVIEWING;
    n->interview_stage = stage;
    n->interview_index = 0;
    n->interview_attempts = 0;
    ctrl_emit(c, ZW_EVT_NODE_UPDATED, n->info.id, NULL, "node %u: interview from '%s'", n->info.id,
              zw_interview_stage_str(stage));
    run_stage(c, n);
}

/* ---- protocol info: controller-local query, not a node command ---- */
static void protocol_info_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_send_slot_t *slot = ctx;
    zw_ctrl_t *c = slot->c;
    zw_node_t *n = zw_ctrl_node(c, slot->node_id);
    if (!n || st == ZW_ERR_ABORTED || n->interview_stage != IV_PROTOCOL_INFO ||
        n->info.state != ZW_NODE_INTERVIEWING) {
        return;
    }
    if (st == ZW_OK && res && res->len >= 6) {
        n->info.capability = res->payload[0];
        n->info.security = res->payload[1];
        n->info.properties3 = res->payload[2];
        n->info.basic = res->payload[3];
        n->info.generic = res->payload[4];
        n->info.specific = res->payload[5];
    }
    if (zw_node_is_sleeping(n) && n->status == ZW_STATUS_UNKNOWN) {
        n->status = n->awake ? ZW_STATUS_AWAKE : ZW_STATUS_ASLEEP;
    }
    advance(c, n);
}

static void nif_done(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    if (res == ZW_CMD_ABORTED || n->interview_stage != IV_NODE_INFO) return;
    if (res == ZW_CMD_OK && n->info.cc_count > 0) {
        advance(c, n);
        return;
    }
    zw_cmd_t cmd = {.kind = ZW_CMD_KIND_NIF, .done = nif_done};
    if (res != ZW_CMD_OK && zw_node_is_sleeping(n)) {
        /* It went back to sleep before answering: ask again at its next wake-up rather than
         * burning the attempts in a second and finishing with no command classes. */
        ctrl_log(c, n->info.id, "node %u: no node info, assuming asleep; asking at next wake-up",
                 n->info.id);
        node_set_awake(c, n, false);
        node_enqueue(c, n, &cmd);
        return;
    }
    if (++n->interview_attempts < 3) {
        node_enqueue(c, n, &cmd);
        return;
    }
    ctrl_log(c, n->info.id, "node %u: no node info after 3 attempts; continuing without", n->info.id);
    advance(c, n);
}

/* ---- iterative stages ---- */
static void cc_version_next(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg);

static void send_next_cc_version(zw_ctrl_t *c, zw_node_t *n)
{
    while (n->interview_index < n->info.cc_count) {
        uint8_t cc = n->info.ccs[n->interview_index];
        /* Version CC itself and a few transport CCs don't need a version query. */
        if (cc == CC_MULTI_CMD || cc == CC_CRC16_ENCAP) {
            n->interview_index++;
            continue;
        }
        uint8_t cmd[] = {CC_VERSION, VERSION_CC_GET, cc};
        node_send(c, n, 0, cmd, sizeof(cmd), CC_VERSION, VERSION_CC_REPORT, cc_version_next, NULL);
        return;
    }
    advance(c, n);
}

static void cc_version_next(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    if (res == ZW_CMD_ABORTED || n->interview_stage != IV_CC_VERSIONS) return;
    n->interview_index++;
    send_next_cc_version(c, n);
}

static void ep_caps_next(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg);

/* An S2 device whose keys we don't know (its record was lost or wiped): ask it under each of
 * our keys, highest first; the one it answers under is what it holds. */
static const uint8_t probe_order[] = {S2_CLASS_ACCESS, S2_CLASS_AUTH, S2_CLASS_UNAUTH};

static bool sec_probe_wanted(const zw_ctrl_t *c, const zw_node_t *n)
{
    return zw_node_has_cc(n, 0, CC_SECURITY_2) && !(n->info.sec_flags & ZW_SEC_KNOWN) && c->s2_key_mask &&
           !sec_boot_active(c, n->info.id);
}

static void sec_probe_done(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg);

static void sec_probe_next(zw_ctrl_t *c, zw_node_t *n)
{
    bool lr = n->info.id >= 256;
    while (n->interview_index < sizeof(probe_order)) {
        uint8_t cls = probe_order[n->interview_index];
        zw_s2_slot_t sl = zw_s2_slot_for(n->info.id, cls);
        if (sl != S2_KEY_NONE && sl < S2_KEY_COUNT && (c->s2_key_mask & (1u << sl)) && !(lr && cls == S2_CLASS_UNAUTH)) {
            n->info.s2_granted = cls;
            n->info.sec_flags &= (uint8_t)~ZW_SEC_LIST;
            uint8_t cmd[] = {CC_SECURITY_2, S2_CMDS_SUPPORTED_GET};
            node_send(c, n, 0, cmd, 2, CC_SECURITY_2, S2_CMDS_SUPPORTED_REPORT, sec_probe_done, NULL);
            return;
        }
        n->interview_index++;
    }
    n->info.s2_granted = 0;
    n->info.sec_flags |= ZW_SEC_KNOWN;
    ctrl_log(c, n->info.id, "node %u: it answers under none of our keys: not secure", n->info.id);
    ctrl_save_node(c, n);
    advance(c, n);
}

static void sec_probe_done(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    if (res == ZW_CMD_ABORTED || n->interview_stage != IV_SECURITY) {
        if (!(n->info.sec_flags & ZW_SEC_KNOWN)) n->info.s2_granted = 0; /* only a guess: drop it */
        return;
    }
    if (n->info.sec_flags & ZW_SEC_LIST) {
        char names[64];
        n->info.sec_flags |= ZW_SEC_KNOWN;
        ctrl_log(c, n->info.id, "node %u: it answers under its %s key: secure", n->info.id,
                 zw_s2_class_names(n->info.s2_granted, names, sizeof(names)));
        ctrl_save_node(c, n);
        advance(c, n);
        return;
    }
    n->interview_index++;
    sec_probe_next(c, n);
}

/* Collect CCs that endpoints have but the root doesn't; their versions come next. */
static void collect_ep_only_ccs(zw_node_t *n)
{
    n->info.ep_only_count = 0;
    for (int e = 0; e < n->info.ep_count && e < ZW_MAX_ENDPOINTS; e++) {
        const zw_endpoint_t *ep = &n->info.ep[e];
        for (int i = 0; i < ep->cc_count; i++) {
            uint8_t cc = ep->ccs[i];
            if (zw_node_has_cc(n, 0, cc)) continue;
            bool dup = false;
            for (int k = 0; k < n->info.ep_only_count; k++) dup |= n->info.ep_only_ccs[k] == cc;
            if (dup || n->info.ep_only_count >= ZW_MAX_EP_ONLY_CCS) continue;
            n->info.ep_only_versions[n->info.ep_only_count] = 0;
            n->info.ep_only_ccs[n->info.ep_only_count++] = cc;
        }
    }
}

static void ep_cc_version_next(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    if (res == ZW_CMD_ABORTED || n->interview_stage != IV_EP_CC_VERSIONS) return;
    n->interview_index++;
    if (n->interview_index < n->info.ep_only_count) {
        uint8_t cmd[] = {CC_VERSION, VERSION_CC_GET, n->info.ep_only_ccs[n->interview_index]};
        node_send(c, n, 0, cmd, sizeof(cmd), CC_VERSION, VERSION_CC_REPORT, ep_cc_version_next, NULL);
        return;
    }
    advance(c, n);
}

static void send_next_ep_caps(zw_ctrl_t *c, zw_node_t *n)
{
    if (n->interview_index < n->info.ep_count) {
        uint8_t e = (uint8_t)(n->interview_index + 1);
        uint8_t cmd[] = {CC_MULTI_CHANNEL, MC_CAP_GET, e};
        if (!n->info.s2_granted) {
            node_send(c, n, 0, cmd, sizeof(cmd), CC_MULTI_CHANNEL, MC_CAP_REPORT, ep_caps_next, NULL);
            return;
        }
        /* the capability report lists only what the endpoint takes plain: ask it what it takes
         * encrypted too (after the report, which resets the list) */
        node_send(c, n, 0, cmd, sizeof(cmd), CC_MULTI_CHANNEL, MC_CAP_REPORT, NULL, NULL);
        uint8_t sg[] = {CC_SECURITY_2, S2_CMDS_SUPPORTED_GET};
        node_send(c, n, e, sg, sizeof(sg), CC_SECURITY_2, S2_CMDS_SUPPORTED_REPORT, ep_caps_next, NULL);
        return;
    }
    advance(c, n);
}

static void ep_caps_next(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    if (res == ZW_CMD_ABORTED || n->interview_stage != IV_ENDPOINT_CAPS) return;
    n->interview_index++;
    send_next_ep_caps(c, n);
}

uint32_t wakeup_clamp(const zw_node_t *n, uint32_t iv)
{
    if (!n->wu_max) return iv; /* capabilities unknown */
    if (iv < n->wu_min) iv = n->wu_min;
    if (iv > n->wu_max) iv = n->wu_max;
    if (n->wu_step) iv = n->wu_min + (iv - n->wu_min) / n->wu_step * n->wu_step;
    return iv;
}

static void wakeup_caps_done(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    if (res == ZW_CMD_ABORTED || n->interview_stage != IV_WAKEUP) return;
    uint32_t iv = n->info.wakeup_interval ? n->info.wakeup_interval : ZW_DEFAULT_WAKEUP_INTERVAL;
    iv = wakeup_clamp(n, iv);
    uint8_t own = (uint8_t)c->info.node_id;
    uint8_t cmd[] = {CC_WAKE_UP, WAKEUP_INTERVAL_SET, (uint8_t)(iv >> 16), (uint8_t)(iv >> 8),
                     (uint8_t)iv, own};
    node_send(c, n, 0, cmd, sizeof(cmd), 0, 0, NULL, NULL);
    n->info.wakeup_interval = iv;
    finish_stage(c, n);
}

static void wakeup_get_done(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    if (res == ZW_CMD_ABORTED || n->interview_stage != IV_WAKEUP) return;
    if (zw_node_cc_version(n, CC_WAKE_UP) >= 2) {
        uint8_t cmd[] = {CC_WAKE_UP, WAKEUP_CAPS_GET};
        if (node_send(c, n, 0, cmd, 2, CC_WAKE_UP, WAKEUP_CAPS_REPORT, wakeup_caps_done, NULL) == ZW_OK) return;
    }
    wakeup_caps_done(c, n, res, arg);
}

static void run_stage(zw_ctrl_t *c, zw_node_t *n)
{
    for (;;) {
        switch (n->interview_stage) {
        case IV_PROTOCOL_INFO: {
            zw_request_t req;
            zw_request_init(&req, FUNC_GET_NODE_PROTOCOL_INFO);
            req.len = (uint8_t)put_node_id(c, req.payload, n->info.id);
            req.done = protocol_info_done;
            if (ctrl_submit_slot(c, &req, n->info.id, 0, false) != ZW_OK) {
                n->interview_stage++;
                continue;
            }
            return;
        }
        case IV_NODE_INFO:
            if (n->info.cc_count > 0) break; /* already known (from inclusion) */
            {
                zw_cmd_t cmd = {.kind = ZW_CMD_KIND_NIF, .done = nif_done};
                node_enqueue(c, n, &cmd);
            }
            return;
        case IV_SECURITY:
            if (!(n->info.sec_flags & ZW_SEC_KNOWN) && sec_probe_wanted(c, n)) {
                n->info.s2_granted = 0;
                sec_probe_next(c, n);
                return;
            }
            if (!n->info.s2_granted) break;
            {
                uint8_t cmd[] = {CC_SECURITY_2, S2_CMDS_SUPPORTED_GET};
                node_send(c, n, 0, cmd, 2, CC_SECURITY_2, S2_CMDS_SUPPORTED_REPORT, NULL, NULL);
            }
            finish_stage(c, n);
            return;
        case IV_MANUFACTURER:
            if (!zw_node_has_cc(n, 0, CC_MANUFACTURER_SPECIFIC)) break;
            {
                uint8_t cmd[] = {CC_MANUFACTURER_SPECIFIC, MANUF_GET};
                node_send(c, n, 0, cmd, 2, CC_MANUFACTURER_SPECIFIC, MANUF_REPORT, NULL, NULL);
            }
            finish_stage(c, n);
            return;
        case IV_VERSION:
            if (!zw_node_has_cc(n, 0, CC_VERSION)) break;
            {
                uint8_t cmd[] = {CC_VERSION, VERSION_GET};
                node_send(c, n, 0, cmd, 2, CC_VERSION, VERSION_REPORT, NULL, NULL);
            }
            finish_stage(c, n);
            return;
        case IV_CC_VERSIONS:
            if (!zw_node_has_cc(n, 0, CC_VERSION)) break;
            send_next_cc_version(c, n);
            return;
        case IV_ZWPLUS:
            if (!zw_node_has_cc(n, 0, CC_ZWAVEPLUS_INFO)) break;
            {
                uint8_t cmd[] = {CC_ZWAVEPLUS_INFO, ZWPLUS_GET};
                node_send(c, n, 0, cmd, 2, CC_ZWAVEPLUS_INFO, ZWPLUS_REPORT, NULL, NULL);
            }
            finish_stage(c, n);
            return;
        case IV_ENDPOINTS:
            if (!zw_node_has_cc(n, 0, CC_MULTI_CHANNEL)) {
                n->info.ep_count = 0;
                break;
            }
            {
                uint8_t cmd[] = {CC_MULTI_CHANNEL, MC_EP_GET};
                node_send(c, n, 0, cmd, 2, CC_MULTI_CHANNEL, MC_EP_REPORT, NULL, NULL);
            }
            finish_stage(c, n);
            return;
        case IV_ENDPOINT_CAPS:
            if (n->info.ep_count == 0) break;
            send_next_ep_caps(c, n);
            return;
        case IV_EP_CC_VERSIONS:
            collect_ep_only_ccs(n);
            if (!n->info.ep_only_count || !zw_node_has_cc(n, 0, CC_VERSION)) break;
            {
                uint8_t cmd[] = {CC_VERSION, VERSION_CC_GET, n->info.ep_only_ccs[0]};
                node_send(c, n, 0, cmd, sizeof(cmd), CC_VERSION, VERSION_CC_REPORT, ep_cc_version_next, NULL);
            }
            return;
        case IV_WAKEUP:
            if (!zw_node_has_cc(n, 0, CC_WAKE_UP)) break;
            {
                uint8_t cmd[] = {CC_WAKE_UP, WAKEUP_INTERVAL_GET};
                node_send(c, n, 0, cmd, 2, CC_WAKE_UP, WAKEUP_INTERVAL_REPORT, wakeup_get_done, NULL);
            }
            return;
        case IV_ASSOCIATION: {
            uint8_t own = (uint8_t)c->info.node_id;
            bool mca = zw_node_has_cc(n, 0, CC_MULTI_CHANNEL_ASSOCIATION);
            bool assoc = zw_node_has_cc(n, 0, CC_ASSOCIATION);
            if (mca && n->info.ep_count > 0) {
                /* Endpoint-addressed lifeline: reports arrive multi-channel encapsulated. */
                uint8_t rm[] = {CC_MULTI_CHANNEL_ASSOCIATION, ASSOC_REMOVE, 1, own};
                node_send(c, n, 0, rm, sizeof(rm), 0, 0, NULL, NULL);
                uint8_t set[] = {CC_MULTI_CHANNEL_ASSOCIATION, ASSOC_SET, 1, 0x00, own, 0x00};
                node_send(c, n, 0, set, sizeof(set), 0, 0, NULL, NULL);
            } else if (assoc) {
                uint8_t set[] = {CC_ASSOCIATION, ASSOC_SET, 1, own};
                node_send(c, n, 0, set, sizeof(set), 0, 0, NULL, NULL);
            } else if (mca) {
                uint8_t set[] = {CC_MULTI_CHANNEL_ASSOCIATION, ASSOC_SET, 1, own};
                node_send(c, n, 0, set, sizeof(set), 0, 0, NULL, NULL);
            } else {
                break;
            }
            finish_stage(c, n);
            return;
        }
        case IV_VALUES:
            node_queue_value_gets(c, n);
            finish_stage(c, n);
            return;
        case IV_DONE:
        default:
            n->interview_stage = IV_DONE;
            n->info.state = ZW_NODE_READY;
            ctrl_save_node(c, n);
            ctrl_emit(c, ZW_EVT_NODE_UPDATED, n->info.id, NULL, "node %u: interview complete",
                      n->info.id);
            node_kick(c, n); /* sleeping node: sends No More Information */
            return;
        }
        n->interview_stage++;
        n->interview_index = 0;
        n->interview_attempts = 0;
    }
}

/* ---- initial / refresh value queries ---- */
static void queue_get(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, uint8_t cc, uint8_t get, uint8_t report)
{
    uint8_t cmd[] = {cc, get};
    node_send(c, n, ep, cmd, 2, cc, report, NULL, NULL);
}

void node_queue_value_gets(zw_ctrl_t *c, zw_node_t *n)
{
    for (uint8_t ep = 0; ep <= n->info.ep_count; ep++) {
        bool sw_bin = zw_node_has_cc(n, ep, CC_SWITCH_BINARY);
        bool sw_ml = zw_node_has_cc(n, ep, CC_SWITCH_MULTILEVEL);
        bool sensor = zw_node_has_cc(n, ep, CC_THERMOSTAT_MODE) || zw_node_has_cc(n, ep, CC_SENSOR_BINARY) ||
                      zw_node_has_cc(n, ep, CC_SENSOR_MULTILEVEL) ||
                      zw_node_has_cc(n, ep, CC_NOTIFICATION);
        /* Root of a multi-channel device usually mirrors endpoint 1: skip duplicates. */
        if (ep == 0 && n->info.ep_count > 0 && !zw_node_has_cc(n, 0, CC_BATTERY)) {
            continue;
        }
        if (sw_bin) queue_get(c, n, ep, CC_SWITCH_BINARY, CMD_GET, CMD_REPORT);
        if (sw_ml) queue_get(c, n, ep, CC_SWITCH_MULTILEVEL, CMD_GET, CMD_REPORT);
        if (!sw_bin && !sw_ml && !sensor && zw_node_has_cc(n, ep, CC_BASIC) && ep > 0) {
            queue_get(c, n, ep, CC_BASIC, CMD_GET, CMD_REPORT);
        }
        if (zw_node_has_cc(n, ep, CC_SENSOR_BINARY)) {
            queue_get(c, n, ep, CC_SENSOR_BINARY, CMD_GET, CMD_REPORT);
        }
        if (zw_node_has_cc(n, ep, CC_SENSOR_MULTILEVEL)) {
            if (zw_node_cc_version(n, CC_SENSOR_MULTILEVEL) >= 5) {
                /* supported sensor report triggers per-type Gets (see zw_cc.c) */
                uint8_t cmd[] = {CC_SENSOR_MULTILEVEL, 0x01};
                node_send(c, n, ep, cmd, 2, CC_SENSOR_MULTILEVEL, 0x02, NULL, NULL);
            } else {
                queue_get(c, n, ep, CC_SENSOR_MULTILEVEL, SENSOR_ML_GET, SENSOR_ML_REPORT);
            }
        }
        if (zw_node_has_cc(n, ep, CC_METER)) {
            if (zw_node_cc_version(n, CC_METER) >= 2) {
                uint8_t cmd[] = {CC_METER, 0x03};
                node_send(c, n, ep, cmd, 2, CC_METER, 0x04, NULL, NULL);
            } else {
                queue_get(c, n, ep, CC_METER, METER_GET, METER_REPORT);
            }
        }
        if (zw_node_has_cc(n, ep, CC_COLOR_SWITCH)) {
            /* the supported report triggers per-component Gets (see zw_cc.c) */
            uint8_t cmd[] = {CC_COLOR_SWITCH, COLOR_SUPPORTED_GET};
            node_send(c, n, ep, cmd, 2, CC_COLOR_SWITCH, COLOR_SUPPORTED_REPORT, NULL, NULL);
        }
        if (zw_node_has_cc(n, ep, CC_THERMOSTAT_MODE)) {
            queue_get(c, n, ep, CC_THERMOSTAT_MODE, THERMO_SUPPORTED_GET, THERMO_SUPPORTED_REPORT);
            queue_get(c, n, ep, CC_THERMOSTAT_MODE, CMD_GET, CMD_REPORT);
        }
        if (zw_node_has_cc(n, ep, CC_THERMOSTAT_FAN_MODE)) {
            queue_get(c, n, ep, CC_THERMOSTAT_FAN_MODE, THERMO_SUPPORTED_GET, THERMO_SUPPORTED_REPORT);
            queue_get(c, n, ep, CC_THERMOSTAT_FAN_MODE, CMD_GET, CMD_REPORT);
        }
        if (zw_node_has_cc(n, ep, CC_THERMOSTAT_FAN_STATE)) {
            queue_get(c, n, ep, CC_THERMOSTAT_FAN_STATE, CMD_GET, CMD_REPORT);
        }
        if (zw_node_has_cc(n, ep, CC_THERMOSTAT_OP_STATE)) {
            queue_get(c, n, ep, CC_THERMOSTAT_OP_STATE, CMD_GET, CMD_REPORT);
        }
        if (zw_node_has_cc(n, ep, CC_THERMOSTAT_SETPOINT)) {
            for (uint8_t type = 1; type <= 2; type++) {
                uint8_t get[] = {CC_THERMOSTAT_SETPOINT, CMD_GET, type};
                node_send(c, n, ep, get, sizeof(get), CC_THERMOSTAT_SETPOINT, CMD_REPORT, NULL, NULL);
            }
        }
        if (ep == 0 && zw_node_has_cc(n, 0, CC_BATTERY)) {
            queue_get(c, n, 0, CC_BATTERY, CMD_GET, CMD_REPORT);
        }
    }
    /* Root-only devices: Basic for anything that has no specific actuator/sensor CC. */
    if (n->info.ep_count == 0 && !zw_node_has_cc(n, 0, CC_SWITCH_BINARY) &&
        !zw_node_has_cc(n, 0, CC_SWITCH_MULTILEVEL) && !zw_node_has_cc(n, 0, CC_SENSOR_BINARY) &&
        !zw_node_has_cc(n, 0, CC_SENSOR_MULTILEVEL) && !zw_node_has_cc(n, 0, CC_NOTIFICATION) &&
        !zw_node_has_cc(n, 0, CC_METER) && !zw_node_has_cc(n, 0, CC_THERMOSTAT_MODE) &&
        !zw_node_has_cc(n, 0, CC_THERMOSTAT_SETPOINT) && zw_node_has_cc(n, 0, CC_BASIC)) {
        queue_get(c, n, 0, CC_BASIC, CMD_GET, CMD_REPORT);
    }
}
