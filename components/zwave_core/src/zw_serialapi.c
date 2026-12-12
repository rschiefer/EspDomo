#include "zw_serialapi.h"

#include <string.h>

static inline bool time_reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

const char *zw_status_str(zw_status_t s)
{
    switch (s) {
    case ZW_OK: return "ok";
    case ZW_ERR_NO_ACK: return "no ack";
    case ZW_ERR_RESPONSE_TIMEOUT: return "response timeout";
    case ZW_ERR_RESPONSE_FAILED: return "response failed";
    case ZW_ERR_CALLBACK_TIMEOUT: return "callback timeout";
    case ZW_ERR_QUEUE_FULL: return "queue full";
    case ZW_ERR_ABORTED: return "aborted";
    case ZW_ERR_INVALID: return "invalid";
    }
    return "?";
}

void zw_request_init(zw_request_t *r, uint8_t func_id)
{
    memset(r, 0, sizeof(*r));
    r->func_id = func_id;
    r->cb_id_offset = -1;
    r->expect_response = true;
}

void zw_engine_init(zw_engine_t *e, const zw_port_t *port, zw_unsolicited_fn on_unsolicited,
                    void *ctx)
{
    memset(e, 0, sizeof(*e));
    e->port = *port;
    e->on_unsolicited = on_unsolicited;
    e->unsolicited_ctx = ctx;
    e->next_cb_id = 1;
    zw_parser_init(&e->parser);
}

static void port_write(zw_engine_t *e, const uint8_t *data, size_t len)
{
    if (e->trace) {
        e->trace(e->trace_ctx, 'T', data, len);
    }
    if (e->port.write) {
        e->port.write(e->port.ctx, data, len);
    }
}

void zw_engine_send_raw(zw_engine_t *e, uint8_t byte)
{
    port_write(e, &byte, 1);
}

static zw_status_t validate(const zw_request_t *req)
{
    if (req->len > ZW_MAX_PAYLOAD) return ZW_ERR_INVALID;
    if (req->expect_callback && (req->cb_id_offset < 0 || req->cb_id_offset >= req->len)) {
        return ZW_ERR_INVALID;
    }
    if (req->cb_id_offset >= (int)req->len) return ZW_ERR_INVALID;
    return ZW_OK;
}

zw_status_t zw_engine_submit(zw_engine_t *e, const zw_request_t *req)
{
    zw_status_t st = validate(req);
    if (st != ZW_OK) return st;
    if (e->q_count >= ZW_QUEUE_LEN) return ZW_ERR_QUEUE_FULL;
    uint8_t idx = (uint8_t)((e->q_head + e->q_count) % ZW_QUEUE_LEN);
    e->queue[idx] = *req;
    e->q_count++;
    return ZW_OK;
}

zw_status_t zw_engine_submit_front(zw_engine_t *e, const zw_request_t *req)
{
    zw_status_t st = validate(req);
    if (st != ZW_OK) return st;
    if (e->q_count >= ZW_QUEUE_LEN) return ZW_ERR_QUEUE_FULL;
    e->q_head = (uint8_t)((e->q_head + ZW_QUEUE_LEN - 1) % ZW_QUEUE_LEN);
    e->queue[e->q_head] = *req;
    e->q_count++;
    return ZW_OK;
}

static void complete(zw_engine_t *e, zw_status_t status, const zw_frame_t *callback)
{
    zw_request_t req = e->cur; /* copy: done() may submit and we reuse e->cur later */
    zw_frame_t response;
    bool have_response = e->have_response;
    if (have_response) {
        response = e->response;
    }
    e->state = ZW_ENGINE_IDLE;
    e->have_response = false;

    if (status == ZW_ERR_NO_ACK || status == ZW_ERR_RESPONSE_TIMEOUT) {
        e->consecutive_failures++;
    } else if (status != ZW_ERR_ABORTED) {
        e->consecutive_failures = 0;
    }

    if (req.done) {
        e->depth++;
        req.done(req.ctx, status, have_response ? &response : NULL, callback);
        e->depth--;
    }
}

