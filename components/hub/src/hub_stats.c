/* Long-term statistics: see hub_stats.h */
#include "hub_stats.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#ifdef ESP_PLATFORM /* the firmware: PSRAM (internal RAM is scarce), internal if there is none */
#include "esp_heap_caps.h"
#define st_calloc(n, sz)   heap_caps_calloc_prefer((n), (sz), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT)
#define st_realloc(p, sz)  heap_caps_realloc_prefer((p), (sz), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT)
#else
#define st_calloc  calloc
#define st_realloc realloc
#endif

static const char KIND_CH[] = {'-', 'm', 'k', 'p', 'e'}; /* by kind: mean, meter (kWh), power, estimate */

static int kind_of(char c)
{
    for (int i = 1; i < 5; i++)
        if (KIND_CH[i] == c) return i;
    return HUB_STAT_NONE;
}

void hub_stats_init(hub_stats_t *s) { memset(s, 0, sizeof(*s)); }

static void ent_free(hub_stat_ent_t *e)
{
    if (!e) return;
    free(e->hours.pts);
    free(e->days.pts);
    free(e);
}

void hub_stats_free(hub_stats_t *s)
{
    for (int i = 0; i < s->n; i++) ent_free(s->ents[i]);
    free(s->unsaved);
    memset(s, 0, sizeof(*s));
}

static hub_stat_ent_t *find(const hub_stats_t *s, const char *id)
{
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->ents[i]->id, id)) return s->ents[i];
    return NULL;
}

const hub_stat_ent_t *hub_stats_get(const hub_stats_t *s, const char *id) { return find(s, id); }

static bool is_energy_kind(int k) { return k == HUB_STAT_METER || k == HUB_STAT_POWER || k == HUB_STAT_ESTIMATE; }

bool hub_stats_track(hub_stats_t *s, const char *id, int kind, const char *unit, double watts, bool energy)
{
    if (!id || !*id || kind <= HUB_STAT_NONE || kind > HUB_STAT_ESTIMATE) return false;
    hub_stat_ent_t *e = find(s, id);
    if (!e) {
        if (s->n >= HUB_STATS_MAX) return false;
        e = st_calloc(1, sizeof(*e));
        if (!e) return false;
        e->hours.pts = st_calloc(HUB_STATS_HOURS, sizeof(hub_stat_pt_t));
        e->days.pts = st_calloc(HUB_STATS_DAYS, sizeof(hub_stat_pt_t));
        if (!e->hours.pts || !e->days.pts) {
            ent_free(e);
            return false;
        }
        e->hours.cap = HUB_STATS_HOURS;
        e->days.cap = HUB_STATS_DAYS;
        snprintf(e->id, sizeof(e->id), "%s", id);
        e->mn = e->d_mn = NAN;
        e->mx = e->d_mx = NAN;
        s->ents[s->n++] = e;
    }
    if (e->kind != kind) e->valid = false; /* a new meaning: start afresh */
    e->kind = (uint8_t)kind;
    e->energy = energy && is_energy_kind(kind);
    snprintf(e->unit, sizeof(e->unit), "%s", unit ? unit : "");
    e->watts = watts;
    return true;
}

void hub_stats_untrack(hub_stats_t *s, const char *id)
{
    for (int i = 0; i < s->n; i++) {
        if (strcmp(s->ents[i]->id, id)) continue;
        ent_free(s->ents[i]);
        s->ents[i] = s->ents[--s->n];
        return;
    }
}

static void ring_put(hub_stat_ring_t *r, const hub_stat_pt_t *p)
{
    /* loaded lines may repeat one already kept (a period saved twice): replace it */
    if (r->count) {
        int last = (r->head + r->cap - 1) % r->cap;
        if (r->pts[last].t == p->t) {
            r->pts[last] = *p;
            return;
        }
        if (r->pts[last].t > p->t) return; /* older than what we have: out of order, skip */
    }
    r->pts[r->head] = *p;
    r->head = (r->head + 1) % r->cap;
    if (r->count < r->cap) r->count++;
}

static const hub_stat_pt_t *ring_at(const hub_stat_ring_t *r, int i) /* 0 = oldest */
{
    return &r->pts[(r->head + r->cap - r->count + i) % r->cap];
}

