#pragma once
/* One CC1101, two bands: when it listens on 915 MHz for a Davis weather station and when on
 * 433.92 MHz for everything else (rf433.c). Plain logic on microsecond times, so the host tests
 * can drive it.
 *
 * The station sends one packet every (40 + id) / 16 s, each on the next of 51 channels. Once the
 * hub has heard one it knows when and where the next comes, so it leaves 433 MHz only for a short
 * window around each (about 2% of the time) and gives a window up to a 433 MHz signal that is
 * arriving at that moment. Until it has heard one (after a restart, or when the station went
 * quiet) it must search: it sits on one channel in bursts, every packet the station sends there
 * being a 1-in-51 chance, so a search takes about a minute of 915 MHz listening on average. */
#include <stdbool.h>
#include <stdint.h>

typedef enum { RFS_433 = 0, RFS_DAVIS } rfs_band_t;

#define RFS_PRE_US 25000     /* a window opens this long before the expected packet */
#define RFS_POST_US 25000    /* and closes this long after */
#define RFS_WIDEN_US 8000    /* each window missed in a row widens it by this, each side */
#define RFS_WIDEN_MAX 150000
#define RFS_LOST 40          /* windows missed in a row: the station is lost, search again */
#define RFS_YIELD_MAX 3      /* windows given to 433 MHz signals: one more each, one less per packet heard */
/* A search listens in bursts, each on one channel, and picks each burst's channel so the bursts
 * together cover every timing the station could have: the station is on channel c at times
 * t0 + c*P (mod 51*P), so a burst on c from t covers "phase" t - c*P onwards, and the next burst
 * goes on the channel that continues where this one ended. Fast, the first ten minutes: 8 periods
 * on, 4 off (two thirds of the time on 915 MHz, every timing covered in about 3.5 minutes); slow
 * after that: 4 on, 20 off (a sixth of the time, every timing covered in about 13 minutes). */
#define RFS_FAST_S 600
#define RFS_FAST_ON 8
#define RFS_FAST_OFF 4
#define RFS_SLOW_ON 4
#define RFS_SLOW_OFF 20

typedef struct {
    bool on;            /* sharing: a station is wanted */
    int id;             /* its transmitter id 1-8 (the period depends on it) */
    int64_t force_until; /* a search asked for by hand: 915 MHz only until then */
    /* following */
    bool locked;
    bool in_window;
    int64_t expect;     /* when the next packet should be seen */
    int ch;             /* on which channel */
    int misses, yields; /* in a row */
    /* searching */
    int64_t search_from;
    int64_t next_u;              /* the phase the next burst should start from */
    int64_t burst_from, burst_until, next_burst;
    int64_t burst_u;             /* the phase this burst started at */
    int park_ch;
    /* what it did */
    rfs_band_t band;    /* the band rfs_want last gave */
    int64_t band_since;
    uint64_t us_davis;  /* time on 915 MHz */
    int64_t started;
    uint32_t windows, caught, missed, yielded, searches;
} rfs_t;

uint32_t rfs_period_us(int id);
/* start sharing (on) or stop (all 433 MHz); a search begins */
void rfs_start(rfs_t *s, bool on, int id, int64_t now);
/* which band the radio should be on now; *ch: the Davis channel for RFS_DAVIS.
 * busy433: a 433 MHz signal is coming in right now */
rfs_band_t rfs_want(rfs_t *s, int64_t now, bool busy433, int *ch);
/* a good packet from station id was just read, on channel ch */
void rfs_heard(rfs_t *s, int64_t now, int id, int ch);
/* the share of time on 915 MHz since start, percent */
int rfs_davis_pct(const rfs_t *s, int64_t now);