static void transmit(zw_engine_t *e)
{
    uint8_t buf[ZW_MAX_FRAME];
    if (e->cur.cb_id_offset >= 0) {
        e->cur.payload[e->cur.cb_id_offset] = e->cur_cb_id;
    }
    size_t n = zw_frame_encode(ZW_TYPE_REQ, e->cur.func_id, e->cur.payload, e->cur.len, buf,
                               sizeof(buf));
    e->attempts++;
    if (e->attempts > 1) {
        e->stats.tx_retransmits++;
    }
    e->stats.tx_frames++;
    e->state = ZW_ENGINE_WAIT_ACK;
    e->deadline = e->now + ZW_ACK_TIMEOUT_MS;
    port_write(e, buf, n);
}

static void start_next(zw_engine_t *e)
{
    if (e->state != ZW_ENGINE_IDLE || e->q_count == 0 || e->depth > 0) {
        return;
    }
    /* Don't talk over a frame the controller is in the middle of sending. */
    if (zw_parser_busy(&e->parser)) {
        return;
    }
    e->cur = e->queue[e->q_head];
    e->q_head = (uint8_t)((e->q_head + 1) % ZW_QUEUE_LEN);
    e->q_count--;
    e->attempts = 0;
    e->have_response = false;
    if (e->cur.cb_id_offset >= 0) {
        e->cur_cb_id = e->next_cb_id;
        e->next_cb_id = (uint8_t)(e->next_cb_id == 0xFF ? 1 : e->next_cb_id + 1);
    } else {
        e->cur_cb_id = 0;
    }
    transmit(e);
}

static void retry_or_fail(zw_engine_t *e)
{
    if (e->attempts < ZW_MAX_ATTEMPTS) {
        e->state = ZW_ENGINE_BACKOFF;
        e->deadline = e->now + 100 + 1000u * (e->attempts - 1);
    } else {
        complete(e, ZW_ERR_NO_ACK, NULL);
    }
}

static void after_ack(zw_engine_t *e)
{
    if (e->cur.expect_response) {
        e->state = ZW_ENGINE_WAIT_RESPONSE;
        e->deadline = e->now + (e->cur.response_timeout_ms ? e->cur.response_timeout_ms
                                                             : ZW_DEFAULT_RESPONSE_TIMEOUT_MS);
    } else if (e->cur.expect_callback) {
        e->state = ZW_ENGINE_WAIT_CALLBACK;
        e->deadline = e->now + (e->cur.callback_timeout_ms ? e->cur.callback_timeout_ms
                                                             : ZW_DEFAULT_CALLBACK_TIMEOUT_MS);
    } else {
        complete(e, ZW_OK, NULL);
    }
}

static void handle_response(zw_engine_t *e, const zw_frame_t *f)
{
    e->response = *f;
    e->have_response = true;
    if (e->cur.response_ok && !e->cur.response_ok(f)) {
        complete(e, ZW_ERR_RESPONSE_FAILED, NULL);
        return;
    }
    if (e->cur.expect_callback) {
        e->state = ZW_ENGINE_WAIT_CALLBACK;
        e->deadline = e->now + (e->cur.callback_timeout_ms ? e->cur.callback_timeout_ms
                                                             : ZW_DEFAULT_CALLBACK_TIMEOUT_MS);
    } else {
        complete(e, ZW_OK, NULL);
    }
}

static void handle_frame(zw_engine_t *e, const zw_frame_t *f)
{
    e->stats.rx_frames++;

    if (f->type == ZW_TYPE_RES) {
        if (f->func_id == e->cur.func_id && e->cur.expect_response) {
            if (e->state == ZW_ENGINE_WAIT_RESPONSE) {
                handle_response(e, f);
                return;
            }
            if (e->state == ZW_ENGINE_WAIT_ACK) {
                /* ACK got lost but the response made it: accept both. */
                handle_response(e, f);
                return;
            }
        }
        e->stats.stale_frames++;
        return;
    }

    /* REQ from controller: our callback, or unsolicited. */
    if (e->state == ZW_ENGINE_WAIT_CALLBACK && f->func_id == e->cur.func_id && f->len >= 1 &&
        f->payload[0] == e->cur_cb_id) {
        if (e->cur.callback_final && !e->cur.callback_final(f)) {
            e->deadline = e->now + (e->cur.callback_timeout_ms ? e->cur.callback_timeout_ms
                                                               : ZW_DEFAULT_CALLBACK_TIMEOUT_MS);
            return;
        }
        complete(e, ZW_OK, f);
        return;
    }
    e->stats.unsolicited++;
    if (e->on_unsolicited) {
        e->depth++;
        e->on_unsolicited(e->unsolicited_ctx, f);
        e->depth--;
    }
}

