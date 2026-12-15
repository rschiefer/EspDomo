/*
 * Simulated Z-Wave controller stick (Serial API device side) with simulated nodes.
 * Speaks real Serial API bytes; capabilities are taken from the ZST39 capture.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "zw_frame.h"
#include "zw_s2.h"

#define SIM_MAX_NODES 8
#define SIM_MAX_OUT 256

typedef struct {
    uint8_t generic, specific;
    uint8_t ccs[8];
    uint8_t n_ccs;
    uint8_t sw;
} sim_ep_t;

/* A device that supports Security 2 (joining side of the key exchange). */
typedef struct {
    bool on;
    uint8_t request;          /* S2_CLASS_* it asks for in its KEX Report */
    uint8_t priv[32], pub[32];/* its key pair: the DSK is pub[0..16) */
    zw_s2_t st;
    uint8_t join;             /* SIM_JOIN_* */
    uint8_t granted;          /* what the KEX Set granted */
    uint8_t keys_left, held;  /* keys still to fetch / received */
    uint8_t joined;           /* classes it holds once the exchange ended (0 = not secure) */
    uint8_t pend[4][64];      /* encrypted sends waiting for a nonce */
    uint8_t pend_len[4], pend_slot[4];
    int n_pend;
    uint8_t last[64], last_len, last_slot; /* last encrypted send: again after an SOS Nonce Report */
    bool last_resent;
    int resends;
    uint8_t kex_fail;         /* behaviour: answer the KEX Set with this KEX Fail */
    bool silent_after_kex_set;/* behaviour: stops answering after the KEX Set */
    bool smart_start;         /* asks to join by itself (SmartStart) */
    bool lr;                  /* ... over Z-Wave Long Range */
    bool strict;              /* takes nothing plain but S2 itself and Transport Service (Long Range) */
    bool rx_secure;           /* the command being handled came encrypted */
    int plain_ignored;        /* plain commands for its secure CCs it dropped */
    int decrypt_fail, secure_rx, nonce_gets;
    uint8_t last_echo_keys;   /* keys in the KEX Report echo it got */
} sim_s2_t;

enum { SIM_JOIN_IDLE = 0, SIM_JOIN_PUB, SIM_JOIN_ECHO, SIM_JOIN_KEYS, SIM_JOIN_DONE };

typedef struct sim_node {
    uint16_t id;          /* 0 until included */
    bool in_network;
    bool listening;
    bool awake;
    uint8_t basic, generic, specific;
    uint8_t ccs[32];
    uint8_t versions[32];
    uint8_t n_ccs;
    uint16_t manuf, ptype, pid;
    uint8_t ep_count;
    sim_ep_t ep[4];
    /* state */
    uint8_t sw;       /* binary switch 0/0xFF */
    uint8_t level;    /* multilevel 0..99 */
    int16_t temp_x10; /* temperature, 1 decimal */
    uint8_t humidity;
    uint8_t battery;
    uint32_t wakeup_iv;
    uint8_t wakeup_dest;
    uint8_t lifeline[4];
    uint8_t n_lifeline;
    bool lifeline_mc;
    struct { uint8_t node, ep, mc; } grp[3][5]; /* association groups 1..3 */
    uint8_t grp_n[3];
    int32_t config[64];        /* configuration parameters 0..63 */
    uint8_t config_size[64];   /* 0 = 1 byte */
    int config_sets;           /* Configuration Sets received */
    int config_sets_at_sw;     /* config_sets when the last Switch Set came */
    bool supervision_used;
    int sup_gets;              /* supervised commands from the controller */
    int sup_drop;              /* lose this many of them (no answer, not carried out) */
    bool sup_no_support;       /* answers No Support and ignores what's inside */
    int rx_count;
    int nmi_count;
    uint8_t last_cmd[64];
    uint8_t last_len;
    bool unreachable; /* listening node that stopped answering */
    uint8_t tmode;
    uint8_t tmode_mask;       /* modes it supports (bit n = mode n) */
    uint8_t fan_mode, fan_mask, fan_state;
    int16_t setpoint_x10[3]; /* index = setpoint type (1 heat, 2 cool) */
    uint8_t setpoint_scale;
    uint8_t color[5];          /* warm white, cold white, red, green, blue */
    int color_sets;
    /* inclusion behaviour */
    uint32_t incl_delay_ms;    /* extra time before PROTOCOL_DONE (slow device) */
    bool incl_fail;            /* stick reports ADD_STATUS_FAILED after NODE_FOUND */
    bool incl_ignore;          /* still in another network: ignores add mode */
    bool is_controller;        /* joins as a controller (ADDING_CONTROLLER) */
    bool incl_no_found;        /* NODE_FOUND frame lost */
    sim_s2_t s2;
} sim_node_t;

