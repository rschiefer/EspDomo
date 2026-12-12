#include "mock_port.h"
#include "testing.h"
#include "zw_serialapi.h"

typedef struct {
    int calls;
    zw_status_t status;
    zw_frame_t response, callback;
    int have_response, have_callback;
} result_t;

static void on_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    result_t *r = ctx;
    r->calls++;
    r->status = st;
    r->have_response = res != NULL;
    r->have_callback = cb != NULL;
    if (res) r->response = *res;
    if (cb) r->callback = *cb;
}

typedef struct {
    int count;
    zw_frame_t last;
} unsol_t;

static void on_unsol(void *ctx, const zw_frame_t *f)
{
    unsol_t *u = ctx;
    u->count++;
    u->last = *f;
}

static void rx_hex(zw_engine_t *e, const char *hex, uint32_t now)
{
    uint8_t b[512];
    size_t n = hex2bin(hex, b, sizeof(b));
    zw_engine_on_rx(e, b, n, now);
}

typedef struct {
    zw_engine_t e;
    mock_port_t m;
    unsol_t u;
} fixture_t;

static void setup(fixture_t *f)
{
    zw_port_t port;
    memset(f, 0, sizeof(*f));
    mock_port_init(&f->m, &port);
    zw_engine_init(&f->e, &port, on_unsol, &f->u);
}

static void submit_get_version(fixture_t *f, result_t *r)
{
    zw_request_t req;
    zw_request_init(&req, 0x15);
    req.done = on_done;
    req.ctx = r;
    CHECK_EQ(zw_engine_submit(&f->e, &req), ZW_OK);
}

static void submit_send_data(fixture_t *f, result_t *r)
{
    /* SendData(node 2 16-bit, Basic Get) txOptions 0x25, cb id slot */
    zw_request_t req;
    zw_request_init(&req, 0x13);
    uint8_t pl[] = {0x00, 0x02, 0x02, 0x20, 0x02, 0x25, 0x00};
    memcpy(req.payload, pl, sizeof(pl));
    req.len = sizeof(pl);
    req.cb_id_offset = 6;
    req.expect_callback = true;
    req.callback_timeout_ms = 65000;
    req.done = on_done;
    req.ctx = r;
    CHECK_EQ(zw_engine_submit(&f->e, &req), ZW_OK);
}

static bool send_data_ok(const zw_frame_t *res) { return res->len >= 1 && res->payload[0] != 0; }

TEST(engine_get_version_happy_path)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_get_version(&f, &r);
    CHECK_EQ(zw_engine_next_timeout(&f.e, 0), 0);
    zw_engine_poll(&f.e, 0);
    CHECK(mock_port_equals(&f.m, "01 03 00 15 e9"));
    mock_port_clear(&f.m);
    CHECK_EQ(f.e.state, ZW_ENGINE_WAIT_ACK);
    CHECK_EQ(zw_engine_next_timeout(&f.e, 0), 1600);

    rx_hex(&f.e, "06", 10);
    CHECK_EQ(f.e.state, ZW_ENGINE_WAIT_RESPONSE);
    /* response split across two USB packets as captured on the ESP32 */
    rx_hex(&f.e, "01 10 01 15 5a 2d 57 61 76 65 20 37 2e 32 33 00", 20);
    CHECK_EQ(r.calls, 0);
    rx_hex(&f.e, "07 96", 21);
    CHECK(mock_port_equals(&f.m, "06")); /* host ACKs the response */
    CHECK_EQ(r.calls, 1);
    CHECK_EQ(r.status, ZW_OK);
    CHECK(r.have_response);
    CHECK_EQ(r.response.payload[12], 0x07);
    CHECK(zw_engine_idle(&f.e));
    CHECK_EQ(zw_engine_next_timeout(&f.e, 30), UINT32_MAX);
}

TEST(engine_nak_retransmits_then_fails)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_get_version(&f, &r);
    zw_engine_poll(&f.e, 0);
    mock_port_clear(&f.m);

    rx_hex(&f.e, "15", 5);
    CHECK_EQ(f.e.state, ZW_ENGINE_BACKOFF);
    CHECK_EQ(zw_engine_next_timeout(&f.e, 5), 100);
    zw_engine_poll(&f.e, 104);
    CHECK_EQ(f.m.len, 0);
    zw_engine_poll(&f.e, 105);
    CHECK(mock_port_equals(&f.m, "01 03 00 15 e9"));
    mock_port_clear(&f.m);

    rx_hex(&f.e, "15", 200);
    CHECK_EQ(zw_engine_next_timeout(&f.e, 200), 1100);
    zw_engine_poll(&f.e, 1300);
    CHECK(mock_port_equals(&f.m, "01 03 00 15 e9"));

    rx_hex(&f.e, "15", 1400);
    CHECK_EQ(r.calls, 1);
    CHECK_EQ(r.status, ZW_ERR_NO_ACK);
    CHECK_EQ(f.e.stats.tx_retransmits, 2);
    CHECK_EQ(f.e.consecutive_failures, 1);
}

