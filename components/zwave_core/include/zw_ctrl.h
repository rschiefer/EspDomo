/*
 * Z-Wave host controller: startup, node registry, interview, command classes,
 * inclusion/exclusion. Single-threaded: every function must be called from the
 * thread that owns the zw_ctrl_t (the driver task on ESP32, the test on host).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zw_serialapi.h"
#include "zw_s2.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZW_MAX_NODES       64   /* registry capacity (v1) */
#define ZW_MAX_CCS         48
#define ZW_MAX_ENDPOINTS   8    /* endpoints 1..8 (0 = root device) */
#define ZW_MAX_EP_CCS      24
#define ZW_MAX_VALUES      48
#define ZW_NODE_QUEUE_LEN  24
#define ZW_SUPERVISION_DUP_MS 10000 /* same session id within this = retransmission */
#define ZW_SCENE_DUP_MS 2000        /* same Central Scene sequence number within this */
#define ZW_MAX_CMD_LEN     46
#define ZW_NAME_LEN        32

typedef enum {
    ZW_CTRL_DISCONNECTED = 0,
    ZW_CTRL_STARTING,
    ZW_CTRL_READY,
    ZW_CTRL_FAILED,
} zw_ctrl_state_t;

typedef enum {
    ZW_NODE_NEW = 0,          /* just included / discovered, interview not started */
    ZW_NODE_INTERVIEWING,
    ZW_NODE_READY,
} zw_node_state_t;

typedef enum {
    ZW_STATUS_UNKNOWN = 0,
    ZW_STATUS_ALIVE,
    ZW_STATUS_ASLEEP,
    ZW_STATUS_AWAKE,
    ZW_STATUS_DEAD,
} zw_node_status_t;

typedef enum {
    ZW_INCL_IDLE = 0,
    ZW_INCL_INCLUDING,        /* waiting for a device to press its button */
    ZW_INCL_ADDING,           /* node found, protocol inclusion running */
    ZW_INCL_EXCLUDING,
    ZW_INCL_STOPPING,         /* Stop pressed while adding: letting the add finish */
} zw_incl_state_t;

/* How the last add/remove ended (shown by the UI once the state is back to idle). */
typedef enum {
    ZW_INCL_RES_NONE = 0,     /* none yet, or still running */
    ZW_INCL_RES_ADDED,
    ZW_INCL_RES_REMOVED,      /* excluded (also: a device reset from another network) */
    ZW_INCL_RES_STOPPED,      /* stopped by the user before a device answered */
    ZW_INCL_RES_TIMEOUT,      /* no device answered */
    ZW_INCL_RES_FAILED,       /* a device answered but the add/remove failed */
    ZW_INCL_RES_NOT_PRIMARY,  /* the stick isn't allowed to include/exclude */
} zw_incl_result_t;

typedef struct {
    uint8_t endpoint;
    uint8_t cc;
    uint8_t prop;      /* sensor type / meter type / notification type / scene / param */
    uint8_t prop2;     /* meter scale, ... */
    int32_t value;
    uint8_t precision; /* decimal places */
    uint8_t scale;
    uint8_t size;      /* config param size */
    uint8_t restored;  /* loaded from flash, not reported again since boot */
    uint32_t updated;  /* controller uptime seconds */
} zw_value_t;
#define ZW_VALUE_VERSION 1 /* bump on zw_value_t layout change (persisted) */

typedef struct {
    uint8_t generic, specific;
    uint8_t cc_count;
    uint8_t ccs[ZW_MAX_EP_CCS];
} zw_endpoint_t;

/* Everything here is persisted; keep it plain data. Bump ZW_NODE_INFO_VERSION on layout change. */
#define ZW_NODE_INFO_VERSION 5
/* Records from before S2 (version 4): 444 bytes stored, of which the fields before s2_granted
 * are the data and the rest was padding. zw_node_info_upgrade() reads either layout. */
