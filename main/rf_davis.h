#pragma once
/* Davis Instruments Vantage Vue / Vantage Pro2 outdoor unit (ISS), North American 915 MHz:
 * GFSK 19.2 kbit/s, sync word 0xCB89, 10-byte packets sent least significant bit first, CRC-16
 * CCITT (init 0) over bytes 0-5 in bytes 6-7. It hops over 51 channels in a fixed order, one
 * packet every (40 + id) / 16 s. (As DavisRFM69 and CC1101-Weather-Receiver receive it.) */
#include <stdbool.h>
#include <stdint.h>

#define DAVIS_CHANNELS 51
#define DAVIS_PACKET 10

/* CC1101 FREQ2/1/0 for a 26 MHz crystal, in hop order */
extern const uint8_t davis_freq_us[DAVIS_CHANNELS][3];

typedef struct {
    uint8_t id;          /* transmitter id 1-8 */
    uint8_t type;        /* upper nibble of byte 0 */
    bool low_battery;
    int wind_mph;
    int wind_dir;        /* degrees, 0 = no reading */
    bool has_temp;  float temp_f;
    bool has_hum;   float humidity;
    bool has_rain;  int rain_tips;      /* running count, 0-127, 0.01 in each */
    bool has_gust;  int gust_mph;
    bool has_rate;  float rain_rate_inh; /* inches an hour (US 0.01 in bucket), 0 = no rain */
    bool has_cap;   float supercap_v;
    bool has_solar; float solar_wm2;
    bool has_uv;    float uv;
    uint8_t b[DAVIS_PACKET]; /* bit order corrected */
} davis_msg_t;

uint8_t davis_reverse(uint8_t x);
uint16_t davis_crc(const uint8_t *b, int n);
/* raw: the 10 bytes as the radio gave them (MSB first). true if the CRC checks */
bool davis_parse(const uint8_t *raw, davis_msg_t *m);
uint32_t davis_period_ms(int id);