static void note_minmax(hub_stat_ent_t *e, double v)
{
    if (isnan(e->mn) || v < e->mn) e->mn = (float)v;
    if (isnan(e->mx) || v > e->mx) e->mx = (float)v;
}

/* the value held from last_t to `to` into this hour's sums (and its min / max: a value counts
 * once it has been held) */
static void accumulate(hub_stat_ent_t *e, int64_t to)
{
    if (!e->valid || to <= e->last_t) {
        if (to > e->last_t) e->last_t = to;
        return;
    }
    double dt = (double)(to - e->last_t);
    if (e->kind != HUB_STAT_METER) {
        e->wsum += e->v * dt;
        e->secs += dt;
        note_minmax(e, e->v);
        if (e->kind == HUB_STAT_POWER || e->kind == HUB_STAT_ESTIMATE) e->kwh += e->v * dt / 3.6e6;
    }
    e->last_t = to;
}


static void add_line(hub_stats_t *s, char kind, const hub_stat_ent_t *e, const hub_stat_pt_t *p)
{
    char line[192];
    int n = snprintf(line, sizeof(line), "%c\t%lu\t%s\t%c\t%s\t%.6g\t%.6g\t%.6g\t%.6g\n", kind, (unsigned long)p->t, e->id,
                     KIND_CH[e->kind], e->unit, (double)p->mean, (double)p->min, (double)p->max, (double)p->kwh);
    if (n <= 0 || n >= (int)sizeof(line)) return;
    if (s->unsaved_len + (size_t)n > s->unsaved_cap) {
        size_t cap = s->unsaved_cap ? s->unsaved_cap * 2 : 4096;
        while (cap < s->unsaved_len + (size_t)n) cap *= 2;
        if (cap > 256 * 1024) return; /* nobody saving them: don't grow without end */
        char *b = st_realloc(s->unsaved, cap);
        if (!b) return;
        s->unsaved = b;
        s->unsaved_cap = cap;
    }
    memcpy(s->unsaved + s->unsaved_len, line, (size_t)n);
    s->unsaved_len += (size_t)n;
}

static int64_t local_day(int64_t t, int32_t off) /* start of t's local day, unix */
{
    int64_t l = t + off;
    int64_t d = l >= 0 ? l / 86400 : (l - 86399) / 86400;
    return d * 86400 - off;
}

static void close_day(hub_stats_t *s, hub_stat_ent_t *e)
{
    if (!e->day) return;
    bool any = e->d_secs > 0 || !isnan(e->d_mn) || e->d_kwh > 0;
    if (any) {
        hub_stat_pt_t p = {.t = (uint32_t)e->day, .mean = e->d_secs > 0 ? (float)(e->d_wsum / e->d_secs) : NAN,
                           .min = e->d_mn, .max = e->d_mx, .kwh = is_energy_kind(e->kind) ? (float)e->d_kwh : NAN};
        if (e->kind == HUB_STAT_METER) p.mean = e->valid ? (float)e->v : NAN;
        ring_put(&e->days, &p);
        add_line(s, 'd', e, &p);
    }
    e->d_wsum = e->d_secs = e->d_kwh = 0;
    e->d_mn = e->d_mx = NAN;
}

/* close the hour that started at e->hour */
static void close_hour(hub_stats_t *s, hub_stat_ent_t *e)
{
    int64_t end = e->hour + 3600;
    accumulate(e, end);
    bool any = e->secs > 0 || e->kwh > 0 || !isnan(e->mn);
    if (any) {
        hub_stat_pt_t p = {.t = (uint32_t)e->hour, .mean = e->secs > 0 ? (float)(e->wsum / e->secs) : NAN,
                           .min = e->mn, .max = e->mx, .kwh = is_energy_kind(e->kind) ? (float)e->kwh : NAN};
        if (e->kind == HUB_STAT_METER) p.mean = e->valid ? (float)e->v : NAN;
        ring_put(&e->hours, &p);
        add_line(s, 'h', e, &p);
        /* into the local day */
        int64_t d = local_day(e->hour, s->utc_offset);
        if (e->day && d != e->day) close_day(s, e);
        e->day = d;
        e->d_wsum += e->wsum;
        e->d_secs += e->secs;
        e->d_kwh += e->kwh;
        if (!isnan(p.min) && (isnan(e->d_mn) || p.min < e->d_mn)) e->d_mn = p.min;
        if (!isnan(p.max) && (isnan(e->d_mx) || p.max > e->d_mx)) e->d_mx = p.max;
    }
    if (e->day && local_day(end, s->utc_offset) != e->day) { /* that was the day's last hour */
        close_day(s, e);
        e->day = 0;
    }
    e->wsum = e->secs = e->kwh = 0;
    e->mn = e->mx = NAN;
    e->hour = end;
}

