/*
 * Controller core: startup sequence, unsolicited frame dispatch, inclusion/exclusion,
 * registry and recovery.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zw_internal.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
static void *node_alloc(void)
{
    /* Node objects are ~3 KB each: keep them out of internal SRAM when PSRAM exists. */
    return heap_caps_calloc_prefer(1, sizeof(zw_node_t), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
}
#else
static void *node_alloc(void) { return calloc(1, sizeof(zw_node_t)); }
#endif

static inline bool time_reached(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

/* ------------------------------------------------------------------------- */
/* helpers                                                                    */

void ctrl_emit(zw_ctrl_t *c, zw_event_type_t type, uint16_t node_id, const zw_value_t *v,
               const char *fmt, ...)
{
    if (type == ZW_EVT_NODE_ADDED || type == ZW_EVT_NODE_REMOVED) c->topology_changes++;
    if (!c->hooks.event) return;
    char text[192];
    text[0] = 0;
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(text, sizeof(text), fmt, ap);
        va_end(ap);
    }
    zw_event_t ev = {.type = type, .node_id = node_id, .value = v, .text = fmt ? text : NULL};
    c->hooks.event(c->hooks.ctx, &ev);
}

size_t put_node_id(const zw_ctrl_t *c, uint8_t *buf, uint16_t id)
{
    if (c->info.node_id_type == 2) {
        buf[0] = (uint8_t)(id >> 8);
        buf[1] = (uint8_t)id;
        return 2;
    }
    buf[0] = (uint8_t)id;
    return 1;
}

size_t get_node_id(const zw_ctrl_t *c, const uint8_t *buf, size_t avail, uint16_t *id)
{
    if (c->info.node_id_type == 2) {
        if (avail < 2) return 0;
        *id = (uint16_t)((buf[0] << 8) | buf[1]);
        return 2;
    }
    if (avail < 1) return 0;
    *id = buf[0];
    return 1;
}

bool ctrl_func_supported(const zw_ctrl_t *c, uint8_t func)
{
    if (func == 0) return false;
    return (c->info.func_bitmap[(func - 1) / 8] >> ((func - 1) % 8)) & 1;
}

bool ctrl_setup_supported(const zw_ctrl_t *c, uint8_t sub)
{
    if (sub == 0) return false;
    return (c->info.setup_bitmap[(sub - 1) / 8] >> ((sub - 1) % 8)) & 1;
}

zw_status_t ctrl_submit(zw_ctrl_t *c, const zw_request_t *req)
{
    zw_status_t st = zw_engine_submit(&c->engine, req);
    if (st != ZW_OK) {
        ctrl_log(c, 0, "serial api: submit func 0x%02x failed: %s", req->func_id, zw_status_str(st));
    }
    return st;
}

static void set_state(zw_ctrl_t *c, zw_ctrl_state_t st)
{
    if (c->state == st) return;
    c->state = st;
    ctrl_emit(c, ZW_EVT_CTRL_STATE, 0, NULL, "controller %s", zw_ctrl_state_str(st));
}

static void set_incl_state(zw_ctrl_t *c, zw_incl_state_t st, uint16_t node_id)
{
    c->incl_state = st;
    ctrl_emit(c, ZW_EVT_INCLUSION, node_id, NULL, "%s", zw_incl_state_str(st));
}

/* ------------------------------------------------------------------------- */
/* registry                                                                   */

zw_node_t *zw_ctrl_node(zw_ctrl_t *c, uint16_t id)
{
    for (int i = 0; i < c->node_count; i++) {
        if (c->nodes[i]->info.id == id) return c->nodes[i];
    }
    return NULL;
}

zw_node_t *ctrl_add_node(zw_ctrl_t *c, uint16_t id)
{
    zw_node_t *n = zw_ctrl_node(c, id);
    if (n) return n;
    if (c->node_count >= ZW_MAX_NODES || id == 0) return NULL;
    n = node_alloc();
    if (!n) return NULL;
    n->info.id = id;
    n->info.state = ZW_NODE_NEW;
    n->status = ZW_STATUS_UNKNOWN;
    /* keep sorted by id for stable listings */
    int pos = c->node_count;
    while (pos > 0 && c->nodes[pos - 1]->info.id > id) {
        c->nodes[pos] = c->nodes[pos - 1];
        pos--;
    }
    c->nodes[pos] = n;
    c->node_count++;
    return n;
}

void ctrl_delete_node(zw_ctrl_t *c, uint16_t id)
{
    for (int i = 0; i < c->node_count; i++) {
        zw_node_t *n = c->nodes[i];
        if (n->info.id != id) continue;
        if (c->hooks.node_deleting) c->hooks.node_deleting(c->hooks.ctx, c, n);
        node_abort_all(c, n);
        sec_on_node_deleted(c, id);
        memmove(&c->nodes[i], &c->nodes[i + 1], sizeof(c->nodes[0]) * (size_t)(c->node_count - i - 1));
        c->node_count--;
        c->nodes[c->node_count] = NULL;
        free(n);
        if (c->hooks.delete_node) c->hooks.delete_node(c->hooks.ctx, c->info.home_id, id);
        return;
    }
}

void ctrl_save_node(zw_ctrl_t *c, zw_node_t *n)
{
    if (c->hooks.save_node && c->info.home_id) {
        c->hooks.save_node(c->hooks.ctx, c->info.home_id, &n->info);
    }
}

void zw_ctrl_restore_radio(zw_ctrl_t *c, uint16_t node_id, const zw_radio_snap_t *r)
{
    zw_node_t *n = zw_ctrl_node(c, node_id);
    if (!n || !r || r->version != ZW_RADIO_VERSION) return;
    if (r->flags & ZW_RADIO_RSSI) {
        n->rssi = r->rssi;
        n->rssi_min = r->rssi_min;
        n->rssi_max = r->rssi_max;
        n->rssi_avg4 = r->rssi_avg4;
        n->rssi_valid = true;
    }
    if (r->flags & ZW_RADIO_ACK) n->ack_rssi = r->ack_rssi, n->ack_rssi_valid = true;
    if (r->flags & ZW_RADIO_NOISE) n->noise = r->noise, n->noise_valid = true;
    if (r->flags & ZW_RADIO_ROUTE) {
        n->route_valid = true;
        n->route_hops = r->route_hops > 4 ? 4 : r->route_hops;
        memcpy(n->route, r->route, sizeof(n->route));
        n->route_speed = r->route_speed;
        n->route_attempts = r->route_attempts;
    }
    n->rx_at = r->rx_at;
    n->tx_at = r->tx_at;
    n->radio_restored = true;
}

void zw_ctrl_flush_values(zw_ctrl_t *c)
{
    for (int i = 0; i < c->node_count; i++) {
        node_save_values(c, c->nodes[i]);
        node_save_radio(c, c->nodes[i]);
    }
}

void zw_ctrl_restore_values(zw_ctrl_t *c, uint16_t node_id, const zw_value_t *values, uint8_t count)
{
    zw_node_t *n = zw_ctrl_node(c, node_id);
    if (!n) return;
    if (count > ZW_MAX_VALUES) count = ZW_MAX_VALUES;
    memcpy(n->values, values, sizeof(zw_value_t) * count);
    for (int i = 0; i < count; i++) {
        n->values[i].restored = 1;
        n->values[i].updated = 0;
    }
    n->value_count = count;
}

_Static_assert(ZW_NODE_INFO_V4_DATA <= ZW_NODE_INFO_V4_SIZE, "v4 node record layout");

bool zw_node_info_upgrade(zw_node_info_t *out, const void *raw, size_t len, unsigned version)
{
    memset(out, 0, sizeof(*out));
    if (version == ZW_NODE_INFO_VERSION && len == sizeof(*out)) {
        memcpy(out, raw, sizeof(*out));
        return true;
    }
    if (version == 4 && len == ZW_NODE_INFO_V4_SIZE) {
        memcpy(out, raw, ZW_NODE_INFO_V4_DATA);
        return true;
    }
    return false;
}

