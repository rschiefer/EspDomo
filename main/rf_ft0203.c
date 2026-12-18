#include "rf_ft0203.h"
#include <string.h>

static uint8_t crc8(const uint8_t *b, int n)
{
    uint8_t c = 0xc0;
    for (int i = 0; i < n; i++) {
        c ^= b[i];
        for (int k = 0; k < 8; k++) c = (uint8_t)(c & 0x80 ? (c << 1) ^ 0x31 : c << 1);
    }
    return c;
}

bool ft0203_find(const uint8_t *bits, int n, ft0203_msg_t *m)
{
    for (int o = 0; o + 64 <= n; o++) {
        uint8_t b[9] = {0x14};
        bool clean = true;
        for (int i = 0; i < 64 && clean; i++) {
            if (bits[o + i] > 1) clean = false;
            else b[1 + i / 8] = (uint8_t)(b[1 + i / 8] << 1 | bits[o + i]);
        }
        if (!clean || b[6] != 0xff || b[7] != 0xff || crc8(b, 9) != 0) continue;
        memset(m, 0, sizeof(*m));
        memcpy(m->b, b, 9);
        m->id = b[1] << 3 | b[2] >> 5;
        m->battery_ok = (b[2] >> 4) & 1;
        m->avg_ms = (float)(((b[2] & 1) << 8) | b[3]) / 10.0f;
        m->gust_ms = (float)(((b[2] >> 1 & 1) << 8) | b[4]) / 10.0f;
        m->dir = ((b[2] >> 2 & 1) << 8) | b[5];
        return true;
    }
    return false;
}
