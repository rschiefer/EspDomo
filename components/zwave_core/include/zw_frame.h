/*
 * Z-Wave Serial API framing.
 *
 *   Data frame: [SOF=0x01] [LEN] [TYPE] [FUNC] [payload...] [CHK]
 *     LEN  = number of bytes after LEN, including CHK  (= payload_len + 3)
 *     TYPE = 0x00 request (REQ) / 0x01 response (RES)
 *     CHK  = 0xFF XOR every byte from LEN through the last payload byte
 *   Flow control: single bytes ACK=0x06, NAK=0x15, CAN=0x18
 *
 * Pure C, no platform dependencies.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZW_SOF 0x01
#define ZW_ACK 0x06
#define ZW_NAK 0x15
#define ZW_CAN 0x18

#define ZW_TYPE_REQ 0x00
#define ZW_TYPE_RES 0x01

/* LEN is one byte and covers TYPE+FUNC+payload+CHK. */
#define ZW_MAX_PAYLOAD 252
#define ZW_MAX_FRAME (ZW_MAX_PAYLOAD + 5)

/* A frame must complete within this many ms of its SOF byte (Serial API RX timeout). */
#define ZW_FRAME_RX_TIMEOUT_MS 1500

typedef struct {
    uint8_t type;
    uint8_t func_id;
    uint8_t len; /* payload length */
    uint8_t payload[ZW_MAX_PAYLOAD];
} zw_frame_t;

/* XOR checksum over `len` bytes starting at `data`, seeded with 0xFF. */
uint8_t zw_checksum(const uint8_t *data, size_t len);

/* Encode a data frame into `out`. Returns bytes written, 0 if it doesn't fit. */
size_t zw_frame_encode(uint8_t type, uint8_t func_id, const uint8_t *payload, size_t payload_len,
                       uint8_t *out, size_t out_size);

typedef enum {
    ZW_PARSE_NONE = 0,  /* byte consumed, nothing complete yet */
    ZW_PARSE_ACK,
    ZW_PARSE_NAK,
    ZW_PARSE_CAN,
    ZW_PARSE_FRAME,     /* complete, valid frame in *out; host must ACK */
    ZW_PARSE_BAD_FRAME, /* complete frame with bad checksum; host must NAK */
} zw_parse_result_t;

typedef struct {
    uint8_t buf[ZW_MAX_FRAME];
    size_t pos;           /* bytes collected, 0 = hunting for SOF */
    uint32_t start_ms;    /* time the SOF arrived */
    uint32_t garbage;     /* bytes discarded while hunting / after timeouts */
    uint32_t timeouts;    /* partial frames dropped by the RX timeout */
} zw_parser_t;

void zw_parser_init(zw_parser_t *p);

/* Feed one byte received at `now_ms`. */
zw_parse_result_t zw_parser_feed(zw_parser_t *p, uint8_t byte, uint32_t now_ms, zw_frame_t *out);

/* True if a frame is partially received. */
static inline bool zw_parser_busy(const zw_parser_t *p) { return p->pos > 0; }

#ifdef __cplusplus
}
#endif
