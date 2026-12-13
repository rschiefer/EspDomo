#include "hub_notify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

void hub_notify_init(hub_notify_t *n)
{
    memset(n, 0, sizeof(*n));
    n->next_id = 1;
}

static void put(hub_note_t *x, uint32_t id, int64_t t, bool read, const char *title, const char *message)
{
    x->id = id;
    x->t = t;
    x->read = read;
    snprintf(x->title, sizeof(x->title), "%s", title && *title ? title : "EspDomo");
    snprintf(x->message, sizeof(x->message), "%s", message ? message : "");
}

const hub_note_t *hub_notify_add(hub_notify_t *n, const char *title, const char *message, int64_t t)
{
    if (n->count == HUB_NOTIFY_MAX) {
        memmove(&n->n[0], &n->n[1], sizeof(n->n[0]) * (HUB_NOTIFY_MAX - 1));
        n->count--;
    }
    hub_note_t *x = &n->n[n->count++];
    put(x, n->next_id++, t, false, title, message);
    n->seq++;
    return x;
}

bool hub_notify_dismiss(hub_notify_t *n, uint32_t id)
{
    for (int i = 0; i < n->count; i++) {
        if (n->n[i].id != id) continue;
        memmove(&n->n[i], &n->n[i + 1], sizeof(n->n[0]) * (size_t)(n->count - i - 1));
        n->count--;
        n->seq++;
        return true;
    }
    return false;
}

void hub_notify_clear(hub_notify_t *n)
{
    if (!n->count) return;
    n->count = 0;
    n->seq++;
}

void hub_notify_mark_read(hub_notify_t *n)
{
    bool ch = false;
    for (int i = 0; i < n->count; i++) {
        if (!n->n[i].read) n->n[i].read = ch = true;
    }
    if (ch) n->seq++;
}

int hub_notify_unread(const hub_notify_t *n)
{
    int k = 0;
    for (int i = 0; i < n->count; i++) k += !n->n[i].read;
    return k;
}

static cJSON *note_json(const hub_note_t *x)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", x->id);
    cJSON_AddNumberToObject(o, "t", (double)x->t);
    cJSON_AddStringToObject(o, "title", x->title);
    cJSON_AddStringToObject(o, "message", x->message);
    cJSON_AddBoolToObject(o, "read", x->read);
    return o;
}

cJSON *hub_notify_json(const hub_notify_t *n)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "seq", n->seq);
    cJSON_AddNumberToObject(o, "unread", hub_notify_unread(n));
    cJSON *a = cJSON_AddArrayToObject(o, "notifications");
    for (int i = n->count - 1; i >= 0; i--) cJSON_AddItemToArray(a, note_json(&n->n[i]));
    return o;
}

char *hub_notify_export(const hub_notify_t *n)
{
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < n->count; i++) cJSON_AddItemToArray(a, note_json(&n->n[i]));
    char *s = cJSON_PrintUnformatted(a);
    cJSON_Delete(a);
    return s;
}

bool hub_notify_load(hub_notify_t *n, const char *json)
{
    cJSON *a = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsArray(a)) {
        cJSON_Delete(a);
        return false;
    }
    hub_notify_init(n);
    const cJSON *x;
    cJSON_ArrayForEach(x, a)
    {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(x, "id"), *t = cJSON_GetObjectItemCaseSensitive(x, "t");
        const cJSON *ti = cJSON_GetObjectItemCaseSensitive(x, "title"), *m = cJSON_GetObjectItemCaseSensitive(x, "message");
        if (!cJSON_IsNumber(id) || id->valuedouble < 1 || !cJSON_IsString(m) || n->count == HUB_NOTIFY_MAX) continue;
        hub_note_t *e = &n->n[n->count++];
        put(e, (uint32_t)id->valuedouble, cJSON_IsNumber(t) ? (int64_t)t->valuedouble : 0,
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(x, "read")), cJSON_IsString(ti) ? ti->valuestring : NULL,
            m->valuestring);
        if (e->id >= n->next_id) n->next_id = e->id + 1;
    }
    cJSON_Delete(a);
    return true;
}

void hub_notify_fill(char *out, size_t len, const char *tmpl, const char *automation, const char *entity,
                     const char *state, const char *time)
{
    static const char *const keys[] = {"automation", "entity", "state", "time"};
    const char *vals[] = {automation, entity, state, time};
    size_t o = 0;
    if (!len) return;
    for (const char *p = tmpl ? tmpl : ""; *p && o + 1 < len;) {
        bool done = false;
        if (p[0] == '{' && p[1] == '{') {
            for (size_t k = 0; k < 4 && !done; k++) {
                size_t kl = strlen(keys[k]);
                const char *q = p + 2;
                while (*q == ' ') q++;
                if (strncmp(q, keys[k], kl)) continue;
                q += kl;
                while (*q == ' ') q++;
                if (q[0] != '}' || q[1] != '}') continue;
                for (const char *v = vals[k] ? vals[k] : ""; *v && o + 1 < len; v++) out[o++] = *v;
                p = q + 2;
                done = true;
            }
        }
        if (!done) out[o++] = *p++;
    }
    out[o] = 0;
}