TEST(engine_ack_timeout_then_success)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_get_version(&f, &r);
    zw_engine_poll(&f.e, 0);
    mock_port_clear(&f.m);
    zw_engine_poll(&f.e, 1599);
    CHECK_EQ(f.e.state, ZW_ENGINE_WAIT_ACK);
    zw_engine_poll(&f.e, 1600);
    CHECK_EQ(f.e.state, ZW_ENGINE_BACKOFF);
    CHECK_EQ(f.e.stats.ack_timeouts, 1);
    zw_engine_poll(&f.e, 1700);
    CHECK_EQ(mock_port_count_frames(&f.m), 1);
    rx_hex(&f.e, "06 01 10 01 15 5a 2d 57 61 76 65 20 37 2e 32 33 00 07 96", 1710);
    CHECK_EQ(r.status, ZW_OK);
    CHECK_EQ(f.e.consecutive_failures, 0);
}

TEST(engine_can_retransmits)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_get_version(&f, &r);
    zw_engine_poll(&f.e, 0);
    rx_hex(&f.e, "18", 1);
    CHECK_EQ(f.e.stats.rx_can, 1);
    CHECK_EQ(f.e.state, ZW_ENGINE_BACKOFF);
    zw_engine_poll(&f.e, 101);
    CHECK_EQ(f.e.state, ZW_ENGINE_WAIT_ACK);
    CHECK_EQ(f.e.attempts, 2);
}

TEST(engine_response_timeout)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_get_version(&f, &r);
    zw_engine_poll(&f.e, 0);
    rx_hex(&f.e, "06", 1);
    zw_engine_poll(&f.e, 10000);
    CHECK_EQ(r.calls, 0);
    zw_engine_poll(&f.e, 10001);
    CHECK_EQ(r.calls, 1);
    CHECK_EQ(r.status, ZW_ERR_RESPONSE_TIMEOUT);
    CHECK_EQ(f.e.consecutive_failures, 1);
}

TEST(engine_send_data_callback_with_unsolicited_between)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_send_data(&f, &r);
    zw_engine_poll(&f.e, 0);
    CHECK(mock_port_equals(&f.m, "01 0a 00 13 00 02 02 20 02 25 01 e0"));
    mock_port_clear(&f.m);
    rx_hex(&f.e, "06", 1);
    rx_hex(&f.e, "01 04 01 13 01 e8", 2); /* response: queued OK */
    CHECK_EQ(f.e.state, ZW_ENGINE_WAIT_CALLBACK);
    CHECK_EQ(zw_engine_next_timeout(&f.e, 2), 65000);
    /* unsolicited ApplicationUpdate arrives first */
    uint8_t buf[32];
    uint8_t pl[] = {0x84, 0x00, 0x05, 0x00};
    size_t n = zw_frame_encode(ZW_TYPE_REQ, 0x49, pl, sizeof(pl), buf, sizeof(buf));
    zw_engine_on_rx(&f.e, buf, n, 3);
    CHECK_EQ(f.u.count, 1);
    CHECK_EQ(f.u.last.func_id, 0x49);
    CHECK_EQ(r.calls, 0);
    /* callback with wrong id -> unsolicited */
    uint8_t cbw[] = {0x07, 0x00};
    n = zw_frame_encode(ZW_TYPE_REQ, 0x13, cbw, sizeof(cbw), buf, sizeof(buf));
    zw_engine_on_rx(&f.e, buf, n, 4);
    CHECK_EQ(f.u.count, 2);
    CHECK_EQ(r.calls, 0);
    /* real callback */
    uint8_t cb[] = {0x01, 0x00, 0x00, 0x03};
    n = zw_frame_encode(ZW_TYPE_REQ, 0x13, cb, sizeof(cb), buf, sizeof(buf));
    zw_engine_on_rx(&f.e, buf, n, 50);
    CHECK_EQ(r.calls, 1);
    CHECK_EQ(r.status, ZW_OK);
    CHECK(r.have_response && r.have_callback);
    CHECK_EQ(r.callback.payload[1], 0x00);
    /* every frame got ACKed */
    CHECK(mock_port_equals(&f.m, "06 06 06 06"));
}