void zw_ctrl_restore_node(zw_ctrl_t *c, const zw_node_info_t *info)
{
    zw_node_t *n = ctrl_add_node(c, info->id);
    if (!n) return;
    n->info = *info;
    n->info.name[ZW_NAME_LEN - 1] = 0;
    n->info.location[ZW_NAME_LEN - 1] = 0;
    if (n->info.cc_count > ZW_MAX_CCS) n->info.cc_count = ZW_MAX_CCS;
    if (n->info.ep_count > ZW_MAX_ENDPOINTS) n->info.ep_count = ZW_MAX_ENDPOINTS;
    for (int i = 0; i < ZW_MAX_ENDPOINTS; i++) {
        if (n->info.ep[i].cc_count > ZW_MAX_EP_CCS) n->info.ep[i].cc_count = ZW_MAX_EP_CCS;
    }
}

/* ------------------------------------------------------------------------- */
/* startup sequence                                                           */

enum {
    ST_CAPS = 0,
    ST_NVM_CLOSE,
    ST_RF_ON,
    ST_VERSION,
    ST_SETUP_SUPPORTED,
    ST_NODE_ID_TYPE,
    ST_TX_STATUS,
    ST_REGION,
    ST_MEMORY_ID,
    ST_CTRL_CAPS,
    ST_INIT_DATA,
    ST_LR_NODES,
    ST_PROTOCOL_INFO,
    ST_DONE,
};

static void startup_next(zw_ctrl_t *c);
static void startup_finish(zw_ctrl_t *c);

static void startup_fail(zw_ctrl_t *c, const char *what, zw_status_t st)
{
    ctrl_log(c, 0, "startup: %s failed (%s), retrying in 5 s", what, zw_status_str(st));
    set_state(c, ZW_CTRL_FAILED);
    c->startup_retry = true;
    c->startup_retry_at = c->now + 5000;
}

static void startup_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_ctrl_t *c = ctx;
    if (st == ZW_ERR_ABORTED || c->state != ZW_CTRL_STARTING) return;
    const uint8_t *p = res ? res->payload : NULL;
    size_t len = res ? res->len : 0;
    zw_ctrl_info_t *in = &c->info;

    switch (c->startup_step) {
    case ST_CAPS:
        if (st != ZW_OK || len < 8) {
            startup_fail(c, "GetSerialApiCapabilities", st);
            return;
        }
        in->app_version = p[0];
        in->app_revision = p[1];
        in->manufacturer_id = (uint16_t)(p[2] << 8 | p[3]);
        in->product_type = (uint16_t)(p[4] << 8 | p[5]);
        in->product_id = (uint16_t)(p[6] << 8 | p[7]);
        memset(in->func_bitmap, 0, sizeof(in->func_bitmap));
        memcpy(in->func_bitmap, p + 8, len - 8 > 32 ? 32 : len - 8);
        break;
    case ST_NVM_CLOSE:
    case ST_RF_ON:
        break; /* best effort: see startup_next */
    case ST_VERSION:
        if (st != ZW_OK || len < 2) {
            startup_fail(c, "GetVersion", st);
            return;
        }
        {
            size_t sl = strnlen((const char *)p, len - 1);
            if (sl >= sizeof(in->version)) sl = sizeof(in->version) - 1;
            memcpy(in->version, p, sl);
            in->version[sl] = 0;
            in->library_type = p[len - 1];
        }
        break;
    case ST_SETUP_SUPPORTED:
        memset(in->setup_bitmap, 0, sizeof(in->setup_bitmap));
        if (st == ZW_OK && len >= 2 && p[0] == SETUP_GET_SUPPORTED) {
            if (len > 2) {
                memcpy(in->setup_bitmap, p + 2, len - 2 > 32 ? 32 : len - 2);
                /* SDK < 7.19.1 put sub-command n at bit n instead of n-1 (as Z-Wave JS notes) */
                unsigned maj = 0, min = 0;
                if (sscanf(in->version, "Z-Wave %u.%u", &maj, &min) == 2 && maj == 7 && min < 19) {
                    for (int i = 0; i < 32; i++) {
                        in->setup_bitmap[i] = (uint8_t)(in->setup_bitmap[i] >> 1 |
                                                        (i < 31 ? (in->setup_bitmap[i + 1] & 1) << 7 : 0));
                    }
                }
            } else {
                for (int b = 0; b < 8; b++) {
                    if (p[1] & (1 << b)) {
                        uint8_t sub = (uint8_t)(1 << b);
                        in->setup_bitmap[(sub - 1) / 8] |= (uint8_t)(1 << ((sub - 1) % 8));
                    }
                }
            }
        }
        break;
    case ST_NODE_ID_TYPE:
        if (st == ZW_OK && len >= 2 && p[0] == SETUP_SET_NODE_ID_TYPE && p[1]) {
            in->node_id_type = 2;
        }
        break;
    case ST_TX_STATUS:
        in->tx_status_report = st == ZW_OK && len >= 2 && p[1];
        break;
    case ST_REGION:
        if (st == ZW_OK && len >= 2 && p[0] == SETUP_GET_RF_REGION) in->rf_region = p[1];
        break;
    case ST_MEMORY_ID:
        if (st != ZW_OK || len < 5) {
            startup_fail(c, "MemoryGetId", st);
            return;
        }
        in->home_id = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        /* The response length tells us which node ID encoding the controller uses. */
        if (len >= 6) {
            in->node_id_type = 2;
            in->node_id = (uint16_t)(p[4] << 8 | p[5]);
        } else {
            in->node_id_type = 1;
            in->node_id = p[4];
        }
        ctrl_log(c, 0, "home id %08lx, controller node %u, %u-bit node ids",
                 (unsigned long)in->home_id, in->node_id, in->node_id_type * 8);
        if (c->node_count == 0 && c->hooks.load_nodes) {
            c->hooks.load_nodes(c->hooks.ctx, c, in->home_id);
        }
        break;
    case ST_CTRL_CAPS:
        if (st == ZW_OK && len >= 1) {
            in->ctrl_caps = p[0];
            if (!(p[0] & (CTRL_CAPS_SECONDARY | CTRL_CAPS_SUC))) {
                ctrl_log(c, 0, "note: the stick is not SUC/SIS: new devices get no return route to it");
            }
        }
        break;
    case ST_INIT_DATA:
        if (st != ZW_OK || len < 3) {
            startup_fail(c, "GetSerialApiInitData", st);
            return;
        }
        in->api_version = p[0];
        in->api_caps = p[1];
        c->init_node_count = 0;
        {
            uint8_t blen = p[2];
            if ((size_t)blen + 3 > len) blen = (uint8_t)(len - 3);
            for (int i = 0; i < blen * 8; i++) {
                if (p[3 + i / 8] & (1 << (i % 8))) {
                    uint16_t id = (uint16_t)(i + 1);
                    if (id != in->node_id && c->init_node_count < ZW_MAX_NODES) {
                        c->init_node_ids[c->init_node_count++] = id;
                    }
                }
            }
            if ((size_t)3 + blen + 2 <= len) {
                in->chip_type = p[3 + blen];
                in->chip_version = p[4 + blen];
            }
        }
        c->lr_segment = 0;
        break;
    case ST_LR_NODES:
        /* [more, segment, len, bitmask...] */
        if (st == ZW_OK && len >= 3) {
            uint8_t more = p[0], seg = p[1], blen = p[2];
            if ((size_t)blen + 3 > len) blen = (uint8_t)(len - 3);
            for (int i = 0; i < blen * 8; i++) {
                if (p[3 + i / 8] & (1 << (i % 8))) {
                    uint16_t id = (uint16_t)(256 + seg * 1024 + i);
                    if (c->init_node_count < ZW_MAX_NODES) c->init_node_ids[c->init_node_count++] = id;
                }
            }
            if (more && c->lr_segment < 3) {
                c->lr_segment++;
                c->startup_step--; /* repeat this step for the next segment */
            }
        }
        c->startup_node_idx = 0;
        break;
    case ST_PROTOCOL_INFO: {
        uint16_t id = c->init_node_ids[c->startup_node_idx];
        zw_node_t *n = ctrl_add_node(c, id);
        if (n && st == ZW_OK && len >= 6) {
            n->info.capability = p[0];
            n->info.security = p[1];
            n->info.properties3 = p[2];
            n->info.basic = p[3];
            n->info.generic = p[4];
            n->info.specific = p[5];
        }
        c->startup_node_idx++;
        if (c->startup_node_idx < c->init_node_count) {
            c->startup_step--; /* repeat for next node */
        }
        break;
    }
    default:
        break;
    }
    (void)cb;
    c->startup_step++;
    startup_next(c);
}

