/* One CC1101, two bands: see rf_share.h */
#include "rf_share.h"

#include <string.h>

#include "rf_davis.h"

#define S_US 1000000LL

uint32_t rfs_period_us(int id) { return (uint32_t)((40 + (id < 1 || id > 8 ? 1 : id)) * 1000000 / 16); }

static void search_begin(rfs_t *s, int64_t now)
{
    s->locked = false;
    s->in_window = false;
    s->misses = s->yields = 0;
    s->search_from = s->next_burst = now;
    s->burst_from = s->burst_until = 0;
    s->next_u = 0;
    s->searches++;
}

void rfs_start(rfs_t *s, bool on, int id, int64_t now)
{
    int park = s->park_ch;
    memset(s, 0, sizeof(*s));
    s->on = on;
    s->id = id >= 1 && id <= 8 ? id : 1;
    s->park_ch = park > 0 && park < DAVIS_CHANNELS ? park : 1; /* 1: 902.4 MHz, nearest a 433 MHz board's tuning */
    s->started = s->band_since = now;
    s->band = RFS_433;
    search_begin(s, now);
}

static rfs_band_t decide(rfs_t *s, int64_t now, bool busy, int *ch)
{
    bool force = now < s->force_until;
    if (!s->on && !force) return RFS_433;
    while (s->locked) {
        int64_t wide = (int64_t)s->misses * RFS_WIDEN_US;
        if (wide > RFS_WIDEN_MAX) wide = RFS_WIDEN_MAX;
        int64_t open = s->expect - RFS_PRE_US - wide, close = s->expect + RFS_POST_US + wide;
        if (now >= close) { /* it passed without a packet */
            s->misses++;
            s->missed++;
            s->in_window = false;
            s->expect += rfs_period_us(s->id);
            s->ch = (s->ch + 1) % DAVIS_CHANNELS;
            if (s->misses >= RFS_LOST) search_begin(s, now);
            continue;
        }
        *ch = s->ch;
        if (now < open) return force ? RFS_DAVIS : RFS_433;
        if (!s->in_window) {
            if (busy && !force && s->yields < RFS_YIELD_MAX) {
                /* a 433 MHz signal is arriving: let this packet go (the next is a period away) */
                s->yields++;
                s->yielded++;
                s->expect += rfs_period_us(s->id);
                s->ch = (s->ch + 1) % DAVIS_CHANNELS;
                continue;
            }
            s->in_window = true;
            s->windows++;
        }
        return RFS_DAVIS;
    }
    /* searching */
    *ch = s->park_ch;
    if (force) return RFS_DAVIS; /* by hand: on one channel all the time */
    int64_t p = rfs_period_us(s->id), round = p * DAVIS_CHANNELS;
    bool fast = now - s->search_from < RFS_FAST_S * S_US;
    if (s->burst_until) {
        if (now < s->burst_until) return RFS_DAVIS;
        /* the burst is over: the next starts where it left off */
        s->next_u = (s->burst_u + (s->burst_until - s->burst_from)) % round;
        s->next_burst = s->burst_until + (fast ? RFS_FAST_OFF : RFS_SLOW_OFF) * p;
        s->burst_until = 0;
    }
    if (now < s->next_burst || busy) return RFS_433; /* a burst starts only between 433 MHz signals */
    /* the channel whose phase now is at or just before next_u (a little overlap) */
    int64_t d = ((now - s->next_u) % round + round) % round;
    int c = (int)((d + p - 1) / p);
    s->park_ch = c % DAVIS_CHANNELS;
    s->burst_u = ((now - (int64_t)c * p) % round + round) % round;
    s->burst_from = now;
    s->burst_until = now + (fast ? RFS_FAST_ON : RFS_SLOW_ON) * p;
    *ch = s->park_ch;
    return RFS_DAVIS;
}

rfs_band_t rfs_want(rfs_t *s, int64_t now, bool busy433, int *ch)
{
    int c = s->ch;
    rfs_band_t b = decide(s, now, busy433, &c);
    if (b != s->band) {
        if (s->band == RFS_DAVIS) s->us_davis += (uint64_t)(now - s->band_since);
        s->band = b;
        s->band_since = now;
    }
    *ch = c;
    return b;
}

void rfs_heard(rfs_t *s, int64_t now, int id, int ch)
{
    if (id < 1 || id > 8 || ch < 0 || ch >= DAVIS_CHANNELS) return;
    if (s->locked && id != s->id) return; /* another station: heard, not followed */
    uint32_t p = rfs_period_us(id);
    if (s->locked && ch == s->ch) {
        /* where it was expected: nudge the timing (the poll sees a packet a few ms late, unevenly) */
        int64_t err = now - s->expect;
        if (err < -RFS_PRE_US || err > RFS_POST_US) s->expect = now + p;
        else s->expect += err / 4 + p;
    } else {
        s->expect = now + p;
    }
    s->locked = true;
    s->id = id;
    s->ch = (ch + 1) % DAVIS_CHANNELS;
    s->misses = 0;
    if (s->yields) s->yields--;
    s->in_window = false;
    s->caught++;
}

int rfs_davis_pct(const rfs_t *s, int64_t now)
{
    uint64_t on = s->us_davis + (s->band == RFS_DAVIS ? (uint64_t)(now - s->band_since) : 0);
    int64_t all = now - s->started;
    return all > 0 ? (int)(on * 100 / (uint64_t)all) : 0;
}
