#include <stdlib.h>
#include "testing.h"
#include "../../main/rf_davis.h"
#include "../../main/rf_share.h"

/* A simulated station: one packet every period, each on the next channel. The radio hears it
 * when it was on that channel on 915 MHz for the whole packet (about 8 ms). The hub polls about
 * every 2 ms, a little late now and then. */
typedef struct {
    rfs_t s;
    int64_t t, next_pkt;
    int st_ch, id;
    bool quiet;       /* the station stops sending */
    int64_t on_since; /* on 915 MHz, this channel, since */
    int cur_ch;
    rfs_band_t cur;
    int64_t busy_until; /* a 433 MHz signal arriving */
    int64_t us_433;
    unsigned rnd;
} world_t;

static unsigned rnd(world_t *w) { return w->rnd = w->rnd * 1103515245u + 12345u, (w->rnd >> 16) & 0x7fff; }

static void run(world_t *w, int64_t until)
{
    while (w->t < until) {
        w->t += 2000 + (rnd(w) % 8 == 0 ? (int64_t)(rnd(w) % 4000) : 0);
        int ch = -1;
        bool busy = w->cur == RFS_433 && w->t < w->busy_until;
        rfs_band_t b = rfs_want(&w->s, w->t, busy, &ch);
        if (b != w->cur || (b == RFS_DAVIS && ch != w->cur_ch)) {
            w->cur = b;
            w->cur_ch = ch;
            w->on_since = w->t + 1000; /* tuning and calibrating */
        }
        while (w->next_pkt <= w->t) {
            int64_t at = w->next_pkt;
            if (!w->quiet && w->cur == RFS_DAVIS && w->cur_ch == w->st_ch && w->on_since <= at - 8000)
                rfs_heard(&w->s, w->t, w->id, w->st_ch);
            w->next_pkt += rfs_period_us(w->id);
            w->st_ch = (w->st_ch + 1) % DAVIS_CHANNELS;
        }
    }
}

static void world(world_t *w, int id, int start_ch, int64_t first, unsigned seed)
{
    memset(w, 0, sizeof(*w));
    w->id = id;
    w->st_ch = start_ch;
    w->next_pkt = first;
    w->rnd = seed;
    w->t = 1;
    rfs_start(&w->s, true, id, w->t);
}

TEST(rf_share_off_stays_on_433)
{
    rfs_t s;
    memset(&s, 0, sizeof(s));
    rfs_start(&s, false, 1, 0);
    int ch;
    for (int64_t t = 0; t < 600LL * 1000000; t += 50000) CHECK_EQ(rfs_want(&s, t, false, &ch), RFS_433);
    CHECK_EQ(rfs_davis_pct(&s, 600LL * 1000000), 0);
}

TEST(rf_share_finds_and_follows)
{
    for (unsigned seed = 1; seed <= 8; seed++) {
        world_t w;
        world(&w, 1, (int)(seed * 13) % DAVIS_CHANNELS, 700000 + seed * 91000, seed);
        run(&w, 600LL * 1000000);
        CHECK(w.s.locked); /* found within ten minutes */
        int64_t from = w.t;
        uint32_t caught = w.s.caught, windows = w.s.windows;
        uint64_t on = w.s.us_davis;
        rfs_t before = w.s;
        (void)before;
        run(&w, from + 3600LL * 1000000);
        CHECK(w.s.locked);
        /* following for an hour: nearly every packet caught, about 2% of the time on 915 MHz */
        uint32_t n = w.s.windows - windows, got = w.s.caught - caught;
        CHECK(n > 1350);
        CHECK(got * 100 >= n * 98);
        uint64_t used = w.s.us_davis - on;
        CHECK(used * 100 < 3600ULL * 1000000 * 3);
        CHECK_EQ(w.s.searches, 1);
    }
}

