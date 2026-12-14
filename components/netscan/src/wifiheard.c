#include "wifiheard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

void wh_init(wh_table_t *t)
{
    memset(t, 0, sizeof(*t));
}

void wh_window_start(wh_table_t *t, const uint8_t bssid[6], const uint8_t own[6], uint8_t channel)
{
    memcpy(t->bssid, bssid, 6);
    memcpy(t->own, own, 6);
    t->channel = channel;
    for (int i = 0; i < t->count; i++) t->d[i].n = 0, t->d[i].sum = 0;
}

static wh_dev_t *slot(wh_table_t *t, const uint8_t mac[6])
{
    for (int i = 0; i < t->count; i++)
        if (!memcmp(t->d[i].mac, mac, 6)) return &t->d[i];
    wh_dev_t *d = NULL;
    if (t->count < WH_MAX) {
        d = &t->d[t->count++];
    } else {
        /* full: the one heard longest ago gives way, unless every one was heard this window */
        for (int i = 0; i < t->count; i++)
            if (!t->d[i].n && (!d || t->d[i].at < d->at)) d = &t->d[i];
        if (!d) return NULL;
    }
    memset(d, 0, sizeof(*d));
    memcpy(d->mac, mac, 6);
    return d;
}

bool wh_frame(wh_table_t *t, const uint8_t *f, size_t len, int rssi)
{
    if (len < 24 || rssi >= 0 || rssi < -127) return false;
    uint8_t type = (f[0] >> 2) & 3, flags = f[1];
    if (type != 2) return false;                     /* data frames only */
    if ((flags & 3) != 1) return false;              /* to the router (to-DS, not from-DS) */
    if (memcmp(f + 4, t->bssid, 6)) return false;    /* to our router */
    const uint8_t *src = f + 10;                     /* the transmitter: the device itself */
    if (src[0] & 1) return false;                    /* not a real station address */
    if (!memcmp(src, t->own, 6) || !memcmp(src, t->bssid, 6)) return false;
    wh_dev_t *d = slot(t, src);
    if (!d) {
        t->dropped++;
        return false;
    }
    if (!d->n || rssi < d->lo) d->lo = (int8_t)rssi;
    if (!d->n || rssi > d->hi) d->hi = (int8_t)rssi;
    d->sum += rssi;
    if (d->n < UINT16_MAX) d->n++;
    return true;
}

void wh_window_end(wh_table_t *t, int64_t now)
{
    for (int i = 0; i < t->count; i++) {
        wh_dev_t *d = &t->d[i];
        if (!d->n) continue;
        int avg = d->sum >= 0 ? (int)(d->sum / d->n) : -(int)((-d->sum + d->n / 2) / d->n);
        d->rssi = (int8_t)avg;
        d->rssi_min = d->lo;
        d->rssi_max = d->hi;
        d->frames = d->n;
        d->at = now;
        d->n = 0;
        d->sum = 0;
    }
    t->last_window = now;
    t->windows++;
}

void wh_set_ip(wh_table_t *t, const uint8_t mac[6], uint32_t ip)
{
    for (int i = 0; i < t->count; i++)
        if (!memcmp(t->d[i].mac, mac, 6)) t->d[i].ip = ip;
}

static int by_strength(const void *a, const void *b)
{
    const wh_dev_t *x = *(const wh_dev_t *const *)a, *y = *(const wh_dev_t *const *)b;
    return y->rssi - x->rssi;
}

cJSON *wh_json(const wh_table_t *t)
{
    cJSON *o = cJSON_CreateObject();
    if (t->channel) cJSON_AddNumberToObject(o, "channel", t->channel);
    if (t->last_window) cJSON_AddNumberToObject(o, "last_window", (double)t->last_window);
    cJSON_AddNumberToObject(o, "windows", t->windows);
    cJSON *arr = cJSON_AddArrayToObject(o, "devices");
    const wh_dev_t *list[WH_MAX];
    int n = 0;
    for (int i = 0; i < t->count; i++)
        if (t->d[i].at) list[n++] = &t->d[i];
    qsort(list, (size_t)n, sizeof(list[0]), by_strength);
    for (int i = 0; i < n; i++) {
        const wh_dev_t *d = list[i];
        cJSON *x = cJSON_CreateObject();
        char s[18];
        snprintf(s, sizeof(s), "%02x:%02x:%02x:%02x:%02x:%02x", d->mac[0], d->mac[1], d->mac[2], d->mac[3], d->mac[4],
                 d->mac[5]);
        cJSON_AddStringToObject(x, "mac", s);
        if (d->ip) {
            snprintf(s, sizeof(s), "%u.%u.%u.%u", (unsigned)(d->ip >> 24), (unsigned)(d->ip >> 16) & 255,
                     (unsigned)(d->ip >> 8) & 255, (unsigned)d->ip & 255);
            cJSON_AddStringToObject(x, "ip", s);
        }
        cJSON_AddNumberToObject(x, "rssi", d->rssi);
        cJSON_AddNumberToObject(x, "min", d->rssi_min);
        cJSON_AddNumberToObject(x, "max", d->rssi_max);
        cJSON_AddNumberToObject(x, "frames", d->frames);
        cJSON_AddNumberToObject(x, "at", (double)d->at);
        cJSON_AddItemToArray(arr, x);
    }
    return o;
}
