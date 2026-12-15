/*
 * Z-Wave Security 2 (S2): keys, singlecast nonces (SPAN), message encapsulation, and the
 * DSK / QR code formats. Pure logic, no I/O: the controller sends what these build.
 *
 * Key slots: mesh S2 Unauthenticated / Authenticated / Access Control, and the Long Range
 * Authenticated / Access Control keys (Long Range devices get their own keys, and no
 * Unauthenticated class). Plus one temporary key while a device is being bootstrapped.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zw_crypto.h"

#define CC_SECURITY_2 0x9F
#define S2_NONCE_GET 0x01
#define S2_NONCE_REPORT 0x02
#define S2_MSG_ENCAP 0x03
#define S2_KEX_GET 0x04
#define S2_KEX_REPORT 0x05
#define S2_KEX_SET 0x06
#define S2_KEX_FAIL 0x07
#define S2_PUBKEY_REPORT 0x08
#define S2_NET_KEY_GET 0x09
#define S2_NET_KEY_REPORT 0x0A
#define S2_NET_KEY_VERIFY 0x0B
#define S2_TRANSFER_END 0x0C
#define S2_CMDS_SUPPORTED_GET 0x0D
#define S2_CMDS_SUPPORTED_REPORT 0x0E

/* security class bits, as in KEX Report/Set "keys" fields */
#define S2_CLASS_UNAUTH 0x01
#define S2_CLASS_AUTH 0x02
#define S2_CLASS_ACCESS 0x04
#define S2_CLASS_S0 0x80

#define KEX_FAIL_KEY 0x01
#define KEX_FAIL_SCHEME 0x02
#define KEX_FAIL_CURVES 0x03
#define KEX_FAIL_DECRYPT 0x05
#define KEX_FAIL_CANCEL 0x06
#define KEX_FAIL_AUTH 0x07
#define KEX_FAIL_GET 0x08
#define KEX_FAIL_VERIFY 0x09
#define KEX_FAIL_REPORT 0x0A

typedef enum {
    S2_KEY_UNAUTH = 0,
    S2_KEY_AUTH,
    S2_KEY_ACCESS,
    S2_KEY_LR_AUTH,
    S2_KEY_LR_ACCESS,
    S2_KEY_COUNT,
    S2_KEY_TEMP = 7, /* the bootstrap key of the one device being added */
    S2_KEY_NONE = 0xFF,
} zw_s2_slot_t;

#define ZW_S2_PEERS 24
#define ZW_S2_OVERHEAD 30 /* header, SPAN extension, tag */

typedef struct {
    uint8_t ccm[16];
    uint8_t pers[32];
    bool set;
} zw_s2_key_t;

typedef enum { SPAN_NONE = 0, SPAN_LOCAL_EI, SPAN_REMOTE_EI, SPAN_READY } zw_span_state_t;

typedef struct {
    uint16_t peer;
    uint8_t state;      /* zw_span_state_t */
    uint8_t slot;       /* key the SPAN was made with */
    uint8_t ei[16];     /* our EI (LOCAL_EI) or theirs (REMOTE_EI) */
    zw_drbg_t span;
    uint8_t own_seq;
    bool own_seq_set;
    uint8_t peer_seq;
    bool peer_seq_set;
    uint32_t used;
} zw_s2_peer_t;

typedef struct {
    uint32_t home_id;
    uint16_t own_id;
    zw_s2_key_t keys[S2_KEY_COUNT];
    zw_s2_key_t temp;
    uint16_t temp_peer; /* 0 = no temporary key */
    zw_drbg_t rng;
    zw_s2_peer_t peers[ZW_S2_PEERS];
    uint32_t tick;
} zw_s2_t;

void zw_s2_init(zw_s2_t *s, const uint8_t entropy[32]);
void zw_s2_set_network(zw_s2_t *s, uint32_t home_id, uint16_t own_id);
/* fresh entropy (mixed into the generator) */
void zw_s2_reseed(zw_s2_t *s, const uint8_t entropy[32]);
void zw_s2_random(zw_s2_t *s, uint8_t *out, size_t len);
void zw_s2_set_key(zw_s2_t *s, zw_s2_slot_t slot, const uint8_t pnk[16]);
bool zw_s2_has_key(const zw_s2_t *s, zw_s2_slot_t slot);
/* the slot a class bit (S2_CLASS_*) uses for a node; S2_KEY_NONE if none (LR has no Unauthenticated) */
zw_s2_slot_t zw_s2_slot_for(uint16_t node_id, uint8_t class_bit);
/* the highest class of granted (S2_CLASS_* bits) as a slot for this node */
zw_s2_slot_t zw_s2_highest_slot(uint16_t node_id, uint8_t granted);

