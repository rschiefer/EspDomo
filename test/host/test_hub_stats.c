#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_stats.h"
#include "testing.h"

/* 2026-12-14 00:00 UTC; the hub at UTC-6 */
#define T0  1797206400LL
#define OFF (-6 * 3600)

static bool near(double a, double b) { return fabs(a - b) < 1e-3; }

static const hub_stat_pt_t *last_pt(const hub_stat_ring_t *r)
{
    return r->count ? &r->pts[(r->head + r->cap - 1) % r->cap] : NULL;
}

TEST(stats_mean_hour_and_day)
{
    hub_stats_t s;
    hub_stats_init(&s);
    CHECK(hub_stats_track(&s, "temp", HUB_STAT_MEAN, "°F", 0, false));
    hub_stats_tick(&s, T0, OFF);
    hub_stats_state(&s, "temp", "60", -1, T0);
    hub_stats_state(&s, "temp", "70", -1, T0 + 1800);
    hub_stats_tick(&s, T0 + 3600, OFF);
    const hub_stat_ent_t *e = hub_stats_get(&s, "temp");
    CHECK(e->hours.count == 1);
    const hub_stat_pt_t *p = last_pt(&e->hours);
    CHECK(p->t == T0 && near(p->mean, 65) && near(p->min, 60) && near(p->max, 70) && isnan(p->kwh));
    /* the value carries on: the next hour is all 70 */
    hub_stats_tick(&s, T0 + 7200, OFF);
    p = last_pt(&e->hours);
    CHECK(p->t == T0 + 3600 && near(p->mean, 70) && near(p->min, 70));
    /* unavailable: not counted, and the hour after has no point */
    hub_stats_state(&s, "temp", "unavailable", -1, T0 + 7200);
    hub_stats_tick(&s, T0 + 3 * 3600, OFF);
    CHECK(e->hours.count == 2);

    /* local midnight (06:00 UTC) closes the local day of the 13th */
    hub_stats_state(&s, "temp", "50", -1, T0 + 3 * 3600);
    hub_stats_tick(&s, T0 + 6 * 3600, OFF);
    CHECK(e->days.count == 1);
    p = last_pt(&e->days);
    CHECK(p->t == T0 - 18 * 3600); /* 2026-12-13 00:00 local */
    CHECK(near(p->min, 50) && near(p->max, 70));
    CHECK(near(p->mean, (65.0 + 70 + 50 * 3) / 5));

    /* lines out and back in */
    char buf[4096];
    size_t n = hub_stats_take_unsaved(&s, buf, sizeof(buf));
    buf[n] = 0;
    CHECK(strstr(buf, "h\t1797206400\ttemp\tm\t°F\t65\t60\t70\tnan\n") != NULL);
    CHECK(strstr(buf, "d\t1797141600\ttemp\tm\t") != NULL);
    CHECK(hub_stats_take_unsaved(&s, buf, sizeof(buf)) == 0);
    hub_stats_t s2;
    hub_stats_init(&s2);
    int lines = 0;
    for (char *l = strtok(buf, "\n"); l; l = strtok(NULL, "\n")) lines += hub_stats_load_line(&s2, l);
    CHECK(lines == 6);
    const hub_stat_ent_t *e2 = hub_stats_get(&s2, "temp");
    CHECK(e2 && e2->kind == HUB_STAT_MEAN && e2->hours.count == 5 && e2->days.count == 1);
    CHECK(!strcmp(e2->unit, "°F"));
    CHECK(!hub_stats_load_line(&s2, "x\t1\ttemp\tm\t\t1\t1\t1\tnan"));
    CHECK(!hub_stats_load_line(&s2, "h\tabc\ttemp\tm\t\t1\t1\t1\tnan"));
    CHECK(!hub_stats_load_line(&s2, "h\t1797206400\ttemp\tm"));
    /* the same hour again replaces it */
    CHECK(hub_stats_load_line(&s2, "h\t1797224400\ttemp\tm\t°F\t55\t50\t60\tnan"));
    CHECK(e2->hours.count == 5 && near(last_pt(&e2->hours)->mean, 55));
    hub_stats_free(&s2);

    /* series: finished hours, then the one in progress */
    hub_stats_state(&s, "temp", "52", -1, T0 + 6 * 3600 + 600);
    cJSON *j = hub_stats_series_json(&s, "temp", false, T0 + 4 * 3600, T0 + 6 * 3600 + 1200);
    cJSON *pts = cJSON_GetObjectItem(j, "points");
    CHECK(cJSON_GetArraySize(pts) == 3);
    cJSON *cur = cJSON_GetArrayItem(pts, 2);
    CHECK(cJSON_GetArrayItem(cur, 0)->valuedouble == T0 + 6 * 3600);
    CHECK(near(cJSON_GetArrayItem(cur, 1)->valuedouble, 51) && near(cJSON_GetArrayItem(cur, 3)->valuedouble, 52));
    CHECK(cJSON_IsNull(cJSON_GetArrayItem(cur, 4)));
    cJSON_Delete(j);
    j = hub_stats_series_json(&s, "temp", true, 0, T0 + 6 * 3600 + 1200);
    pts = cJSON_GetObjectItem(j, "points");
    CHECK(cJSON_GetArraySize(pts) == 2); /* the 13th, and today so far */
    CHECK(cJSON_GetArrayItem(cJSON_GetArrayItem(pts, 1), 0)->valuedouble == T0 + 6 * 3600);
    cJSON_Delete(j);
    CHECK(!hub_stats_series_json(&s, "nope", false, 0, T0));
    hub_stats_free(&s);
}

