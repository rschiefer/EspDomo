/*
 * Automation rules: value triggers -> set_value actions. Runs in the controller thread,
 * driven by value_update() (rules_on_value) and zw_ctrl_poll() (delayed "for" triggers).
 */
#include <stdio.h>
#include <stddef.h>
#include <string.h>

#include "zw_internal.h"

static const char *const OPS[] = {"changes", "eq", "ne", "gt", "lt", "ge", "le", "time"};
#define N_OPS 8

const char *zw_rule_op_str(zw_rule_op_t op) { return (unsigned)op < N_OPS ? OPS[op] : "?"; }

int zw_rule_op_parse(const char *s)
{
    if (!s) return -1;
    for (int i = 0; i < N_OPS; i++) {
        if (!strcmp(s, OPS[i])) return i;
    }
    return -1;
}

static int find(const zw_ctrl_t *c, uint8_t id)
{
    for (int i = 0; i < c->rule_count; i++) {
        if (c->rules[i].id == id) return i;
    }
    return -1;
}

const zw_rule_t *zw_rule_get(const zw_ctrl_t *c, uint8_t id, const zw_rule_state_t **state)
{
    int i = find(c, id);
    if (i < 0) return NULL;
    if (state) *state = &c->rule_state[i];
    return &c->rules[i];
}

/* stored rules only grow at the end: older versions must keep their offsets */
_Static_assert(offsetof(zw_rule_t, win_to) == 64 && offsetof(zw_rule_t, extra_count) == 68 &&
                   offsetof(zw_rule_t, t_has_prop2) == 108,
               "zw_rule_t layout");

static bool valid(const zw_rule_t *r)
{
    if (!r->a_node || r->for_s > 7 * 86400) return false;
    if (r->extra_count > ZW_RULE_EXTRA) return false;
    for (int i = 0; i < r->extra_count; i++) {
        if (!r->extra[i].node || !r->extra[i].cc) return false;
    }
    if (r->window && (r->win_from >= 1440 || r->win_to >= 1440 || r->win_from == r->win_to)) return false;
    if (r->t_op == ZW_OP_TIME) return r->t_node == 0 && r->t_milli >= 0 && r->t_milli < 1440 && (r->t_prop & 0x7F);
    return r->t_node && r->t_op <= ZW_OP_LE;
}

static void rule_seed(zw_ctrl_t *c, int i);

void zw_rules_load(zw_ctrl_t *c, const zw_rule_t *rules, uint8_t count)
{
    c->rule_count = 0;
    memset(c->rule_state, 0, sizeof(c->rule_state));
    for (int i = 0; i < count && c->rule_count < ZW_MAX_RULES; i++) {
        if (!rules[i].id || !valid(&rules[i]) || find(c, rules[i].id) >= 0) continue;
        c->rules[c->rule_count] = rules[i];
        c->rules[c->rule_count].name[sizeof(rules[i].name) - 1] = 0;
        rule_seed(c, c->rule_count);
        c->rule_count++;
    }
}

static void save(zw_ctrl_t *c)
{
    if (c->hooks.save_rules) c->hooks.save_rules(c->hooks.ctx, c->info.home_id, c->rules, c->rule_count);
}

uint8_t zw_rule_put(zw_ctrl_t *c, const zw_rule_t *rule)
{
    if (!valid(rule)) return 0;
    int i = rule->id ? find(c, rule->id) : -1;
    zw_rule_state_t keep = {0};
    if (i >= 0) keep = c->rule_state[i];
    if (i < 0) {
        if (c->rule_count >= ZW_MAX_RULES) return 0;
        uint8_t id = rule->id;
        if (!id) {
            for (id = 1; find(c, id) >= 0; id++) {
            }
        }
        i = c->rule_count++;
        c->rules[i] = *rule;
        c->rules[i].id = id;
    } else {
        c->rules[i] = *rule;
    }
    c->rules[i].name[sizeof(c->rules[i].name) - 1] = 0;
    /* an edit, enable or rename keeps the counters but restarts the trigger from the current value */
    memset(&c->rule_state[i], 0, sizeof(c->rule_state[i]));
    c->rule_state[i].fired = keep.fired;
    c->rule_state[i].last_fired_s = keep.last_fired_s;
    rule_seed(c, i);
    save(c);
    return c->rules[i].id;
}

