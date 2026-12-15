/* Internal interfaces shared between zwave_core source files. */
#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "zw_ctrl.h"
#include "zw_defs.h"

#define ZW_REPORT_TIMEOUT_MS        8000
#define ZW_SUPERVISION_TIMEOUT_MS   4000 /* a Set's confirmation (Supervision Report) */
#define ZW_INCLUSION_TIMEOUT_MS     60000
#define ZW_ADDING_TIMEOUT_MS        60000
#define ZW_INCL_STOPPING_MS         10000 /* Stop pressed while adding: wait this long for the add to finish */
#define ZW_INCL_GRACE_MS            70000 /* after Stop/timeout: still accept the stick's add/remove callbacks
                                           * (our stop may wait behind a 65 s SendData) */
#define ZW_NIF_TIMEOUT_MS           10000
#define ZW_SOFT_RESET_WAIT_MS       1500
#define ZW_VALUES_SAVE_DELAY_MS     60000
#define ZW_DEFAULT_WAKEUP_INTERVAL  3600
#define ZW_DEAD_AFTER_FAILURES      3

/* interview stages */
enum {
    IV_PROTOCOL_INFO = 0,
    IV_NODE_INFO,
    IV_SECURITY,      /* S2: the CCs it takes only encrypted */
    IV_MANUFACTURER,
    IV_VERSION,
    IV_CC_VERSIONS,
    IV_ZWPLUS,
    IV_ENDPOINTS,
    IV_ENDPOINT_CAPS,
    IV_EP_CC_VERSIONS,
    IV_WAKEUP,
    IV_ASSOCIATION,
    IV_VALUES,
    IV_DONE,
};

/* zw_ctrl.c */
void ctrl_emit(zw_ctrl_t *c, zw_event_type_t type, uint16_t node_id, const zw_value_t *v,
               const char *fmt, ...) __attribute__((format(printf, 5, 6)));
/* snprintf that never leaves half a UTF-8 character at the end */
void zw_utf8_copy(char *dst, size_t size, const char *src);

#define ctrl_log(c, node, ...) ctrl_emit((c), ZW_EVT_LOG, (node), NULL, __VA_ARGS__)
size_t put_node_id(const zw_ctrl_t *c, uint8_t *buf, uint16_t id);
/* Returns bytes consumed, 0 if not enough data. */
size_t get_node_id(const zw_ctrl_t *c, const uint8_t *buf, size_t avail, uint16_t *id);
bool ctrl_func_supported(const zw_ctrl_t *c, uint8_t func);
void ctrl_restart_fresh(zw_ctrl_t *c);
bool zw_ctrl_nvm_busy(const zw_ctrl_t *c);
void node_values_changed(zw_ctrl_t *c, zw_node_t *n);
/* seed: the value is known but did not change (first report after a reboot): update the
 * rules' edge state without firing. */
void rules_on_value(zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *v, bool seed);
void rules_poll(zw_ctrl_t *c);
uint32_t rules_next_timeout(const zw_ctrl_t *c);
uint32_t wakeup_clamp(const zw_node_t *n, uint32_t iv);
void node_save_values(zw_ctrl_t *c, zw_node_t *n);
int64_t unix_now(void);
void node_radio_changed(zw_ctrl_t *c, zw_node_t *n);
void node_radio_snap(const zw_node_t *n, zw_radio_snap_t *r);
void node_save_radio(zw_ctrl_t *c, zw_node_t *n);
bool ctrl_setup_supported(const zw_ctrl_t *c, uint8_t sub);
zw_node_t *ctrl_add_node(zw_ctrl_t *c, uint16_t id);
void ctrl_delete_node(zw_ctrl_t *c, uint16_t id);
void ctrl_save_node(zw_ctrl_t *c, zw_node_t *n);
zw_status_t ctrl_submit(zw_ctrl_t *c, const zw_request_t *req);
zw_status_t ctrl_submit_slot(zw_ctrl_t *c, zw_request_t *req, uint16_t node_id, uint16_t seq, bool quiet);

/* zw_secure.c: Security 2 */
zw_s2_slot_t sec_tx_slot(zw_ctrl_t *c, const zw_node_t *n, uint8_t sec, const uint8_t *data, uint8_t len);
int sec_wrap(zw_ctrl_t *c, zw_node_t *n, zw_s2_slot_t slot, const uint8_t *plain, size_t plen, uint8_t *out,
             size_t max);
