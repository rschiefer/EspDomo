#include <string.h>
#include "testing.h"
#include "../../main/rf_davis.h"

/* a packet as the ISS sends it: bytes 0-5, CRC, 0xFFFF, each byte least significant bit first */
static void make(uint8_t *raw, uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3, uint8_t b4, uint8_t b5)
{
    uint8_t b[10] = {b0, b1, b2, b3, b4, b5, 0, 0, 0xFF, 0xFF};
    uint16_t crc = davis_crc(b, 6);
    b[6] = (uint8_t)(crc >> 8);
    b[7] = (uint8_t)crc;
    for (int i = 0; i < 10; i++) raw[i] = davis_reverse(b[i]);
}

TEST(davis_reverse_and_crc)
{
    CHECK_EQ(davis_reverse(0x01), 0x80);
    CHECK_EQ(davis_reverse(0xCB), 0xD3);
    /* CRC-16/XMODEM check value */
    CHECK_EQ(davis_crc((const uint8_t *)"123456789", 9), 0x31C3);
    CHECK_EQ(davis_period_ms(1), 2562);
}

TEST(davis_decode_readings)
{
    uint8_t raw[10];
    davis_msg_t m;
    /* temperature 70.0 F (11200 = 0x2BC0), id 1, wind 5 mph from 0x40 */
    make(raw, 0x80, 5, 0x40, 0x2B, 0xC0, 0x00);
    CHECK(davis_parse(raw, &m));
    CHECK_EQ(m.id, 1);
    CHECK_EQ(m.type, 8);
    CHECK(m.has_temp && m.temp_f > 69.99f && m.temp_f < 70.01f);
    CHECK_EQ(m.wind_mph, 5);
    CHECK_EQ(m.wind_dir, 90);
    CHECK(!m.low_battery);
    /* below zero */
    make(raw, 0x80, 0, 0, 0xFE, 0x70, 0);
    CHECK(davis_parse(raw, &m) && m.temp_f < -2.49f && m.temp_f > -2.51f);
    /* humidity 54.3 % (543 = 0x21F): low byte in b3, high nibble in b4's top */
    make(raw, 0xA2, 0, 0, 0x1F, 0x20, 0);
    CHECK(davis_parse(raw, &m));
    CHECK_EQ(m.id, 3);
    CHECK(m.has_hum && m.humidity > 54.29f && m.humidity < 54.31f);
    /* rain tips, low battery */
    make(raw, 0xE8, 0, 0, 0x85, 0, 0);
    CHECK(davis_parse(raw, &m) && m.has_rain && m.rain_tips == 5 && m.low_battery && m.id == 1);
    /* no rain */
    make(raw, 0x50, 0, 0, 0xFF, 0, 0);
    CHECK(davis_parse(raw, &m) && m.has_rate && m.rain_rate_inh == 0);
    /* supercap 3.21 V: 321 = 80*4 + 1 */
    make(raw, 0x20, 0, 0, 80, 0x40, 0);
    CHECK(davis_parse(raw, &m) && m.has_cap && m.supercap_v > 3.20f && m.supercap_v < 3.22f);
}

TEST(davis_rejects_bad)
{
    uint8_t raw[10];
    davis_msg_t m;
    make(raw, 0x80, 5, 0x40, 0x2B, 0xC0, 0x00);
    raw[3] ^= 0x10;
    CHECK(!davis_parse(raw, &m));
    memset(raw, 0, sizeof(raw));
    CHECK(!davis_parse(raw, &m));
    /* all 51 channels between 902 and 928 MHz (26 MHz crystal) */
    for (int i = 0; i < DAVIS_CHANNELS; i++) {
        uint32_t f = (uint32_t)davis_freq_us[i][0] << 16 | davis_freq_us[i][1] << 8 | davis_freq_us[i][2];
        double hz = f * 26e6 / 65536.0;
        CHECK(hz > 902e6 && hz < 928e6);
    }
}