static void advance(hub_stats_t *s, hub_stat_ent_t *e, int64_t now)
{
    if (!e->hour) e->hour = now - now % 3600;
    if (now - e->hour > 3 * 86400) { /* long offline: don't walk every empty hour */
        close_hour(s, e);
        e->valid = false;
        e->hour = now - now % 3600;
        e->last_t = now;
    }
    while (now >= e->hour + 3600) close_hour(s, e);
    /* a local day with no hours since (the hub was off over midnight) */
    if (e->day && local_day(now, s->utc_offset) != e->day && e->hour >= e->day + 86400) {
        close_day(s, e);
        e->day = 0;
    }
}

static bool parse_num(const char *st, double *v)
{
    if (!st || !*st) return false;
    char *end;
    *v = strtod(st, &end);
    return *end == 0 && isfinite(*v);
}

static double meter_kwh(const hub_stat_ent_t *e, double v)
{
    return !strcmp(e->unit, "Wh") ? v / 1000 : !strcmp(e->unit, "MWh") ? v * 1000 : v;
}

void hub_stats_state(hub_stats_t *s, const char *id, const char *st, int brightness, int64_t t)
{
    hub_stat_ent_t *e = find(s, id);
    if (!e || t <= 0) return;
    advance(s, e, t);
    accumulate(e, t);
    double v;
    if (e->kind == HUB_STAT_ESTIMATE) {
        if (!strcmp(st, "on")) {
            double f = brightness >= 0 ? brightness / 255.0 : 1.0;
            v = e->watts * f;
        } else if (!strcmp(st, "off") || !strcmp(st, "closed") || !strcmp(st, "idle")) {
            v = 0;
        } else {
            e->valid = false; /* unavailable / unknown: not counted */
            return;
        }
    } else if (!parse_num(st, &v)) {
        e->valid = false;
        return;
    } else if (e->kind == HUB_STAT_METER) {
        v = meter_kwh(e, v);
        if (e->valid) {
            double d = v - e->v;
            if (d < 0) d = v; /* the meter was reset */
            if (d < 1000) e->kwh += d; /* a jump of a megawatt-hour is a bad reading */
        }
    } else if (e->kind == HUB_STAT_POWER && !strcmp(e->unit, "kW")) {
        v *= 1000;
    }
    e->v = v;
    e->valid = true;
    e->last_t = t;
    if (e->kind == HUB_STAT_METER) note_minmax(e, v); /* readings, not held values */
}

void hub_stats_tick(hub_stats_t *s, int64_t now, int32_t off)
{
    if (now <= 0) return;
    s->utc_offset = off;
    for (int i = 0; i < s->n; i++) advance(s, s->ents[i], now);
}

size_t hub_stats_take_unsaved(hub_stats_t *s, char *buf, size_t len)
{
    if (!s->unsaved_len || !len) return 0;
    size_t n = 0;
    while (n < s->unsaved_len) { /* whole lines that fit */
        const char *nl = memchr(s->unsaved + n, '\n', s->unsaved_len - n);
        if (!nl) break;
        size_t end = (size_t)(nl - s->unsaved) + 1;
        if (end > len) break;
        n = end;
    }
    if (!n) return 0;
    memcpy(buf, s->unsaved, n);
    memmove(s->unsaved, s->unsaved + n, s->unsaved_len - n);
    s->unsaved_len -= n;
    return n;
}

static float fnum(const char *f)
{
    char *end;
    double v = strtod(f, &end);
    return end != f ? (float)v : NAN;
}

