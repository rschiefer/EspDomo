#include "hub_history.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

bool hub_history_init(hub_history_t *h, int cap)
{
    memset(h, 0, sizeof(*h));
    h->recs = calloc((size_t)cap, sizeof(hub_hist_rec_t));
    h->ids = calloc(HUB_HIST_MAX_IDS, sizeof(*h->ids));
    h->last = calloc(HUB_HIST_MAX_IDS, sizeof(*h->last));
    h->changed = calloc(HUB_HIST_MAX_IDS, sizeof(*h->changed));
    h->real = calloc(HUB_HIST_MAX_IDS, sizeof(*h->real));
    h->real_t = calloc(HUB_HIST_MAX_IDS, sizeof(*h->real_t));
    if (!h->recs || !h->ids || !h->last || !h->changed || !h->real || !h->real_t) {
        hub_history_free(h);
        return false;
    }
    h->cap = cap;
    return true;
}

void hub_history_free(hub_history_t *h)
{
    free(h->recs);
    free(h->ids);
    free(h->last);
    free(h->changed);
    free(h->real);
    free(h->real_t);
    memset(h, 0, sizeof(*h));
}

/* index of an id, added when new; -1 = table full */
static int id_index(hub_history_t *h, const char *id, bool add)
{
    for (int i = 0; i < h->nids; i++)
        if (!strcmp(h->ids[i], id)) return i;
    if (!add || h->nids >= HUB_HIST_MAX_IDS || strlen(id) >= HUB_ID_LEN) return -1;
    snprintf(h->ids[h->nids], HUB_ID_LEN, "%s", id);
    h->last[h->nids][0] = 0;
    h->changed[h->nids] = 0;
    h->real[h->nids][0] = 0;
    h->real_t[h->nids] = 0;
    return h->nids++;
}

/* id i takes state st at t: when it changed. The first state seen isn't a change (when it got
 * it is unknown), and coming back from unavailable/unknown to the state it had before keeps the
 * time of that state (a restart or a short dropout isn't a change). */
static void took(hub_history_t *h, int i, const char *st, int64_t t)
{
    bool gap = !strcmp(st, "unavailable") || !strcmp(st, "unknown");
    if (!h->last[i][0]) h->changed[i] = 0;
    else if (!gap && !strcmp(h->real[i], st)) h->changed[i] = h->real_t[i];
    else h->changed[i] = t;
    snprintf(h->last[i], HUB_HIST_STATE_LEN, "%s", st);
    if (!gap && strcmp(h->real[i], st)) {
        snprintf(h->real[i], HUB_HIST_STATE_LEN, "%s", st);
        h->real_t[i] = h->changed[i];
    }
}

static void push(hub_history_t *h, int id, char kind, const char *state, int64_t t, bool unsaved)
{
    if (!h->cap) return;
    hub_hist_rec_t *r = &h->recs[h->head];
    r->t = t;
    r->id = (uint16_t)id;
    r->kind = (uint8_t)kind;
    snprintf(r->state, sizeof(r->state), "%s", state);
    h->head = (h->head + 1) % h->cap;
    if (h->count < h->cap) h->count++;
    if (unsaved && h->unsaved < h->cap) h->unsaved++;
}

void hub_history_state(hub_history_t *h, const char *entity_id, const char *state, int64_t t)
{
    if (!entity_id || !state) return;
    int i = id_index(h, entity_id, true);
    if (i < 0) return;
    char st[HUB_HIST_STATE_LEN];
    snprintf(st, sizeof(st), "%s", state);
    if (!strcmp(h->last[i], st)) return;
    took(h, i, st, t);
    push(h, i, 's', st, t, true);
}

static int find_id(const hub_history_t *h, const char *id)
{
    for (int i = 0; i < h->nids; i++)
        if (!strcmp(h->ids[i], id)) return i;
    return -1;
}

int64_t hub_history_last_changed(const hub_history_t *h, const char *entity_id)
{
    int i = h && h->changed && entity_id ? find_id(h, entity_id) : -1;
    return i < 0 ? 0 : h->changed[i];
}

void hub_history_event(hub_history_t *h, const char *entity_id, const char *event_type, int64_t t)
{
    if (!entity_id || !event_type) return;
    int i = id_index(h, entity_id, true);
    if (i >= 0) push(h, i, 'e', event_type, t, true);
}

/* the k-th oldest record */
static const hub_hist_rec_t *at(const hub_history_t *h, int k)
{
    return &h->recs[(h->head - h->count + k + h->cap) % h->cap];
}