static void startup_submit(zw_ctrl_t *c, uint8_t func, const uint8_t *pl, uint8_t len)
{
    zw_request_t req;
    zw_request_init(&req, func);
    if (len) memcpy(req.payload, pl, len);
    req.len = len;
    req.done = startup_done;
    req.ctx = c;
    if (ctrl_submit(c, &req) != ZW_OK) startup_fail(c, "submit", ZW_ERR_QUEUE_FULL);
}

static void startup_next(zw_ctrl_t *c)
{
    for (;;) {
        uint8_t pl[8];
        switch (c->startup_step) {
        case ST_CAPS:
            startup_submit(c, FUNC_GET_SERIAL_API_CAPS, NULL, 0);
            return;
        case ST_NVM_CLOSE:
            /* An NVM backup/restore cut short by an ESP reboot or a port reopen leaves the stick
             * (which keeps its power) with its NVM open and its radio off: undo both. */
            if (!ctrl_func_supported(c, FUNC_NVM_BACKUP_RESTORE)) break;
            pl[0] = NVM_OP_CLOSE;
            pl[1] = 0;
            pl[2] = 0;
            pl[3] = 0;
            startup_submit(c, FUNC_NVM_BACKUP_RESTORE, pl, 4);
            return;
        case ST_RF_ON:
            if (!ctrl_func_supported(c, FUNC_SET_RF_RECEIVE_MODE)) break;
            pl[0] = 1;
            startup_submit(c, FUNC_SET_RF_RECEIVE_MODE, pl, 1);
            return;
        case ST_VERSION:
            startup_submit(c, FUNC_GET_VERSION, NULL, 0);
            return;
        case ST_SETUP_SUPPORTED:
            if (!ctrl_func_supported(c, FUNC_SERIAL_API_SETUP)) break;
            pl[0] = SETUP_GET_SUPPORTED;
            startup_submit(c, FUNC_SERIAL_API_SETUP, pl, 1);
            return;
        case ST_NODE_ID_TYPE:
            if (!ctrl_setup_supported(c, SETUP_SET_NODE_ID_TYPE)) break;
            pl[0] = SETUP_SET_NODE_ID_TYPE;
            pl[1] = 2; /* 16-bit */
            startup_submit(c, FUNC_SERIAL_API_SETUP, pl, 2);
            return;
        case ST_TX_STATUS:
            if (!ctrl_setup_supported(c, SETUP_SET_TX_STATUS_REPORT)) break;
            pl[0] = SETUP_SET_TX_STATUS_REPORT;
            pl[1] = 0xFF;
            startup_submit(c, FUNC_SERIAL_API_SETUP, pl, 2);
            return;
        case ST_REGION:
            if (!ctrl_setup_supported(c, SETUP_GET_RF_REGION)) break;
            pl[0] = SETUP_GET_RF_REGION;
            startup_submit(c, FUNC_SERIAL_API_SETUP, pl, 1);
            return;
        case ST_MEMORY_ID:
            startup_submit(c, FUNC_MEMORY_GET_ID, NULL, 0);
            return;
        case ST_CTRL_CAPS:
            startup_submit(c, FUNC_GET_CONTROLLER_CAPS, NULL, 0);
            return;
        case ST_INIT_DATA:
            startup_submit(c, FUNC_GET_INIT_DATA, NULL, 0);
            return;
        case ST_LR_NODES:
            if (!ctrl_func_supported(c, FUNC_GET_LR_NODES)) {
                c->startup_node_idx = 0;
                break;
            }
            pl[0] = c->lr_segment;
            startup_submit(c, FUNC_GET_LR_NODES, pl, 1);
            return;
        case ST_PROTOCOL_INFO:
            if (c->startup_node_idx >= c->init_node_count) break;
            {
                size_t n = put_node_id(c, pl, c->init_node_ids[c->startup_node_idx]);
                startup_submit(c, FUNC_GET_NODE_PROTOCOL_INFO, pl, (uint8_t)n);
            }
            return;
        case ST_DONE:
        default:
            startup_finish(c);
            return;
        }
        c->startup_step++;
    }
}