#define ZW_NODE_INFO_V4_SIZE 444u
#define ZW_NODE_INFO_V4_DATA offsetof(zw_node_info_t, s2_granted)
#define ZW_MAX_EP_ONLY_CCS 16
typedef struct {
    uint16_t id;
    uint8_t state;                 /* zw_node_state_t */
    uint8_t capability, security, properties3;  /* GetNodeProtocolInfo */
    uint8_t basic, generic, specific;
    uint8_t cc_count;
    uint8_t ccs[ZW_MAX_CCS];
    uint8_t cc_versions[ZW_MAX_CCS];
    uint16_t manufacturer_id, product_type, product_id;
    uint8_t lib_type, proto_major, proto_minor, app_major, app_minor;
    uint8_t zwplus_version, zwplus_role, zwplus_node_type;
    uint16_t zwplus_icon;
    uint8_t ep_count;
    uint8_t ep_flags;
    zw_endpoint_t ep[ZW_MAX_ENDPOINTS];
    uint32_t wakeup_interval;
    uint8_t assoc_groups;
    /* versions of CCs that only endpoints have (the root's are in cc_versions) */
    uint8_t ep_only_count;
    uint8_t ep_only_ccs[ZW_MAX_EP_ONLY_CCS];
    uint8_t ep_only_versions[ZW_MAX_EP_ONLY_CCS];
    char name[ZW_NAME_LEN];
    char location[ZW_NAME_LEN];
    /* v5: Security 2. s2_granted: the S2_CLASS_* keys it holds (0 = not securely included).
     * sec_ccs: the command classes it takes only encrypted (S2 Commands Supported Report). */
    uint8_t s2_granted;
    uint8_t sec_flags;             /* ZW_SEC_* */
    uint8_t sec_cc_count;
    uint8_t sec_ccs[ZW_MAX_CCS];
    uint8_t dsk[16];               /* its DSK (first 16 bytes of its public key), if bootstrapped */
    uint8_t pad5_[1];
} zw_node_info_t;
#define ZW_SEC_KNOWN   0x01 /* the bootstrap ran (granted or not) */
#define ZW_SEC_LIST    0x02 /* sec_ccs came from the device */
#define ZW_SEC_DSK     0x04 /* dsk is set */
#define ZW_SEC_FAILED  0x08 /* it asked for S2 but the bootstrap failed: included without security */

typedef struct zw_ctrl zw_ctrl_t;

/* A node's last radio readings, kept across restarts (see the save_radio hook) */
#define ZW_RADIO_VERSION 1
#define ZW_RADIO_RSSI    0x01
#define ZW_RADIO_ACK     0x02
#define ZW_RADIO_NOISE   0x04
#define ZW_RADIO_ROUTE   0x08
typedef struct {
    uint8_t version, flags;        /* ZW_RADIO_* */
    int8_t rssi, rssi_min, rssi_max, ack_rssi, noise;
    uint8_t route_hops, route[4], route_speed, route_attempts;
    int16_t rssi_avg4;
    int64_t rx_at, tx_at;          /* Unix seconds: last frame heard / last report, 0 = not known */
} zw_radio_snap_t;
typedef struct zw_node zw_node_t;

typedef enum {
    ZW_CMD_OK = 0,
    ZW_CMD_TX_FAILED,     /* controller couldn't deliver (no ACK from node, etc.) */
    ZW_CMD_NO_REPORT,     /* delivered but the expected report didn't arrive */
    ZW_CMD_ABORTED,
} zw_cmd_result_t;

typedef void (*zw_cmd_done_fn)(zw_ctrl_t *c, zw_node_t *n, zw_cmd_result_t res, void *arg);

typedef enum {
    ZW_CMD_KIND_SEND = 0,      /* SendData */
    ZW_CMD_KIND_BARRIER,       /* just call done when reached */
    ZW_CMD_KIND_NIF,           /* RequestNodeInfo, wait for ApplicationUpdate */
} zw_cmd_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t endpoint;
    uint8_t len;
    uint8_t data[ZW_MAX_CMD_LEN];
    uint8_t expect_cc, expect_cmd; /* expect_cc = 0: no report expected */
    uint32_t timeout_ms;
    zw_cmd_done_fn done;
    void *arg;
    uint8_t sec;                   /* ZW_CMD_SEC_* */
    uint8_t tries;                 /* times sent again (Supervision) */
} zw_cmd_t;
#define ZW_CMD_SEC_AUTO  0 /* encrypted if the node is secure and takes the CC only that way */
#define ZW_CMD_SEC_PLAIN 1
#define ZW_CMD_SEC_TEMP  2 /* the bootstrap's temporary key */

#define ZW_MAX_ASSOC_GROUPS 8
#define ZW_MAX_ASSOC_MEMBERS 10

typedef struct {
    uint16_t node;
    uint8_t ep;      /* 0 = the node itself */
    uint8_t mc;      /* listed as a Multi Channel destination (node/endpoint pair) */
} zw_assoc_member_t;

typedef struct {
    uint8_t valid;       /* a report arrived */
    uint8_t max;         /* destinations the group holds */
    uint8_t count;
    uint8_t collecting;  /* more reports to follow */
    char name[24];       /* Association Group Info name ("" = unknown) */
    zw_assoc_member_t m[ZW_MAX_ASSOC_MEMBERS];
} zw_assoc_group_t;

struct zw_node {
    zw_node_info_t info;