bool hub_stats_load_line(hub_stats_t *s, const char *line)
{
    char buf[192];
    snprintf(buf, sizeof(buf), "%s", line);
    char *f[9];
    int n = 0;
    for (char *p = buf, *tok; n < 9 && (tok = strsep(&p, "\t\n"));) f[n++] = tok;
    if (n < 9 || (strcmp(f[0], "h") && strcmp(f[0], "d")) || !*f[2] || strlen(f[3]) != 1) return false;
    int kind = kind_of(f[3][0]);
    char *end;
    unsigned long t = strtoul(f[1], &end, 10);
    if (!kind || *end || !t) return false;
    hub_stat_ent_t *e = find(s, f[2]);
    if (!e) {
        if (!hub_stats_track(s, f[2], kind, f[4], 0, is_energy_kind(kind))) return false;
        e = find(s, f[2]);
    }
    hub_stat_pt_t p = {.t = (uint32_t)t, .mean = fnum(f[5]), .min = fnum(f[6]), .max = fnum(f[7]), .kwh = fnum(f[8])};
    ring_put(f[0][0] == 'h' ? &e->hours : &e->days, &p);
    return true;
}

static cJSON *num_or_null(float v) { return isnan(v) ? cJSON_CreateNull() : cJSON_CreateNumber(round(v * 1000) / 1000); }

static cJSON *pt_json(const hub_stat_pt_t *p)
{
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, cJSON_CreateNumber(p->t));
    cJSON_AddItemToArray(a, num_or_null(p->mean));
    cJSON_AddItemToArray(a, num_or_null(p->min));
    cJSON_AddItemToArray(a, num_or_null(p->max));
    cJSON_AddItemToArray(a, num_or_null(p->kwh));
    return a;
}

/* the hour / day in progress, as a point (with what has accumulated up to now) */
static bool current(const hub_stat_ent_t *e, bool days, int64_t now, int32_t off, hub_stat_pt_t *p)
{
    hub_stat_ent_t c = *e; /* a copy: accumulate to now without changing the real one */
    if (!c.hour) return false;
    accumulate(&c, now);
    double wsum = c.wsum, secs = c.secs, kwh = c.kwh;
    float mn = c.mn, mx = c.mx;
    uint32_t t = (uint32_t)c.hour;
    if (days) {
        if (!c.day) c.day = local_day(c.hour, off); /* no finished hour today yet */
        wsum += c.d_wsum;
        secs += c.d_secs;
        kwh += c.d_kwh;
        if (!isnan(c.d_mn) && (isnan(mn) || c.d_mn < mn)) mn = c.d_mn;
        if (!isnan(c.d_mx) && (isnan(mx) || c.d_mx > mx)) mx = c.d_mx;
        t = (uint32_t)c.day;
    }
    if (secs <= 0 && kwh <= 0 && isnan(mn)) return false;
    *p = (hub_stat_pt_t){.t = t, .mean = secs > 0 ? (float)(wsum / secs) : NAN, .min = mn, .max = mx,
                         .kwh = is_energy_kind(e->kind) ? (float)kwh : NAN};
    if (e->kind == HUB_STAT_METER) p->mean = e->valid ? (float)e->v : NAN;
    return true;
}

static const char *kind_name(int k)
{
    return k == HUB_STAT_METER ? "meter" : k == HUB_STAT_POWER ? "power" : k == HUB_STAT_ESTIMATE ? "estimate" : "mean";
}

cJSON *hub_stats_series_json(const hub_stats_t *s, const char *id, bool days, int64_t since, int64_t now)
{
    const hub_stat_ent_t *e = find(s, id);
    if (!e) return NULL;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "entity_id", e->id);
    cJSON_AddStringToObject(o, "kind", kind_name(e->kind));
    cJSON_AddStringToObject(o, "unit", e->kind == HUB_STAT_ESTIMATE || e->kind == HUB_STAT_POWER ? "W" : e->unit);
    cJSON_AddStringToObject(o, "period", days ? "day" : "hour");
    cJSON *a = cJSON_AddArrayToObject(o, "points");
    const hub_stat_ring_t *r = days ? &e->days : &e->hours;
    hub_stat_pt_t cur;
    bool has_cur = current(e, days, now, s->utc_offset, &cur);
    for (int i = 0; i < r->count; i++) {
        const hub_stat_pt_t *p = ring_at(r, i);
        if ((int64_t)p->t < since || (has_cur && p->t >= cur.t)) continue;
        cJSON_AddItemToArray(a, pt_json(p));
    }
    if (has_cur && (int64_t)cur.t >= since - (days ? 86400 : 3600)) cJSON_AddItemToArray(a, pt_json(&cur));
    return o;
}