int zw_rules_replace(zw_ctrl_t *c, const zw_rule_t *rules, int count)
{
    c->rule_count = 0;
    memset(c->rule_state, 0, sizeof(c->rule_state));
    for (int i = 0; i < count && c->rule_count < ZW_MAX_RULES; i++) {
        if (!valid(&rules[i])) continue;
        zw_rule_t r = rules[i];
        if (!r.id || find(c, r.id) >= 0) {
            for (r.id = 1; find(c, r.id) >= 0; r.id++) {
            }
        }
        r.name[sizeof(r.name) - 1] = 0;
        c->rules[c->rule_count] = r;
        rule_seed(c, c->rule_count);
        c->rule_count++;
    }
    save(c);
    return c->rule_count;
}

zw_status_t zw_rule_delete(zw_ctrl_t *c, uint8_t id)
{
    int i = find(c, id);
    if (i < 0) return ZW_ERR_INVALID;
    int rest = c->rule_count - i - 1;
    memmove(&c->rules[i], &c->rules[i + 1], sizeof(c->rules[0]) * (size_t)rest);
    memmove(&c->rule_state[i], &c->rule_state[i + 1], sizeof(c->rule_state[0]) * (size_t)rest);
    c->rule_count--;
    save(c);
    return ZW_OK;
}

static bool in_window(const zw_ctrl_t *c, const zw_rule_t *r)
{
    if (!r->window || c->clock_key < 0) return true;
    int m = (int)(c->clock_key % 1440);
    return r->win_from < r->win_to ? m >= r->win_from && m < r->win_to : m >= r->win_from || m < r->win_to;
}

static zw_status_t fire_now(zw_ctrl_t *c, int i)
{
    const zw_rule_t *r = &c->rules[i];
    zw_rule_state_t *s = &c->rule_state[i];
    s->fired++;
    s->last_fired_s = zw_ctrl_uptime_s(c);
    zw_status_t st = ZW_OK;
    for (int k = 0; k <= r->extra_count && k <= ZW_RULE_EXTRA; k++) {
        zw_rule_action_t a = {.node = r->a_node, .ep = r->a_ep, .cc = r->a_cc, .prop = r->a_prop,
                              .size = r->a_size, .value = r->a_value};
        if (k) a = r->extra[k - 1];
        zw_status_t s1 = zw_ctrl_set_value(c, a.node, a.ep, a.cc, a.prop, a.value, a.size);
        ctrl_log(c, a.node, "rule %u%s%s: set node %u %s = %ld%s", r->id, r->name[0] ? " " : "", r->name,
                 a.node, zw_cc_name(a.cc), (long)a.value, s1 == ZW_OK ? "" : " (failed)");
        if (s1 != ZW_OK && st == ZW_OK) st = s1;
    }
    return st;
}

/* triggered (not "Run"): honours the time window */
static zw_status_t fire(zw_ctrl_t *c, int i)
{
    const zw_rule_t *r = &c->rules[i];
    if (!in_window(c, r)) {
        ctrl_log(c, r->a_node, "rule %u%s%s: outside %02u:%02u-%02u:%02u, skipped", r->id, r->name[0] ? " " : "",
                 r->name, r->win_from / 60, r->win_from % 60, r->win_to / 60, r->win_to % 60);
        return ZW_OK;
    }
    return fire_now(c, i);
}

zw_status_t zw_rule_run(zw_ctrl_t *c, uint8_t id)
{
    int i = find(c, id);
    return i < 0 ? ZW_ERR_INVALID : fire_now(c, i);
}

static int64_t to_milli(const zw_value_t *v)
{
    int64_t m = (int64_t)v->value * 1000;
    for (int p = 0; p < v->precision && p < 9; p++) m /= 10;
    return m;
}

static bool holds(const zw_rule_t *r, int64_t m)
{
    switch (r->t_op) {
    case ZW_OP_EQ: return m == r->t_milli;
    case ZW_OP_NE: return m != r->t_milli;
    case ZW_OP_GT: return m > r->t_milli;
    case ZW_OP_LT: return m < r->t_milli;
    case ZW_OP_GE: return m >= r->t_milli;
    case ZW_OP_LE: return m <= r->t_milli;
    default: return true; /* CHANGES */
    }
}

/* A value trigger fires on the condition becoming true. When a rule is created, edited,
 * enabled or loaded, its edge state starts from the value as it is now: a condition that
 * already holds (temperature already above 20) is not a new edge. */