    /* runtime */
    zw_value_t values[ZW_MAX_VALUES];
    uint8_t value_count;
    zw_node_status_t status;
    bool awake;
    uint8_t failed_tx;
    uint32_t last_seen;            /* uptime seconds */
    uint32_t tx_ok, tx_failed, rx;  /* radio statistics since boot */
    uint32_t last_tx_ms;           /* transmit time of the last delivered frame */
    int8_t rssi;                   /* dBm of the last received frame */
    bool rssi_valid;
    int8_t rssi_min, rssi_max;     /* of the frames received since boot */
    int16_t rssi_avg4;             /* running average of them, dBm x 4 */
    /* the stick's transmit report for the last frame the node acknowledged (700/800 series) */
    bool route_valid;
    uint8_t route_hops;            /* repeaters on the way: 0 = direct */
    uint8_t route[4];              /* their node ids */
    uint8_t route_speed;           /* 1 = 9.6 kbit/s, 2 = 40k, 3 = 100k, 4 = Long Range */
    uint8_t route_attempts;
    bool ack_rssi_valid, noise_valid;
    int8_t ack_rssi;               /* dBm of the acknowledgement heard back (from the last hop) */
    int8_t noise;                  /* background noise the stick measured on that channel */
    int64_t rx_at, tx_at;          /* Unix seconds of the last reading of each kind, 0 = none */
    bool radio_restored;           /* readings loaded from flash, none new since the restart */
    bool radio_dirty, radio_saved; /* to persist; saved at least once since start */
    uint32_t radio_save_at;
    /* which nodes this one can hear directly, as the stick last learned (GetRoutingInfo);
     * bit n-1 = node n, node 1 = the hub's stick */
    bool nbrs_valid;
    uint8_t nbrs[29];
    int64_t nbrs_at;
    uint8_t interview_stage;
    uint8_t interview_index;
    uint8_t interview_attempts;

    zw_cmd_t queue[ZW_NODE_QUEUE_LEN];
    uint8_t q_head, q_count;
    bool in_flight;                /* queue[q_head] has been sent */
    bool waiting_report;
    uint32_t report_deadline;
    bool nmi_pending;
    uint16_t send_seq;
    bool values_dirty;             /* sleeping node: values to persist */
    uint8_t scene_seq, sup_session, sup_session_ep; /* duplicate detection */
    uint32_t scene_at, sup_at;                       /* when they were seen (c->now) */
    uint32_t wu_min, wu_max, wu_step;                /* Wake Up capabilities (0 = unknown) */
    bool scene_seq_valid, sup_session_valid;
    uint8_t sup_tx;                /* our last Supervision session id */
    uint8_t sup_status;            /* what its Supervision Report said (0xFE: nothing) */
    bool sup_off;                  /* it answered No Support: send its commands plainly */
    uint32_t values_save_at;
    zw_assoc_group_t assoc[ZW_MAX_ASSOC_GROUPS]; /* read on demand (zw_ctrl_assoc_refresh) */
    bool assoc_refreshing;
    /* Security 2: the head command waits for the node's nonce; the last encrypted command, to
     * send again once if the node answers it with a Nonce Report (it couldn't decrypt it) */
    bool s2_nonce_wait;
    uint8_t s2_last[ZW_MAX_CMD_LEN];
    uint8_t s2_last_len, s2_last_ep, s2_last_sec;
    bool s2_last_retried;
    uint32_t s2_last_at;
    uint32_t s2_rx_fail;           /* frames it sent that couldn't be decrypted */
    uint32_t s2_plain_dropped;     /* plain frames for its secure CCs, not believed */
};

typedef enum {
    ZW_EVT_CTRL_STATE,      /* controller state changed */
    ZW_EVT_INCLUSION,       /* inclusion state changed; node_id set when a node was added/removed */
    ZW_EVT_NODE_ADDED,
    ZW_EVT_NODE_REMOVED,
    ZW_EVT_NODE_UPDATED,    /* info / interview progress / status changed */
    ZW_EVT_VALUE,           /* value changed: value set */
    ZW_EVT_NOTIFICATION,    /* transient: central scene, notification, basic set */
    ZW_EVT_LOG,             /* text */
} zw_event_type_t;

typedef struct {
    zw_event_type_t type;
    uint16_t node_id;
    const zw_value_t *value;
    const char *text;
} zw_event_t;

/* ---- automation rules ----
 * "When <trigger value> <op> <threshold> [for N seconds], set <action value>."
 * Comparison ops fire when the condition becomes true (edge), CHANGES on every change.
 * Central Scene triggers fire on every key event.
 * TIME triggers ("At hh:mm on <days>, set ...") have no trigger value: t_node = 0,
 * t_milli = minute of the day (0..1439), t_prop = weekday mask (bit 0 = Sunday). */
