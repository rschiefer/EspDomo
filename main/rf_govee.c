/* Govee 433 MHz sensors: ported from rtl_433 src/devices/govee.c (decoders "govee" and
 * "govee_h5054"); frame timings measured from the captures attached to rtl_433 issues #1518 and
 * #2265. Pure C: the host tests build it too. */
#include "rf_govee.h"

#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

/* rtl_433 crc16(): MSB-first, no reflection, no xorout. CRC-16/AUG-CCITT. */
static uint16_t crc16_ccitt(const uint8_t *m, int n, uint16_t poly, uint16_t init)
{
    uint16_t r = init;
    for (int i = 0; i < n; i++) {
        r ^= (uint16_t)m[i] << 8;
        for (int j = 0; j < 8; j++) r = (r & 0x8000) ? (uint16_t)((r << 1) ^ poly) : (uint16_t)(r << 1);
    }
    return r;
}

/* Decode one 6-byte (already inverted) message. Returns 1 if valid. */
int govee_decode_bytes(const uint8_t *b, govee_msg_t *o)
{
    memset(o, 0, sizeof(*o));
    memcpy(o->b, b, 6);
    o->id = (uint16_t)(b[0] << 8 | b[1]);
    o->wet = -1;
    o->battery_pct = -1;
    o->leak_num = -1;
    o->model = "Govee-Water";

    /* v2 (board rev ~2021+, rtl_433 "govee_h5054"): II II 3E DD CC CC, CRC over all 6 == 0 */
    if (crc16_ccitt(b, 6, 0x1021, 0x1d0f) == 0) {
        o->ver = GOVEE_V2_CRC;
        switch (b[2] & 0x0f) {
        case 0x0: o->event = "Button Press"; o->wet = 0; break;   /* DD always 0x54 */
        case 0x1: o->event = "Battery Report"; o->battery_pct = b[3]; break;
        case 0x2: o->event = "Water Leak"; o->wet = 1; o->leak_num = b[3]; break;
        default: o->event = "Unknown"; break;
        }
        return 1;
    }

    /* v1 (rtl_433 "govee"): II II ?E DD ?? 101PPPP1, P = nibble-xor of bytes 0..4 */
    if ((b[0] | b[1] | b[2] | b[3] | b[4]) == 0) return 0;   /* rtl_433 #3695 */
    if (o->id == 0xffff || b[5] == 0) return 0;
    if ((b[5] & 0xE1) != 0xA1) return 0;                     /* stricter than rtl_433: fixed 101....1 frame bits */
    uint16_t event = (uint16_t)(b[2] << 8 | b[3]);
    if (event == 0xffff) return 0;
    uint8_t x = b[0] ^ b[1] ^ b[2] ^ b[3] ^ b[4];
    if ((uint8_t)((x >> 4) ^ (x & 0x0f)) != ((b[5] >> 1) & 0x0f)) return 0;
    o->ver = GOVEE_V1_PARITY;
    int etype = b[2] & 0x0f;
    event &= 0x0fff;
    if (event == 0xafa)      { o->event = "Button Press"; o->wet = 0; }
    else if (event == 0xbfb) { o->event = "Water Leak"; o->wet = 1; }
    else if (etype == 0xc)   { o->event = "Battery Report"; o->battery_pct = b[3]; } /* mV ~ 1800 + 12*pct */
    else if (event == 0xdfd) { o->event = "Heartbeat"; }
    else if (event == 0xe7f) { o->event = "Open"; o->model = "Govee-Contact"; }
    else                     { o->event = "Unknown"; }
    return 1;
}

/* 48 raw bits (1 = short pulse) -> inverted bytes */
static void pack_inverted(const uint8_t *bits, uint8_t *b)
{
    for (int i = 0; i < 6; i++) {
        uint8_t v = 0;
        for (int j = 0; j < 8; j++) v = (uint8_t)(v << 1 | (bits[i * 8 + j] ? 0 : 1));
        b[i] = v;
    }
}

/*
 * From EspDomo bit rows (s_bits in rf433.c analyze(): 0/1, 2 = row break).
 * Accepts 48-bit rows and 49-bit rows (48 + the trailing ~265 us marker pulse,
 * which EspDomo glues on because its PWM row break is 3 x the longest gap
 * cluster ~= 2.5 ms, longer than the 1.46/1.97 ms end-of-frame gap).
 * Returns 1 and fills *o with the most-repeated valid message (needs >= min_rep).
 */
int govee_decode_rows(const uint8_t *bits, int n, int min_rep, govee_msg_t *o)
{
    govee_msg_t best = {0}, cur;
    int start = 0;
    for (int i = 0; i <= n; i++) {
        if (i < n && bits[i] != 2) continue;
        int len = i - start;
        if (len == 48 || len == 49) {
            uint8_t b[6];
            pack_inverted(bits + start, b);
            if (govee_decode_bytes(b, &cur)) {
                if (best.ver && !memcmp(best.b, cur.b, 6)) best.repeats++;
                else if (!best.ver || best.repeats < 1) { best = cur; best.repeats = 1; }
            }
        }
        start = i + 1;
    }
    if (!best.ver || best.repeats < min_rep) return 0;
    *o = best;
    return 1;
}

/*
 * Straight from signed pulse widths (s_p in rf433.c: +on / -off, us), so the
 * Govee decoder doesn't depend on the generic clustering in analyze().
 */
int govee_decode_pulses(const int16_t *p, int np, int min_rep, govee_msg_t *o)
{
    EXT_RAM_BSS_ATTR static uint8_t bits[1100]; /* one caller: the 433 MHz listen task */
    int nb = 0;
    for (int i = 0; i < np && nb < (int)sizeof(bits) - 1; i++) {
        int w = p[i];
        if (w > 0) {
            if (w >= 150 && w < 560) bits[nb++] = 1;        /* short ~270 */
            else if (w >= 560 && w < 1200) bits[nb++] = 0;  /* long ~840 */
            else if (nb && bits[nb - 1] != 2) bits[nb++] = 2;
        } else if (-w > 1200) {                             /* rtl_433 gap_limit 900; real end gap 1456/1970 */
            if (nb && bits[nb - 1] != 2) bits[nb++] = 2;
        }
    }
    return govee_decode_rows(bits, nb, min_rep, o);
}