TEST(stats_energy)
{
    hub_stats_t s;
    hub_stats_init(&s);
    int64_t t = T0 + 6 * 3600; /* local midnight */
    hub_stats_tick(&s, t, OFF);
    CHECK(hub_stats_track(&s, "meter", HUB_STAT_METER, "kWh", 0, true));
    CHECK(hub_stats_track(&s, "plug_w", HUB_STAT_POWER, "W", 0, true));
    CHECK(hub_stats_track(&s, "lamp", HUB_STAT_ESTIMATE, "", 60, true));
    CHECK(hub_stats_track(&s, "dimmer", HUB_STAT_ESTIMATE, "", 100, true));
    CHECK(hub_stats_track(&s, "temp", HUB_STAT_MEAN, "°F", 0, true)); /* not an energy kind */
    hub_stats_state(&s, "meter", "100", -1, t);
    hub_stats_state(&s, "meter", "100.5", -1, t + 600);
    hub_stats_state(&s, "meter", "0.2", -1, t + 1200); /* reset */
    hub_stats_state(&s, "meter", "99999", -1, t + 1300); /* a bad jump: ignored */
    hub_stats_state(&s, "plug_w", "200", -1, t);
    hub_stats_state(&s, "lamp", "on", -1, t);
    hub_stats_state(&s, "lamp", "off", -1, t + 1800);
    hub_stats_state(&s, "dimmer", "on", 128, t);
    hub_stats_tick(&s, t + 3600, OFF);
    const hub_stat_ent_t *m = hub_stats_get(&s, "meter"), *w = hub_stats_get(&s, "plug_w");
    const hub_stat_ent_t *l = hub_stats_get(&s, "lamp"), *d = hub_stats_get(&s, "dimmer");
    CHECK(near(last_pt(&m->hours)->kwh, 0.7));
    CHECK(near(last_pt(&w->hours)->kwh, 0.2) && near(last_pt(&w->hours)->mean, 200));
    CHECK(near(last_pt(&l->hours)->kwh, 0.03) && near(last_pt(&l->hours)->mean, 30));
    CHECK(near(last_pt(&d->hours)->kwh, 100 * 128 / 255.0 / 1000));
    CHECK(!hub_stats_get(&s, "temp")->energy);

    /* kW and Wh are converted */
    CHECK(hub_stats_track(&s, "kw", HUB_STAT_POWER, "kW", 0, true));
    CHECK(hub_stats_track(&s, "wh", HUB_STAT_METER, "Wh", 0, true));
    hub_stats_state(&s, "kw", "1.5", -1, t + 3600);
    hub_stats_state(&s, "wh", "1000", -1, t + 3600);
    hub_stats_state(&s, "wh", "1500", -1, t + 5400);
    hub_stats_tick(&s, t + 7200, OFF);
    CHECK(near(last_pt(&hub_stats_get(&s, "kw")->hours)->kwh, 1.5));
    CHECK(near(last_pt(&hub_stats_get(&s, "wh")->hours)->kwh, 0.5));

    /* totals by local day: yesterday is empty, today so far */
    cJSON *j = hub_stats_energy_json(&s, t - 86400, t + 7200 + 900);
    cJSON *src = cJSON_GetObjectItem(j, "sources");
    CHECK(cJSON_GetArraySize(src) == 6);
    cJSON *x;
    double sum_today = 0;
    cJSON_ArrayForEach(x, src) {
        sum_today += cJSON_GetObjectItem(x, "today")->valuedouble;
        if (!strcmp(cJSON_GetObjectItem(x, "entity_id")->valuestring, "plug_w")) {
            CHECK(near(cJSON_GetObjectItem(x, "now_w")->valuedouble, 200));
            CHECK(near(cJSON_GetObjectItem(x, "today")->valuedouble, 0.2 * 2.25));
        }
        if (!strcmp(cJSON_GetObjectItem(x, "entity_id")->valuestring, "meter")) CHECK(!cJSON_GetObjectItem(x, "now_w"));
    }
    cJSON *days = cJSON_GetObjectItem(j, "days");
    CHECK(cJSON_GetArraySize(days) == 1);
    CHECK(cJSON_GetArrayItem(cJSON_GetArrayItem(days, 0), 0)->valuedouble == t);
    CHECK(near(cJSON_GetArrayItem(cJSON_GetArrayItem(days, 0), 1)->valuedouble, sum_today));
    cJSON_Delete(j);

    /* the next local day: today's becomes yesterday's */
    hub_stats_tick(&s, t + 86400 + 60, OFF);
    j = hub_stats_energy_json(&s, t - 86400, t + 86400 + 60);
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(j, "sources")) if (!strcmp(cJSON_GetObjectItem(x, "entity_id")->valuestring, "lamp"))
    {
        CHECK(near(cJSON_GetObjectItem(x, "yesterday")->valuedouble, 0.03));
        CHECK(near(cJSON_GetObjectItem(x, "today")->valuedouble, 0));
    }
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(j, "days")) >= 2);
    cJSON_Delete(j);

    /* untrack */
    hub_stats_untrack(&s, "lamp");
    CHECK(!hub_stats_get(&s, "lamp"));
    hub_stats_free(&s);
}

TEST(stats_offline_and_limits)
{
    hub_stats_t s;
    hub_stats_init(&s);
    CHECK(!hub_stats_track(&s, "", HUB_STAT_MEAN, "", 0, false));
    CHECK(!hub_stats_track(&s, "x", 9, "", 0, false));
    CHECK(hub_stats_track(&s, "x", HUB_STAT_MEAN, "", 0, false));
    hub_stats_state(&s, "x", "5", -1, 0); /* no clock yet: ignored */
    CHECK(!hub_stats_get(&s, "x")->valid);
    hub_stats_state(&s, "x", "5", -1, T0);
    hub_stats_tick(&s, T0 + 30 * 86400, OFF); /* a month off: no thousand empty hours */
    const hub_stat_ent_t *e = hub_stats_get(&s, "x");
    CHECK(e->hours.count == 1 && !e->valid);
    for (int i = 0; i < HUB_STATS_MAX + 5; i++) {
        char id[16];
        snprintf(id, sizeof(id), "e%d", i);
        hub_stats_track(&s, id, HUB_STAT_MEAN, "", 0, false);
    }
    CHECK(s.n == HUB_STATS_MAX);
    hub_stats_free(&s);
}