#define ZW_MAX_RULES 32
#define ZW_RULE_VERSION 4 /* bump on zw_rule_t layout change (persisted); only append fields */
#define ZW_RULE_EXTRA 3   /* actions besides the first (a_*) */
typedef struct {
    uint16_t node;
    uint8_t ep, cc, prop, size;
    uint8_t pad_[2];
    int32_t value;
} zw_rule_action_t;
typedef enum {
    ZW_OP_CHANGES = 0, ZW_OP_EQ, ZW_OP_NE, ZW_OP_GT, ZW_OP_LT, ZW_OP_GE, ZW_OP_LE, ZW_OP_TIME,
} zw_rule_op_t;
typedef struct {
    uint8_t id;           /* 1..255, 0 = new */
    uint8_t enabled;
    char name[32];
    uint16_t t_node;
    uint8_t t_ep, t_cc, t_prop, t_op;
    int32_t t_milli;      /* threshold x1000 (independent of the value's precision) */
    uint32_t for_s;       /* condition must hold this long */
    uint16_t a_node;
    uint8_t a_ep, a_cc, a_prop, a_size;
    int32_t a_value;      /* raw, as zw_ctrl_set_value takes it */
    /* v2: act only between win_from and win_to (minutes of the local day; may cross midnight).
     * Without a set clock the rule acts anyway. */
    uint8_t window;
    uint8_t pad_;
    uint16_t win_from, win_to;
    uint8_t pad2_[2];     /* v2 tail padding, made explicit so v3 fields start after it */
    /* v3: more actions, run in order after the first */
    uint8_t extra_count;
    uint8_t pad3_[3];
    zw_rule_action_t extra[ZW_RULE_EXTRA];
    /* v4: value triggers also match the value's prop2 (meter scale, v1 alarm type...).
     * Rules from before v4 load with t_has_prop2 = 0: any prop2, as they always did. */
    uint8_t t_has_prop2;
    uint8_t t_prop2;
    uint8_t pad4_[2];
} zw_rule_t;
typedef struct {
    bool last, pending;
    uint32_t due;         /* ms */
    uint32_t fired;
    uint32_t last_fired_s;
    int32_t time_day;     /* TIME rules: local day it last ran (never twice a day) */
} zw_rule_state_t;

/* ---- SmartStart: devices that join by themselves, known by their DSK ---- */
#define ZW_MAX_PROV 16
#define ZW_PROV_VERSION 1
typedef struct {
    uint8_t dsk[16];
    uint8_t classes;          /* S2_CLASS_* to grant */
    uint8_t protocol;         /* 0 Z-Wave, 1 Z-Wave Long Range */
    uint8_t active;           /* 0: ignore its requests */
    uint8_t pad_;
    uint16_t node_id;         /* once included */
    uint16_t manufacturer_id, product_type, product_id;
    char name[32];
} zw_prov_t;

typedef struct {
    /* Event sink (UI, logs). */
    void (*event)(void *ctx, const zw_event_t *ev);
    /* Persistence (optional). load_nodes is called once the home ID is known and should
     * call zw_ctrl_restore_node() for each stored node bound to that home ID. */
    void (*load_nodes)(void *ctx, zw_ctrl_t *c, uint32_t home_id);
    void (*save_node)(void *ctx, uint32_t home_id, const zw_node_info_t *info);
    void (*delete_node)(void *ctx, uint32_t home_id, uint16_t node_id);
    /* Last known values of sleeping nodes, so they show after a reboot (optional).
     * Batched: called at most once a minute per node. Restore with zw_ctrl_restore_values(). */
    void (*save_values)(void *ctx, uint32_t home_id, uint16_t node_id, const zw_value_t *values,
                        uint8_t count);
    /* A node's last radio readings, so the signal page has them after a restart (optional).
     * Batched: the first within a minute, then at most every 6 h, and on flush. */
    void (*save_radio)(void *ctx, uint32_t home_id, uint16_t node_id, const zw_radio_snap_t *r);
    /* Rules changed through the API (optional). */
    void (*save_rules)(void *ctx, uint32_t home_id, const zw_rule_t *rules, uint8_t count);
    /* Controller wants a hard recovery (reopen port / power cycle). */
    void (*recover)(void *ctx, int level);
    /* A node is about to leave the registry (excluded, removed, re-included, gone from the
     * stick): n and its values are still valid here (optional). */
    void (*node_deleting)(void *ctx, const zw_ctrl_t *c, const zw_node_t *n);
    /* The SmartStart provisioning list changed (optional). */
    void (*save_prov)(void *ctx, const zw_prov_t *list, uint8_t count);
    /* The S2 network keys were replaced (restore from a backup file): keep them (optional). */
    void (*save_s2_keys)(void *ctx, const uint8_t pnk[S2_KEY_COUNT][16], uint8_t mask);
    void *ctx;
} zw_ctrl_hooks_t;