TEST(rf_share_search_time)
{
    /* the first catch, over many starting points: about a minute and a half on average at 2/3 duty */
    int64_t total = 0, worst = 0;
    for (unsigned seed = 1; seed <= 40; seed++) {
        world_t w;
        world(&w, 1, (int)(seed * 7) % DAVIS_CHANNELS, 300000 + seed * 61000, seed);
        while (!w.s.locked && w.t < 1800LL * 1000000) run(&w, w.t + 1000000);
        CHECK(w.s.locked);
        total += w.t;
        if (w.t > worst) worst = w.t;
    }
    CHECK(total / 40 < 240LL * 1000000);
    CHECK(worst < 900LL * 1000000);
}

TEST(rf_share_gives_way_to_433)
{
    world_t w;
    world(&w, 2, 5, 500000, 3);
    run(&w, 900LL * 1000000);
    CHECK(w.s.locked);
    /* a 433 signal arrives just before each of the next two windows: both are given up */
    for (int k = 0; k < 2; k++) {
        int64_t open = w.s.expect - RFS_PRE_US;
        run(&w, open - 20000);
        w.busy_until = open + 200000;
        uint32_t y = w.s.yielded;
        run(&w, open + 250000);
        CHECK_EQ(w.s.yielded, y + 1);
        CHECK(w.s.locked);
    }
    /* and it is still following afterwards */
    uint32_t c = w.s.caught;
    run(&w, w.t + 60LL * 1000000);
    CHECK(w.s.caught > c + 20);
    /* a 433 signal that never stops can't starve it: every packet heard earns one more give-way,
     * three at most, so it listens to at least every other packet */
    w.busy_until = w.t + 30LL * 1000000;
    uint32_t y = w.s.yielded;
    c = w.s.caught;
    run(&w, w.t + 30LL * 1000000);
    CHECK(w.s.yielded - y <= 8);
    CHECK(w.s.caught > c + 3);
}

TEST(rf_share_lost_then_found)
{
    world_t w;
    world(&w, 1, 20, 400000, 5);
    run(&w, 900LL * 1000000);
    CHECK(w.s.locked);
    /* the station goes quiet for five minutes (a battery change): it is lost, a search begins */
    w.quiet = true;
    run(&w, w.t + 300LL * 1000000);
    CHECK(!w.s.locked);
    CHECK_EQ(w.s.searches, 2);
    /* searching costs a share of the time, but not all of it */
    int64_t a = w.t;
    uint64_t on = w.s.us_davis + (w.s.band == RFS_DAVIS ? (uint64_t)(w.t - w.s.band_since) : 0);
    run(&w, a + 120LL * 1000000);
    uint64_t on2 = w.s.us_davis + (w.s.band == RFS_DAVIS ? (uint64_t)(w.t - w.s.band_since) : 0);
    CHECK((on2 - on) * 100 < 120ULL * 1000000 * 75);
    w.quiet = false;
    run(&w, w.t + 900LL * 1000000);
    CHECK(w.s.locked);
}

TEST(rf_share_drifting_clock)
{
    /* the station's clock runs 100 ppm fast: following keeps up */
    world_t w;
    world(&w, 1, 3, 800000, 9);
    run(&w, 900LL * 1000000);
    CHECK(w.s.locked);
    uint32_t c = w.s.caught, n = w.s.windows;
    for (int i = 0; i < 1400; i++) {
        run(&w, w.t + 2562500);
        w.next_pkt -= 256; /* each period 256 us short */
    }
    CHECK(w.s.locked);
    CHECK((w.s.caught - c) * 100 >= (w.s.windows - n) * 97);
}

TEST(rf_share_forced_search)
{
    rfs_t s;
    memset(&s, 0, sizeof(s));
    rfs_start(&s, false, 1, 0);
    s.force_until = 60LL * 1000000;
    int ch;
    CHECK_EQ(rfs_want(&s, 1000, false, &ch), RFS_DAVIS);
    CHECK_EQ(ch, 1);
    CHECK_EQ(rfs_want(&s, 59LL * 1000000, true, &ch), RFS_DAVIS);
    CHECK_EQ(rfs_want(&s, 61LL * 1000000, false, &ch), RFS_433);
}