static void startup_finish(zw_ctrl_t *c)
{
    /* Reconcile registry with the controller's node list. */
    for (int i = c->node_count - 1; i >= 0; i--) {
        uint16_t id = c->nodes[i]->info.id;
        bool present = false;
        for (int k = 0; k < c->init_node_count; k++) {
            if (c->init_node_ids[k] == id) present = true;
        }
        if (!present) {
            ctrl_log(c, id, "node %u no longer in controller, removing", id);
            ctrl_delete_node(c, id);
        }
    }
    c->recover_level = 0;
    set_state(c, ZW_CTRL_READY);
    ctrl_log(c, 0, "ready: %s, %d node(s), region %s", c->info.version, c->node_count,
             zw_region_str(c->info.rf_region));

    for (int i = 0; i < c->node_count; i++) {
        zw_node_t *n = c->nodes[i];
        if (zw_node_is_sleeping(n)) {
            n->status = ZW_STATUS_ASLEEP;
        }
        if (n->info.state != ZW_NODE_READY) {
            interview_start(c, n, n->info.state == ZW_NODE_NEW ? IV_NODE_INFO : n->interview_stage);
        } else if (!zw_node_is_sleeping(n)) {
            node_queue_value_gets(c, n);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* unsolicited frames                                                         */

/* The node is the one being added right now: incl_finish_add registers it (with its NIF) once
 * the add ends, so it must not be auto-added first and then deleted and re-added. */
static bool incl_pending(const zw_ctrl_t *c, uint16_t id)
{
    return c->incl_state != ZW_INCL_IDLE && id == c->incl_node_id;
}

static void handle_app_command(zw_ctrl_t *c, uint16_t src, const uint8_t *cmd, size_t len)
{
    if (len < 1) return;
    zw_node_t *n = zw_ctrl_node(c, src);
    if (!n) {
        if (c->state != ZW_CTRL_READY || src == c->info.node_id || src == 0 || incl_pending(c, src)) return;
        /* A node we didn't know about (e.g. included by another controller). */
        n = ctrl_add_node(c, src);
        if (!n) return;
        ctrl_log(c, src, "unknown node %u sent a command, adding it", src);
        ctrl_emit(c, ZW_EVT_NODE_ADDED, src, NULL, "node %u discovered", src);
        interview_start(c, n, IV_PROTOCOL_INFO);
    }
    node_seen(c, n);
    if (sec_on_command(c, n, cmd, len)) return;
    if (!sec_plain_ok(c, n, cmd[0])) {
        /* a securely included device sends these encrypted: a plain one is someone else's */
        n->s2_plain_dropped++;
        return;
    }
    node_on_command(c, n, 0, cmd, len);
}

static void incl_send_stop(zw_ctrl_t *c, uint8_t func, bool with_callback)
{
    zw_request_t req;
    zw_request_init(&req, func);
    req.payload[0] = ADD_NODE_STOP;
    req.payload[1] = 0;
    req.len = 2;
    req.expect_response = false;
    if (with_callback) req.cb_id_offset = 1;
    /* FIFO, not front: a not-yet-sent start request must go out before its stop. */
    ctrl_submit(c, &req);
}

static void incl_finish_add(zw_ctrl_t *c)
{
    uint16_t id = c->incl_node_id;
    c->incl_node_id = 0;
    c->incl_result = id ? ZW_INCL_RES_ADDED : ZW_INCL_RES_STOPPED;
    set_incl_state(c, ZW_INCL_IDLE, id);
    if (!id) return;
    zw_node_t *n = zw_ctrl_node(c, id);
    if (n) {
        /* Re-included with same id: start over. */
        ctrl_delete_node(c, id);
    }
    n = ctrl_add_node(c, id);
    if (!n) {
        ctrl_log(c, id, "registry full, cannot add node %u", id);
        return;
    }
    if (c->incl_have_nif) {
        node_apply_nif(c, n, c->incl_nif, c->incl_nif_len);
    }
    n->awake = true; /* nodes stay awake right after inclusion */
    ctrl_emit(c, ZW_EVT_NODE_ADDED, id, NULL, "node %u added", id);
    if (sec_boot_wants(c, n)) {
        sec_boot_start(c, n); /* the interview follows the key exchange */
    } else {
        c->incl_prov = -1;
        interview_start(c, n, IV_PROTOCOL_INFO);
    }
}

/* Add/remove ended without a node: leave add/remove mode and report why. */
static void incl_abort(zw_ctrl_t *c, uint8_t func, zw_incl_result_t res)
{
    incl_send_stop(c, func, false);
    c->incl_node_id = 0;
    c->incl_result = res;
    c->incl_grace_func = 0;
    set_incl_state(c, ZW_INCL_IDLE, 0);
}

/* Stop or timeout while waiting for a device: the device may have been pressed just then and
 * the stick may already be adding/removing it (our stop can wait behind other traffic). */
static void incl_abort_waiting(zw_ctrl_t *c, uint8_t func, zw_incl_result_t res)
{
    incl_abort(c, func, res);
    c->incl_grace_func = func;
    c->incl_grace_until = c->now + ZW_INCL_GRACE_MS;
}

/* An add/remove callback arriving after incl_abort_waiting that shows the device is in fact
 * being added/removed. */
static bool incl_late(const zw_ctrl_t *c, uint8_t func, const uint8_t *p, size_t len)
{
    if (c->incl_state != ZW_INCL_IDLE || c->incl_grace_func != func || len < 2 ||
        (int32_t)(c->now - c->incl_grace_until) >= 0) {
        return false;
    }
    if (func == FUNC_ADD_NODE) {
        return p[1] == ADD_STATUS_NODE_FOUND || p[1] == ADD_STATUS_ADDING_END_NODE ||
               p[1] == ADD_STATUS_ADDING_CONTROLLER || p[1] == ADD_STATUS_PROTOCOL_DONE;
    }
    return p[1] == REMOVE_STATUS_NODE_FOUND || p[1] == REMOVE_STATUS_REMOVING_END ||
           p[1] == REMOVE_STATUS_REMOVING_CTRL || p[1] == REMOVE_STATUS_DONE;
}

static void handle_add_node(zw_ctrl_t *c, const uint8_t *p, size_t len)
{
    if (len < 2) return;
    uint8_t status = p[1];
    switch (status) {
    case ADD_STATUS_READY:
        /* The window counts from here: the start request may have waited behind other traffic. */
        if (c->incl_state == ZW_INCL_INCLUDING) c->incl_deadline = c->now + ZW_INCLUSION_TIMEOUT_MS;
        ctrl_log(c, 0, "inclusion: ready, press the device's inclusion button");
        break;
    case ADD_STATUS_NODE_FOUND:
        ctrl_log(c, 0, "inclusion: device found, adding it");
        if (c->incl_state == ZW_INCL_STOPPING) break;
        c->incl_deadline = c->now + ZW_ADDING_TIMEOUT_MS;
        set_incl_state(c, ZW_INCL_ADDING, 0);
        break;
    case ADD_STATUS_ADDING_END_NODE:
    case ADD_STATUS_ADDING_CONTROLLER: {
        uint16_t id = 0;
        size_t k = get_node_id(c, p + 2, len - 2, &id);
        if (!k) break;
        c->incl_node_id = id;
        c->incl_have_nif = false;
        size_t off = 2 + k;
        if (off < len) {
            uint8_t nl = p[off];
            if (off + 1 + nl > len) nl = (uint8_t)(len - off - 1);
            if (nl > sizeof(c->incl_nif)) nl = sizeof(c->incl_nif);
            memcpy(c->incl_nif, p + off + 1, nl);
            c->incl_nif_len = nl;
            c->incl_have_nif = nl >= 3;
        }
        ctrl_log(c, id, "inclusion: adding %s %u", status == ADD_STATUS_ADDING_CONTROLLER ? "controller" : "node", id);
        /* NODE_FOUND may have been lost or late: the add runs under the adding deadline */
        if (c->incl_state != ZW_INCL_STOPPING) {
            c->incl_deadline = c->now + ZW_ADDING_TIMEOUT_MS;
            if (c->incl_state != ZW_INCL_ADDING) set_incl_state(c, ZW_INCL_ADDING, id);
        }
        break;
    }
    case ADD_STATUS_PROTOCOL_DONE:
        incl_send_stop(c, FUNC_ADD_NODE, true);
        break;
    case ADD_STATUS_DONE:
        incl_send_stop(c, FUNC_ADD_NODE, false);
        incl_finish_add(c);
        break;
    case ADD_STATUS_FAILED:
        ctrl_log(c, 0, "inclusion failed: try again close to the stick; if it was paired before, Remove device first");
        incl_abort(c, FUNC_ADD_NODE, ZW_INCL_RES_FAILED);
        break;
    case ADD_STATUS_NOT_PRIMARY:
        ctrl_log(c, 0, "inclusion refused: the stick is not the primary controller of its network");
        incl_abort(c, FUNC_ADD_NODE, ZW_INCL_RES_NOT_PRIMARY);
        break;
    default:
        ctrl_log(c, 0, "inclusion: unexpected status 0x%02x from the stick", status);
        break;
    }
}

static void handle_remove_node(zw_ctrl_t *c, const uint8_t *p, size_t len)
{
    if (len < 2) return;
    uint8_t status = p[1];
    switch (status) {
    case REMOVE_STATUS_READY:
        if (c->incl_state == ZW_INCL_EXCLUDING) c->incl_deadline = c->now + ZW_INCLUSION_TIMEOUT_MS;
        ctrl_log(c, 0, "exclusion: ready, press the device's button");
        break;
    case REMOVE_STATUS_NODE_FOUND:
        ctrl_log(c, 0, "exclusion: device found, removing it");
        c->incl_deadline = c->now + ZW_ADDING_TIMEOUT_MS;
        break;
    case REMOVE_STATUS_REMOVING_END:
    case REMOVE_STATUS_REMOVING_CTRL: {
        uint16_t id = 0;
        if (get_node_id(c, p + 2, len - 2, &id)) c->incl_node_id = id;
        break;
    }
    case REMOVE_STATUS_DONE: {
        incl_send_stop(c, FUNC_REMOVE_NODE, false);
        uint16_t id = c->incl_node_id;
        c->incl_node_id = 0;
        if (id && zw_ctrl_node(c, id)) {
            ctrl_delete_node(c, id);
            ctrl_emit(c, ZW_EVT_NODE_REMOVED, id, NULL, "node %u excluded", id);
        } else {
            ctrl_log(c, 0, "exclusion: device reset (it was not part of this network)");
        }
        c->incl_result = ZW_INCL_RES_REMOVED;
        c->incl_grace_func = 0;
        set_incl_state(c, ZW_INCL_IDLE, id);
        break;
    }
    case REMOVE_STATUS_FAILED:
        ctrl_log(c, 0, "exclusion failed");
        incl_abort(c, FUNC_REMOVE_NODE, ZW_INCL_RES_FAILED);
        break;
    case REMOVE_STATUS_NOT_PRIMARY:
        ctrl_log(c, 0, "exclusion refused: the stick is not the primary controller of its network");
        incl_abort(c, FUNC_REMOVE_NODE, ZW_INCL_RES_NOT_PRIMARY);
        break;
    default:
        ctrl_log(c, 0, "exclusion: unexpected status 0x%02x from the stick", status);
        break;
    }
}

static void handle_app_update(zw_ctrl_t *c, const uint8_t *p, size_t len)
{
    if (len < 1) return;
    uint8_t status = p[0];
    uint16_t id = 0;
    size_t k = get_node_id(c, p + 1, len - 1, &id);
    switch (status) {
    case UPDATE_NODE_INFO_RECEIVED: {
        if (!k) return;
        zw_node_t *n = zw_ctrl_node(c, id);
        if (!n) {
            if (c->state == ZW_CTRL_READY && id != c->info.node_id && !incl_pending(c, id)) {
                n = ctrl_add_node(c, id);
                if (n) {
                    ctrl_emit(c, ZW_EVT_NODE_ADDED, id, NULL, "node %u discovered", id);
                    interview_start(c, n, IV_PROTOCOL_INFO);
                }
            }
            if (!n) return;
        }
        size_t off = 1 + k;
        if (off < len) {
            uint8_t nl = p[off];
            if (off + 1 + nl > len) nl = (uint8_t)(len - off - 1);
            node_apply_nif(c, n, p + off + 1, nl);
        }
        node_seen(c, n);
        if (zw_node_is_sleeping(n)) node_set_awake(c, n, true);
        interview_on_nif(c, n, true);
        break;
    }
    case UPDATE_NODE_INFO_REQ_FAILED: {
        /* No node id in the payload. The stick handles requests in order, so it is the oldest
         * outstanding one: the node whose request was accepted first (earliest deadline), or one
         * whose request is still unanswered if none was accepted yet. Fail only that node. */
        zw_node_t *pick = NULL;
        for (int i = 0; i < c->node_count; i++) {
            zw_node_t *n = c->nodes[i];
            if (!n->in_flight || !n->q_count || n->queue[n->q_head].kind != ZW_CMD_KIND_NIF) continue;
            if (!pick || (n->waiting_report && !pick->waiting_report) ||
                (n->waiting_report && pick->waiting_report &&
                 (int32_t)(n->report_deadline - pick->report_deadline) < 0)) {
                pick = n;
            }
        }
        if (pick) interview_on_nif(c, pick, false);
        break;
    }
    case UPDATE_DELETE_DONE:
        if (k) ctrl_log(c, id, "controller reports node %u deleted", id);
        break;
    case UPDATE_SMART_START_HOME_ID:
    case UPDATE_SMART_START_LR_HOME_ID:
        sec_smart_update(c, status, p, len);
        break;
    case UPDATE_NEW_ID_ASSIGNED:
        if (k) ctrl_log(c, id, "controller reports new node id %u", id);
        break;
    default:
        break;
    }
}

/* RSSI 125..127 are codes (below sensitivity, saturated, not available), not measurements. */
static void rx_stats(zw_ctrl_t *c, uint16_t src, int rssi)
{
    zw_node_t *n = zw_ctrl_node(c, src);
    if (!n) return;
    n->rx++;
    if (rssi < 125) {
        if (!n->rssi_valid) {
            n->rssi_min = n->rssi_max = (int8_t)rssi;
            n->rssi_avg4 = (int16_t)(rssi * 4);
        } else {
            if (rssi < n->rssi_min) n->rssi_min = (int8_t)rssi;
            if (rssi > n->rssi_max) n->rssi_max = (int8_t)rssi;
            n->rssi_avg4 = (int16_t)((n->rssi_avg4 * 3 + rssi * 4) / 4); /* the last few frames weigh most */
        }
        n->rssi = (int8_t)rssi;
        n->rssi_valid = true;
        n->rx_at = unix_now();
        node_radio_changed(c, n);
    }
}

static void on_unsolicited(void *ctx, const zw_frame_t *f)
{
    zw_ctrl_t *c = ctx;
    const uint8_t *p = f->payload;
    size_t len = f->len;

    switch (f->func_id) {
    case FUNC_APPLICATION_COMMAND: {
        /* [rxStatus, src, len, cmd...] */
        if (len < 3) return;
        uint16_t src;
        size_t k = get_node_id(c, p + 1, len - 1, &src);
        if (!k || 1 + k >= len) return;
        uint8_t cl = p[1 + k];
        if (2 + k + cl > len) return;
        handle_app_command(c, src, p + 2 + k, cl);
        rx_stats(c, src, 2 + k + cl < len ? (int)(int8_t)p[2 + k + cl] : 127);
        break;
    }
    case FUNC_BRIDGE_APPLICATION_CMD: {
        /* [rxStatus, dst, src, len, cmd...] */
        if (len < 4) return;
        uint16_t dst, src;
        size_t k1 = get_node_id(c, p + 1, len - 1, &dst);
        if (!k1) return;
        size_t k2 = get_node_id(c, p + 1 + k1, len - 1 - k1, &src);
        if (!k2 || 1 + k1 + k2 >= len) return;
        uint8_t cl = p[1 + k1 + k2];
        if (2 + k1 + k2 + cl > len) return;
        handle_app_command(c, src, p + 2 + k1 + k2, cl);
        /* then: multicast mask length, mask, RSSI */
        size_t m = 2 + k1 + k2 + cl;
        rx_stats(c, src, m < len && m + 1 + p[m] < len ? (int)(int8_t)p[m + 1 + p[m]] : 127);
        break;
    }
    case FUNC_APPLICATION_UPDATE:
        handle_app_update(c, p, len);
        break;
    case FUNC_ADD_NODE:
        if (incl_late(c, FUNC_ADD_NODE, p, len)) {
            /* Finish it like a Stop pressed while adding: the add ends, then the node is ours. */
            ctrl_log(c, 0, "inclusion: the stick was already adding a device when it was stopped, finishing that");
            c->incl_grace_func = 0;
            c->incl_node_id = 0;
            c->incl_have_nif = false;
            c->incl_deadline = c->now + ZW_INCL_STOPPING_MS;
            set_incl_state(c, ZW_INCL_STOPPING, 0);
        }
        if (c->incl_state == ZW_INCL_INCLUDING || c->incl_state == ZW_INCL_ADDING ||
            c->incl_state == ZW_INCL_STOPPING) {
            handle_add_node(c, p, len);
        }
        break;
    case FUNC_REMOVE_NODE:
        if (c->incl_state == ZW_INCL_EXCLUDING) {
            handle_remove_node(c, p, len);
        } else if (incl_late(c, FUNC_REMOVE_NODE, p, len)) {
            /* The stick finishes a removal it had started: the node is gone from its network. */
            c->incl_grace_until = c->now + ZW_ADDING_TIMEOUT_MS; /* as long as a running removal may take */
            handle_remove_node(c, p, len);
        }
        break;
    case FUNC_SERIAL_API_STARTED:
        ctrl_log(c, 0, "controller (re)started");
        if (c->soft_reset_wait || c->state == ZW_CTRL_READY || c->state == ZW_CTRL_FAILED) {
            c->soft_reset_wait = false;
            zw_ctrl_start(c, c->now);
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------------- */
/* lifecycle                                                                  */

void zw_ctrl_init(zw_ctrl_t *c, const zw_port_t *port, const zw_ctrl_hooks_t *hooks)
{
    memset(c, 0, sizeof(*c));
    if (hooks) c->hooks = *hooks;
    zw_engine_init(&c->engine, port, on_unsolicited, c);
    c->info.rf_region = 0xFF;
    c->info.node_id_type = 1;
    c->clock_key = -1;
    uint8_t zero[32] = {0};
    zw_s2_init(&c->s2, zero); /* zw_ctrl_s2_seed adds real entropy */
    c->incl_prov = -1;
}

void zw_ctrl_deinit(zw_ctrl_t *c)
{
    zw_ctrl_stop(c);
    zw_ctrl_nvm_free(c);
    zw_ctrl_flush_values(c);
    for (int i = 0; i < c->node_count; i++) free(c->nodes[i]);
    c->node_count = 0;
}

/* At most ZW_QUEUE_LEN queued requests plus the one in progress hold a slot, and the engine
 * completes them in order, so a ring larger than that never hands out a live slot - as long as
 * a failed submit gives its slot back (ctrl_submit_slot). */
_Static_assert(ZW_SEND_SLOTS > ZW_QUEUE_LEN + 1, "send slot ring must outlast the engine queue");

static zw_send_slot_t *ctrl_slot(zw_ctrl_t *c, uint16_t node_id, uint16_t seq)
{
    zw_send_slot_t *s = &c->slots[c->slot_next];
    c->slot_next = (uint8_t)((c->slot_next + 1) % ZW_SEND_SLOTS);
    s->c = c;
    s->node_id = node_id;
    s->seq = seq;
    return s;
}

/* Submit a request whose completion context is a send slot. When the engine refuses it (queue
 * full) the slot is handed back: otherwise retries would use up the ring and overwrite the slot
 * of a request still queued, whose completion then finds the wrong node and is lost. */
zw_status_t ctrl_submit_slot(zw_ctrl_t *c, zw_request_t *req, uint16_t node_id, uint16_t seq, bool quiet)
{
    req->ctx = ctrl_slot(c, node_id, seq);
    zw_status_t st = quiet ? zw_engine_submit(&c->engine, req) : ctrl_submit(c, req);
    if (st != ZW_OK) c->slot_next = (uint8_t)((c->slot_next + ZW_SEND_SLOTS - 1) % ZW_SEND_SLOTS);
    return st;
}

static void heal_next(zw_ctrl_t *c);

/* A paused heal has no request in flight that an abort would end: drop it here. */
static void heal_cancel(zw_ctrl_t *c)
{
    c->heal_all = false;
    c->heal_wait = false;
    c->heal_node = 0;
}

void zw_ctrl_start(zw_ctrl_t *c, uint32_t now)
{
    c->now = now;
    zw_engine_abort_all(&c->engine, ZW_ERR_ABORTED);
    for (int i = 0; i < c->node_count; i++) node_abort_all(c, c->nodes[i]);
    c->incl_state = ZW_INCL_IDLE;
    c->incl_grace_func = 0;
    c->smart_listen = false;
    heal_cancel(c);
    c->startup_retry = false;
    c->soft_reset_wait = false;
    c->startup_step = ST_CAPS;
    c->startup_node_idx = 0;
    c->init_node_count = 0;
    set_state(c, ZW_CTRL_STARTING);
    /* A NAK first makes the controller drop any half-received frame. */
    zw_engine_send_raw(&c->engine, ZW_NAK);
    startup_next(c);
    zw_engine_poll(&c->engine, now);
}

void zw_ctrl_stop(zw_ctrl_t *c)
{
    zw_engine_abort_all(&c->engine, ZW_ERR_ABORTED);
    for (int i = 0; i < c->node_count; i++) node_abort_all(c, c->nodes[i]);
    c->incl_state = ZW_INCL_IDLE;
    c->incl_grace_func = 0;
    c->smart_listen = false;
    heal_cancel(c);
    c->startup_retry = false;
    c->soft_reset_wait = false;
    set_state(c, ZW_CTRL_DISCONNECTED);
}

void zw_ctrl_on_rx(zw_ctrl_t *c, const uint8_t *data, size_t len, uint32_t now)
{
    c->now = now;
    zw_engine_on_rx(&c->engine, data, len, now);
    for (int i = 0; i < c->node_count; i++) node_kick(c, c->nodes[i]);
    zw_engine_poll(&c->engine, now);
}

static void incl_timeout(zw_ctrl_t *c)
{
    switch (c->incl_state) {
    case ZW_INCL_INCLUDING:
        ctrl_log(c, 0, "inclusion timed out: no device answered. If it was paired before, use Remove device first");
        ctrl_log(c, 0, "inclusion: also check it is a Z-Wave device made for the stick's region (%s)",
                 zw_region_str(c->info.rf_region));
        incl_abort_waiting(c, FUNC_ADD_NODE, ZW_INCL_RES_TIMEOUT);
        break;
    case ZW_INCL_ADDING:
    case ZW_INCL_STOPPING:
        if (c->incl_node_id) {
            /* The node has its id in the stick's network: don't lose it because DONE is late. */
            ctrl_log(c, c->incl_node_id, "inclusion: node %u did not finish in time, adding it anyway", c->incl_node_id);
            incl_send_stop(c, FUNC_ADD_NODE, false);
            incl_finish_add(c);
        } else {
            ctrl_log(c, 0, "inclusion timed out while adding the device: try again close to the stick");
            incl_abort(c, FUNC_ADD_NODE, c->incl_state == ZW_INCL_STOPPING ? ZW_INCL_RES_STOPPED : ZW_INCL_RES_FAILED);
        }
        break;
    case ZW_INCL_EXCLUDING:
        ctrl_log(c, 0, "exclusion timed out: no device answered");
        incl_abort_waiting(c, FUNC_REMOVE_NODE, ZW_INCL_RES_TIMEOUT);
        break;
    default:
        break;
    }
}

static void check_recovery(zw_ctrl_t *c)
{
    if (c->engine.consecutive_failures < 3) return;
    c->engine.consecutive_failures = 0;
    c->recover_level++;
    if (c->recover_level == 1) {
        ctrl_log(c, 0, "controller unresponsive: soft reset");
        zw_ctrl_soft_reset(c);
    } else {
        ctrl_log(c, 0, "controller still unresponsive: requesting port reopen (level %u)",
                 c->recover_level);
        if (c->hooks.recover) c->hooks.recover(c->hooks.ctx, c->recover_level);
        if (c->recover_level >= 3) c->recover_level = 0;
    }
}

/* GetBackgroundRSSI: [ch0, ch1, ch2, (ch3 = Long Range)] dBm; 125..127 are codes, not readings */
static void noise_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    (void)cb;
    zw_ctrl_t *c = ctx;
    c->noise_asked = false;
    if (st != ZW_OK || !res || res->len < 2) return;
    c->noise_channels = (uint8_t)(res->len > 4 ? 4 : res->len);
    for (int i = 0; i < 4; i++) {
        int v = i < c->noise_channels ? (int)(int8_t)res->payload[i] : 127;
        c->noise[i] = (int8_t)(v >= 125 ? 127 : v);
    }
}

#define NOISE_EVERY_MS (5u * 60u * 1000u)

static void noise_poll(zw_ctrl_t *c, uint32_t now)
{
    if (c->state != ZW_CTRL_READY || c->noise_asked || c->incl_state != ZW_INCL_IDLE || zw_ctrl_nvm_busy(c)) return;
    if (!ctrl_func_supported(c, FUNC_GET_BACKGROUND_RSSI)) return;
    if (c->noise_at && !time_reached(now, c->noise_at)) return;
    c->noise_at = now + NOISE_EVERY_MS;
    if (!c->noise_at) c->noise_at = 1;
    zw_request_t req;
    zw_request_init(&req, FUNC_GET_BACKGROUND_RSSI);
    req.len = 0;
    req.done = noise_done;
    req.ctx = c;
    if (ctrl_submit(c, &req) == ZW_OK) c->noise_asked = true;
}

/* GetRoutingInfo: a 29-byte bitmap of the nodes the asked one has heard directly */
static void nbrs_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    (void)cb;
    zw_ctrl_t *c = ctx;
    c->nbrs_asked = false;
    if (st != ZW_OK || !res || res->len < 29) return;
    zw_node_t *n = zw_ctrl_node(c, c->nbrs_node);
    if (!n) return;
    memcpy(n->nbrs, res->payload, 29);
    n->nbrs_valid = true;
    n->nbrs_at = unix_now();
}

#define NBRS_FIRST_MS (2u * 60u * 1000u)  /* after the stick is ready */
#define NBRS_STEP_MS  (20u * 1000u)       /* between nodes */
#define NBRS_ROUND_MS (60u * 60u * 1000u) /* between rounds */

static void nbrs_poll(zw_ctrl_t *c, uint32_t now)
{
    if (c->state != ZW_CTRL_READY || c->nbrs_asked || c->incl_state != ZW_INCL_IDLE || zw_ctrl_nvm_busy(c)) {
        if (c->state != ZW_CTRL_READY) c->nbrs_at = 0;
        return;
    }
    if (!ctrl_func_supported(c, FUNC_GET_ROUTING_INFO)) return;
    if (!c->nbrs_at) { c->nbrs_at = now + NBRS_FIRST_MS; if (!c->nbrs_at) c->nbrs_at = 1; return; }
    if (!time_reached(now, c->nbrs_at)) return;
    /* next mesh node (Long Range nodes talk only to the stick, so they have no neighbours) */
    zw_node_t *n = NULL;
    while (c->nbrs_idx < c->node_count) {
        zw_node_t *m = c->nodes[c->nbrs_idx++];
        if (m && m->info.id <= 232) { n = m; break; }
    }
    if (!n) {
        c->nbrs_idx = 0;
        c->nbrs_at = now + NBRS_ROUND_MS;
        if (!c->nbrs_at) c->nbrs_at = 1;
        return;
    }
    c->nbrs_at = now + NBRS_STEP_MS;
    if (!c->nbrs_at) c->nbrs_at = 1;
    zw_request_t req;
    zw_request_init(&req, FUNC_GET_ROUTING_INFO);
    size_t k = put_node_id(c, req.payload, n->info.id);
    req.payload[k++] = 0; /* keep bad links and non-repeaters: we want everything it hears */
    req.payload[k++] = 0; /* no callback */
    req.len = (uint8_t)k;
    req.done = nbrs_done;
    req.ctx = c;
    c->nbrs_node = n->info.id;
    if (ctrl_submit(c, &req) == ZW_OK) c->nbrs_asked = true;
}

void zw_ctrl_poll(zw_ctrl_t *c, uint32_t now)
{
    c->now = now;
    zw_engine_poll(&c->engine, now);

    if (c->startup_retry && time_reached(now, c->startup_retry_at)) {
        c->startup_retry = false;
        zw_ctrl_start(c, now);
    }
    if (c->soft_reset_wait && time_reached(now, c->soft_reset_at)) {
        /* No SerialApiStarted seen (older firmware or USB re-enumeration pending): restart anyway. */
        c->soft_reset_wait = false;
        zw_ctrl_start(c, now);
    }

    if (c->incl_state != ZW_INCL_IDLE && time_reached(now, c->incl_deadline)) incl_timeout(c);
    if (c->heal_wait && c->state == ZW_CTRL_READY && c->incl_state == ZW_INCL_IDLE && !zw_ctrl_nvm_busy(c)) {
        ctrl_log(c, 0, "network heal resumed");
        heal_next(c);
    }

    for (int i = 0; i < c->node_count; i++) node_poll(c, c->nodes[i]);
    sec_poll(c);
    if (c->state == ZW_CTRL_READY) {
        rules_poll(c);
        sec_smart_listen(c);
    }
    noise_poll(c, now);
    nbrs_poll(c, now);
    for (int i = 0; i < c->node_count; i++) node_kick(c, c->nodes[i]);
    check_recovery(c);
    zw_engine_poll(&c->engine, now);
}

uint32_t zw_ctrl_next_timeout(zw_ctrl_t *c, uint32_t now)
{
    uint32_t t = zw_engine_next_timeout(&c->engine, now);
#define MIN_DEADLINE(d)                                                    \
    do {                                                                   \
        uint32_t _d = time_reached(now, (d)) ? 0 : (uint32_t)((d) - now); \
        if (_d < t) t = _d;                                                \
    } while (0)
    if (c->startup_retry) MIN_DEADLINE(c->startup_retry_at);
    if (c->soft_reset_wait) MIN_DEADLINE(c->soft_reset_at);
    if (c->incl_state != ZW_INCL_IDLE) MIN_DEADLINE(c->incl_deadline);
    {
        uint32_t st = sec_next_timeout(c);
        if (st < t) t = st;
    }
    for (int i = 0; i < c->node_count; i++) {
        uint32_t nt = node_next_timeout(c, c->nodes[i]);
        if (nt < t) t = nt;
    }
    if (c->state == ZW_CTRL_READY) {
        uint32_t rt = rules_next_timeout(c);
        if (rt < t) t = rt;
        if (c->noise_at && !c->noise_asked) MIN_DEADLINE(c->noise_at);
        if (c->nbrs_at && !c->nbrs_asked) MIN_DEADLINE(c->nbrs_at);
    }
#undef MIN_DEADLINE
    return t;
}

/* ------------------------------------------------------------------------- */
/* operations                                                                 */

static void incl_start_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_ctrl_t *c = ctx;
    if (st != ZW_OK && st != ZW_ERR_ABORTED) {
        ctrl_log(c, 0, "inclusion/exclusion request failed: %s", zw_status_str(st));
        c->incl_result = ZW_INCL_RES_FAILED;
        set_incl_state(c, ZW_INCL_IDLE, 0);
    }
}

static zw_status_t start_add_remove(zw_ctrl_t *c, uint8_t func, zw_incl_state_t st)
{
    if (c->state != ZW_CTRL_READY || zw_ctrl_nvm_busy(c)) return ZW_ERR_INVALID;
    if (c->incl_state != ZW_INCL_IDLE) return ZW_ERR_INVALID;
    if (c->boot.state != ZW_BOOT_IDLE) return ZW_ERR_INVALID; /* the last one is still getting its keys */
    zw_request_t req;
    zw_request_init(&req, func);
    req.payload[0] = ADD_NODE_ANY | ADD_NODE_OPT_HIGH_POWER | ADD_NODE_OPT_NETWORK_WIDE;
    req.payload[1] = 0;
    req.len = 2;
    req.cb_id_offset = 1;
    req.expect_response = false;
    req.done = incl_start_done;
    req.ctx = c;
    zw_status_t s = ctrl_submit(c, &req);
    if (s != ZW_OK) return s;
    c->incl_node_id = 0;
    c->incl_have_nif = false;
    c->incl_result = ZW_INCL_RES_NONE;
    c->incl_grace_func = 0;
    c->incl_deadline = c->now + ZW_INCLUSION_TIMEOUT_MS;
    c->smart_listen = false; /* add/remove mode replaces SmartStart listening */
    c->incl_prov = -1;
    set_incl_state(c, st, 0);
    return ZW_OK;
}

/* A device on the SmartStart list asked to join: include it by its home ids (the stick then
 * reports the add as for a button press). */
zw_status_t ctrl_start_smart(zw_ctrl_t *c, const uint8_t nwi[4], const uint8_t auth[4], bool long_range)
{
    if (c->state != ZW_CTRL_READY || zw_ctrl_nvm_busy(c) || c->incl_state != ZW_INCL_IDLE) return ZW_ERR_INVALID;
    zw_request_t req;
    zw_request_init(&req, FUNC_ADD_NODE);
    req.payload[0] = ADD_NODE_SMART_START_DSK | ADD_NODE_OPT_HIGH_POWER | ADD_NODE_OPT_NETWORK_WIDE |
                     (long_range ? ADD_NODE_OPT_LONG_RANGE : 0);
    req.payload[1] = 0;
    memcpy(&req.payload[2], nwi, 4);
    memcpy(&req.payload[6], auth, 4);
    req.len = 10;
    req.cb_id_offset = 1;
    req.expect_response = false;
    req.done = incl_start_done;
    req.ctx = c;
    zw_status_t s = ctrl_submit(c, &req);
    if (s != ZW_OK) return s;
    c->incl_node_id = 0;
    c->incl_have_nif = false;
    c->incl_result = ZW_INCL_RES_NONE;
    c->incl_grace_func = 0;
    c->incl_deadline = c->now + ZW_INCLUSION_TIMEOUT_MS;
    set_incl_state(c, ZW_INCL_INCLUDING, 0);
    return ZW_OK;
}

zw_status_t zw_ctrl_start_inclusion(zw_ctrl_t *c)
{
    return start_add_remove(c, FUNC_ADD_NODE, ZW_INCL_INCLUDING);
}

zw_status_t zw_ctrl_start_exclusion(zw_ctrl_t *c)
{
    return start_add_remove(c, FUNC_REMOVE_NODE, ZW_INCL_EXCLUDING);
}

zw_status_t zw_ctrl_stop_inclusion(zw_ctrl_t *c)
{
    switch (c->incl_state) {
    case ZW_INCL_INCLUDING:
        incl_abort_waiting(c, FUNC_ADD_NODE, ZW_INCL_RES_STOPPED);
        break;
    case ZW_INCL_ADDING:
        /* A device is mid-add: stopping now would leave it in the stick's network but not in
         * ours. Ask the stick to stop and keep handling its callbacks until the add ends. */
        incl_send_stop(c, FUNC_ADD_NODE, false);
        c->incl_deadline = c->now + ZW_INCL_STOPPING_MS;
        ctrl_log(c, 0, "inclusion: stopping once the device being added is done");
        set_incl_state(c, ZW_INCL_STOPPING, c->incl_node_id);
        break;
    case ZW_INCL_EXCLUDING:
        incl_abort_waiting(c, FUNC_REMOVE_NODE, ZW_INCL_RES_STOPPED);
        break;
    default:
        break;
    }
    return ZW_OK;
}

static bool remove_failed_ok(const zw_frame_t *res) { return res->len >= 1 && res->payload[0] == 0; }

static void remove_failed_cb(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_send_slot_t *r = ctx;
    zw_ctrl_t *c = r->c;
    if (st == ZW_ERR_ABORTED) return;
    if (st == ZW_ERR_RESPONSE_FAILED) {
        ctrl_log(c, r->node_id, "remove failed node %u: controller refused (node not marked failed?)", r->node_id);
        return;
    }
    if (st != ZW_OK || !cb || cb->len < 2) {
        ctrl_log(c, r->node_id, "remove failed node %u: %s", r->node_id, zw_status_str(st));
        return;
    }
    if (cb->payload[1] == FAILED_NODE_REMOVED) {
        ctrl_delete_node(c, r->node_id);
        ctrl_emit(c, ZW_EVT_NODE_REMOVED, r->node_id, NULL, "failed node %u removed", r->node_id);
    } else if (cb->payload[1] == FAILED_NODE_OK) {
        ctrl_log(c, r->node_id, "node %u responded; it is not failed and was not removed", r->node_id);
    } else {
        ctrl_log(c, r->node_id, "node %u could not be removed", r->node_id);
    }
    (void)res;
}

zw_status_t zw_ctrl_remove_failed(zw_ctrl_t *c, uint16_t node_id)
{
    if (c->state != ZW_CTRL_READY || zw_ctrl_nvm_busy(c) || !zw_ctrl_node(c, node_id)) return ZW_ERR_INVALID;
    zw_request_t req;
    zw_request_init(&req, FUNC_REMOVE_FAILED_NODE);
    size_t k = put_node_id(c, req.payload, node_id);
    req.payload[k] = 0;
    req.len = (uint8_t)(k + 1);
    req.cb_id_offset = (int16_t)k;
    req.expect_callback = true;
    req.response_ok = remove_failed_ok;
    req.callback_timeout_ms = 65000;
    req.done = remove_failed_cb;
    return ctrl_submit_slot(c, &req, node_id, 0, false);
}

zw_status_t zw_ctrl_soft_reset(zw_ctrl_t *c)
{
    if (c->state == ZW_CTRL_DISCONNECTED) return ZW_ERR_INVALID;
    zw_engine_abort_all(&c->engine, ZW_ERR_ABORTED);
    for (int i = 0; i < c->node_count; i++) node_abort_all(c, c->nodes[i]);
    zw_request_t req;
    zw_request_init(&req, FUNC_SOFT_RESET);
    req.expect_response = false;
    zw_engine_submit(&c->engine, &req);
    c->incl_state = ZW_INCL_IDLE;
    c->incl_grace_func = 0;
    heal_cancel(c);
    c->soft_reset_wait = true;
    c->soft_reset_at = c->now + ZW_SOFT_RESET_WAIT_MS;
    set_state(c, ZW_CTRL_STARTING);
    return ZW_OK;
}

/* After the stick's memory was replaced (NVM restore): reset it and forget the nodes held in
 * memory, so startup loads the registry of whatever network the stick now has. */
void ctrl_restart_fresh(zw_ctrl_t *c)
{
    zw_ctrl_flush_values(c);
    zw_ctrl_soft_reset(c); /* aborts every queued command first */
    int n = c->node_count;
    for (int i = 0; i < n; i++) free(c->nodes[i]);
    c->node_count = 0;
    c->heal_all = false;
    /* The rules belong to the old registry too: startup loads them again with the nodes when the
     * restored memory is the same network. Another network's rules must not act on its devices. */
    zw_rules_load(c, NULL, 0);
    ctrl_emit(c, ZW_EVT_CTRL_STATE, 0, NULL, "controller restarting with restored memory (%d node(s) dropped)", n);
}

zw_status_t zw_ctrl_reload(zw_ctrl_t *c)
{
    if (c->state != ZW_CTRL_READY || c->incl_state != ZW_INCL_IDLE || zw_ctrl_nvm_busy(c)) return ZW_ERR_INVALID;
    ctrl_restart_fresh(c);
    return ZW_OK;
}

/* ---- heal ---- */

static bool heal_cb_final(const zw_frame_t *cb) { return cb->len < 2 || cb->payload[1] != NEIGHBOR_UPDATE_STARTED; }
static zw_status_t heal_submit(zw_ctrl_t *c, uint16_t id);

static bool healable(const zw_ctrl_t *c, const zw_node_t *n)
{
    return n->info.id < 256 && n->info.id != c->info.node_id && !zw_node_is_sleeping(n) &&
           n->status != ZW_STATUS_DEAD;
}

static void heal_next(zw_ctrl_t *c)
{
    if (!c->heal_all) return;
    if (c->state != ZW_CTRL_READY || c->incl_state != ZW_INCL_IDLE || zw_ctrl_nvm_busy(c)) {
        /* A neighbor update takes the stick for up to 65 s: not while it is in add/remove mode
         * (it would hold up the stop) or its radio is off for a backup. zw_ctrl_poll resumes. */
        if (!c->heal_wait) ctrl_log(c, 0, "network heal paused until add/remove or the backup is over");
        c->heal_wait = true;
        return;
    }
    c->heal_wait = false;
    for (;;) {
        uint16_t next = 0; /* lowest healable id above the last one */
        for (int i = 0; i < c->node_count; i++) {
            const zw_node_t *n = c->nodes[i];
            if (n->info.id > c->heal_node && (!next || n->info.id < next) && healable(c, n)) next = n->info.id;
        }
        if (!next) break;
        if (heal_submit(c, next) == ZW_OK) return;
        c->heal_node = next; /* couldn't queue it: skip */
        c->heal_failed++;
    }
    c->heal_all = false;
    c->heal_wait = false;
    c->heal_node = 0;
    ctrl_emit(c, ZW_EVT_CTRL_STATE, 0, NULL, "network heal finished: %u node(s) updated, %u failed", c->heal_done,
              c->heal_failed);
}

static void heal_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_ctrl_t *c = ctx;
    if (st == ZW_ERR_ABORTED) {
        c->heal_all = false;
        c->heal_node = 0;
        return;
    }
    uint16_t id = c->heal_node;
    if (st == ZW_OK && cb && cb->len >= 2 && cb->payload[1] == NEIGHBOR_UPDATE_DONE) {
        c->heal_done++;
        ctrl_log(c, id, "node %u: neighbors updated", id);
    } else {
        c->heal_failed++;
        ctrl_log(c, id, "node %u: neighbor update failed (%s)", id, st == ZW_OK ? "node did not respond" : zw_status_str(st));
    }
    if (c->heal_all) {
        heal_next(c);
    } else {
        c->heal_node = 0;
    }
}

static zw_status_t heal_submit(zw_ctrl_t *c, uint16_t id)
{
    zw_request_t req;
    zw_request_init(&req, FUNC_REQUEST_NEIGHBOR_UPDATE);
    size_t k = put_node_id(c, req.payload, id);
    req.payload[k] = 0;
    req.len = (uint8_t)(k + 1);
    req.cb_id_offset = (int16_t)k;
    req.expect_response = false;
    req.expect_callback = true;
    req.callback_final = heal_cb_final;
    req.callback_timeout_ms = 65000;
    req.done = heal_done;
    req.ctx = c;
    zw_status_t st = ctrl_submit(c, &req);
    if (st == ZW_OK) {
        c->heal_node = id;
        ctrl_log(c, id, "node %u: updating neighbors", id);
    }
    return st;
}

zw_status_t zw_ctrl_heal_node(zw_ctrl_t *c, uint16_t node_id)
{
    const zw_node_t *n = zw_ctrl_node(c, node_id);
    if (c->state != ZW_CTRL_READY || zw_ctrl_nvm_busy(c) || c->incl_state != ZW_INCL_IDLE || c->heal_node || !n ||
        !healable(c, n) ||
        !ctrl_func_supported(c, FUNC_REQUEST_NEIGHBOR_UPDATE)) {
        return ZW_ERR_INVALID;
    }
    return heal_submit(c, node_id);
}

zw_status_t zw_ctrl_heal_network(zw_ctrl_t *c)
{
    if (c->state != ZW_CTRL_READY || zw_ctrl_nvm_busy(c) || c->incl_state != ZW_INCL_IDLE || c->heal_node ||
        !ctrl_func_supported(c, FUNC_REQUEST_NEIGHBOR_UPDATE)) {
        return ZW_ERR_INVALID;
    }
    c->heal_all = true;
    c->heal_done = c->heal_failed = 0;
    ctrl_log(c, 0, "network heal started");
    heal_next(c); /* heal_node is 0: starts with the lowest id */
    return ZW_OK;
}

static void set_region_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_ctrl_t *c = ctx;
    if (st == ZW_OK && res && res->len >= 2 && res->payload[1]) {
        ctrl_log(c, 0, "RF region changed, soft-resetting controller");
        zw_ctrl_soft_reset(c);
    } else if (st != ZW_ERR_ABORTED) {
        ctrl_log(c, 0, "set RF region failed (%s)", zw_status_str(st));
    }
}

zw_status_t zw_ctrl_set_region(zw_ctrl_t *c, uint8_t region)
{
    if (c->state != ZW_CTRL_READY || zw_ctrl_nvm_busy(c) || !ctrl_setup_supported(c, SETUP_SET_RF_REGION)) {
        return ZW_ERR_INVALID;
    }
    zw_request_t req;
    zw_request_init(&req, FUNC_SERIAL_API_SETUP);
    req.payload[0] = SETUP_SET_RF_REGION;
    req.payload[1] = region;
    req.len = 2;
    req.done = set_region_done;
    req.ctx = c;
    return ctrl_submit(c, &req);
}