/* Completion context for engine requests made on behalf of a node: the node may be
 * deleted before the engine completes, so look it up by id and check the sequence. */
typedef struct {
    zw_ctrl_t *c;
    uint16_t node_id;
    uint16_t seq;
} zw_send_slot_t;
#define ZW_SEND_SLOTS 40

typedef struct {
    char version[16];
    uint8_t library_type;
    uint8_t app_version, app_revision;
    uint16_t manufacturer_id, product_type, product_id;
    uint8_t func_bitmap[32];
    uint8_t setup_bitmap[32];  /* bit n = sub-command n supported */
    uint32_t home_id;
    uint16_t node_id;
    uint8_t ctrl_caps;
    uint8_t api_version, api_caps;
    uint8_t chip_type, chip_version;
    uint8_t rf_region;         /* 0xFF unknown */
    uint8_t node_id_type;      /* 1 = 8-bit, 2 = 16-bit */
    bool tx_status_report;
} zw_ctrl_info_t;

/* ---- Security 2 bootstrap (key exchange right after a device joins) ---- */
typedef enum {
    ZW_BOOT_IDLE = 0,
    ZW_BOOT_KEX_REPORT,   /* KEX Get sent, waiting for what it asks for */
    ZW_BOOT_PUBKEY,       /* keys granted, waiting for its public key */
    ZW_BOOT_PIN,          /* waiting for the user to type the PIN */
    ZW_BOOT_ECHO,         /* temporary key made, waiting for its KEX Set echo */
    ZW_BOOT_KEYS,         /* sending it the network keys */
    ZW_BOOT_VERIFY,       /* key sent, waiting for it to prove it has it */
} zw_boot_state_t;

typedef enum {
    ZW_BOOT_RES_NONE = 0,
    ZW_BOOT_RES_OK,
    ZW_BOOT_RES_FAILED,   /* included, but without security */
} zw_boot_result_t;

typedef struct {
    uint8_t state;            /* zw_boot_state_t */
    uint16_t node;
    uint32_t deadline;        /* ms (c->now) */
    uint8_t kex[4];           /* its KEX Report: flags, schemes, curves, keys */
    uint8_t granted;          /* S2_CLASS_* we gave it */
    uint8_t pending;          /* granted keys not yet sent and verified */
    uint8_t current;          /* the key being sent */
    uint8_t priv[32], pub[32], node_pub[32];
    bool smart_start;
    bool have_dsk;            /* the full DSK is known (QR code / SmartStart / typed): no prompt */
    uint8_t dsk[16];
    bool have_pin;
    uint16_t pin;
    uint8_t allowed;          /* SmartStart: the classes the provisioning entry grants (0 = any) */
    /* its KEX Set echo, when it came while we waited for the PIN: read once the PIN is in */
    uint8_t held[48];
    uint8_t held_len;
    /* the outcome of the last bootstrap, for the UI */
    uint8_t result;           /* zw_boot_result_t */
    uint16_t result_node;
    uint8_t result_granted;
    char why[80];
    /* entered before Add device: used by the next classic inclusion */
    bool next_set;
    bool next_full;           /* next_dsk is a whole DSK, else only next_pin */
    uint8_t next_dsk[16];
    uint16_t next_pin;
} zw_s2_boot_t;


struct zw_ctrl {
    zw_engine_t engine;
    zw_ctrl_hooks_t hooks;
    zw_ctrl_state_t state;
    zw_ctrl_info_t info;
    uint32_t now;              /* ms */

    zw_node_t *nodes[ZW_MAX_NODES];
    uint8_t node_count;

    /* startup sequence */
    uint8_t startup_step;
    uint16_t startup_node_idx;
    uint16_t init_node_ids[ZW_MAX_NODES + 8];
    uint16_t init_node_count;
    uint8_t lr_segment;

    /* inclusion / exclusion */
    zw_incl_state_t incl_state;
    uint32_t incl_deadline;
    uint16_t incl_node_id;
    zw_incl_result_t incl_result;
    uint8_t incl_nif[ZW_MAX_CCS + 3];
    uint8_t incl_nif_len;
    bool incl_have_nif;
    /* After Stop or a timeout the stick may still be mid-add/remove (its callbacks can cross
     * our stop request): accept them for a short while so the node isn't lost. */
    uint8_t incl_grace_func;   /* FUNC_ADD_NODE / FUNC_REMOVE_NODE, 0 = none */
    uint32_t incl_grace_until;