static void rule_seed(zw_ctrl_t *c, int i)
{
    const zw_rule_t *r = &c->rules[i];
    if (r->t_op == ZW_OP_TIME) return;
    const zw_node_t *n = zw_ctrl_node(c, r->t_node);
    const zw_value_t *v = n ? zw_node_value(n, r->t_ep, r->t_cc, r->t_prop, r->t_has_prop2 ? r->t_prop2 : 0) : NULL;
    if (v) c->rule_state[i].last = holds(r, to_milli(v));
}

void rules_on_value(zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *v, bool seed)
{
    for (int i = 0; i < c->rule_count; i++) {
        const zw_rule_t *r = &c->rules[i];
        zw_rule_state_t *s = &c->rule_state[i];
        if (!r->enabled || r->t_op == ZW_OP_TIME || r->t_node != n->info.id || r->t_ep != v->endpoint || r->t_cc != v->cc ||
            r->t_prop != v->prop || (r->t_has_prop2 && r->t_prop2 != v->prop2)) {
            continue;
        }
        bool cond = holds(r, to_milli(v));
        bool edge = r->t_op == ZW_OP_CHANGES || v->cc == CC_CENTRAL_SCENE || v->cc == CC_SCENE_ACTIVATION ? cond : cond && !s->last;
        s->last = cond;
        if (seed) {
            if (!cond) s->pending = false;
        } else if (!cond) {
            s->pending = false; /* condition broke before "for" elapsed */
        } else if (edge) {
            if (r->for_s) {
                s->pending = true;
                s->due = c->now + r->for_s * 1000;
            } else {
                fire(c, i);
            }
        }
    }
}

void rules_poll(zw_ctrl_t *c)
{
    for (int i = 0; i < c->rule_count; i++) {
        zw_rule_state_t *s = &c->rule_state[i];
        if (s->pending && (int32_t)(c->now - s->due) >= 0) {
            s->pending = false;
            if (c->rules[i].enabled) fire(c, i);
        }
    }
}

uint32_t rules_next_timeout(const zw_ctrl_t *c)
{
    uint32_t t = UINT32_MAX;
    for (int i = 0; i < c->rule_count; i++) {
        const zw_rule_state_t *s = &c->rule_state[i];
        if (!s->pending) continue;
        uint32_t d = (int32_t)(s->due - c->now) <= 0 ? 0 : s->due - c->now;
        if (d < t) t = d;
    }
    return t;
}

static void run_time_rules(zw_ctrl_t *c, int32_t day, int minute)
{
    int wday = (int)((day % 7 + 7 + 4) % 7); /* 1970-01-01 was a Thursday */
    for (int i = 0; i < c->rule_count; i++) {
        const zw_rule_t *r = &c->rules[i];
        zw_rule_state_t *s = &c->rule_state[i];
        if (!r->enabled || r->t_op != ZW_OP_TIME || r->t_milli != minute || !((r->t_prop >> wday) & 1) ||
            s->time_day == day) {
            continue;
        }
        s->time_day = day;
        if (r->for_s) {
            s->pending = true; /* "for" = delay after the time */
            s->due = c->now + r->for_s * 1000;
        } else {
            fire(c, i);
        }
    }
}

#define CLOCK_CATCH_UP_MIN 90 /* forward steps up to this are replayed minute by minute */

void zw_ctrl_set_clock(zw_ctrl_t *c, int32_t local_day, int minute_of_day)
{
    if (minute_of_day < 0 || minute_of_day >= 1440 || local_day < 1 || local_day > 1000000) return;
    int32_t key = local_day * 1440 + minute_of_day;
    int32_t prev = c->clock_key;
    if (key == prev) return;
    /* the first reading only arms the clock: a reboot at 07:30 must not repeat a 07:30 rule */
    if (prev < 0) {
        c->clock_key = key;
        return;
    }
    /* Stick restarting (soft reset, USB recovery, restore): hold the clock so the minutes missed
     * meanwhile are replayed by the catch-up below once the controller is ready again. */
    if (c->state != ZW_CTRL_READY) return;
    c->clock_key = key;
    if (key > prev && key - prev <= CLOCK_CATCH_UP_MIN) {
        /* replay each skipped minute as "now", so time windows see that minute */
        for (int32_t m = prev + 1; m <= key; m++) {
            c->clock_key = m;
            run_time_rules(c, m / 1440, (int)(m % 1440));
        }
    } else {
        run_time_rules(c, local_day, minute_of_day); /* big or backward step: just this minute */
    }
}
