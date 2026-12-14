/*
 * The Tuya local protocol (devices sold for the Tuya / Smart Life apps, and brands built on it
 * such as Sunbeam's Wi-Fi heated bedding), as far as EspDomo uses it:
 *
 *   discovery  every few seconds a device broadcasts on UDP 6666 (protocol 3.1, plain JSON) or
 *              6667 (3.3+, AES-128-ECB with a key every device shares) a JSON like
 *              {"ip","gwId","active","ability","mode","encrypt","productKey","version"}.
 *              3.5 devices use a different frame (prefix 00006699, AES-GCM): main/tuya.c
 *              decrypts those and hands the JSON to tuya_discovery_json.
 *   control    TCP 6668, frames 000055AA seq cmd len payload crc32 0000AA55. 3.3 encrypts the
 *              payload with the device's own "local key" (AES-128-ECB, PKCS#7), and commands
 *              other than a query carry a plain "3.3" + 12 zero bytes header before it.
 *
 * Plain C, no ESP-IDF (host tested): it has its own small AES-128.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define TUYA_PORT          6668
#define TUYA_UDP_PLAIN     6666
#define TUYA_UDP_ENCRYPTED 6667

#define TUYA_CMD_CONTROL   0x07
#define TUYA_CMD_STATUS    0x08 /* the device telling us a change */
#define TUYA_CMD_HEARTBEAT 0x09
#define TUYA_CMD_DP_QUERY  0x0a
#define TUYA_CMD_UDP       0x13 /* discovery broadcast */

#define TUYA_ID_LEN  32
#define TUYA_KEY_LEN 17 /* 16 characters */

/* the key discovery broadcasts are encrypted with: md5("yGAdlopoPVldABfn") */
extern const uint8_t TUYA_UDP_KEY[16];

/* ---- AES-128-ECB ---- */
void tuya_aes_ecb(const uint8_t key[16], const uint8_t *in, uint8_t *out, size_t len, bool encrypt);
/* PKCS#7: pads in[len] into out (cap >= len + 16), returns the padded length */
size_t tuya_encrypt(const uint8_t key[16], const uint8_t *in, size_t len, uint8_t *out);
/* decrypts in place and strips the padding; returns the plain length, or -1 */
int tuya_decrypt(const uint8_t key[16], uint8_t *buf, size_t len);

uint32_t tuya_crc32(const uint8_t *p, size_t n);

/* ---- 55AA frames ---- */
/* Returns the frame length written into out (cap >= plen + 24), 0 when it doesn't fit. */
size_t tuya_frame_build(uint32_t seq, uint32_t cmd, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap);
typedef struct {
    uint32_t seq, cmd;
    const uint8_t *payload; /* inside the buffer given */
    size_t plen;
} tuya_frame_t;
/* One frame from the start of buf: returns its length, 0 = need more bytes, -1 = not a frame
 * (or a bad checksum: skip a byte and look again). */
int tuya_frame_parse(const uint8_t *buf, size_t len, tuya_frame_t *f);

/* ---- what a device's discovery broadcast says ---- */
typedef struct {
    char ip[16];
    char id[TUYA_ID_LEN];      /* gwId, the device id */
    char product[TUYA_ID_LEN]; /* productKey */
    char version[8];           /* "3.3" */
} tuya_found_t;

/* A UDP datagram from port 6666 or 6667 (55AA frame, or a bare encrypted payload). */
bool tuya_discovery_decode(const uint8_t *pkt, size_t len, tuya_found_t *out);
/* The JSON inside (also for 3.5 broadcasts decrypted elsewhere). */
bool tuya_discovery_json(const char *json, tuya_found_t *out);

/* What a known product is, by productKey ("Sunbeam heated mattress pad"), or NULL. */
const char *tuya_product_name(const char *product_key);

/* ---- 3.3 messages ---- */
/* The frame for a command to a 3.3 device: {"devId","uid","t","dps"} (dps NULL = {}), encrypted
 * with its local key. Returns the frame length, 0 when it doesn't fit. */
size_t tuya_message33(const uint8_t key[16], uint32_t seq, uint32_t cmd, const char *dev_id, uint32_t t,
                      const struct cJSON *dps, uint8_t *out, size_t cap);
/* The JSON in a frame from a 3.3 device (return code and version header skipped), decrypted;
 * NULL when there is none (an empty reply) or it can't be read. Free with free(). */
char *tuya_payload33(const uint8_t key[16], const tuya_frame_t *f);

#ifdef __cplusplus
}
#endif