    uint32_t topology_changes; /* nodes added or removed since start */

    /* recovery */
    bool startup_retry;
    uint32_t startup_retry_at;
    uint8_t recover_level;
    bool soft_reset_wait;
    uint32_t soft_reset_at;

    /* radio background noise per channel, dBm (127 = not known), asked every few minutes */
    int8_t noise[4];
    uint8_t noise_channels;
    uint32_t noise_at;
    bool noise_asked;

    /* neighbour lists: one node asked at a time, the whole round every hour */
    uint32_t nbrs_at;
    uint8_t nbrs_idx;
    uint16_t nbrs_node;
    bool nbrs_asked;

    /* controller NVM backup */
    struct {
        uint8_t state;         /* zw_nvm_state_t */
        uint8_t step;
        uint8_t restore;       /* the running/last operation is a restore */
        uint8_t *buf;
        uint32_t size, offset;
        uint32_t home_id;      /* network the backup belongs to */
        uint32_t backups;      /* completed backups since start: a new one sits in buf */
        char error[48];
    } nvm;

    zw_send_slot_t slots[ZW_SEND_SLOTS];
    uint8_t slot_next;

    /* network heal: one node at a time */
    bool heal_all;
    bool heal_wait;            /* heal_all paused while add/remove or an NVM backup runs */
    uint16_t heal_node;        /* in progress (or last done while paused), 0 = none */
    uint16_t heal_done, heal_failed;

    zw_rule_t rules[ZW_MAX_RULES];
    zw_rule_state_t rule_state[ZW_MAX_RULES];
    uint8_t rule_count;
    int32_t clock_key;    /* last minute seen by zw_ctrl_set_clock (day*1440+min), -1 = none */

    /* Security 2 */
    zw_s2_t s2;
    bool s2_ready;                        /* seeded */
    uint8_t s2_pnk[S2_KEY_COUNT][16];     /* network keys (secret) */
    uint8_t s2_key_mask;                  /* bit n: slot n set */
    zw_s2_boot_t boot;

    /* SmartStart */
    zw_prov_t prov[ZW_MAX_PROV];
    uint8_t prov_count;
    bool smart_listen;                    /* listening for SmartStart requests */
    bool rx_secure;                       /* the command being handled came S2 encrypted */
    int8_t incl_prov;                     /* the entry being included, -1 none */
};

/* ---- lifecycle ---- */
void zw_ctrl_init(zw_ctrl_t *c, const zw_port_t *port, const zw_ctrl_hooks_t *hooks);
/* Abort everything and free all nodes. */
void zw_ctrl_deinit(zw_ctrl_t *c);
/* Port is open: start the startup sequence. */
void zw_ctrl_start(zw_ctrl_t *c, uint32_t now);
/* Port closed / device gone. */
void zw_ctrl_stop(zw_ctrl_t *c);
void zw_ctrl_on_rx(zw_ctrl_t *c, const uint8_t *data, size_t len, uint32_t now);
void zw_ctrl_poll(zw_ctrl_t *c, uint32_t now);
uint32_t zw_ctrl_next_timeout(zw_ctrl_t *c, uint32_t now);

/* ---- registry ---- */
zw_node_t *zw_ctrl_node(zw_ctrl_t *c, uint16_t id);
/* Called from hooks.load_nodes. */
/* Turn a stored node record of any known layout into the current one (true), or refuse it.
 * Older records get the fields they lacked zeroed. */
bool zw_node_info_upgrade(zw_node_info_t *out, const void *raw, size_t len, unsigned version);
void zw_ctrl_restore_node(zw_ctrl_t *c, const zw_node_info_t *info);
/* Save pending sleeping-node values now (before a reboot). */
void zw_ctrl_flush_values(zw_ctrl_t *c);
/* Called from hooks.load_nodes after zw_ctrl_restore_node(). */
void zw_ctrl_restore_values(zw_ctrl_t *c, uint16_t node_id, const zw_value_t *values, uint8_t count);
void zw_ctrl_restore_radio(zw_ctrl_t *c, uint16_t node_id, const zw_radio_snap_t *r);
bool zw_node_has_cc(const zw_node_t *n, uint8_t endpoint, uint8_t cc);
uint8_t zw_node_cc_version(const zw_node_t *n, uint8_t cc);
bool zw_node_is_sleeping(const zw_node_t *n);
const zw_value_t *zw_node_value(const zw_node_t *n, uint8_t ep, uint8_t cc, uint8_t prop, uint8_t prop2);