size_t sec_nonce_get(zw_ctrl_t *c, zw_node_t *n, uint8_t *out, size_t max);
/* an S2 frame from n (cmd[0] == 0x9F): handled (decrypted and passed on); false if not S2 */
/* a plain (unencrypted) command with this CC may be believed from n */
bool sec_plain_ok(const zw_ctrl_t *c, const zw_node_t *n, uint8_t cc);
bool sec_on_command(zw_ctrl_t *c, zw_node_t *n, const uint8_t *cmd, size_t len);
bool sec_boot_wants(const zw_ctrl_t *c, const zw_node_t *n);
bool sec_boot_active(const zw_ctrl_t *c, uint16_t id);
void sec_boot_start(zw_ctrl_t *c, zw_node_t *n);
void sec_poll(zw_ctrl_t *c);
uint32_t sec_next_timeout(const zw_ctrl_t *c);
void sec_on_node_deleted(zw_ctrl_t *c, uint16_t id);
void sec_merge_ccs(zw_node_t *n);
void sec_smart_listen(zw_ctrl_t *c);
void sec_smart_update(zw_ctrl_t *c, uint8_t status, const uint8_t *p, size_t len);
/* zw_ctrl.c: start a SmartStart inclusion */
zw_status_t ctrl_start_smart(zw_ctrl_t *c, const uint8_t nwi[4], const uint8_t auth[4], bool long_range);

/* zw_node.c: per-node command queue */
zw_status_t node_enqueue(zw_ctrl_t *c, zw_node_t *n, const zw_cmd_t *cmd);
zw_status_t node_send(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len,
                      uint8_t expect_cc, uint8_t expect_cmd, zw_cmd_done_fn done, void *arg);
zw_status_t node_send_ex(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len,
                         uint8_t expect_cc, uint8_t expect_cmd, zw_cmd_done_fn done, void *arg, uint8_t sec);
/* a nonce report came from n: send what waited for it, or again what it couldn't decrypt */
void node_s2_nonce(zw_ctrl_t *c, zw_node_t *n);
zw_status_t node_send_direct_sec(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len, uint8_t sec);
/* a Set the device confirms (Supervision): the queue waits for it, sends it again once if no
 * answer comes, plainly if the device says it doesn't take them */
zw_status_t node_send_supervised(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, uint8_t len);
zw_status_t node_barrier(zw_ctrl_t *c, zw_node_t *n, zw_cmd_done_fn done, void *arg);
void node_kick(zw_ctrl_t *c, zw_node_t *n);
void node_poll(zw_ctrl_t *c, zw_node_t *n);
uint32_t node_next_timeout(const zw_ctrl_t *c, const zw_node_t *n);
void node_abort_all(zw_ctrl_t *c, zw_node_t *n);
void node_on_command(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data, size_t len);
void node_check_report(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, uint8_t cc, uint8_t cmd);
void node_set_awake(zw_ctrl_t *c, zw_node_t *n, bool awake);
void node_set_status(zw_ctrl_t *c, zw_node_t *n, zw_node_status_t st);
void node_seen(zw_ctrl_t *c, zw_node_t *n);
/* Send a command outside the queue (replies like Supervision Report, Wake Up NMI). */
zw_status_t node_send_direct(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *data,
                             uint8_t len);
/* Fill node CC list from a NIF / AddNode payload: basic, generic, specific, CCs... */
void node_apply_nif(zw_ctrl_t *c, zw_node_t *n, const uint8_t *nif, size_t len);

/* zw_interview.c */
void interview_start(zw_ctrl_t *c, zw_node_t *n, uint8_t stage);
void interview_on_nif(zw_ctrl_t *c, zw_node_t *n, bool ok);
void node_queue_value_gets(zw_ctrl_t *c, zw_node_t *n);

/* zw_cc.c: parse a command (already de-encapsulated) and update node state */
void cc_handle(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, const uint8_t *d, size_t len);
void value_update(zw_ctrl_t *c, zw_node_t *n, uint8_t ep, uint8_t cc, uint8_t prop, uint8_t prop2,
                  int32_t value, uint8_t precision, uint8_t scale, uint8_t size);
/* Big-endian signed integer of size 1/2/4. */
int32_t cc_read_int(const uint8_t *p, uint8_t size);
uint16_t crc16_ccitt(const uint8_t *data, size_t len, uint16_t crc);

/* zw_api.c, shared with zw_fullbackup.c */
struct cJSON;
struct cJSON *zw_api_export_json(const zw_ctrl_t *c); /* {"version","home_id","nodes":[names],"rules"} */
const char *zw_api_rule_from_json(struct cJSON *b, zw_rule_t *r); /* NULL = ok, else why not */