typedef struct {
    uint32_t at;
    uint16_t len;
    uint8_t data[ZW_MAX_FRAME];
} sim_out_t;

typedef struct {
    uint32_t now;
    zw_parser_t parser;
    sim_out_t out[SIM_MAX_OUT];
    int n_out;

    uint32_t home_id;
    uint8_t node_id_type;      /* 1 or 2 */
    uint8_t region;
    bool use_bridge_cmd;       /* deliver commands as 0xA8 (bridge library) */
    bool soft_reset_pending;

    sim_node_t nodes[SIM_MAX_NODES];
    int n_nodes;
    uint16_t next_node_id;
    uint16_t next_lr_id;       /* Long Range ids start at 256 */
    bool smart_listen;         /* the host put the stick in SmartStart listen mode */
    int smart_adds;            /* SmartStart add requests from the host */

    bool adding, removing;
    bool not_primary;          /* answer add/remove mode with status 0x23 */
    int add_stops;             /* ADD_NODE_STOP requests seen */
    uint8_t add_cb, remove_cb;

    int nak_next;              /* NAK this many host frames */
    bool mute;                 /* don't answer at all (lockup) */
    int host_frames;
    int func_count[256];
    int host_acks;

    /* controller NVM */
    uint8_t nvm[1000];
    uint16_t nvm_size;
    bool nvm_open;
    int nvm_writes;
    int soft_resets;
    bool rf_off;
    bool nvm_read_error_once;  /* next read returns status 1 */
    int sends_while_rf_off;
    int heals;
    int heals_busy;            /* neighbor updates sent while in add mode or with the radio off */
} sim_t;

void sim_init(sim_t *s);
/* Bytes the host wrote. */
void sim_host_write(sim_t *s, const uint8_t *data, size_t len);
/* Pop bytes due at s->now; returns length (0 = nothing). */
size_t sim_pop_due(sim_t *s, uint8_t *buf, size_t cap);
uint32_t sim_next_due(const sim_t *s); /* UINT32_MAX if none */

sim_node_t *sim_add_switch(sim_t *s, uint16_t id);            /* id 0 = not included yet */
sim_node_t *sim_add_dimmer(sim_t *s, uint16_t id);
sim_node_t *sim_add_sensor(sim_t *s, uint16_t id);            /* sleeping, battery */
sim_node_t *sim_add_power_strip(sim_t *s, uint16_t id);       /* 2 endpoints */
sim_node_t *sim_add_thermostat(sim_t *s, uint16_t id);
sim_node_t *sim_add_bulb(sim_t *s, uint16_t id);               /* RGBW, Color Switch v3 */
sim_node_t *sim_node(sim_t *s, uint16_t id);

/* Device-side actions */
void sim_press_button(sim_t *s, sim_node_t *n);
/* Any unsolicited request frame from the stick. */
void sim_push_request(sim_t *s, uint8_t func, const uint8_t *pl, size_t len, uint32_t delay);      /* during add/remove mode */
void sim_wake_up(sim_t *s, sim_node_t *n);           /* sends Wake Up Notification */
void sim_local_toggle(sim_t *s, sim_node_t *n);      /* physical switch: report to lifeline */
void sim_send_report(sim_t *s, sim_node_t *n, uint8_t ep, const uint8_t *cmd, uint8_t len);
/* Security 2: the device asks for these classes; its DSK and PIN. */
void sim_s2_enable(sim_t *s, sim_node_t *n, uint8_t classes);
void sim_s2_dsk(const sim_node_t *n, uint8_t dsk[16]);
uint16_t sim_s2_pin(const sim_node_t *n);
/* SmartStart: a powered-up listed device announces itself (only heard while the stick listens).
 * false if the stick isn't listening. */
bool sim_smart_start_request(sim_t *s, sim_node_t *n);
void sim_send_supervised(sim_t *s, sim_node_t *n, const uint8_t *cmd, uint8_t len, uint8_t session);
