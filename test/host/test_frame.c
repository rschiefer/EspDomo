#include "testing.h"
#include "zw_frame.h"

TEST(frame_encode_get_version)
{
    uint8_t out[16];
    size_t n = zw_frame_encode(ZW_TYPE_REQ, 0x15, NULL, 0, out, sizeof(out));
    const uint8_t expect[] = {0x01, 0x03, 0x00, 0x15, 0xE9};
    CHECK_EQ(n, 5);
    CHECK_MEM(out, expect, 5);
}

TEST(frame_encode_setup_get_supported)
{
    uint8_t out[16];
    const uint8_t pl[] = {0x01};
    size_t n = zw_frame_encode(ZW_TYPE_REQ, 0x0B, pl, 1, out, sizeof(out));
    uint8_t expect[8];
    size_t en = hex2bin("01 04 00 0b 01 f1", expect, sizeof(expect));
    CHECK_EQ(n, en);
    CHECK_MEM(out, expect, en);
}

TEST(frame_encode_too_big)
{
    uint8_t out[300];
    uint8_t pl[ZW_MAX_PAYLOAD + 1] = {0};
    CHECK_EQ(zw_frame_encode(0, 0x13, pl, sizeof(pl), out, sizeof(out)), 0);
    CHECK_EQ(zw_frame_encode(0, 0x13, pl, ZW_MAX_PAYLOAD, out, sizeof(out)), ZW_MAX_PAYLOAD + 5);
    CHECK_EQ(zw_frame_encode(0, 0x13, pl, 10, out, 14), 0);
}

static int feed_all(zw_parser_t *p, const uint8_t *d, size_t n, uint32_t t, zw_frame_t *f,
                    zw_parse_result_t *last)
{
    int frames = 0;
    for (size_t i = 0; i < n; i++) {
        zw_parse_result_t r = zw_parser_feed(p, d[i], t, f);
        if (r != ZW_PARSE_NONE) *last = r;
        if (r == ZW_PARSE_FRAME) frames++;
    }
    return frames;
}

/* Real capture: GetVersion response from the ZST39. */
TEST(parser_real_get_version_response)
{
    uint8_t d[64];
    size_t n = hex2bin("01 10 01 15 5a 2d 57 61 76 65 20 37 2e 32 33 00 07 96", d, sizeof(d));
    zw_parser_t p;
    zw_parser_init(&p);
    zw_frame_t f;
    zw_parse_result_t last = ZW_PARSE_NONE;
    CHECK_EQ(feed_all(&p, d, n, 0, &f, &last), 1);
    CHECK_EQ(f.type, ZW_TYPE_RES);
    CHECK_EQ(f.func_id, 0x15);
    CHECK_EQ(f.len, 13);
    CHECK(memcmp(f.payload, "Z-Wave 7.23", 11) == 0);
    CHECK_EQ(f.payload[12], 0x07);
}

/* The ESP32 capture delivered the same frame in 16+2 byte USB packets. */
TEST(parser_split_across_packets)
{
    uint8_t d[64];
    size_t n = hex2bin("01 10 01 15 5a 2d 57 61 76 65 20 37 2e 32 33 00 07 96", d, sizeof(d));
    for (size_t split = 1; split < n; split++) {
        zw_parser_t p;
        zw_parser_init(&p);
        zw_frame_t f;
        zw_parse_result_t last = ZW_PARSE_NONE;
        int frames = feed_all(&p, d, split, 0, &f, &last);
        frames += feed_all(&p, d + split, n - split, 5, &f, &last);
        CHECK_EQ(frames, 1);
        CHECK_EQ(f.func_id, 0x15);
    }
}

TEST(parser_ack_then_frame_in_one_chunk)
{
    uint8_t d[64];
    size_t n = hex2bin("06 01 04 01 05 3c c3 06", d, sizeof(d));
    zw_parser_t p;
    zw_parser_init(&p);
    zw_frame_t f;
    zw_parse_result_t results[8];
    int k = 0;
    for (size_t i = 0; i < n; i++) {
        zw_parse_result_t r = zw_parser_feed(&p, d[i], 0, &f);
        if (r != ZW_PARSE_NONE) results[k++] = r;
    }
    CHECK_EQ(k, 3);
    CHECK_EQ(results[0], ZW_PARSE_ACK);
    CHECK_EQ(results[1], ZW_PARSE_FRAME);
    CHECK_EQ(results[2], ZW_PARSE_ACK);
    CHECK_EQ(f.func_id, 0x05);
    CHECK_EQ(f.payload[0], 0x3c);
}