void zw_engine_on_rx(zw_engine_t *e, const uint8_t *data, size_t len, uint32_t now)
{
    e->now = now;
    if (e->trace && len) {
        e->trace(e->trace_ctx, 'R', data, len);
    }
    for (size_t i = 0; i < len; i++) {
        zw_frame_t frame;
        uint32_t garbage_before = e->parser.garbage;
        zw_parse_result_t r = zw_parser_feed(&e->parser, data[i], now, &frame);
        e->stats.rx_garbage += e->parser.garbage - garbage_before;
        switch (r) {
        case ZW_PARSE_NONE:
            break;
        case ZW_PARSE_ACK:
            if (e->state == ZW_ENGINE_WAIT_ACK) {
                after_ack(e);
            }
            break;
        case ZW_PARSE_NAK:
            e->stats.rx_nak++;
            if (e->state == ZW_ENGINE_WAIT_ACK) {
                retry_or_fail(e);
            }
            break;
        case ZW_PARSE_CAN:
            e->stats.rx_can++;
            if (e->state == ZW_ENGINE_WAIT_ACK) {
                retry_or_fail(e);
            }
            break;
        case ZW_PARSE_BAD_FRAME:
            e->stats.rx_bad_checksum++;
            zw_engine_send_raw(e, ZW_NAK);
            break;
        case ZW_PARSE_FRAME:
            zw_engine_send_raw(e, ZW_ACK);
            handle_frame(e, &frame);
            break;
        }
    }
    start_next(e);
}

void zw_engine_poll(zw_engine_t *e, uint32_t now)
{
    e->now = now;

    if (zw_parser_busy(&e->parser) &&
        (uint32_t)(now - e->parser.start_ms) > ZW_FRAME_RX_TIMEOUT_MS) {
        e->stats.rx_garbage += e->parser.pos;
        e->parser.garbage += e->parser.pos;
        e->parser.timeouts++;
        e->parser.pos = 0;
    }

    if (e->state != ZW_ENGINE_IDLE && time_reached(now, e->deadline)) {
        switch (e->state) {
        case ZW_ENGINE_WAIT_ACK:
            e->stats.ack_timeouts++;
            retry_or_fail(e);
            break;
        case ZW_ENGINE_BACKOFF:
            transmit(e);
            break;
        case ZW_ENGINE_WAIT_RESPONSE:
            e->stats.response_timeouts++;
            complete(e, ZW_ERR_RESPONSE_TIMEOUT, NULL);
            break;
        case ZW_ENGINE_WAIT_CALLBACK:
            e->stats.callback_timeouts++;
            complete(e, ZW_ERR_CALLBACK_TIMEOUT, NULL);
            break;
        default:
            break;
        }
    }
    start_next(e);
}

uint32_t zw_engine_next_timeout(const zw_engine_t *e, uint32_t now)
{
    uint32_t t = UINT32_MAX;
    if (e->state != ZW_ENGINE_IDLE) {
        t = time_reached(now, e->deadline) ? 0 : e->deadline - now;
    } else if (e->q_count > 0) {
        t = 0;
    }
    if (zw_parser_busy(&e->parser)) {
        uint32_t end = e->parser.start_ms + ZW_FRAME_RX_TIMEOUT_MS + 1;
        uint32_t pt = time_reached(now, end) ? 0 : end - now;
        if (e->state == ZW_ENGINE_IDLE && e->q_count > 0) {
            t = pt; /* queued work is waiting for the partial frame */
        }
        if (pt < t) t = pt;
    }
    return t;
}

void zw_engine_abort_all(zw_engine_t *e, zw_status_t reason)
{
    e->depth++;
    if (e->state != ZW_ENGINE_IDLE) {
        complete(e, reason, NULL);
    }
    while (e->q_count > 0) {
        zw_request_t req = e->queue[e->q_head];
        e->q_head = (uint8_t)((e->q_head + 1) % ZW_QUEUE_LEN);
        e->q_count--;
        if (req.done) {
            req.done(req.ctx, reason, NULL, NULL);
        }
    }
    e->depth--;
    e->state = ZW_ENGINE_IDLE;
    e->have_response = false;
    zw_parser_init(&e->parser);
}
