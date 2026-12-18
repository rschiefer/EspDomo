#include <string.h>
#include "testing.h"
#include "../../main/rf_mc.h"

static void to_str(const uint8_t *b, int n, char *out)
{
    for (int i = 0; i < n; i++) out[i] = b[i] == 2 ? '/' : (char)('0' + b[i]);
    out[n] = 0;
}

/* encode bits as Manchester pulses ("10" = 1), half-bit u, merging equal neighbours */
static int encode(const char *bits, int u, int16_t *p)
{
    int n = 0, lvl = -1, len = 0;
    for (const char *c = bits; *c; c++)
        for (int h = 0; h < 2; h++) {
            int l = (*c == '1') ^ h;
            if (l == lvl) len += u;
            else {
                if (lvl >= 0) p[n++] = (int16_t)(lvl ? len : -len);
                lvl = l;
                len = u;
            }
        }
    if (lvl == 1) p[n++] = (int16_t)len;
    return n;
}

/* a real burst the hub heard on 433.92 MHz every 16 s (an unknown sensor): it read it as PWM */
static const int16_t k_heard[] = {
    515, -473, 509, -453, 519, -463, 513, -465, 517, -457, 515, -469, 511, -467, 511, -469, 509,
    -935, 1013, -939, 1023, -939, 515, -467, 993, -959, 511, -449, 1015, -951, 529, -445, 517, -471,
    493, -485, 503, -473, 511, -471, 513, -449, 525, -453, 519, -463, 1017, -925, 543, -433, 519,
    -473, 509, -471, 515, -443, 1023, -947, 993, -949, 513, -467, 513, -467, 515, -469, 497, -459,
    1021, -445, 537, -949, 985, -961, 511, -469, 511, -465, 487, -489, 509, -469, 997, -467, 485,
    -473, 527, -949, 993, -479, 507, -475, 495, -493, 487, -469, 505, -461, 521, -463, 511, -463,
    511, -461, 511, -479, 517, -447, 515, -467, 527, -461, 487, -487, 491, -487, 495, -479, 503,
    -949, 517, -465, 1001, -947, 511, -465, 1005, -475, 501, -973, 491
};

TEST(rf_mc_real_burst)
{
    int unit = 0;
    CHECK(rf_mc_looks(507, 1006, 455, 950, &unit));
    CHECK(unit > 450 && unit < 510);
    uint8_t b[256];
    char s[260];
    int n = rf_mc_decode(k_heard, (int)(sizeof(k_heard) / sizeof(k_heard[0])), unit, 1600, b, 256);
    to_str(b, n, s);
    CHECK_STR(s, "1111111110101001001000000000100000101000001101000001110111111111111111100100110");
}

TEST(rf_mc_not_pwm_or_ppm)
{
    CHECK(!rf_mc_looks(200, 400, 400, 0, NULL));   /* PWM: one gap width */
    CHECK(!rf_mc_looks(500, 0, 1000, 2000, NULL)); /* PPM: one pulse width */
    CHECK(!rf_mc_looks(300, 900, 300, 900, NULL)); /* 1:3, not Manchester */
}

TEST(rf_mc_round_trip_and_rows)
{
    const char *msg = "0000000001010110110111111111011111010111110010111110001";
    int16_t p[400];
    int n = encode(msg, 490, p);
    p[n++] = -9000; /* a row gap, then the message again */
    n += encode(msg, 500, p + n);
    uint8_t b[300];
    char s[300], want[300];
    int nb = rf_mc_decode(p, n, 495, 3000, b, 300);
    to_str(b, nb, s);
    snprintf(want, sizeof(want), "%s/%s", msg, msg);
    CHECK_STR(s, want);
}

TEST(rf_mc_resyncs_after_a_glitch)
{
    int16_t p[200];
    int n = encode("1100101011110000", 500, p);
    int g = 4;
    while (g < n && p[g] != 500 && p[g] != -500) g++;
    CHECK(g < n);
    p[g] = (int16_t)(p[g] > 0 ? 1000 : -1000); /* one pulse a half-bit too long */
    uint8_t b[64];
    int nb = rf_mc_decode(p, n, 500, 3000, b, 64);
    int rows = 0;
    for (int i = 0; i < nb; i++) rows += b[i] == 2;
    CHECK(rows >= 1);      /* it broke the row there */
    CHECK(nb >= 12);       /* and kept decoding after it */
}
