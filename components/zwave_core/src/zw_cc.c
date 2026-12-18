/*
 * Command class handling: de-encapsulation, report parsing into the node value store,
 * and builders for user operations.
 */
#include <stdio.h>
#include <string.h>

#include "zw_internal.h"
#include "zw_s2.h"


int32_t cc_read_int(const uint8_t *p, uint8_t size)
{
    switch (size) {
    case 1: return (int8_t)p[0];
    case 2: return (int16_t)((p[0] << 8) | p[1]);
    case 4: return (int32_t)((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]);
    default: return 0;
    }
}

uint16_t crc16_ccitt(const uint8_t *data, size_t len, uint16_t crc)
{
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

void value_update(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, uint8_t cc, uint8_t prop, uint8_t prop2,
                  int32_t value, uint8_t precision, uint8_t scale, uint8_t size)
{
    zw_value_t *v = NULL;
    for (int i = 0; i < n->value_count; i++) {
        zw_value_t *x = &n->values[i];
        if (x->endpoint == ep && x->cc == cc && x->prop == prop && x->prop2 == prop2) {
            v = x;
            break;
        }
    }
    bool changed = true;
    bool key_event = cc == CC_CENTRAL_SCENE || cc == CC_SCENE_ACTIVATION; /* every key event counts */
    /* The first report of a state since boot (the startup refresh, or a restored value
     * reported again) says what the state is, not that it changed: it only seeds the rules'
     * edge state, so a reboot doesn't re-run automations. Events always count. */
    bool seed = !key_event && cc != CC_NOTIFICATION;
    if (v) {
        bool same = v->value == value && v->precision == precision && v->scale == scale;
        /* A saved value that changed while we were down (21.5 then, 21.6 now): seed the rules
         * with the saved one first, so only a real edge from it fires. */
        if (seed && v->restored && !same) rules_on_value(c, n, v, true);
        seed = seed && same && v->restored;
        changed = !same || v->restored || key_event;
    } else {
        if (n->value_count >= ZW_MAX_VALUES) return;
        v = &n->values[n->value_count++];
        memset(v, 0, sizeof(*v));
        v->endpoint = ep;
        v->cc = cc;
        v->prop = prop;
        v->prop2 = prop2;
    }
    v->value = value;
    v->precision = precision;
    v->scale = scale;
    v->size = size;
    v->restored = 0;
    v->updated = zw_ctrl_uptime_s(c);
    if (changed) {
        node_values_changed(c, n);
        ctrl_emit(c, ZW_EVT_VALUE, n->info.id, v, NULL);
        rules_on_value(c, n, v, seed);
    }
}

static void set_ep_ccs(zw_endpoint_t *e, const uint8_t *ccs, size_t len)
{
    e->cc_count = 0;
    for (size_t i = 0; i < len && e->cc_count < ZW_MAX_EP_CCS; i++) {
        if (ccs[i] == CC_MARK) break;
        if (ccs[i] >= 0xF1) { i++; continue; }
        e->ccs[e->cc_count++] = ccs[i];
    }
}

static void handle_supervision_get(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *d, size_t len)
{
    /* [0x6C, 0x01, flags|session, len, cmd...] */
    if (len < 4) return;
    uint8_t session = d[2] & 0x3F;
    uint8_t inner_len = d[3];
    if ((size_t)4 + inner_len > len) inner_len = (uint8_t)(len - 4);
    const uint8_t rep[] = {CC_SUPERVISION, SUPERVISION_REPORT, session, 0xFF /* SUCCESS */, 0x00};
    node_send_direct(c, n, ep, rep, sizeof(rep));
    /* A repeated session id shortly after is a retransmission (our report got lost): answer,
     * don't re-apply. Later it is a new command from a device that restarted its session
     * counter (battery change, power cycle): apply it. */
    if (n->sup_session_valid && n->sup_session == session && n->sup_session_ep == ep &&
        (uint32_t)(c->now - n->sup_at) < ZW_SUPERVISION_DUP_MS) {
        return;
    }
    n->sup_session = session;
    n->sup_session_ep = ep;
    n->sup_session_valid = true;
    n->sup_at = c->now;
    cc_handle(c, n, ep, d + 4, inner_len);
}

static void handle_multi_channel(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *d, size_t len)
{
    uint8_t cmd = d[1];
    switch (cmd) {
    case MC_CMD_ENCAP:
        if (len >= 4) {
            cc_handle(c, n, d[2] & 0x7F, d + 4, len - 4);
        }
        return; /* inner command does the report matching */
    case MC_EP_REPORT:
        if (len >= 4) {
            n->info.ep_flags = d[2];
            uint8_t count = d[3] & 0x7F;
            n->info.ep_count = count > ZW_MAX_ENDPOINTS ? ZW_MAX_ENDPOINTS : count;
        }
        break;
    case MC_CAP_REPORT:
        if (len >= 5) {
            uint8_t e = d[2] & 0x7F;
            if (e >= 1 && e <= ZW_MAX_ENDPOINTS) {
                zw_endpoint_t *x = &n->info.ep[e - 1];
                x->generic = d[3];
                x->specific = d[4];
                set_ep_ccs(x, d + 5, len - 5);
            }
        }
        break;
    default:
        break;
    }
    node_check_report(c, n, ep, CC_MULTI_CHANNEL, cmd);
}

static void handle_sensor_ml(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *d, size_t len)
{
    if (d[1] == 0x02 && len >= 3) { /* supported sensor report: query each type */
        int queued = 0;
        for (size_t i = 2; i < len && queued < 8; i++) {
            for (int b = 0; b < 8 && queued < 8; b++) {
                if (d[i] & (1 << b)) {
                    uint8_t type = (uint8_t)((i - 2) * 8 + b + 1);
                    /* ask in the scale the sensor reports in by itself (a sensor set to °F
                     * answers a plain Get in °C otherwise, and the unit flips back and forth) */
                    const zw_value_t *had = zw_node_value(n, ep, CC_SENSOR_MULTILEVEL, type, 0);
                    uint8_t get[] = {CC_SENSOR_MULTILEVEL, SENSOR_ML_GET, type,
                                     (uint8_t)(had ? (had->scale & 3) << 3 : 0x00)};
                    node_send(c, n, ep, get, sizeof(get), CC_SENSOR_MULTILEVEL, SENSOR_ML_REPORT, NULL,
                              NULL);
                    queued++;
                }
            }
        }
    } else if (d[1] == SENSOR_ML_REPORT && len >= 5) {
        uint8_t type = d[2];
        uint8_t precision = d[3] >> 5, scale = (d[3] >> 3) & 3, size = d[3] & 7;
        if ((size == 1 || size == 2 || size == 4) && len >= (size_t)4 + size) {
            value_update(c, n, ep, CC_SENSOR_MULTILEVEL, type, 0, cc_read_int(d + 4, size), precision,
                         scale, size);
        }
    }
}

static void handle_meter(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *d, size_t len)
{
    if (d[1] == 0x04 && len >= 4) { /* supported report */
        uint8_t mask = d[3] & 0x7F;
        int queued = 0;
        for (int s = 0; s < 7 && queued < 4; s++) {
            if (mask & (1 << s)) {
                uint8_t get[] = {CC_METER, METER_GET, (uint8_t)(s << 3)};
                node_send(c, n, ep, get, sizeof(get), CC_METER, METER_REPORT, NULL, NULL);
                queued++;
            }
        }
    } else if (d[1] == METER_REPORT && len >= 5) {
        uint8_t type = d[2] & 0x1F;
        uint8_t rate = (d[2] >> 5) & 3; /* 1 import, 2 export */
        uint8_t precision = d[3] >> 5, size = d[3] & 7;
        uint8_t scale = (uint8_t)(((d[2] >> 7) & 1) << 2 | ((d[3] >> 3) & 3));
        if ((size == 1 || size == 2 || size == 4) && len >= (size_t)4 + size) {
            if (scale == 7) {
                /* v4+: real scale in Scale2, after value, delta time and (if delta) previous value */
                size_t off = 4 + size;
                if (len >= off + 2) {
                    uint16_t delta = (uint16_t)(d[off] << 8 | d[off + 1]);
                    off += 2 + (delta ? size : 0);
                    if (len > off) scale = (uint8_t)(8 + (d[off] & 0x0F));
                }
            }
            /* prop2 keys the value: scale, plus bit 7 for export so both directions are kept */
            value_update(c, n, ep, CC_METER, type, (uint8_t)(scale | (rate == 2 ? 0x80 : 0)),
                         cc_read_int(d + 4, size), precision, scale, size);
        }
    }
}

/* Append unless listed already (a repeated multi-part report must not duplicate members). */
static void assoc_add_member(zw_assoc_group_t *g, uint16_t node, uint8_t ep, uint8_t mc)
{
    for (int k = 0; k < g->count; k++) {
        if (g->m[k].node == node && g->m[k].ep == ep && g->m[k].mc == mc) return;
    }
    if (g->count < ZW_MAX_ASSOC_MEMBERS) g->m[g->count++] = (zw_assoc_member_t){node, ep, mc};
}

/* Association / Multi Channel Association reports (both share the layout of the node list). */
static void assoc_report(zw_ctrl_t *c, zw_node_t *n, uint8_t cc, const uint8_t *d, size_t len)
{
    uint8_t cmd = d[1];
    if (cmd == ASSOC_GROUPINGS_REPORT && len >= 3) {
        n->info.assoc_groups = d[2];
        if (n->assoc_refreshing) {
            n->assoc_refreshing = false;
            uint8_t groups = d[2] < ZW_MAX_ASSOC_GROUPS ? d[2] : ZW_MAX_ASSOC_GROUPS;
            for (uint8_t g = 1; g <= groups; g++) {
                uint8_t get[] = {cc, ASSOC_GET, g};
                node_send(c, n, 0, get, sizeof(get), cc, ASSOC_REPORT, NULL, NULL);
                if (zw_node_has_cc(n, 0, CC_ASSOCIATION_GRP_INFO) && !n->assoc[g - 1].name[0]) {
                    uint8_t name[] = {CC_ASSOCIATION_GRP_INFO, AGI_NAME_GET, g};
                    node_send(c, n, 0, name, sizeof(name), CC_ASSOCIATION_GRP_INFO, AGI_NAME_REPORT, NULL, NULL);
                }
            }
        }
        return;
    }
    if (cmd != ASSOC_REPORT || len < 5 || d[2] == 0 || d[2] > ZW_MAX_ASSOC_GROUPS) return;
    zw_assoc_group_t *g = &n->assoc[d[2] - 1];
    if (!g->collecting) g->count = 0;
    g->valid = 1;
    g->max = d[3];
    g->collecting = d[4] > 0;
    bool mc = false;
    for (size_t i = 5; i < len; i++) {
        if (d[i] == 0x00 && cc == CC_MULTI_CHANNEL_ASSOCIATION && !mc) {
            mc = true;
            continue;
        }
        if (!mc) {
            assoc_add_member(g, d[i], 0, 0);
            continue;
        }
        if (i + 1 >= len) break;
        uint8_t node = d[i], ep = d[++i];
        if (ep & 0x80) { /* bit-addressed endpoints 1..7 */
            for (uint8_t b = 0; b < 7; b++) {
                if (ep & (1u << b)) assoc_add_member(g, node, (uint8_t)(b + 1), 1);
            }
        } else {
            assoc_add_member(g, node, ep, 1);
        }
    }
    ctrl_emit(c, ZW_EVT_NODE_UPDATED, n->info.id, NULL, NULL);
}

/* Many battery sensors (door/window, motion) report through Basic Set to the controller instead
 * of their Binary Sensor / Notification reports. For a sensor device that has Binary Sensor, the
 * Basic Set is that sensor's state (as Z-Wave JS maps it), so the binary sensor follows it. */
static void basic_set_to_sensor(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, uint8_t level)
{
    uint8_t g = n->info.generic;
    if (ep && ep <= n->info.ep_count && ep <= ZW_MAX_ENDPOINTS) g = n->info.ep[ep - 1].generic;
    if (g != 0x07 && g != 0x20 && g != 0x21 && g != 0xA1) return; /* not a sensor: Basic is its level */
    if (!zw_node_has_cc(n, ep, CC_SENSOR_BINARY) && !(ep && zw_node_has_cc(n, 0, CC_SENSOR_BINARY))) return;
    uint8_t prop = 0;
    for (int i = 0; i < n->value_count; i++) {
        if (n->values[i].cc == CC_SENSOR_BINARY && n->values[i].endpoint == ep) {
            prop = n->values[i].prop; /* the type the sensor reported before */
            break;
        }
    }
    value_update(c, n, ep, CC_SENSOR_BINARY, prop, 0, level ? 1 : 0, 0, 0, 1);
}

void cc_handle(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *d, size_t len)
{
    if (len < 1) return;
    uint8_t cc = d[0];
    uint8_t cmd = len > 1 ? d[1] : 0;
    if (len < 2 && cc != 0x00) return;

    switch (cc) {
    case CC_MULTI_CHANNEL:
        handle_multi_channel(c, n, ep, d, len);
        return;

    case CC_CRC16_ENCAP:
        if (cmd == CRC16_ENCAP && len >= 6) {
            uint16_t want = (uint16_t)(d[len - 2] << 8 | d[len - 1]);
            if (crc16_ccitt(d, len - 2, 0x1D0F) == want) {
                cc_handle(c, n, ep, d + 2, len - 4);
            } else {
                ctrl_log(c, n->info.id, "node %u: CRC16 mismatch, dropped", n->info.id);
            }
        }
        return;

    case CC_MULTI_CMD:
        if (cmd == MULTI_CMD_ENCAP && len >= 3) {
            size_t i = 3;
            for (int k = 0; k < d[2] && i < len; k++) {
                uint8_t l = d[i];
                if (i + 1 + l > len) break;
                cc_handle(c, n, ep, d + i + 1, l);
                i += 1u + l;
            }
        }
        return;

    case CC_SUPERVISION:
        if (cmd == SUPERVISION_GET) handle_supervision_get(c, n, ep, d, len);
        else if (cmd == SUPERVISION_REPORT && len >= 4 && n->q_count && n->in_flight) {
            /* the answer to the supervised Set we're waiting on (same session) */
            const zw_cmd_t *q = &n->queue[n->q_head];
            if (q->kind == ZW_CMD_KIND_SEND && q->expect_cc == CC_SUPERVISION && q->len >= 3 &&
                (q->data[2] & 0x3F) == (d[2] & 0x3F)) {
                n->sup_status = d[3];
                node_check_report(c, n, q->endpoint, CC_SUPERVISION, SUPERVISION_REPORT);
            }
        }
        return;

    case CC_SECURITY_2:
        /* an endpoint's secure CC list (S2 Commands Supported Report inside Multi Channel) */
        if (c->rx_secure && ep >= 1 && ep <= ZW_MAX_ENDPOINTS && cmd == S2_CMDS_SUPPORTED_REPORT) {
            zw_endpoint_t *x = &n->info.ep[ep - 1];
            for (size_t i = 2; i < len && x->cc_count < ZW_MAX_EP_CCS; i++) {
                uint8_t cc2 = d[i];
                if (cc2 == CC_MARK) break;
                if (cc2 >= 0xF1) { i++; continue; }
                bool dup = false;
                for (int k = 0; k < x->cc_count; k++) dup |= x->ccs[k] == cc2;
                if (!dup) x->ccs[x->cc_count++] = cc2;
            }
            ctrl_save_node(c, n);
            node_check_report(c, n, ep, CC_SECURITY_2, cmd);
        }
        return;
    case CC_SECURITY:
        ctrl_log(c, n->info.id, "node %u: S0 frame ignored (S0 isn't supported)", n->info.id);
        return;

    case CC_BASIC:
        if ((cmd == CMD_REPORT || cmd == CMD_SET) && len >= 3 && d[2] != 0xFE /* unknown */) {
            value_update(c, n, ep, CC_BASIC, 0, 0, d[2] == 0xFF ? 99 : d[2], 0, 0, 1);
            if (cmd == CMD_SET) {
                ctrl_emit(c, ZW_EVT_NOTIFICATION, n->info.id, NULL, "node %u ep %u: basic set %u",
                          n->info.id, ep, d[2]);
                basic_set_to_sensor(c, n, ep, d[2]);
            }
        }
        break;

    case CC_SWITCH_BINARY:
        if (cmd == CMD_REPORT && len >= 3 && d[2] != 0xFE) {
            value_update(c, n, ep, CC_SWITCH_BINARY, 0, 0, d[2] ? 1 : 0, 0, 0, 1);
        }
        break;

    case CC_SWITCH_MULTILEVEL:
        if (cmd == CMD_REPORT && len >= 3 && d[2] != 0xFE) {
            value_update(c, n, ep, CC_SWITCH_MULTILEVEL, 0, 0, d[2] == 0xFF ? 99 : d[2], 0, 0, 1);
        }
        break;

    case CC_SENSOR_BINARY:
        if (cmd == CMD_REPORT && len >= 3) {
            uint8_t type = len >= 4 ? d[3] : 0;
            value_update(c, n, ep, CC_SENSOR_BINARY, type, 0, d[2] ? 1 : 0, 0, 0, 1);
        }
        break;

    case CC_SENSOR_MULTILEVEL:
        handle_sensor_ml(c, n, ep, d, len);
        break;

    case CC_METER:
        handle_meter(c, n, ep, d, len);
        break;

    case CC_NOTIFICATION:
        if (cmd == NOTIFICATION_REPORT && len >= 3) {
            if (len >= 8 && d[6] != 0) {
                uint8_t type = d[6], event = d[7];
                value_update(c, n, ep, CC_NOTIFICATION, type, 0, event, 0, 0, 1);
                ctrl_emit(c, ZW_EVT_NOTIFICATION, n->info.id, NULL,
                          "node %u ep %u: notification type %u event %u", n->info.id, ep, type, event);
            } else if (len >= 4) {
                /* v1 alarm: type, level */
                value_update(c, n, ep, CC_NOTIFICATION, 0, d[2], d[3], 0, 0, 1);
                ctrl_emit(c, ZW_EVT_NOTIFICATION, n->info.id, NULL, "node %u ep %u: alarm %u level %u",
                          n->info.id, ep, d[2], d[3]);
            }
        }
        break;

    case CC_BATTERY:
        if (cmd == CMD_REPORT && len >= 3) {
            value_update(c, n, 0, CC_BATTERY, 0, 0, d[2] == 0xFF ? 0 : d[2], 0, 0, 1);
        }
        break;

    case CC_WAKE_UP:
        if (cmd == WAKEUP_INTERVAL_REPORT && len >= 5) {
            n->info.wakeup_interval = (uint32_t)d[2] << 16 | (uint32_t)d[3] << 8 | d[4];
        } else if (cmd == WAKEUP_CAPS_REPORT && len >= 14) {
            n->wu_min = (uint32_t)d[2] << 16 | (uint32_t)d[3] << 8 | d[4];
            n->wu_max = (uint32_t)d[5] << 16 | (uint32_t)d[6] << 8 | d[7];
            n->wu_step = (uint32_t)d[11] << 16 | (uint32_t)d[12] << 8 | d[13];
        } else if (cmd == WAKEUP_NOTIFICATION) {
            ctrl_log(c, n->info.id, "node %u woke up", n->info.id);
            node_set_awake(c, n, true);
            node_kick(c, n); /* empty queue + ready -> No More Information */
        }
        break;

    case CC_VERSION:
        if (cmd == VERSION_REPORT && len >= 7) {
            n->info.lib_type = d[2];
            n->info.proto_major = d[3];
            n->info.proto_minor = d[4];
            n->info.app_major = d[5];
            n->info.app_minor = d[6];
        } else if (cmd == VERSION_CC_REPORT && len >= 4) {
            for (int i = 0; i < n->info.cc_count; i++) {
                if (n->info.ccs[i] == d[2]) n->info.cc_versions[i] = d[3];
            }
            for (int i = 0; i < n->info.ep_only_count && i < ZW_MAX_EP_ONLY_CCS; i++) {
                if (n->info.ep_only_ccs[i] == d[2]) n->info.ep_only_versions[i] = d[3];
            }
        }
        break;

    case CC_MANUFACTURER_SPECIFIC:
        if (cmd == MANUF_REPORT && len >= 8) {
            n->info.manufacturer_id = (uint16_t)(d[2] << 8 | d[3]);
            n->info.product_type = (uint16_t)(d[4] << 8 | d[5]);
            n->info.product_id = (uint16_t)(d[6] << 8 | d[7]);
        }
        break;

    case CC_ZWAVEPLUS_INFO:
        if (cmd == ZWPLUS_REPORT && len >= 7) {
            n->info.zwplus_version = d[2];
            n->info.zwplus_role = d[3];
            n->info.zwplus_node_type = d[4];
            n->info.zwplus_icon = (uint16_t)(d[5] << 8 | d[6]);
        }
        break;

    case CC_ASSOCIATION:
    case CC_MULTI_CHANNEL_ASSOCIATION:
        if (ep == 0) assoc_report(c, n, cc, d, len);
        break;

    case CC_ASSOCIATION_GRP_INFO:
        if (ep == 0 && cmd == AGI_NAME_REPORT && len >= 4 && d[2] >= 1 && d[2] <= ZW_MAX_ASSOC_GROUPS) {
            char *name = n->assoc[d[2] - 1].name;
            size_t nl = d[3];
            if (nl > len - 4) nl = len - 4;
            if (nl > 23) nl = 23;
            for (size_t i = 0; i < nl; i++) name[i] = (d[4 + i] >= 0x20 && d[4 + i] < 0x7F) ? (char)d[4 + i] : '?';
            name[nl] = 0;
        }
        break;

    case CC_SCENE_ACTIVATION: /* older remotes/keypads: "scene N" sent to the lifeline */
        if (cmd == SCENE_ACTIVATION_SET && len >= 3 && d[2]) {
            value_update(c, n, ep, CC_SCENE_ACTIVATION, 0, 0, d[2], 0, 0, 1);
            ctrl_emit(c, ZW_EVT_NOTIFICATION, n->info.id, NULL, "node %u: scene %u activated", n->info.id, d[2]);
        }
        break;

    case CC_CENTRAL_SCENE:
        if (cmd == CENTRAL_SCENE_NOTIFICATION && len >= 5) {
            uint8_t key = d[3] & 0x07, scene = d[4];
            /* same sequence number shortly after: retransmission (later: the remote restarted) */
            if (n->scene_seq_valid && n->scene_seq == d[2] &&
                (uint32_t)(c->now - n->scene_at) < ZW_SCENE_DUP_MS) {
                break;
            }
            n->scene_seq = d[2];
            n->scene_seq_valid = true;
            n->scene_at = c->now;
            value_update(c, n, ep, CC_CENTRAL_SCENE, scene, 0, key, 0, 0, 1);
            ctrl_emit(c, ZW_EVT_NOTIFICATION, n->info.id, NULL,
                      "node %u: scene %u key attribute %u", n->info.id, scene, key);
        }
        break;

    case CC_CONFIGURATION:
        if (cmd == CONFIG_REPORT && len >= 5) {
            uint8_t size = d[3] & 7;
            if ((size == 1 || size == 2 || size == 4) && len >= (size_t)4 + size) {
                value_update(c, n, ep, CC_CONFIGURATION, d[2], 0, cc_read_int(d + 4, size), 0, 0, size);
            }
        }
        break;

    case CC_THERMOSTAT_MODE:
    case CC_THERMOSTAT_FAN_MODE:
        if (cmd == CMD_REPORT && len >= 3) {
            value_update(c, n, ep, cc, 0, 0, d[2] & (cc == CC_THERMOSTAT_MODE ? 0x1F : 0x0F), 0, 0, 1);
        } else if (cmd == THERMO_SUPPORTED_REPORT && len >= 3) {
            /* bit n of the bit mask = mode n (up to 31) */
            uint32_t mask = 0;
            for (size_t i = 2; i < len && i < 6; i++) mask |= (uint32_t)d[i] << (8 * (i - 2));
            value_update(c, n, ep, cc, THERMO_PROP_SUPPORTED, 0, (int32_t)(mask & 0x7FFFFFFF), 0, 0, 4);
        }
        break;

    case CC_THERMOSTAT_FAN_STATE:
        if (cmd == CMD_REPORT && len >= 3) {
            value_update(c, n, ep, CC_THERMOSTAT_FAN_STATE, 0, 0, d[2] & 0x0F, 0, 0, 1);
        }
        break;

    case CC_COLOR_SWITCH:
        if (cmd == COLOR_SUPPORTED_REPORT && len >= 4) {
            uint16_t mask = (uint16_t)(d[2] | d[3] << 8);
            /* warm white, cold white, red, green, blue: the rest are rare and not shown */
            for (uint8_t id = 0; id <= 4; id++) {
                if (!(mask & (1u << id))) continue;
                uint8_t get[] = {CC_COLOR_SWITCH, COLOR_GET, id};
                node_send(c, n, ep, get, sizeof(get), CC_COLOR_SWITCH, COLOR_REPORT, NULL, NULL);
            }
        } else if (cmd == COLOR_REPORT && len >= 4 && d[2] <= 4) {
            value_update(c, n, ep, CC_COLOR_SWITCH, d[2], 0, d[3], 0, 0, 1);
        }
        break;

    case CC_THERMOSTAT_OP_STATE:
        if (cmd == CMD_REPORT && len >= 3) {
            value_update(c, n, ep, CC_THERMOSTAT_OP_STATE, 0, 0, d[2] & 0x0F, 0, 0, 1);
        }
        break;

    case CC_THERMOSTAT_SETPOINT:
        if (cmd == CMD_REPORT && len >= 5) {
            uint8_t type = d[2] & 0x0F;
            uint8_t precision = d[3] >> 5, scale = (d[3] >> 3) & 3, size = d[3] & 7;
            if (type && (size == 1 || size == 2 || size == 4) && len >= (size_t)4 + size) {
                value_update(c, n, ep, CC_THERMOSTAT_SETPOINT, type, 0, cc_read_int(d + 4, size), precision,
                             scale, size);
            }
        }
        break;

    case CC_DEVICE_RESET_LOCALLY:
        if (cmd == DEVICE_RESET_LOCALLY_NOTIF) {
            ctrl_log(c, n->info.id, "node %u was factory reset locally; remove it as failed node",
                     n->info.id);
            node_set_status(c, n, ZW_STATUS_DEAD);
        }
        break;

    default:
        break;
    }
    node_check_report(c, n, ep, cc, cmd);
}

/* ------------------------------------------------------------------------- */
/* user operations                                                            */

static zw_node_t *ready_node(zw_ctrl_t *c, uint16_t id)
{
    if (c->state != ZW_CTRL_READY) return NULL;
    return zw_ctrl_node(c, id);
}

zw_status_t zw_ctrl_set_value(zw_ctrl_t *c, uint16_t node_id, uint8_t ep, uint8_t cc, uint8_t prop,
                              int32_t value, uint8_t size)
{
    zw_node_t *n = ready_node(c, node_id);
    if (!n) return ZW_ERR_INVALID;
    if (ep > n->info.ep_count) return ZW_ERR_INVALID;
    uint8_t cmd[12];
    uint8_t len = 0;
    switch (cc) {
    case CC_BASIC:
    case CC_SWITCH_MULTILEVEL: {
        uint8_t v = value >= 255 ? 0xFF : value < 0 ? 0 : value > 99 ? 99 : (uint8_t)value;
        cmd[0] = cc;
        cmd[1] = CMD_SET;
        cmd[2] = v;
        len = 3;
        if (cc == CC_SWITCH_MULTILEVEL && zw_node_cc_version(n, cc) >= 2) {
            cmd[len++] = 0x00; /* duration: instantly, so the confirming Get sees the target */
        }
        break;
    }
    case CC_SWITCH_BINARY:
        cmd[0] = cc;
        cmd[1] = CMD_SET;
        cmd[2] = value ? 0xFF : 0x00;
        len = 3;
        break;
    case CC_CONFIGURATION:
        if (size != 1 && size != 2 && size != 4) return ZW_ERR_INVALID;
        cmd[0] = CC_CONFIGURATION;
        cmd[1] = CONFIG_SET;
        cmd[2] = prop;
        cmd[3] = size;
        len = 4;
        for (int i = size - 1; i >= 0; i--) cmd[len++] = (uint8_t)((uint32_t)value >> (8 * i));
        break;
    case CC_COLOR_SWITCH: {
        cmd[0] = CC_COLOR_SWITCH;
        cmd[1] = COLOR_SET;
        if (prop == COLOR_RGB) {
            if (value < 0 || value > 0xFFFFFF) return ZW_ERR_INVALID;
            cmd[2] = 3;
            cmd[3] = 2; cmd[4] = (uint8_t)(value >> 16);
            cmd[5] = 3; cmd[6] = (uint8_t)(value >> 8);
            cmd[7] = 4; cmd[8] = (uint8_t)value;
            len = 9;
        } else {
            if (prop > 8 || value < 0 || value > 255) return ZW_ERR_INVALID;
            cmd[2] = 1;
            cmd[3] = prop;
            cmd[4] = (uint8_t)value;
            len = 5;
        }
        if (zw_node_cc_version(n, CC_COLOR_SWITCH) >= 2) cmd[len++] = 0x00; /* duration: instantly */
        break;
    }
    case CC_THERMOSTAT_MODE:
    case CC_THERMOSTAT_FAN_MODE:
        if (prop != 0 || value < 0 || value > (cc == CC_THERMOSTAT_MODE ? 31 : 15)) return ZW_ERR_INVALID;
        cmd[0] = cc;
        cmd[1] = CMD_SET;
        cmd[2] = (uint8_t)value; /* fan mode v3+: bit 7 (off) clear */
        len = 3;
        break;
    case CC_THERMOSTAT_SETPOINT: {
        /* value in tenths of a degree, in the unit the device last reported (C/F) */
        if (prop == 0 || prop > 15 || value < -32768 || value > 32767) return ZW_ERR_INVALID;
        const zw_value_t *cur = zw_node_value(n, ep, CC_THERMOSTAT_SETPOINT, prop, 0);
        uint8_t scale = cur ? cur->scale : 0;
        cmd[0] = CC_THERMOSTAT_SETPOINT;
        cmd[1] = CMD_SET;
        cmd[2] = prop;
        cmd[3] = (uint8_t)(1 << 5 | scale << 3 | 2); /* precision 1, size 2 */
        cmd[4] = (uint8_t)((uint16_t)value >> 8);
        cmd[5] = (uint8_t)value;
        len = 6;
        break;
    }
    case CC_WAKE_UP: {
        if (value < 0 || value > 0xFFFFFF) return ZW_ERR_INVALID;
        uint32_t iv = wakeup_clamp(n, (uint32_t)value);
        uint8_t s[] = {CC_WAKE_UP, WAKEUP_INTERVAL_SET, (uint8_t)(iv >> 16), (uint8_t)(iv >> 8),
                       (uint8_t)iv, (uint8_t)c->info.node_id};
        memcpy(cmd, s, sizeof(s));
        len = sizeof(s);
        n->info.wakeup_interval = iv;
        ctrl_save_node(c, n);
        break;
    }
    default:
        return ZW_ERR_INVALID;
    }
    /* on/off, level and colour: the device confirms it carried the Set out (Supervision), so a
     * Set lost on the way (S2 frames crossing when toggled quickly) goes again rather than the
     * Get behind it overtaking it */
    bool supervise = (cc == CC_BASIC || cc == CC_SWITCH_BINARY || cc == CC_SWITCH_MULTILEVEL ||
                      cc == CC_COLOR_SWITCH) && !n->sup_off && zw_node_has_cc(n, 0, CC_SUPERVISION);
    zw_status_t st = supervise ? node_send_supervised(c, n, ep, cmd, len)
                               : node_send(c, n, ep, cmd, len, 0, 0, NULL, NULL);
    if (st != ZW_OK) return st;
    /* confirm */
    if (cc == CC_COLOR_SWITCH) {
        for (uint8_t id = prop == COLOR_RGB ? 2 : prop; id <= (prop == COLOR_RGB ? 4 : prop); id++) {
            uint8_t get[] = {CC_COLOR_SWITCH, COLOR_GET, id};
            node_send(c, n, ep, get, sizeof(get), CC_COLOR_SWITCH, COLOR_REPORT, NULL, NULL);
        }
    } else if (cc == CC_CONFIGURATION || cc == CC_THERMOSTAT_SETPOINT) {
        uint8_t get[] = {cc, cc == CC_CONFIGURATION ? CONFIG_GET : CMD_GET, prop};
        node_send(c, n, ep, get, sizeof(get), cc, cc == CC_CONFIGURATION ? CONFIG_REPORT : CMD_REPORT,
                  NULL, NULL);
    } else if (cc != CC_WAKE_UP) {
        uint8_t get[] = {cc, CMD_GET};
        node_send(c, n, ep, get, sizeof(get), cc, CMD_REPORT, NULL, NULL);
    }
    /* a new mode or fan setting starts or stops the heating and the fan: read what it does now */
    if (cc == CC_THERMOSTAT_MODE || cc == CC_THERMOSTAT_FAN_MODE) {
        static const uint8_t after[] = {CC_THERMOSTAT_OP_STATE, CC_THERMOSTAT_FAN_STATE};
        for (size_t i = 0; i < sizeof(after); i++) {
            if (!zw_node_has_cc(n, ep, after[i])) continue;
            uint8_t get[] = {after[i], CMD_GET};
            node_send(c, n, ep, get, sizeof(get), after[i], CMD_REPORT, NULL, NULL);
        }
    }
    return ZW_OK;
}

zw_status_t zw_ctrl_refresh(zw_ctrl_t *c, uint16_t node_id)
{
    zw_node_t *n = ready_node(c, node_id);
    if (!n) return ZW_ERR_INVALID;
    node_queue_value_gets(c, n);
    return ZW_OK;
}

zw_status_t zw_ctrl_reinterview(zw_ctrl_t *c, uint16_t node_id)
{
    zw_node_t *n = ready_node(c, node_id);
    if (!n) return ZW_ERR_INVALID;
    node_abort_all(c, n);
    zw_node_info_t keep = n->info;
    memset(&n->info, 0, sizeof(n->info));
    n->info.id = keep.id;
    memcpy(n->info.name, keep.name, sizeof(keep.name));
    memcpy(n->info.location, keep.location, sizeof(keep.location));
    /* its keys stay with it: what it was granted isn't something an interview can ask */
    n->info.s2_granted = (keep.sec_flags & ZW_SEC_KNOWN) ? keep.s2_granted : 0; /* else a probe's guess */
    n->info.sec_flags = keep.sec_flags;
    n->info.sec_cc_count = keep.sec_cc_count;
    memcpy(n->info.sec_ccs, keep.sec_ccs, sizeof(keep.sec_ccs));
    memcpy(n->info.dsk, keep.dsk, sizeof(keep.dsk));
    n->value_count = 0;
    node_values_changed(c, n);
    interview_start(c, n, IV_PROTOCOL_INFO);
    return ZW_OK;
}

void zw_utf8_copy(char *dst, size_t size, const char *src)
{
    if (!size) return;
    snprintf(dst, size, "%s", src);
    /* a cut in the middle of a multi-byte character leaves invalid UTF-8 (JSON, MQTT): drop it */
    size_t n = strlen(dst), i = n;
    while (i > 0 && ((unsigned char)dst[i - 1] & 0xC0) == 0x80) i--;
    if (i == 0) return;
    unsigned char lead = (unsigned char)dst[i - 1];
    size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    if (need > 1 && n - (i - 1) < need) dst[i - 1] = 0;
}

zw_status_t zw_ctrl_set_name(zw_ctrl_t *c, uint16_t node_id, const char *name, const char *location)
{
    zw_node_t *n = zw_ctrl_node(c, node_id);
    if (!n) return ZW_ERR_INVALID;
    if (name) zw_utf8_copy(n->info.name, sizeof(n->info.name), name);
    if (location) zw_utf8_copy(n->info.location, sizeof(n->info.location), location);
    ctrl_save_node(c, n);
    ctrl_emit(c, ZW_EVT_NODE_UPDATED, node_id, NULL, "node %u renamed", node_id);
    return ZW_OK;
}

static void ping_done(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    if (res == ZW_CMD_OK) {
        ctrl_log(c, n->info.id, "node %u: ping ok", n->info.id);
    } else if (res != ZW_CMD_ABORTED) {
        ctrl_log(c, n->info.id, "node %u: ping failed", n->info.id);
        if (!zw_node_is_sleeping(n)) node_set_status(c, n, ZW_STATUS_DEAD);
    }
}

zw_status_t zw_ctrl_ping(zw_ctrl_t *c, uint16_t node_id)
{
    zw_node_t *n = ready_node(c, node_id);
    if (!n) return ZW_ERR_INVALID;
    static const uint8_t nop[] = {0x00}; /* No Operation CC */
    return node_send(c, n, 0, nop, 1, 0, 0, ping_done, NULL);
}

zw_status_t zw_ctrl_identify(zw_ctrl_t *c, uint16_t node_id)
{
    zw_node_t *n = ready_node(c, node_id);
    if (!n || zw_node_cc_version(n, CC_INDICATOR) < 3) return ZW_ERR_INVALID;
    /* Indicator Set v3: Node Identify (0x50): on/off period 0.8 s, 3 cycles, on time 0.6 s */
    static const uint8_t cmd[] = {CC_INDICATOR, 0x01, 0x00, 0x03, 0x50, 0x03, 0x08, 0x50, 0x04, 0x03, 0x50, 0x05, 0x06};
    return node_send(c, n, 0, cmd, sizeof(cmd), 0, 0, NULL, NULL);
}

uint8_t zw_ctrl_assoc_cc(const zw_node_t *n)
{
    if (zw_node_has_cc(n, 0, CC_MULTI_CHANNEL_ASSOCIATION)) return CC_MULTI_CHANNEL_ASSOCIATION;
    if (zw_node_has_cc(n, 0, CC_ASSOCIATION)) return CC_ASSOCIATION;
    return 0;
}

static void groupings_done(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg)
{
    if (res != ZW_CMD_OK) n->assoc_refreshing = false; /* no report: don't stay "pending" */
}

zw_status_t zw_ctrl_assoc_refresh(zw_ctrl_t *c, uint16_t node_id)
{
    zw_node_t *n = ready_node(c, node_id);
    uint8_t cc = n ? zw_ctrl_assoc_cc(n) : 0;
    if (!cc) return ZW_ERR_INVALID;
    for (int g = 0; g < ZW_MAX_ASSOC_GROUPS; g++) n->assoc[g].collecting = 0;
    n->assoc_refreshing = true; /* the groupings report queues a get per group */
    uint8_t get[] = {cc, ASSOC_GROUPINGS_GET};
    return node_send(c, n, 0, get, sizeof(get), cc, ASSOC_GROUPINGS_REPORT, groupings_done, NULL);
}

zw_status_t zw_ctrl_assoc_change(zw_ctrl_t *c, uint16_t node_id, uint8_t group, uint16_t target,
                                 uint8_t target_ep, bool mc, bool add)
{
    zw_node_t *n = ready_node(c, node_id);
    uint8_t cc = n ? zw_ctrl_assoc_cc(n) : 0;
    /* association destinations are 8-bit node ids: Long Range nodes can't be targets */
    if (!cc || group == 0 || target == 0 || target > 232 || target_ep > 127) return ZW_ERR_INVALID;
    if (n->info.assoc_groups && group > n->info.assoc_groups) return ZW_ERR_INVALID;
    if (target_ep) mc = true;
    if (mc && cc != CC_MULTI_CHANNEL_ASSOCIATION) return ZW_ERR_INVALID;
    uint8_t cmd[6] = {cc, add ? ASSOC_SET : ASSOC_REMOVE, group};
    uint8_t len = 3;
    if (mc) {
        cmd[len++] = 0x00; /* marker: node/endpoint pairs follow */
        cmd[len++] = (uint8_t)target;
        cmd[len++] = target_ep;
    } else {
        cmd[len++] = (uint8_t)target;
    }
    zw_status_t st = node_send(c, n, 0, cmd, len, 0, 0, NULL, NULL);
    if (st != ZW_OK) return st;
    if (group <= ZW_MAX_ASSOC_GROUPS) {
        n->assoc[group - 1].collecting = 0;
        uint8_t get[] = {cc, ASSOC_GET, group};
        node_send(c, n, 0, get, sizeof(get), cc, ASSOC_REPORT, NULL, NULL);
    }
    return ZW_OK;
}

zw_status_t zw_ctrl_send_raw(zw_ctrl_t *c, uint16_t node_id, uint8_t ep, const uint8_t *data, uint8_t len)
{
    zw_node_t *n = ready_node(c, node_id);
    if (!n) return ZW_ERR_INVALID;
    return node_send(c, n, ep, data, len, 0, 0, NULL, NULL);
}