/* ---- operations (asynchronous; results arrive as events) ---- */
zw_status_t zw_ctrl_start_inclusion(zw_ctrl_t *c);
zw_status_t zw_ctrl_start_exclusion(zw_ctrl_t *c);
zw_status_t zw_ctrl_stop_inclusion(zw_ctrl_t *c);
zw_status_t zw_ctrl_remove_failed(zw_ctrl_t *c, uint16_t node_id);
zw_status_t zw_ctrl_soft_reset(zw_ctrl_t *c);
/* Restart the controller and drop the devices held in memory, without touching the stick's
 * memory: startup loads the device records again (load_nodes), e.g. from a backup file of the
 * network the stick already has. ZW_ERR_INVALID when no stick is connected or the stick is busy
 * (inclusion, a backup or restore). */
zw_status_t zw_ctrl_reload(zw_ctrl_t *c);
zw_status_t zw_ctrl_set_region(zw_ctrl_t *c, uint8_t region);
/* Rediscover a node's neighbors (route repair). Mesh nodes only (not Long Range). */
zw_status_t zw_ctrl_heal_node(zw_ctrl_t *c, uint16_t node_id);
/* Heal every listening mesh node in turn. */
zw_status_t zw_ctrl_heal_network(zw_ctrl_t *c);

/* ---- Security 2 ----
 * Seed once at start (32 bytes of real randomness), and give the network keys (secret: keep
 * them in flash and in backups, or securely included devices must be paired again).
 * mask: bit n = slot n (zw_s2_slot_t) is set. Without keys devices are included without S2. */
void zw_ctrl_s2_seed(zw_ctrl_t *c, const uint8_t entropy[32]);
void zw_ctrl_s2_set_keys(zw_ctrl_t *c, const uint8_t pnk[S2_KEY_COUNT][16], uint8_t mask);
/* For the next Add device: the device's 5-digit PIN or its whole DSK (QR code / label), so no
 * prompt is needed. NULL or "" clears it. ZW_ERR_INVALID if it is neither. */
zw_status_t zw_ctrl_s2_preset(zw_ctrl_t *c, const char *pin_or_dsk);
/* While boot.state is ZW_BOOT_PIN: the PIN printed on the device (first 5 digits of its DSK). */
zw_status_t zw_ctrl_s2_pin(zw_ctrl_t *c, const char *pin);
/* Stop the bootstrap: the device stays included, without security. */
zw_status_t zw_ctrl_s2_cancel(zw_ctrl_t *c);
/* The device's DSK with the first group hidden ("xxxxx-12345-..."), for the PIN prompt. */
void zw_ctrl_s2_prompt_dsk(const zw_ctrl_t *c, char out[48]);
const char *zw_s2_class_names(uint8_t classes, char *buf, size_t size);

/* ---- SmartStart ---- */
/* Add or update (same DSK) an entry; listening starts. */
zw_status_t zw_ctrl_prov_add(zw_ctrl_t *c, const zw_prov_t *e);
zw_status_t zw_ctrl_prov_remove(zw_ctrl_t *c, const uint8_t dsk[16]);
/* At start, from flash (no save hook call). */
void zw_ctrl_prov_restore(zw_ctrl_t *c, const zw_prov_t *list, uint8_t count);

/* Set a value: cc = BASIC/SWITCH_BINARY/SWITCH_MULTILEVEL (value 0..99/255, 0/1),
 * CONFIGURATION (prop = param, size), WAKE_UP (interval s). Queues a Get to confirm. */
zw_status_t zw_ctrl_set_value(zw_ctrl_t *c, uint16_t node_id, uint8_t ep, uint8_t cc, uint8_t prop,
                              int32_t value, uint8_t size);
/* Re-query all values of a node. */
zw_status_t zw_ctrl_refresh(zw_ctrl_t *c, uint16_t node_id);
zw_status_t zw_ctrl_reinterview(zw_ctrl_t *c, uint16_t node_id);
zw_status_t zw_ctrl_set_name(zw_ctrl_t *c, uint16_t node_id, const char *name, const char *location);
/* Ping: NOP-equivalent (Basic Get / NIF request) to check a node is alive. */
zw_status_t zw_ctrl_ping(zw_ctrl_t *c, uint16_t node_id);
/* Make the device blink/beep (Indicator CC v3+). */
zw_status_t zw_ctrl_identify(zw_ctrl_t *c, uint16_t node_id);
/* Associations: the command class used (Multi Channel Association preferred), 0 = none. */
uint8_t zw_ctrl_assoc_cc(const zw_node_t *n);
/* Read the group count, then every group (queued until a sleeping node wakes up). */
zw_status_t zw_ctrl_assoc_refresh(zw_ctrl_t *c, uint16_t node_id);
/* Add/remove target (node, endpoint) to/from a group, then re-read the group. mc (implied by
 * ep > 0) addresses it as a Multi Channel destination, which needs Multi Channel Association. */
