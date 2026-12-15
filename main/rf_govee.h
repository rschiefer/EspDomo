#pragma once
/* Govee 433 MHz water leak sensors (H5054) and door contacts (B5023), as rtl_433's govee.c
 * decodes them: OOK pulse width, 48 bits, inverted, v1 nibble parity or v2 CRC-16. */
#include <stdint.h>

typedef enum { GOVEE_NONE = 0, GOVEE_V1_PARITY = 1, GOVEE_V2_CRC = 2 } govee_ver_t;

typedef struct {
    govee_ver_t ver;
    uint16_t id;
    const char *model;  /* "Govee-Water" / "Govee-Contact" */
    const char *event;  /* "Button Press", "Water Leak", "Battery Report", "Heartbeat", "Open", "Unknown" */
    int wet;            /* 1 leak, 0 dry (button press implies dry), -1 unknown */
    int battery_pct;    /* -1 if not in this message */
    int leak_num;       /* v2 only: leak counter, -1 otherwise */
    uint8_t b[6];
    int repeats;        /* identical valid rows seen in this burst */
} govee_msg_t;

/* one 6-byte message (already inverted): 1 if valid */
int govee_decode_bytes(const uint8_t *b, govee_msg_t *o);
/* bit rows (1 = short pulse, 0 = long, 2 = row break): the most repeated valid message */
int govee_decode_rows(const uint8_t *bits, int n, int min_rep, govee_msg_t *o);
/* signed pulse widths in us (+ carrier on, - off), straight from the radio */
int govee_decode_pulses(const int16_t *p, int np, int min_rep, govee_msg_t *o);
