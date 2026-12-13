/*
 * Wi-Fi relays with an open local web API, as a hub provider (hub_provider.h): Tasmota firmware
 * (any brand, often Tuya plugs flashed with it), and Shelly (Gen1 HTTP API, Gen2+ RPC API).
 * No cloud, no keys: plain HTTP on the home network.
 *
 *   Tasmota   status: GET /cm?cmnd=Status%200        switch: GET /cm?cmnd=Power<n>%20On|Off
 *   Shelly 1  status: GET /status                     switch: GET /relay/<i>?turn=on|off
 *   Shelly 2+ status: GET /rpc/Shelly.GetStatus       switch: GET /rpc/Switch.Set?id=<i>&on=true|false
 *   identify: GET /shelly (both Shelly generations), else Tasmota's Status 0
 *
 * Plain C, no ESP-IDF: main/netplug.c does the HTTP and reports what it learns here. The caller
 * guards a np_list_t with its own lock when more than one task uses it.
 *
 * Ids: device "plug_<n>"; per relay a switch "plug_<n>_switch" (then _switch_2, _3 ...); devices
 * that measure also "plug_<n>_power" / "plug_<n>_energy" (then _power_2 ...), in W and kWh.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_provider.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define NP_MAX      16
#define NP_CH_MAX   4
#define NP_HOST_LEN 64
#define NP_PASS_LEN 64

typedef enum { NP_NONE = 0, NP_TASMOTA, NP_SHELLY1, NP_SHELLY2 } np_kind_t;

typedef struct {
    bool on;
    bool have_power, have_energy;
    double power_w, energy_kwh;
} np_ch_t;

typedef struct {
    char id[16];             /* "plug_3" */
    char name[HUB_NAME_LEN]; /* the user's; "" = the device's own */
    char host[NP_HOST_LEN];
    char pass[NP_PASS_LEN];  /* its web password, "" = none (Tasmota: user admin; Shelly 1: basic auth) */
    np_kind_t kind;
    int n_ch;                /* relays, 1..NP_CH_MAX */
    bool meter;              /* measures power */
    char label[HUB_NAME_LEN]; /* its own name */
    /* learnt */
    bool online, checked;
    int64_t heard;
    char model[32], sw[32], mac[18];
    np_ch_t ch[NP_CH_MAX];
    char error[48];
    int8_t want[NP_CH_MAX];  /* asked for, not sent yet: -1 none, 0 off, 1 on */
} np_dev_t;

typedef struct {
    int count;
    np_dev_t devs[NP_MAX];
    int next_n;
} np_list_t;

/* What a device says it is (from np_identify) */
typedef struct {
    np_kind_t kind;
    int n_ch;
    bool meter;
    bool needs_pass;        /* Shelly with a password on: Gen1 needs it given, Gen2+ isn't handled */
    char label[HUB_NAME_LEN], model[32], sw[32], mac[18];
} np_info_t;

void np_list_init(np_list_t *l);
const char *np_kind_str(np_kind_t k); /* "tasmota", "shelly1", "shelly2" */
np_kind_t np_kind_of(const char *s);

/* Adds a device (body {"host","name"?,"pass"?} with info from np_identify), or changes one when
 * body has an "id" (then info may be NULL: name / pass only). NULL and id_out, or an error. */
const char *np_put(np_list_t *l, const struct cJSON *body, const np_info_t *info, char *id_out, size_t id_len);
bool np_delete(np_list_t *l, const char *id);
np_dev_t *np_find(np_list_t *l, const char *id);
np_dev_t *np_of(np_list_t *l, const char *unique_id);
const char *np_name(const np_dev_t *d);

/* [{"id","name","host","kind","channels","meter","label", stored: "pass"; else "online",...}] */
struct cJSON *np_list_json(const np_list_t *l, bool stored);
bool np_list_load(np_list_t *l, const struct cJSON *arr);

/* Identify from the replies to GET /shelly and GET /cm?cmnd=Status%200 (either NULL or not
 * JSON when it didn't answer). Shelly Gen2+ need their status too (to count switches): pass the
 * reply to /rpc/Shelly.GetStatus as status2 (or NULL). Returns false if it's neither. */
bool np_identify(const char *shelly, const char *tasmota, const char *status2, np_info_t *info);

/* The status request for a device, and the request switching relay ch */
const char *np_status_path(const np_dev_t *d);
bool np_switch_path(const np_dev_t *d, int ch, bool on, char *buf, size_t len);

#define NP_CHANGED_STATE  1
#define NP_CHANGED_DEVICE 2
/* A reply to np_status_path: NP_CHANGED_* bits, -1 if it isn't this kind's answer */
int np_set_reply(np_dev_t *d, const char *json);
int np_set_offline(np_dev_t *d, const char *error);

/* The hub provider over a list */
int np_device_count(void *list);
int np_device(void *list, int i, hub_device_t *dev, hub_entity_t *entities, int max);
bool np_state(void *list, const char *unique_id, char *state, size_t len, struct cJSON *attrs);
hub_result_t np_service(void *list, const char *unique_id, const char *service, const struct cJSON *data);

#ifdef __cplusplus
}
#endif
