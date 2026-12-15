/* IEEE 802.15.4 frames as Zigbee and Thread use them: parse what is heard, build the two
 * discovery requests. Plain C (no ESP-IDF), so the host tests can check it. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { F_BEACON = 0, F_DATA = 1, F_ACK = 2, F_CMD = 3 };
enum { P_UNKNOWN = 0, P_ZIGBEE, P_THREAD, P_OTHER };

typedef struct {
    uint8_t type, version, seq;
    bool secured, ack_req, pan_comp;
    uint8_t dst_mode, src_mode; /* 0 none, 2 short, 3 extended */
    uint16_t dst_pan, src_pan;  /* 0xffff when absent */
    uint16_t dst_short, src_short;
    uint8_t dst_ext[8], src_ext[8]; /* big-endian (as printed) */
    const uint8_t *payload;         /* after the MAC header (and security header) */
    size_t payload_len;             /* without the FCS */
} mac_frame_t;

typedef struct {
    uint8_t proto;                 /* P_ZIGBEE / P_THREAD / P_OTHER */
    bool permit_join;              /* association permit (superframe spec) */
    /* Zigbee */
    uint8_t stack_profile, zb_version;
    bool router_cap, end_device_cap;
    uint8_t depth;
    /* Zigbee or Thread */
    uint8_t epid[8];               /* extended PAN ID, big-endian */
    bool has_epid;
    char name[17];                 /* Thread network name */
} beacon_info_t;

typedef struct {
    /* Zigbee NWK header */
    bool ok;
    uint8_t frame_type, version;
    bool secured;
    uint16_t dst, src;
    bool has_src_ieee;
    uint8_t src_ieee[8];           /* big-endian */
} nwk_info_t;

/* frame: the PSDU without the length byte, len including the 2-byte FCS */
bool mac_parse(const uint8_t *frame, size_t len, mac_frame_t *f);
/* which protocol a frame belongs to, and what it says about its network */
uint8_t frame_proto(const mac_frame_t *f, nwk_info_t *nwk);
bool beacon_parse(const mac_frame_t *f, beacon_info_t *b);
/* a Thread MLE Discovery Response (unsecured MLE over 6LoWPAN): name, ext PAN ID, joining allowed */
bool mle_discovery_response(const mac_frame_t *f, beacon_info_t *b);

/* Build into out[] the PSDU (FCS bytes included, left 0: the radio fills them); returns its length */
size_t build_beacon_request(uint8_t *out, uint8_t seq);
/* MLE Discovery Request to ff02::1 from our extended address (big-endian) */
size_t build_discovery_request(uint8_t *out, uint8_t seq, const uint8_t ext_be[8]);