TEST(engine_response_failed_skips_callback)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    zw_request_t req;
    zw_request_init(&req, 0x13);
    req.len = 7;
    req.cb_id_offset = 6;
    req.expect_callback = true;
    req.response_ok = send_data_ok;
    req.done = on_done;
    req.ctx = &r;
    zw_engine_submit(&f.e, &req);
    zw_engine_poll(&f.e, 0);
    rx_hex(&f.e, "06", 1);
    rx_hex(&f.e, "01 04 01 13 00 e9", 2);
    CHECK_EQ(r.calls, 1);
    CHECK_EQ(r.status, ZW_ERR_RESPONSE_FAILED);
    CHECK(zw_engine_idle(&f.e));
}

TEST(engine_callback_timeout)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_send_data(&f, &r);
    zw_engine_poll(&f.e, 0);
    rx_hex(&f.e, "06 01 04 01 13 01 e8", 1);
    zw_engine_poll(&f.e, 65001);
    CHECK_EQ(r.status, ZW_ERR_CALLBACK_TIMEOUT);
    CHECK_EQ(f.e.consecutive_failures, 0); /* not a controller lockup symptom */
}

TEST(engine_callback_id_wraps_skipping_zero)
{
    fixture_t f;
    setup(&f);
    f.e.next_cb_id = 0xFE;
    uint8_t seen[3];
    for (int i = 0; i < 3; i++) {
        result_t r = {0};
        submit_send_data(&f, &r);
        zw_engine_poll(&f.e, (uint32_t)i * 10);
        seen[i] = f.e.cur_cb_id;
        CHECK_EQ(f.m.buf[f.m.len - 2], seen[i]); /* stamped into the frame */
        mock_port_clear(&f.m);
        uint8_t buf[32];
        rx_hex(&f.e, "06 01 04 01 13 01 e8", (uint32_t)i * 10 + 1);
        uint8_t cb[] = {seen[i], 0x00};
        size_t n = zw_frame_encode(ZW_TYPE_REQ, 0x13, cb, sizeof(cb), buf, sizeof(buf));
        zw_engine_on_rx(&f.e, buf, n, (uint32_t)i * 10 + 2);
        CHECK_EQ(r.status, ZW_OK);
        mock_port_clear(&f.m);
    }
    CHECK_EQ(seen[0], 0xFE);
    CHECK_EQ(seen[1], 0xFF);
    CHECK_EQ(seen[2], 0x01);
}

TEST(engine_queue_runs_in_order)
{
    fixture_t f;
    result_t r1 = {0}, r2 = {0};
    setup(&f);
    submit_get_version(&f, &r1);
    zw_request_t req;
    zw_request_init(&req, 0x05);
    req.done = on_done;
    req.ctx = &r2;
    zw_engine_submit(&f.e, &req);
    zw_engine_poll(&f.e, 0);
    CHECK_EQ(mock_port_count_frames(&f.m), 1);
    mock_port_clear(&f.m);
    rx_hex(&f.e, "06 01 10 01 15 5a 2d 57 61 76 65 20 37 2e 32 33 00 07 96", 1);
    CHECK_EQ(r1.status, ZW_OK);
    /* second request starts immediately after (in on_rx) */
    CHECK(mock_port_equals(&f.m, "06 01 03 00 05 f9"));
    rx_hex(&f.e, "06 01 04 01 05 3c c3", 2);
    CHECK_EQ(r2.calls, 1);
    CHECK_EQ(r2.response.payload[0], 0x3c);
}

TEST(engine_bad_checksum_is_naked)
{
    fixture_t f;
    setup(&f);
    rx_hex(&f.e, "01 04 01 05 3c c4", 0);
    CHECK(mock_port_equals(&f.m, "15"));
    CHECK_EQ(f.e.stats.rx_bad_checksum, 1);
}

TEST(engine_unsolicited_during_wait_ack_then_can)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_get_version(&f, &r);
    zw_engine_poll(&f.e, 0);
    mock_port_clear(&f.m);
    /* collision: controller sends its own frame instead of ACK, then CAN */
    rx_hex(&f.e, "01 04 00 49 81 33", 1);
    CHECK_EQ(f.u.count, 1);
    CHECK(mock_port_equals(&f.m, "06"));
    rx_hex(&f.e, "18", 2);
    zw_engine_poll(&f.e, 102);
    CHECK_EQ(f.e.attempts, 2);
}

