/*
 * Presence: phones (or anything else on the home network) the user tracks, home or away, as a
 * hub provider (hub_provider.h). A device is home while it answers on the network by its
 * hardware (MAC) address, and away when it hasn't for away_after seconds.
 *
 * Plain C, no ESP-IDF: main/presence.c watches the network and reports what it sees through
 * pres_seen; pres_tick turns silence into "away". The caller locks.
 *
 * Ids: device "presence_<n>", entity "presence_<n>_tracker" (domain device_tracker, state
 * "home" / "not_home", "unknown" right after a start). n is never reused while it exists.
 *
 * Phones use a private (random) address per Wi-Fi network; it stays the same on this network
 * unless the phone is set to rotate it ("Rotating" on iPhone), which breaks tracking.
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

#define PRES_MAX           12
#define PRES_AWAY_DEFAULT  600   /* seconds without an answer before "away" */
#define PRES_AWAY_MIN      60
#define PRES_AWAY_MAX      86400

typedef struct {
    char id[20];             /* "presence_3" */
    char name[HUB_NAME_LEN];
    uint8_t mac[6];
    uint32_t away_after;     /* seconds */
    /* learnt */
    uint8_t ip[4];
    bool have_ip;
    bool known;              /* home or away decided (else "unknown") */
    bool home;
    int64_t seen;            /* monotonic seconds of the last answer, 0 = none */
    int64_t seen_unix;       /* the same as unix time, 0 = clock not set */
} pres_t;

typedef struct {
    int count;
    pres_t devs[PRES_MAX];
    int next_n;
} pres_list_t;

void pres_list_init(pres_list_t *l);

/* "aa:bb:cc:dd:ee:ff" (or with dashes) -> bytes */
bool pres_parse_mac(const char *s, uint8_t mac[6]);

/* Adds one, or changes one when body has an "id". body: {"id"?, "name", "mac", "ip"?,
 * "away_after"? (seconds)}. Returns NULL and sets id_out, or an error message. */
const char *pres_put(pres_list_t *l, const struct cJSON *body, char *id_out, size_t id_len);
bool pres_delete(pres_list_t *l, const char *id);
pres_t *pres_find(pres_list_t *l, const char *id);
pres_t *pres_of(pres_list_t *l, const char *unique_id);
pres_t *pres_by_mac(pres_list_t *l, const uint8_t mac[6]);

/* [{"id","name","mac","away_after", and unless stored: "ip","state","seen"}] */
struct cJSON *pres_list_json(const pres_list_t *l, bool stored);
bool pres_list_load(pres_list_t *l, const struct cJSON *arr);

/* It answered at ip. Returns true if it just became home (or its first state). */
bool pres_seen(pres_t *p, const uint8_t ip[4], int64_t now, int64_t now_unix);
/* Turns silence into away. started = when watching began (monotonic s). Puts the ids of
 * those whose state changed into ids[] and returns how many. */
int pres_tick(pres_list_t *l, int64_t now, int64_t started, char ids[][20], int max);

/* The hub provider over a list */
int pres_device_count(void *list);
int pres_device(void *list, int i, hub_device_t *dev, hub_entity_t *entities, int max);
bool pres_state(void *list, const char *unique_id, char *state, size_t len, struct cJSON *attrs);
hub_result_t pres_service(void *list, const char *unique_id, const char *service, const struct cJSON *data);

#ifdef __cplusplus
}
#endif
