#include "presence_model.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static void copy(char *dst, size_t len, const char *src)
{
    snprintf(dst, len, "%s", src ? src : "");
}

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

void pres_list_init(pres_list_t *l)
{
    memset(l, 0, sizeof(*l));
    l->next_n = 1;
}

bool pres_parse_mac(const char *s, uint8_t mac[6])
{
    if (!s || strlen(s) != 17) return false;
    for (int i = 0; i < 6; i++) {
        const char *p = s + 3 * i;
        if (!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1])) return false;
        if (i < 5 && p[2] != ':' && p[2] != '-') return false;
        char h[3] = {p[0], p[1], 0};
        mac[i] = (uint8_t)strtoul(h, NULL, 16);
    }
    return true;
}

static void mac_str(const uint8_t m[6], char *out, size_t len)
{
    snprintf(out, len, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static bool parse_ip(const char *s, uint8_t ip[4])
{
    unsigned a, b, c, d;
    char extra;
    if (!s || sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
        return false;
    ip[0] = (uint8_t)a; ip[1] = (uint8_t)b; ip[2] = (uint8_t)c; ip[3] = (uint8_t)d;
    return true;
}

pres_t *pres_find(pres_list_t *l, const char *id)
{
    for (int i = 0; id && i < l->count; i++)
        if (!strcmp(l->devs[i].id, id)) return &l->devs[i];
    return NULL;
}

pres_t *pres_of(pres_list_t *l, const char *uid)
{
    for (int i = 0; uid && i < l->count; i++) {
        size_t n = strlen(l->devs[i].id);
        if (!strncmp(uid, l->devs[i].id, n) && (!uid[n] || uid[n] == '_')) return &l->devs[i];
    }
    return NULL;
}

pres_t *pres_by_mac(pres_list_t *l, const uint8_t mac[6])
{
    for (int i = 0; i < l->count; i++)
        if (!memcmp(l->devs[i].mac, mac, 6)) return &l->devs[i];
    return NULL;
}

const char *pres_put(pres_list_t *l, const cJSON *body, char *id_out, size_t id_len)
{
    if (!cJSON_IsObject(body)) return "expected an object";
    const char *id = str_of(body, "id"), *name = str_of(body, "name"), *mac_s = str_of(body, "mac");
    const char *ip_s = str_of(body, "ip");
    pres_t *p = id ? pres_find(l, id) : NULL;
    if (id && !p) return "no such device";
    uint8_t mac[6], ip[4];
    if (mac_s && !pres_parse_mac(mac_s, mac)) return "mac must look like aa:bb:cc:dd:ee:ff";
    if (!mac_s && !p) return "mac required";
    if (!mac_s) memcpy(mac, p->mac, 6);
    if (!(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) || (mac[0] & 1)) return "not a device address";
    if (ip_s && !parse_ip(ip_s, ip)) return "ip must look like 192.168.1.20";
    if (!name || !*name) name = p ? p->name : NULL;
    if (!name || !*name) return "name required";
    if (strlen(name) >= HUB_NAME_LEN) return "name too long";
    const cJSON *aa = cJSON_GetObjectItemCaseSensitive(body, "away_after");
    if (aa && (!cJSON_IsNumber(aa) || aa->valuedouble < PRES_AWAY_MIN || aa->valuedouble > PRES_AWAY_MAX))
        return "away_after must be 60 to 86400 seconds";
    pres_t *other = pres_by_mac(l, mac);
    if (other && other != p) return "that device is already tracked";
    char keep_name[HUB_NAME_LEN];
    copy(keep_name, sizeof(keep_name), name); /* name may point into p */
    if (!p) {
        if (l->count >= PRES_MAX) return "the list is full";
        p = &l->devs[l->count++];
        memset(p, 0, sizeof(*p));
        snprintf(p->id, sizeof(p->id), "presence_%d", l->next_n++);
        p->away_after = PRES_AWAY_DEFAULT;
    } else if (memcmp(p->mac, mac, 6)) {
        /* another device: start over */
        char keep_id[20];
        memcpy(keep_id, p->id, sizeof(keep_id));
        uint32_t keep_aa = p->away_after;
        memset(p, 0, sizeof(*p));
        memcpy(p->id, keep_id, sizeof(p->id));
        p->away_after = keep_aa;
    }
    copy(p->name, sizeof(p->name), keep_name);
    memcpy(p->mac, mac, 6);
    if (ip_s) {
        memcpy(p->ip, ip, 4);
        p->have_ip = true;
    }
    if (aa) p->away_after = (uint32_t)aa->valuedouble;
    if (id_out) copy(id_out, id_len, p->id);
    return NULL;
}

bool pres_delete(pres_list_t *l, const char *id)
{
    pres_t *p = pres_find(l, id);
    if (!p) return false;
    int i = (int)(p - l->devs);
    memmove(&l->devs[i], &l->devs[i + 1], sizeof(pres_t) * (size_t)(l->count - i - 1));
    l->count--;
    return true;
}

static const char *state_of(const pres_t *p)
{
    return !p->known ? "unknown" : p->home ? "home" : "not_home";
}

cJSON *pres_list_json(const pres_list_t *l, bool stored)
{
    cJSON *arr = cJSON_CreateArray();
    char buf[20];
    for (int i = 0; i < l->count; i++) {
        const pres_t *p = &l->devs[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", p->id);
        cJSON_AddStringToObject(o, "name", p->name);
        mac_str(p->mac, buf, sizeof(buf));
        cJSON_AddStringToObject(o, "mac", buf);
        cJSON_AddNumberToObject(o, "away_after", p->away_after);
        if (p->have_ip) {
            snprintf(buf, sizeof(buf), "%u.%u.%u.%u", p->ip[0], p->ip[1], p->ip[2], p->ip[3]);
            cJSON_AddStringToObject(o, "ip", buf);
        }
        if (!stored) {
            cJSON_AddStringToObject(o, "state", state_of(p));
            if (p->seen_unix) cJSON_AddNumberToObject(o, "seen", (double)p->seen_unix);
        }
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

bool pres_list_load(pres_list_t *l, const cJSON *arr)
{
    if (!cJSON_IsArray(arr)) return false;
    pres_list_t *n = calloc(1, sizeof(*n));
    if (!n) return false;
    pres_list_init(n);
    const cJSON *x;
    cJSON_ArrayForEach(x, arr)
    {
        const char *id = str_of(x, "id");
        int num = id && !strncmp(id, "presence_", 9) ? atoi(id + 9) : 0;
        if (num <= 0 || pres_find(n, id)) continue;
        /* the same checks as adding, on the new list */
        cJSON *body = cJSON_Duplicate(x, true);
        cJSON_DeleteItemFromObjectCaseSensitive(body, "id");
        char got[20];
        int next = n->next_n;
        n->next_n = num;
        const char *err = pres_put(n, body, got, sizeof(got));
        cJSON_Delete(body);
        n->next_n = err ? next : (num + 1 > next ? num + 1 : next);
    }
    *l = *n;
    free(n);
    return true;
}

bool pres_seen(pres_t *p, const uint8_t ip[4], int64_t now, int64_t now_unix)
{
    bool changed = !p->known || !p->home;
    p->known = p->home = true;
    p->seen = now;
    if (now_unix) p->seen_unix = now_unix;
    memcpy(p->ip, ip, 4);
    p->have_ip = true;
    return changed;
}

int pres_tick(pres_list_t *l, int64_t now, int64_t started, char ids[][20], int max)
{
    int n = 0;
    for (int i = 0; i < l->count; i++) {
        pres_t *p = &l->devs[i];
        int64_t since = p->seen ? p->seen : started;
        if ((p->known && !p->home) || now - since < (int64_t)p->away_after) continue;
        p->known = true;
        p->home = false;
        if (n < max) copy(ids[n++], 20, p->id);
    }
    return n;
}

int pres_device_count(void *list) { return ((pres_list_t *)list)->count; }

int pres_device(void *list, int i, hub_device_t *dev, hub_entity_t *ents, int max)
{
    pres_list_t *l = list;
    if (i < 0 || i >= l->count) return -1;
    const pres_t *p = &l->devs[i];
    memset(dev, 0, sizeof(*dev));
    copy(dev->id, sizeof(dev->id), p->id);
    copy(dev->name, sizeof(dev->name), p->name);
    copy(dev->model, sizeof(dev->model), "Presence (home network)");
    if (max < 1) return 0;
    hub_entity_t *e = &ents[0];
    memset(e, 0, sizeof(*e));
    snprintf(e->unique_id, sizeof(e->unique_id), "%s_tracker", p->id);
    copy(e->device_id, sizeof(e->device_id), p->id);
    copy(e->name, sizeof(e->name), p->name);
    e->domain = "device_tracker";
    return 1;
}

bool pres_state(void *list, const char *uid, char *state, size_t len, cJSON *attrs)
{
    pres_t *p = pres_of(list, uid);
    if (!p || strcmp(uid + strlen(p->id), "_tracker")) return false;
    copy(state, len, state_of(p));
    if (attrs) {
        char buf[20];
        cJSON_AddStringToObject(attrs, "source_type", "router");
        mac_str(p->mac, buf, sizeof(buf));
        cJSON_AddStringToObject(attrs, "mac", buf);
        if (p->have_ip) {
            snprintf(buf, sizeof(buf), "%u.%u.%u.%u", p->ip[0], p->ip[1], p->ip[2], p->ip[3]);
            cJSON_AddStringToObject(attrs, "ip", buf);
        }
        if (p->seen_unix) cJSON_AddNumberToObject(attrs, "last_seen", (double)p->seen_unix);
    }
    return true;
}

hub_result_t pres_service(void *list, const char *uid, const char *service, const cJSON *data)
{
    pres_t *p = pres_of(list, uid);
    return p && !strcmp(uid + strlen(p->id), "_tracker") ? HUB_ERR_NOT_SUPPORTED : HUB_ERR_NOT_FOUND;
}
