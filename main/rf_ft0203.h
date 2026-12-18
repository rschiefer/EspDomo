#pragma once
/* Cotech FT0203 / 18-3676 wireless anemometer, 433.92 MHz: OOK Manchester, half-bit ~490 us, a
 * frame every 16 s. 72-bit payload (rtl_433's cotech_ft0203.c layout, checked against a real frame):
 *   SYNC 0x14 | ID:11 BATT:1 ?:1 DIR_MSB:1 GUST_MSB:1 AVG_MSB:1 | AVG:8 GUST:8 DIR:8 | 0xFFFF | CRC-8
 * CRC-8 poly 0x31 init 0xc0 over all nine bytes gives 0. Speeds are m/s x 10. */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int id;            /* changes when the batteries are changed */
    bool battery_ok;   /* 1 = ok (opposite of the Cotech 36-7959) */
    float avg_ms, gust_ms;
    int dir;           /* degrees */
    uint8_t b[9];
} ft0203_msg_t;

/* look through decoded bits (0/1, 2 between rows; a fall mid-bit = 1) for a valid frame. The sync
 * byte runs into the preamble, whose alternation reads either way, so it is not read from the bits:
 * the eight bytes after it are found by the CRC and the 0xFFFF. */
bool ft0203_find(const uint8_t *bits, int n, ft0203_msg_t *m);
