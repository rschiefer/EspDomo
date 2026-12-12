/*
 * Z-Wave Serial API transaction engine.
 *
 * One host->controller transaction at a time:
 *
 *   IDLE -> send frame -> WAIT_ACK --ACK--> WAIT_RESPONSE --RES--> WAIT_CALLBACK --REQ(cb id)--> done
 *                          |  NAK/CAN/timeout: retransmit (max 3 attempts, backoff 100 + 1000*n ms)
 *
 * Every valid frame from the controller is ACKed immediately; bad checksums are NAKed.
 * Frames that aren't the current transaction's response/callback go to the
 * unsolicited handler (ApplicationCommandHandler, ApplicationUpdate, AddNode progress, ...).
 *
 * The engine never blocks or reads a clock: callers pass `now` (ms, wrapping) into
 * on_rx()/poll() and ask next_timeout() how long they may sleep. That makes it
 * deterministic under test with a virtual clock.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zw_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZW_ACK_TIMEOUT_MS 1600
#define ZW_MAX_ATTEMPTS 3
#define ZW_DEFAULT_RESPONSE_TIMEOUT_MS 10000
#define ZW_DEFAULT_CALLBACK_TIMEOUT_MS 30000
#define ZW_QUEUE_LEN 24

typedef enum {
    ZW_OK = 0,
    ZW_ERR_NO_ACK,           /* not ACKed after all attempts (NAK/CAN/timeout) */
    ZW_ERR_RESPONSE_TIMEOUT,
    ZW_ERR_RESPONSE_FAILED,  /* response_ok() rejected the response; no callback will come */
    ZW_ERR_CALLBACK_TIMEOUT,
    ZW_ERR_QUEUE_FULL,
    ZW_ERR_ABORTED,          /* port closed / engine reset */
    ZW_ERR_INVALID,
} zw_status_t;

const char *zw_status_str(zw_status_t s);

typedef struct zw_request zw_request_t;

/* Completion. `response`/`callback` are NULL when not received. Called exactly once per
 * accepted request. May submit further requests. */
typedef void (*zw_done_fn)(void *ctx, zw_status_t status, const zw_frame_t *response,
                           const zw_frame_t *callback);

struct zw_request {
    uint8_t func_id;
    uint8_t len;
    uint8_t payload[ZW_MAX_PAYLOAD];
    int16_t cb_id_offset;          /* payload index to stamp the callback ID into, -1 = none */
    bool expect_response;
    bool expect_callback;          /* requires cb_id_offset >= 0 */
    uint32_t response_timeout_ms;  /* 0 = default */
    uint32_t callback_timeout_ms;  /* 0 = default */
    /* Optional: decides whether a response means "callback will follow". */
    bool (*response_ok)(const zw_frame_t *res);
    /* Optional: false = progress callback, keep waiting for another (timeout restarts). */
    bool (*callback_final)(const zw_frame_t *cb);
    zw_done_fn done;
    void *ctx;
};

/* Convenience initialiser: request with no payload. */
void zw_request_init(zw_request_t *r, uint8_t func_id);

typedef struct {
    /* Write raw bytes to the controller. Returns 0 on success. */
    int (*write)(void *ctx, const uint8_t *data, size_t len);
    void *ctx;
} zw_port_t;

typedef void (*zw_unsolicited_fn)(void *ctx, const zw_frame_t *frame);

/* Optional frame tracing hook (dir: 'T' tx, 'R' rx). */
typedef void (*zw_trace_fn)(void *ctx, char dir, const uint8_t *data, size_t len);

typedef enum {
    ZW_ENGINE_IDLE,
    ZW_ENGINE_WAIT_ACK,
    ZW_ENGINE_BACKOFF,
    ZW_ENGINE_WAIT_RESPONSE,
    ZW_ENGINE_WAIT_CALLBACK,
} zw_engine_state_t;

typedef struct {
    uint32_t tx_frames, rx_frames, tx_retransmits;
    uint32_t rx_nak, rx_can, rx_bad_checksum, rx_garbage;
    uint32_t ack_timeouts, response_timeouts, callback_timeouts;
    uint32_t unsolicited, stale_frames;
} zw_engine_stats_t;

typedef struct {
    zw_port_t port;
    zw_unsolicited_fn on_unsolicited;
    void *unsolicited_ctx;
    zw_trace_fn trace;
    void *trace_ctx;

    zw_parser_t parser;

    zw_request_t queue[ZW_QUEUE_LEN];
    uint8_t q_head, q_count;

    zw_engine_state_t state;
    zw_request_t cur;
    uint8_t attempts;
    uint8_t cur_cb_id;
    uint8_t next_cb_id;
    uint32_t deadline;
    zw_frame_t response;
    bool have_response;

    /* Consecutive transactions that ended in NO_ACK / RESPONSE_TIMEOUT. Reset on any
     * successful exchange. The driver uses it to trigger lockup recovery. */
    uint32_t consecutive_failures;

    uint32_t now; /* last time seen */
    int depth;    /* re-entrancy guard for done callbacks */
    zw_engine_stats_t stats;
} zw_engine_t;

void zw_engine_init(zw_engine_t *e, const zw_port_t *port, zw_unsolicited_fn on_unsolicited,
                    void *ctx);

/* Queue a request (copied). Returns ZW_OK or ZW_ERR_QUEUE_FULL / ZW_ERR_INVALID.
 * Transmission starts on the next poll()/on_rx(). */
zw_status_t zw_engine_submit(zw_engine_t *e, const zw_request_t *req);

/* Queue at the front (used for urgent requests like stopping inclusion). */
zw_status_t zw_engine_submit_front(zw_engine_t *e, const zw_request_t *req);

/* Bytes from the controller. */
void zw_engine_on_rx(zw_engine_t *e, const uint8_t *data, size_t len, uint32_t now);

/* Run timers and start queued transactions. */
void zw_engine_poll(zw_engine_t *e, uint32_t now);

/* ms until poll() must be called again; UINT32_MAX if nothing is pending. */
uint32_t zw_engine_next_timeout(const zw_engine_t *e, uint32_t now);

/* Fail the current and all queued requests with `reason`; reset parser. */
void zw_engine_abort_all(zw_engine_t *e, zw_status_t reason);

/* Send a raw byte (e.g. the initial NAK that flushes a half-received frame). */
void zw_engine_send_raw(zw_engine_t *e, uint8_t byte);

static inline bool zw_engine_idle(const zw_engine_t *e)
{
    return e->state == ZW_ENGINE_IDLE && e->q_count == 0;
}

#ifdef __cplusplus
}
#endif