cJSON *hub_stats_energy_json(const hub_stats_t *s, int64_t since, int64_t now)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *src = cJSON_AddArrayToObject(o, "sources");
    int64_t today = local_day(now, s->utc_offset), yesterday = local_day(today - 3600, s->utc_offset);
    int64_t from = local_day(since, s->utc_offset);
    int ndays = (int)((today - from) / 86400) + 2; /* DST makes a day 23 or 25 h: round up */
    if (ndays < 1) ndays = 1;
    if (ndays > HUB_STATS_DAYS + 1) ndays = HUB_STATS_DAYS + 1;
    double *tot = st_calloc((size_t)ndays, sizeof(double));
    int64_t *tt = st_calloc((size_t)ndays, sizeof(int64_t));
    if (!tot || !tt) {
        free(tot);
        free(tt);
        return o;
    }
    int used = 0;
    for (int i = 0; i < s->n; i++) {
        const hub_stat_ent_t *e = s->ents[i];
        if (!e->energy) continue;
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "entity_id", e->id);
        cJSON_AddStringToObject(x, "kind", kind_name(e->kind));
        if (e->kind != HUB_STAT_METER && e->valid) cJSON_AddNumberToObject(x, "now_w", round(e->v * 10) / 10);
        double t_today = 0, t_yday = 0;
        cJSON *days = cJSON_AddArrayToObject(x, "days");
        hub_stat_pt_t cur;
        bool has_cur = current(e, true, now, s->utc_offset, &cur);
        for (int k = 0; k <= e->days.count; k++) {
            const hub_stat_pt_t *p = k < e->days.count ? ring_at(&e->days, k) : has_cur ? &cur : NULL;
            if (!p || isnan(p->kwh) || (int64_t)p->t < from) continue;
            if (k < e->days.count && has_cur && p->t >= cur.t) continue;
            if ((int64_t)p->t == today) t_today += p->kwh;
            if ((int64_t)p->t == yesterday) t_yday += p->kwh;
            cJSON *d = cJSON_CreateArray();
            cJSON_AddItemToArray(d, cJSON_CreateNumber(p->t));
            cJSON_AddItemToArray(d, cJSON_CreateNumber(round(p->kwh * 1000) / 1000));
            cJSON_AddItemToArray(days, d);
            /* into the totals by day */
            int j = 0;
            while (j < used && tt[j] != (int64_t)p->t) j++;
            if (j == used && used < ndays) tt[used++] = p->t;
            if (j < ndays) tot[j] += p->kwh;
        }
        cJSON_AddNumberToObject(x, "today", round(t_today * 1000) / 1000);
        cJSON_AddNumberToObject(x, "yesterday", round(t_yday * 1000) / 1000);
        cJSON_AddItemToArray(src, x);
    }
    /* totals, oldest first */
    for (int a = 0; a < used; a++)
        for (int b = a + 1; b < used; b++)
            if (tt[b] < tt[a]) {
                int64_t t0 = tt[a];
                tt[a] = tt[b];
                tt[b] = t0;
                double v0 = tot[a];
                tot[a] = tot[b];
                tot[b] = v0;
            }
    cJSON *days = cJSON_AddArrayToObject(o, "days");
    for (int j = 0; j < used; j++) {
        cJSON *d = cJSON_CreateArray();
        cJSON_AddItemToArray(d, cJSON_CreateNumber((double)tt[j]));
        cJSON_AddItemToArray(d, cJSON_CreateNumber(round(tot[j] * 1000) / 1000));
        cJSON_AddItemToArray(days, d);
    }
    free(tot);
    free(tt);
    return o;
}