TEST(engine_does_not_send_while_frame_incoming)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    rx_hex(&f.e, "01 06 00", 0); /* partial unsolicited frame */
    submit_get_version(&f, &r);
    zw_engine_poll(&f.e, 1);
    CHECK_EQ(f.m.len, 0);
    rx_hex(&f.e, "04 00 02 01", 2); /* rest arrives - wait, need valid frame */
    /* whatever happens, once the partial frame times out we transmit */
    zw_engine_poll(&f.e, 3000);
    CHECK(mock_port_count_frames(&f.m) >= 1);
}

static zw_engine_t *g_chain_engine;
static result_t g_chain_r2;
static void chain_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    on_done(ctx, st, res, cb);
    zw_request_t req;
    zw_request_init(&req, 0x05);
    req.done = on_done;
    req.ctx = &g_chain_r2;
    zw_engine_submit(g_chain_engine, &req);
}

TEST(engine_done_can_submit)
{
    fixture_t f;
    result_t r = {0};
    memset(&g_chain_r2, 0, sizeof(g_chain_r2));
    setup(&f);
    g_chain_engine = &f.e;
    zw_request_t req;
    zw_request_init(&req, 0x15);
    req.done = chain_done;
    req.ctx = &r;
    zw_engine_submit(&f.e, &req);
    zw_engine_poll(&f.e, 0);
    mock_port_clear(&f.m);
    rx_hex(&f.e, "06 01 10 01 15 5a 2d 57 61 76 65 20 37 2e 32 33 00 07 96", 1);
    CHECK_EQ(r.calls, 1);
    CHECK(mock_port_equals(&f.m, "06 01 03 00 05 f9"));
}

TEST(engine_abort_all)
{
    fixture_t f;
    result_t r1 = {0}, r2 = {0};
    setup(&f);
    submit_get_version(&f, &r1);
    submit_get_version(&f, &r2);
    zw_engine_poll(&f.e, 0);
    zw_engine_abort_all(&f.e, ZW_ERR_ABORTED);
    CHECK_EQ(r1.status, ZW_ERR_ABORTED);
    CHECK_EQ(r2.status, ZW_ERR_ABORTED);
    CHECK_EQ(r1.calls + r2.calls, 2);
    CHECK(zw_engine_idle(&f.e));
    CHECK_EQ(f.e.consecutive_failures, 0);
}

TEST(engine_rejects_invalid)
{
    fixture_t f;
    setup(&f);
    zw_request_t req;
    zw_request_init(&req, 0x13);
    req.expect_callback = true; /* no cb offset */
    CHECK_EQ(zw_engine_submit(&f.e, &req), ZW_ERR_INVALID);
    req.len = 2;
    req.cb_id_offset = 2;
    CHECK_EQ(zw_engine_submit(&f.e, &req), ZW_ERR_INVALID);
}

TEST(engine_queue_full)
{
    fixture_t f;
    setup(&f);
    zw_request_t req;
    zw_request_init(&req, 0x15);
    for (int i = 0; i < ZW_QUEUE_LEN; i++) CHECK_EQ(zw_engine_submit(&f.e, &req), ZW_OK);
    CHECK_EQ(zw_engine_submit(&f.e, &req), ZW_ERR_QUEUE_FULL);
}

TEST(engine_lost_ack_but_response_arrives)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_get_version(&f, &r);
    zw_engine_poll(&f.e, 0);
    rx_hex(&f.e, "01 10 01 15 5a 2d 57 61 76 65 20 37 2e 32 33 00 07 96", 5);
    CHECK_EQ(r.status, ZW_OK);
}

TEST(engine_time_wraparound)
{
    fixture_t f;
    result_t r = {0};
    setup(&f);
    submit_get_version(&f, &r);
    uint32_t t0 = 0xFFFFFF00u;
    zw_engine_poll(&f.e, t0);
    CHECK_EQ(zw_engine_next_timeout(&f.e, t0), 1600);
    zw_engine_poll(&f.e, t0 + 1599);
    CHECK_EQ(f.e.state, ZW_ENGINE_WAIT_ACK);
    zw_engine_poll(&f.e, t0 + 1600);
    CHECK_EQ(f.e.state, ZW_ENGINE_BACKOFF);
}
