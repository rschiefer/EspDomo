/*
 * Tuya devices controlled on the home network as a hub provider (hub_provider.h): the user adds
 * one with its device id and "local key" (from their Tuya / Smart Life account); the hub finds
 * its address from its broadcasts and talks protocol 3.3 to it (tuya_proto.h, main/tuya.c).
 *
 * A device is a set of data points (dps): numbered values, true/false, numbers or strings. What
 * it is follows from the ones it reports:
 *   heated mattress pad (Sunbeam): per side power 14/15, heat level 20/21 ("level_1".."level_10"),
 *     preheat 24/25, auto-off 26/27 ("30m".."10h", "Stay_On"), its countdown 28/29 (s); a dual
 *     pad also has master power 1, level 4 and preheat 8; single pads preheat time left 102 (s)
 *     and the safety state 103 ("45_Minutes_Before" / "User_Confirmation").
 *   plug: a true/false 1 (more outlets 2..6), power 19 (W x10), voltage 20 (V x10).
 *
 * Ids: device "tuya_<n>", entities "tuya_<n>_dp<dp>" (switch / select / sensor).
 * Plain C, no ESP-IDF. The caller guards a ty_list_t with its own lock.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_provider.h"
#include "tuya_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define TY_MAX    12
#define TY_DP_MAX 24

typedef enum { TY_DP_NONE = 0, TY_DP_BOOL, TY_DP_INT, TY_DP_STR } ty_dp_type_t;

typedef struct {
    uint8_t id;
    uint8_t type; /* ty_dp_type_t */
    bool b;
    int32_t v;
    char s[24];
} ty_dp_t;

typedef enum { TY_GENERIC = 0, TY_PAD, TY_PLUG } ty_kind_t;

typedef struct {
    char id[16]; /* "tuya_3" */
    char name[HUB_NAME_LEN];
    char dev_id[TUYA_ID_LEN];
    char key[TUYA_KEY_LEN];
    char ip[16]; /* from its broadcasts, or given */
    /* learnt */
    char product[TUYA_ID_LEN];
    char version[8];
    bool online, checked;
    int64_t heard;  /* Unix seconds of its last answer */
    char error[48]; /* "" = none */
    int ndp;
    ty_dp_t dp[TY_DP_MAX];
} ty_dev_t;

typedef struct {
    int count;
    ty_dev_t devs[TY_MAX];
    int next_n;
} ty_list_t;

void ty_list_init(ty_list_t *l);
ty_dev_t *ty_find(ty_list_t *l, const char *id);
ty_dev_t *ty_find_dev_id(ty_list_t *l, const char *dev_id);

/* Adds or changes a device: {"id"?, "name"?, "dev_id", "key"?, "ip"?}. A missing key when
 * changing keeps the stored one. Returns NULL and the id, or an error. */
const char *ty_put(ty_list_t *l, const struct cJSON *body, char *id_out, size_t id_len);
bool ty_delete(ty_list_t *l, const char *id);

/* [{"id","name","dev_id","ip","product","version","online","error"?, "dps"?}], "key" only with secrets */
struct cJSON *ty_list_json(const ty_list_t *l, bool secrets);
bool ty_list_load(ty_list_t *l, const struct cJSON *arr);

#define TY_CHANGED_STATE  1
#define TY_CHANGED_DEVICE 2 /* its entities changed: new data points, or it came back */
/* A device's report ({"dps":{...}} or the dps object itself): TY_CHANGED_* bits. */
int ty_set_dps(ty_dev_t *d, const struct cJSON *dps, int64_t now);
int ty_set_offline(ty_dev_t *d, const char *error);
ty_kind_t ty_kind(const ty_dev_t *d);
const ty_dp_t *ty_dp(const ty_dev_t *d, int id);

/* The hub provider over a list */
int ty_device_count(void *list);
int ty_device(void *list, int i, hub_device_t *dev, hub_entity_t *entities, int max);
bool ty_state(void *list, const char *unique_id, char *state, size_t len, struct cJSON *attrs);
/* A service: puts the data points to send in *dps_out (a new object the caller frees) and the
 * device's id in dev_out. */
hub_result_t ty_service(void *list, const char *unique_id, const char *service, const struct cJSON *data,
                        struct cJSON **dps_out, char *dev_out, size_t dev_len);

#ifdef __cplusplus
}
#endif