/* the bootstrap: temporary key from the ECDH secret and both public keys (ours first) */
void zw_s2_set_temp(zw_s2_t *s, uint16_t peer, const uint8_t secret[32], const uint8_t pub_ctrl[32],
                    const uint8_t pub_node[32]);
void zw_s2_clear_temp(zw_s2_t *s);
/* forget the SPAN with a peer (sequence numbers kept) */
void zw_s2_reset_span(zw_s2_t *s, uint16_t peer);
bool zw_s2_span_ready(zw_s2_t *s, uint16_t peer);
/* the slot the current SPAN uses (S2_KEY_NONE without one) */
zw_s2_slot_t zw_s2_span_slot(zw_s2_t *s, uint16_t peer);

/* builders; they return the length written (0 if out is too small) */
size_t zw_s2_nonce_get(zw_s2_t *s, uint16_t peer, uint8_t *out, size_t max);
/* a Nonce Report with a fresh EI (SOS): the peer will make a new SPAN with it */
size_t zw_s2_nonce_report(zw_s2_t *s, uint16_t peer, uint8_t *out, size_t max);
/* a Nonce Report from a peer: true if it carried an EI (we can now encrypt to it) */
bool zw_s2_on_nonce_report(zw_s2_t *s, uint16_t peer, const uint8_t *d, size_t len);

typedef enum {
    S2_OK = 0,
    S2_NEED_NONCE = -1,  /* no SPAN and no EI from the peer: send Nonce Get first */
    S2_NO_KEY = -2,
    S2_TOO_BIG = -3,
    S2_DUPLICATE = -4,   /* same sequence number as the last one: drop silently */
    S2_NO_SPAN = -5,     /* can't decrypt: answer with a Nonce Report */
    S2_AUTH_FAILED = -6, /* can't decrypt: answer with a Nonce Report */
    S2_MALFORMED = -7,
} zw_s2_err_t;

/* Encrypts plain (a whole command) for peer with the key in slot. Returns the frame length
 * (starting 0x9F 0x03) or an error. */
int zw_s2_encap(zw_s2_t *s, uint16_t peer, zw_s2_slot_t slot, const uint8_t *plain, size_t plen,
                uint8_t *out, size_t max);

/* Decrypts a Message Encapsulation (d starts 0x9F 0x03). slots: the keys it may be under, most
 * likely first (used when a new SPAN is made). On success the command is in out, its length
 * in *olen, and the key in *slot_used. multicast: the frame came as multicast/broadcast. */
int zw_s2_decap(zw_s2_t *s, uint16_t peer, const uint8_t *d, size_t len, const zw_s2_slot_t *slots,
                int n_slots, uint8_t *out, size_t max, size_t *olen, zw_s2_slot_t *slot_used);

/* ---- DSK and QR code ---- */

/* "12345-12345-...": 8 groups, 47 chars + NUL */
void zw_dsk_to_str(const uint8_t dsk[16], char out[48]);
/* accepts the groups with or without dashes/spaces; false if malformed */
bool zw_dsk_parse(const char *s, uint8_t dsk[16]);
/* the 5-digit PIN: the first group */
uint16_t zw_dsk_pin(const uint8_t dsk[16]);
void zw_dsk_nwi_home_id(const uint8_t dsk[16], uint8_t out[4]);
void zw_dsk_auth_home_id(const uint8_t dsk[16], uint8_t out[4]);

typedef struct {
    uint8_t dsk[16];
    uint8_t classes;    /* requested S2_CLASS_* bits */
    uint8_t protocols;  /* bit 0 Z-Wave, bit 1 Z-Wave Long Range (0: not given = Z-Wave) */
    bool smart_start;   /* version 1: the device includes itself (SmartStart) */
    uint16_t manufacturer_id, product_type, product_id;
    bool have_product;
    uint8_t generic, specific;
} zw_qr_info_t;

/* The text of a Z-Wave QR code ("90..."); spaces ignored. false (with a reason) if invalid. */
bool zw_qr_parse(const char *text, zw_qr_info_t *out, const char **why);
