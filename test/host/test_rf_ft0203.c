#include <string.h>
#include "testing.h"
#include "../../main/rf_ft0203.h"

static int from_str(const char *s, uint8_t *b)
{
    int n = 0;
    for (; *s; s++) b[n++] = *s == '/' ? 2 : (uint8_t)(*s - '0');
    return n;
}

/* the frame the hub heard (as rf_mc_decode gives it: the preamble reads as ones) */
static const char *k_heard = "1111111110101001001000000000100000101000001101000001110111111111111111100100110";

TEST(ft0203_real_frame)
{
    uint8_t b[128];
    int n = from_str(k_heard, b);
    ft0203_msg_t m;
    CHECK(ft0203_find(b, n, &m));
    CHECK_EQ(m.id, 1152);
    CHECK(!m.battery_ok);
    CHECK(m.avg_ms > 1.95f && m.avg_ms < 2.05f);
    CHECK(m.gust_ms > 2.55f && m.gust_ms < 2.65f);
    CHECK_EQ(m.dir, 270);
    CHECK_EQ(m.b[8], 0x26);
}

TEST(ft0203_rejects_bad_crc_and_breaks)
{
    uint8_t b[128];
    int n = from_str(k_heard, b);
    ft0203_msg_t m;
    b[40] ^= 1; /* one bit flipped in the gust */
    CHECK(!ft0203_find(b, n, &m));
    n = from_str(k_heard, b);
    b[50] = 2; /* a row break inside the frame */
    CHECK(!ft0203_find(b, n, &m));
    CHECK(!ft0203_find(b, 40, &m)); /* too short */
}
