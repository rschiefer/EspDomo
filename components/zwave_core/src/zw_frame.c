#include "zw_frame.h"

#include <string.h>

uint8_t zw_checksum(const uint8_t *data, size_t len)
{
    uint8_t chk = 0xFF;
    for (size_t i = 0; i < len; i++) {
        chk ^= data[i];
    }
    return chk;
}

size_t zw_frame_encode(uint8_t type, uint8_t func_id, const uint8_t *payload, size_t payload_len,
                       uint8_t *out, size_t out_size)
{
    if (payload_len > ZW_MAX_PAYLOAD || out_size < payload_len + 5) {
        return 0;
    }
    out[0] = ZW_SOF;
    out[1] = (uint8_t)(payload_len + 3);
    out[2] = type;
    out[3] = func_id;
    if (payload_len) {
        memcpy(&out[4], payload, payload_len);
    }
    out[4 + payload_len] = zw_checksum(&out[1], payload_len + 3);
    return payload_len + 5;
}

void zw_parser_init(zw_parser_t *p)
{
    memset(p, 0, sizeof(*p));
}

zw_parse_result_t zw_parser_feed(zw_parser_t *p, uint8_t byte, uint32_t now_ms, zw_frame_t *out)
{
    /* Drop a stale partial frame (stick hiccup, lost bytes). */
    if (p->pos > 0 && (uint32_t)(now_ms - p->start_ms) > ZW_FRAME_RX_TIMEOUT_MS) {
        p->garbage += p->pos;
        p->timeouts++;
        p->pos = 0;
    }

    if (p->pos == 0) {
        switch (byte) {
        case ZW_ACK: return ZW_PARSE_ACK;
        case ZW_NAK: return ZW_PARSE_NAK;
        case ZW_CAN: return ZW_PARSE_CAN;
        case ZW_SOF:
            p->buf[0] = byte;
            p->pos = 1;
            p->start_ms = now_ms;
            return ZW_PARSE_NONE;
        default:
            p->garbage++;
            return ZW_PARSE_NONE;
        }
    }

    if (p->pos == 1) {
        /* LEN must cover at least TYPE, FUNC and CHK. */
        if (byte < 3) {
            p->garbage += 2;
            p->pos = 0;
            return ZW_PARSE_NONE;
        }
    }

    p->buf[p->pos++] = byte;

    if (p->pos < 2 || p->pos < (size_t)p->buf[1] + 2) {
        return ZW_PARSE_NONE;
    }

    /* Complete: buf = SOF LEN TYPE FUNC payload... CHK */
    size_t len = p->buf[1];
    p->pos = 0;
    uint8_t chk = zw_checksum(&p->buf[1], len); /* LEN..last payload byte */
    if (chk != p->buf[len + 1]) {
        return ZW_PARSE_BAD_FRAME;
    }
    if (out) {
        out->type = p->buf[2];
        out->func_id = p->buf[3];
        out->len = (uint8_t)(len - 3);
        memcpy(out->payload, &p->buf[4], out->len);
    }
    return ZW_PARSE_FRAME;
}
