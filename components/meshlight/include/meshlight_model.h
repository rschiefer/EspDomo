/*
 * Bluetooth Mesh lights (bulbs that speak the Bluetooth SIG Mesh lighting models) as a hub
 * provider (hub_provider.h). The hub is the bulbs' provisioner: it joins each one to its own
 * mesh, then switches it and sets its brightness and colour with the standard models
 * (Generic OnOff, Light Lightness, Light HSL, Light CTL).
 *
 * Plain C, no ESP-IDF: main/mesh.c does the radio work; this file keeps the list, turns
 * service calls into what to send next (ml_next) and replies into states. The caller locks.
 *
 * Ids: device "mesh_<n>", entity "mesh_<n>_light" (domain light). n is never reused while
 * it exists.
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

#define ML_MAX 16

/* what a bulb can do (from its composition data) */
#define ML_FEAT_ONOFF     1
#define ML_FEAT_LIGHTNESS 2
#define ML_FEAT_HSL       4
#define ML_FEAT_CTL       8

/* SIG model ids */
#define ML_MODEL_ONOFF_SRV     0x1000
#define ML_MODEL_LEVEL_SRV     0x1002
#define ML_MODEL_LIGHTNESS_SRV 0x1300
#define ML_MODEL_CTL_SRV       0x1303
#define ML_MODEL_CTL_TEMP_SRV  0x1306
#define ML_MODEL_HSL_SRV       0x1307
#define ML_MODEL_HSL_HUE_SRV   0x130A
#define ML_MODEL_HSL_SAT_SRV   0x130B

#define ML_TEMP_MIN 2700 /* shown colour temperature range (K) */
#define ML_TEMP_MAX 6500

typedef struct {
    char id[16];             /* "mesh_3" */
    char name[HUB_NAME_LEN];
    uint8_t uuid[16];
    uint16_t addr;           /* primary element address */
    uint8_t elems;
    uint8_t feat;            /* ML_FEAT_* */
    uint16_t cid, pid;       /* company and product ids */
    bool configured;         /* key given and models bound */
    /* learnt */
    bool checked, online;
    int64_t heard;           /* Unix seconds of its last answer, 0 = none since start */
    bool on;
    uint16_t lightness;      /* 0..65535, the last non-zero one */
    uint16_t hue, sat;       /* 0..65535 */
    uint16_t temp;           /* K, 0 = not known */
    char mode;               /* 'h' colour, 't' white (temperature), 0 = brightness only */
    uint8_t fails;           /* replies missed in a row */
    int8_t rssi;             /* dBm of its last message heard by the hub, 0 = none yet */
    int64_t rssi_at;         /* Unix seconds of it, 0 = none */
    /* its own "I'm here" Bluetooth broadcasts (mesh proxy adverts for our network), heard
     * without asking it anything: its Bluetooth address, learnt, and their strength */
    bool ble_known;
    uint8_t ble[6];
    int8_t adv_rssi;         /* dBm, smoothed; 0 = none yet */
    int64_t adv_at;          /* Unix seconds of the last one */
    /* asked for, not yet sent: -1 = nothing */
    int8_t want_on;
    int32_t want_lightness;
    int32_t want_hue, want_sat;
    int32_t want_temp;
} ml_bulb_t;

typedef struct {
    int count;
    ml_bulb_t b[ML_MAX];
    int next_n;
} ml_list_t;

/* what a bulb's composition data says */
#define ML_BIND_MAX 16
typedef struct {
    uint16_t cid, pid, vid;
    uint8_t feat;
    uint8_t elems;
    int nbind;
    struct { uint8_t elem; uint16_t model; } bind[ML_BIND_MAX]; /* models to give the key to */
} ml_comp_t;

void ml_list_init(ml_list_t *l);
/* A newly joined bulb. Returns it (not yet configured), or NULL if the list is full. */
ml_bulb_t *ml_add(ml_list_t *l, const uint8_t uuid[16], uint16_t addr, uint8_t elems, const char *name);
bool ml_delete(ml_list_t *l, const char *id);
ml_bulb_t *ml_find(ml_list_t *l, const char *id);
ml_bulb_t *ml_of(ml_list_t *l, const char *unique_id);
ml_bulb_t *ml_by_addr(ml_list_t *l, uint16_t addr); /* any of its elements */
/* A proxy advert for our network heard from Bluetooth address ble. It belongs to the bulb that
 * has that address; an address no bulb has is learnt by the only bulb without one (if exactly
 * one lacks it). Returns the bulb or NULL; *learnt says the list needs saving. */
ml_bulb_t *ml_heard_adv(ml_list_t *l, const uint8_t ble[6], int8_t rssi, int64_t now, bool *learnt);
const char *ml_rename(ml_list_t *l, const char *id, const char *name);

/* [{"id","name","uuid","addr","elems","feat","cid","pid","configured", and unless stored:
 *   "online","state","brightness","hs_color","color_temp_kelvin"}] */
struct cJSON *ml_list_json(const ml_list_t *l, bool stored);
bool ml_list_load(ml_list_t *l, const struct cJSON *arr);

/* Composition data page 0 (without the page byte). false if it can't be read. */
bool ml_parse_comp(const uint8_t *d, size_t len, ml_comp_t *out);
void ml_apply_comp(ml_bulb_t *b, const ml_comp_t *c);

/* Replies. Each returns true if what the hub shows changed. */
bool ml_got_onoff(ml_bulb_t *b, bool on);
bool ml_got_lightness(ml_bulb_t *b, uint16_t l);
bool ml_got_hsl(ml_bulb_t *b, uint16_t l, uint16_t h, uint16_t s);
bool ml_got_ctl(ml_bulb_t *b, uint16_t l, uint16_t temp);
bool ml_missed(ml_bulb_t *b); /* no reply: offline after two in a row */

/* The next message to send for what was asked */
typedef enum { ML_SEND_NONE, ML_SEND_ONOFF, ML_SEND_LIGHTNESS, ML_SEND_HSL, ML_SEND_CTL } ml_send_t;
typedef struct {
    ml_send_t what;
    bool on;
    uint16_t lightness, hue, sat, temp;
} ml_action_t;
/* Takes what is wanted off the bulb (one message's worth). */
bool ml_next(ml_bulb_t *b, ml_action_t *a);
/* A sent message the bulb didn't acknowledge: asks for it again, unless something newer was
 * asked for meanwhile. Returns whether it will be sent again. */
bool ml_retry(ml_bulb_t *b, const ml_action_t *a);

/* conversions */
uint16_t ml_bri_to_l(int bri255);
int ml_l_to_bri(uint16_t l);
void ml_rgb_to_hs(int r, int g, int b, double *h_deg, double *s_pct);

/* The hub provider over a list */
int ml_device_count(void *list);
int ml_device(void *list, int i, hub_device_t *dev, hub_entity_t *entities, int max);
bool ml_state(void *list, const char *unique_id, char *state, size_t len, struct cJSON *attrs);
hub_result_t ml_service(void *list, const char *unique_id, const char *service, const struct cJSON *data);

/* Maker by Bluetooth SIG company id, NULL if not known. */
const char *ml_company_name(uint16_t cid);
/* "Colour bulb (Bluetooth Mesh)" etc. from ML_FEAT_* */
const char *ml_kind(uint8_t feat);

#ifdef __cplusplus
}
#endif