zw_status_t zw_ctrl_assoc_change(zw_ctrl_t *c, uint16_t node_id, uint8_t group, uint16_t target,
                                 uint8_t target_ep, bool mc, bool add);
/* Send a raw command (for experiments / unsupported CCs). */
zw_status_t zw_ctrl_send_raw(zw_ctrl_t *c, uint16_t node_id, uint8_t ep, const uint8_t *data,
                             uint8_t len);

/* ---- controller NVM backup ----
 * Reads the stick's whole NVM (network + protocol data) into memory. The radio is off and
 * node traffic is paused while it runs (a few seconds). Read-only: nothing is written. */
typedef enum {
    ZW_NVM_IDLE = 0,
    ZW_NVM_RUNNING,
    ZW_NVM_DONE,           /* c->nvm.buf holds c->nvm.size bytes */
    ZW_NVM_FAILED,         /* c->nvm.error says why */
} zw_nvm_state_t;
zw_status_t zw_ctrl_nvm_backup(zw_ctrl_t *c);
/* Write a backup (raw, exactly the stick's NVM size) back to the stick, then soft-reset it and
 * restart the controller. The stick must run the protocol version the backup came from.
 * data is copied. */
zw_status_t zw_ctrl_nvm_restore(zw_ctrl_t *c, const uint8_t *data, size_t len);
void zw_ctrl_nvm_free(zw_ctrl_t *c);
const char *zw_nvm_state_str(zw_nvm_state_t s);

/* ---- automation rules (see zw_rule_t) ---- */
/* Replace all rules (at startup, from storage). Does not call hooks.save_rules. */
void zw_rules_load(zw_ctrl_t *c, const zw_rule_t *rules, uint8_t count);
/* Add (rule->id == 0) or replace a rule; returns its id, 0 if full/invalid. Saves. */
uint8_t zw_rule_put(zw_ctrl_t *c, const zw_rule_t *rule);
/* Replace all rules (import): invalid ones are dropped, id 0 / duplicate ids get new ids;
 * saved once. Returns how many were kept. */
int zw_rules_replace(zw_ctrl_t *c, const zw_rule_t *rules, int count);
zw_status_t zw_rule_delete(zw_ctrl_t *c, uint8_t id);
/* Run a rule's action now (test button). */
zw_status_t zw_rule_run(zw_ctrl_t *c, uint8_t id);
const zw_rule_t *zw_rule_get(const zw_ctrl_t *c, uint8_t id, const zw_rule_state_t **state);
const char *zw_rule_op_str(zw_rule_op_t op);
int zw_rule_op_parse(const char *s); /* -1 if unknown */
/* Local wall clock (call at least once a minute; the firmware does every second): runs TIME
 * rules when the minute changes. local_day = days since 1970-01-01 of the local date,
 * minute_of_day 0..1439. Minutes skipped by a small forward step (DST spring-forward, a
 * late call) are caught up; a rule runs at most once per local day (DST fall-back). */
void zw_ctrl_set_clock(zw_ctrl_t *c, int32_t local_day, int minute_of_day);

/* ---- names for UI/logs ---- */
const char *zw_ctrl_state_str(zw_ctrl_state_t s);
const char *zw_node_state_str(zw_node_state_t s);
const char *zw_node_status_str(zw_node_status_t s);
const char *zw_incl_state_str(zw_incl_state_t s);
const char *zw_incl_result_str(zw_incl_result_t r);
const char *zw_cc_name(uint8_t cc);
/* Common manufacturers by Z-Wave manufacturer id, NULL if not in the table. */
const char *zw_manufacturer_name(uint16_t id);
/* Product name ("Siren Gen5 (ZW080)") written to buf, or NULL if not known. */
const char *zw_product_name(uint16_t manufacturer_id, uint16_t product_id, char *buf, size_t len);
const char *zw_region_str(uint8_t region);
const char *zw_interview_stage_str(uint8_t stage);
/* A POSIX TZ string newlib's tzset accepts (zone name, then a UTC offset): IANA names like
 * "Europe/Berlin" are not, and would silently leave the clock on UTC. */
bool zw_tz_valid(const char *tz);

/* uptime seconds as used for value timestamps */
static inline uint32_t zw_ctrl_uptime_s(const zw_ctrl_t *c) { return c->now / 1000; }

#ifdef __cplusplus
}
#endif