TEST(parser_bad_checksum)
{
    uint8_t d[16];
    size_t n = hex2bin("01 04 01 05 3c c4", d, sizeof(d));
    zw_parser_t p;
    zw_parser_init(&p);
    zw_frame_t f;
    zw_parse_result_t last = ZW_PARSE_NONE;
    CHECK_EQ(feed_all(&p, d, n, 0, &f, &last), 0);
    CHECK_EQ(last, ZW_PARSE_BAD_FRAME);
    /* parser recovers for the next frame */
    n = hex2bin("01 04 01 05 3c c3", d, sizeof(d));
    CHECK_EQ(feed_all(&p, d, n, 0, &f, &last), 1);
}

TEST(parser_garbage_and_bad_len)
{
    uint8_t d[32];
    /* junk, SOF with LEN=2 (invalid), then a valid frame */
    size_t n = hex2bin("ff 00 42 01 02 01 04 01 05 3c c3", d, sizeof(d));
    zw_parser_t p;
    zw_parser_init(&p);
    zw_frame_t f;
    zw_parse_result_t last = ZW_PARSE_NONE;
    CHECK_EQ(feed_all(&p, d, n, 0, &f, &last), 1);
    CHECK(p.garbage >= 3);
}

TEST(parser_timeout_drops_partial)
{
    uint8_t d[16];
    size_t n = hex2bin("01 04 01", d, sizeof(d));
    zw_parser_t p;
    zw_parser_init(&p);
    zw_frame_t f;
    zw_parse_result_t last = ZW_PARSE_NONE;
    feed_all(&p, d, n, 0, &f, &last);
    CHECK(zw_parser_busy(&p));
    /* rest arrives far too late; parser restarts and finds a new frame */
    n = hex2bin("01 04 01 05 3c c3", d, sizeof(d));
    CHECK_EQ(feed_all(&p, d, n, 5000, &f, &last), 1);
    CHECK_EQ(p.timeouts, 1);
}

/* Randomized: frames interleaved with junk and split arbitrarily always decode. */
TEST(parser_fuzz_roundtrip)
{
    srand(1234);
    for (int iter = 0; iter < 2000; iter++) {
        uint8_t stream[2048];
        size_t sn = 0;
        int expected = 0;
        uint8_t funcs[16];
        while (sn < 1500) {
            if (rand() % 4 == 0) {
                /* junk byte that can't be mistaken for SOF/ACK/NAK/CAN */
                uint8_t j;
                do { j = (uint8_t)rand(); } while (j == ZW_SOF || j == ZW_ACK || j == ZW_NAK || j == ZW_CAN);
                stream[sn++] = j;
                continue;
            }
            uint8_t pl[ZW_MAX_PAYLOAD];
            size_t pn = (size_t)rand() % 60;
            for (size_t i = 0; i < pn; i++) pl[i] = (uint8_t)rand();
            uint8_t fid = (uint8_t)rand();
            size_t w = zw_frame_encode((uint8_t)(rand() & 1), fid, pl, pn, stream + sn,
                                       sizeof(stream) - sn);
            if (!w) break;
            sn += w;
            if (expected < 16) funcs[expected] = fid;
            expected++;
        }
        zw_parser_t p;
        zw_parser_init(&p);
        int got = 0;
        size_t i = 0;
        while (i < sn) {
            size_t chunk = 1 + (size_t)rand() % 64;
            for (size_t k = 0; k < chunk && i < sn; k++, i++) {
                zw_frame_t f;
                if (zw_parser_feed(&p, stream[i], 0, &f) == ZW_PARSE_FRAME) {
                    if (got < 16) CHECK_EQ(f.func_id, funcs[got]);
                    got++;
                }
            }
        }
        CHECK_EQ(got, expected);
        if (got != expected) break;
    }
}

/* Random garbage must never crash or overrun the parser. */
TEST(parser_fuzz_garbage)
{
    srand(99);
    zw_parser_t p;
    zw_parser_init(&p);
    for (int i = 0; i < 200000; i++) {
        zw_frame_t f;
        zw_parse_result_t r = zw_parser_feed(&p, (uint8_t)rand(), (uint32_t)i, &f);
        if (r == ZW_PARSE_FRAME) {
            CHECK(f.len <= ZW_MAX_PAYLOAD);
        }
        CHECK(p.pos < sizeof(p.buf));
    }
}