cJSON *hub_history_entity_json(const hub_history_t *h, const char *entity_id, int64_t since, int limit)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "entity_id", entity_id);
    int id = id_index((hub_history_t *)h, entity_id, false);
    const char *before = NULL;
    int first = h->count, n = 0;
    if (id >= 0) {
        /* newest first to find where the last `limit` changes since `since` start */
        for (int k = h->count - 1; k >= 0; k--) {
            const hub_hist_rec_t *r = at(h, k);
            if (r->id != id) continue;
            if (r->t && r->t < since) {
                if (r->kind == 's') {
                    before = r->state;
                    break;
                }
                continue;
            }
            if (n < limit) first = k, n++;
            else if (r->kind == 's') {
                before = r->state;
                break;
            }
        }
    }
    if (before) cJSON_AddStringToObject(o, "before", before);
    else cJSON_AddNullToObject(o, "before");
    cJSON *arr = cJSON_AddArrayToObject(o, "changes");
    for (int k = first; id >= 0 && k < h->count; k++) {
        const hub_hist_rec_t *r = at(h, k);
        if (r->id != id || (r->t && r->t < since)) continue;
        cJSON *x = cJSON_CreateArray();
        cJSON_AddItemToArray(x, cJSON_CreateNumber((double)r->t));
        cJSON_AddItemToArray(x, cJSON_CreateString(r->state));
        if (r->kind == 'e') cJSON_AddItemToArray(x, cJSON_CreateString("event"));
        cJSON_AddItemToArray(arr, x);
    }
    return o;
}

cJSON *hub_history_logbook_json(const hub_history_t *h, int64_t before, int limit)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(o, "entries");
    int n = 0;
    for (int k = h->count - 1; k >= 0 && n < limit; k--) {
        const hub_hist_rec_t *r = at(h, k);
        if (before && r->t && r->t >= before) continue;
        cJSON *x = cJSON_CreateArray();
        cJSON_AddItemToArray(x, cJSON_CreateNumber((double)r->t));
        cJSON_AddItemToArray(x, cJSON_CreateString(h->ids[r->id]));
        cJSON_AddItemToArray(x, cJSON_CreateString(r->state));
        cJSON_AddItemToArray(x, cJSON_CreateString(r->kind == 'e' ? "e" : "s"));
        cJSON_AddItemToArray(arr, x);
        n++;
    }
    return o;
}

size_t hub_history_take_unsaved(hub_history_t *h, char *buf, size_t len)
{
    size_t used = 0;
    while (h->unsaved > 0) {
        const hub_hist_rec_t *r = at(h, h->count - h->unsaved);
        char line[HUB_ID_LEN + HUB_HIST_STATE_LEN + 40];
        int n = snprintf(line, sizeof(line), "%" PRId64 "\t%c\t%s\t%s\n", r->t, r->kind, h->ids[r->id], r->state);
        if (n <= 0 || (size_t)n >= sizeof(line) || used + (size_t)n >= len) break;
        memcpy(buf + used, line, (size_t)n);
        used += (size_t)n;
        h->unsaved--;
    }
    if (len) buf[used < len ? used : len - 1] = 0;
    return used;
}

bool hub_history_load_line(hub_history_t *h, const char *line)
{
    char *end;
    long long t = strtoll(line, &end, 10);
    if (end == line || *end != '\t' || t < 0) return false;
    char kind = end[1];
    if ((kind != 's' && kind != 'e') || end[2] != '\t') return false;
    const char *id = end + 3, *tab = strchr(id, '\t');
    if (!tab || tab == id || (size_t)(tab - id) >= HUB_ID_LEN) return false;
    char idb[HUB_ID_LEN], st[HUB_HIST_STATE_LEN];
    memcpy(idb, id, (size_t)(tab - id));
    idb[tab - id] = 0;
    size_t sl = strcspn(tab + 1, "\r\n");
    if (sl >= sizeof(st)) sl = sizeof(st) - 1;
    memcpy(st, tab + 1, sl);
    st[sl] = 0;
    int i = id_index(h, idb, true);
    if (i < 0) return false;
    if (kind == 's') took(h, i, st, t);
    push(h, i, kind, st, t, false);
    return true;
}

void hub_history_stamp(hub_history_t *h, int64_t t)
{
    for (int k = h->count - h->unsaved; k < h->count; k++) {
        hub_hist_rec_t *r = &h->recs[(h->head - h->count + k + h->cap) % h->cap];
        if (!r->t) r->t = t;
    }
}
