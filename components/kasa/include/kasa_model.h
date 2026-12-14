/*
 * TP-Link Kasa Wi-Fi plugs and switches as a hub provider (hub_provider.h), controlled on the
 * home network with no cloud account: JSON over TCP port 9999, XOR "encrypted" (each byte
 * XORed with the previous cipher byte, starting from 171), with a 4-byte big-endian length.
 *
 * Plain C, no ESP-IDF: main/kasa.c talks to the plugs and reports what it learns through
 * kasa_set_*. The caller guards a kasa_list_t with its own lock when more than one task uses it.
 *
 * Ids: device "kasa_<n>", entity "kasa_<n>_switch" (switch); plugs with energy monitoring
 * (HS110, KP115 ...) also "kasa_<n>_power" (W) and "kasa_<n>_energy" (kWh). n is given when
 * the plug is added and never reused while it exists.
 *
 * Switching: kasa_service only records what was asked (want); the firmware task sends it and
 * reads the plug back, so the driver task never waits on the network.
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

#define KASA_MAX      16
#define KASA_HOST_LEN 64
#define KASA_PORT     9999

typedef struct {
    char id[16];             /* "kasa_3" */
    char name[HUB_NAME_LEN]; /* the user's; "" = the plug's own alias */
    char host[KASA_HOST_LEN];
    /* learnt from the plug */
    bool online;
    int64_t heard;           /* Unix seconds of its last answer, 0 = none since start */
    bool checked;
    char alias[HUB_NAME_LEN];
    char model[24];
    char sw[40];
    char mac[18];
    bool on;
    bool emeter;             /* has energy monitoring */
    int8_t rssi;             /* its Wi-Fi signal, dBm; 0 = not reported */
    double power_w, energy_kwh;
    bool have_power, have_energy;
    char error[48];
    /* asked for, not sent yet: -1 none, 0 off, 1 on */
    int8_t want;
} kasa_t;

typedef struct {
    int count;
    kasa_t plugs[KASA_MAX];
    int next_n;
} kasa_list_t;

void kasa_list_init(kasa_list_t *l);

/* Adds a plug, or changes one when body has an "id" that exists. body: {"id"?, "name"?, "host"}.
 * Returns NULL and sets id_out, or an error message. */
const char *kasa_put(kasa_list_t *l, const struct cJSON *body, char *id_out, size_t id_len);
bool kasa_delete(kasa_list_t *l, const char *id);
kasa_t *kasa_find(kasa_list_t *l, const char *id);
/* The plug an id (device or entity) belongs to, NULL = none */
kasa_t *kasa_of(kasa_list_t *l, const char *unique_id);
/* The name shown: the user's, else the plug's alias, else "Plug" */
const char *kasa_name(const kasa_t *k);

/* [{"id","name","host", and unless stored: "online","alias","model","on",...}] */
struct cJSON *kasa_list_json(const kasa_list_t *l, bool stored);
bool kasa_list_load(kasa_list_t *l, const struct cJSON *arr);

/* The wire format. kasa_encode: length prefix + cipher of json into out; returns its length,
 * 0 if cap is too small. kasa_decode: cipher (after the length prefix) back to text into out
 * (NUL-terminated); returns false if cap is too small. */
size_t kasa_encode(const char *json, uint8_t *out, size_t cap);
bool kasa_decode(const uint8_t *in, size_t len, char *out, size_t cap);

/* Requests */
#define KASA_CMD_INFO       "{\"system\":{\"get_sysinfo\":{}}}"
#define KASA_CMD_INFO_POWER "{\"system\":{\"get_sysinfo\":{}},\"emeter\":{\"get_realtime\":{}}}"
#define KASA_CMD_ON         "{\"system\":{\"set_relay_state\":{\"state\":1}}}"
#define KASA_CMD_OFF        "{\"system\":{\"set_relay_state\":{\"state\":0}}}"

/* What changed (for zw_driver_provider_changed) */
#define KASA_CHANGED_STATE  1
#define KASA_CHANGED_DEVICE 2

/* A reply to KASA_CMD_INFO(_POWER). Returns KASA_CHANGED_* bits; -1 if it isn't a plug's
 * answer (then nothing is changed). */
int kasa_set_reply(kasa_t *k, const char *json);
/* No answer: returns KASA_CHANGED_STATE if it just went offline (or was never checked). */
int kasa_set_offline(kasa_t *k, const char *error);
/* What a reply says without a plug to put it in (to check an address before adding):
 * false if it isn't a Kasa plug. */
bool kasa_probe_reply(const char *json, char *alias, size_t alias_len, char *model, size_t model_len);

/* The hub provider over a list. */
int kasa_device_count(void *list);
int kasa_device(void *list, int i, hub_device_t *dev, hub_entity_t *entities, int max);
bool kasa_state(void *list, const char *unique_id, char *state, size_t len, struct cJSON *attrs);
hub_result_t kasa_service(void *list, const char *unique_id, const char *service, const struct cJSON *data);

#ifdef __cplusplus
}
#endif
