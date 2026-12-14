/* Long-term statistics (like Home Assistant's): per numeric sensor, an hourly and a daily
 * time-weighted mean, minimum and maximum; per energy source, the kWh used each hour and day.
 *
 * Energy sources:
 *   HUB_STAT_METER     a kWh (or Wh) meter that counts up: the increase (a reset counts from 0)
 *   HUB_STAT_POWER     a power sensor (W or kW): integrated over time, also mean/min/max watts
 *   HUB_STAT_ESTIMATE  a switch or light with a wattage the user gave: watts while on (a light
 *                      at half brightness: half), integrated over time
 * HUB_STAT_MEAN is any other sensor (temperature, humidity...).
 *
 * Hours are UTC hours; days are local days (the caller gives the UTC offset). Finished hours
 * and days come out as text lines to append to files (hub_stats_take_unsaved) and go back in
 * at start (hub_stats_load_line):
 *   "<h|d>\t<start unix>\t<entity id>\t<kind>\t<unit>\t<mean>\t<min>\t<max>\t<kWh>\n"
 *
 * Not thread-safe: one task (the firmware's driver task) uses it. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_provider.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

enum { HUB_STAT_NONE = 0, HUB_STAT_MEAN, HUB_STAT_METER, HUB_STAT_POWER, HUB_STAT_ESTIMATE };

#define HUB_STATS_MAX   96         /* entities */
#define HUB_STATS_HOURS (24 * 31)  /* hourly points kept per entity */
#define HUB_STATS_DAYS  400        /* daily points kept per entity */

typedef struct {
    uint32_t t;               /* start of the hour / local day, unix seconds */
    float mean, min, max;     /* NAN = none */
    float kwh;                /* energy kinds; NAN for the others */
} hub_stat_pt_t;

typedef struct {
    hub_stat_pt_t *pts;
    int cap, head, count;
} hub_stat_ring_t;

typedef struct {
    char id[HUB_ID_LEN];
    uint8_t kind;
    bool energy;              /* counts in the energy totals */
    char unit[12];
    double watts;             /* HUB_STAT_ESTIMATE: power while on */
    /* the value now */
    bool valid;
    double v;                 /* MEAN/POWER: the reading (POWER in W); ESTIMATE: W now; METER: kWh reading */
    int64_t last_t;
    /* this hour so far */
    int64_t hour;             /* its start, 0 = none yet */
    double wsum, secs, kwh;
    float mn, mx;
    /* this local day so far (from finished hours) */
    int64_t day;              /* its start (unix), 0 = none */
    double d_wsum, d_secs, d_kwh;
    float d_mn, d_mx;
    hub_stat_ring_t hours, days;
} hub_stat_ent_t;

typedef struct hub_stats {
    hub_stat_ent_t *ents[HUB_STATS_MAX];
    int n;
    int32_t utc_offset;       /* local time = UTC + this, seconds */
    char *unsaved;            /* lines not yet taken */
    size_t unsaved_len, unsaved_cap;
} hub_stats_t;

void hub_stats_init(hub_stats_t *s);
void hub_stats_free(hub_stats_t *s);

/* Track an entity (again: updates kind / unit / watts). energy: counts in the totals.
 * false = full or out of memory. */
bool hub_stats_track(hub_stats_t *s, const char *id, int kind, const char *unit, double watts, bool energy);
void hub_stats_untrack(hub_stats_t *s, const char *id);
const hub_stat_ent_t *hub_stats_get(const hub_stats_t *s, const char *id);

/* A state at unix time t (t = 0: ignored). brightness: 0..255 for a light, -1 = none. */
void hub_stats_state(hub_stats_t *s, const char *id, const char *state, int brightness, int64_t t);
/* Close the hours (and local days) that ended by now. Call every minute or so. */
void hub_stats_tick(hub_stats_t *s, int64_t now, int32_t utc_offset);

/* Finished hours/days as lines into buf (whole lines); returns bytes written. Call while > 0. */
size_t hub_stats_take_unsaved(hub_stats_t *s, char *buf, size_t len);
/* A saved line back in (tracks the entity if needed); false = not one */
bool hub_stats_load_line(hub_stats_t *s, const char *line);

/* {"entity_id","kind","unit","period":"hour"|"day","points":[[t,mean,min,max,kWh],...]} oldest
 * first, from `since`, the period in progress last. NULL = not tracked. */
struct cJSON *hub_stats_series_json(const hub_stats_t *s, const char *id, bool days, int64_t since, int64_t now);
/* {"sources":[{"entity_id","kind","now_w","today","yesterday","days":[[t,kWh],...]}],
 *  "days":[[t, kWh total],...]} for local days from `since`, today last */
struct cJSON *hub_stats_energy_json(const hub_stats_t *s, int64_t since, int64_t now);

#ifdef __cplusplus
}
#endif
