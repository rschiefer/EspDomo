/* Govee 433 MHz decoder (main/rf_govee.c) against frames sliced from real captures
 * attached to rtl_433 issues #1518 and #2265, sent the way the sensor sends them. */
#include <stdlib.h>
#include <string.h>

#include "../../main/rf_govee.h"
#include "testing.h"

/* hex = the inverted message; a 1 bit is a long pulse on air */
static int synth(const char *hex, int reps, int end_gap, int16_t *p)
{
    int np = 0;
    for (int r = 0; r < reps; r++) {
        for (int i = 0; i < 48; i++) {
            char c[2] = {hex[i / 4], 0};
            int bit = (int)strtol(c, NULL, 16) >> (3 - i % 4) & 1;
            p[np++] = bit ? 840 : 270;
            p[np++] = (int16_t)-(bit ? 280 : 840);
        }
        p[np - 1] = (int16_t)-end_gap;
        p[np++] = 265; /* the marker pulse after each frame */
        p[np++] = -8700;
    }
    return np;
}

static int16_t P[4000];

TEST(govee_leak_old_format)
{
    govee_msg_t m;
    int np = synth("6916fbfbf8bf", 13, 1456, P);
    CHECK(govee_decode_pulses(P, np, 2, &m));
    CHECK_EQ(m.ver, GOVEE_V1_PARITY);
    CHECK_EQ(m.id, 0x6916);
    CHECK_EQ(m.wet, 1);
    CHECK(!strcmp(m.event, "Water Leak"));
}

TEST(govee_button_and_leak_new_format)
{
    govee_msg_t m;
    int np = synth("21f23054dd3c", 13, 1970, P);
    CHECK(govee_decode_pulses(P, np, 2, &m));
    CHECK_EQ(m.ver, GOVEE_V2_CRC);
    CHECK_EQ(m.id, 0x21f2);
    CHECK_EQ(m.wet, 0);
    CHECK(!strcmp(m.event, "Button Press"));
    np = synth("21f23201b10e", 27, 1970, P);
    CHECK(govee_decode_pulses(P, np, 2, &m));
    CHECK_EQ(m.wet, 1);
    CHECK_EQ(m.leak_num, 1);
}

TEST(govee_battery_report)
{
    govee_msg_t m;
    int np = synth("2303fc4dfcb7", 13, 1456, P);
    CHECK(govee_decode_pulses(P, np, 2, &m));
    CHECK_EQ(m.battery_pct, 0x4d);
}

TEST(govee_rejects_bad_check_and_single_frames)
{
    govee_msg_t m;
    int np = synth("21f23054dd3d", 13, 1970, P); /* CRC off by one */
    CHECK(!govee_decode_pulses(P, np, 2, &m));
    np = synth("21f23054dd3c", 1, 1970, P); /* one frame: not enough to believe */
    CHECK(!govee_decode_pulses(P, np, 2, &m));
}
