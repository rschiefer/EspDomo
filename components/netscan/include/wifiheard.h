/*
 * Wi-Fi devices as the hub hears them: for a few seconds now and then the hub's Wi-Fi listens to
 * every frame on its channel (promiscuous mode) and notes how strongly it hears each device that
 * sends to the same router. That is the hub's view, not the router's: a device right next to the
 * router can still be weak here. Only frames a device sends to the router count (to-DS data
 * frames addressed to the hub's own router), so the strength is the device's own transmitter.
 *
 * Plain C, no ESP-IDF: main/wifisniff.c does the radio work. wh_frame runs on the Wi-Fi task
 * for every frame, so it is small and allocates nothing; the caller locks.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define WH_MAX 40

typedef struct {
    uint8_t mac[6];
    uint32_t ip;      /* host order, 0 = not known */
    int8_t rssi;      /* average of the last window it was heard in, dBm */
    int8_t rssi_min, rssi_max; /* in that window */
    uint16_t frames;  /* in that window */
    int64_t at;       /* Unix seconds of that window */
    /* this window, so far */
    int32_t sum;
    uint16_t n;
    int8_t lo, hi;
} wh_dev_t;

typedef struct {
    wh_dev_t d[WH_MAX];
    int count;
    uint8_t bssid[6]; /* the router the hub is on: only frames to it count */
    uint8_t own[6];   /* the hub's own address (never listed) */
    uint8_t channel;
    int64_t last_window; /* Unix seconds of the last finished window, 0 = none */
    uint32_t windows;
    uint32_t dropped;    /* frames from devices with no room left in the table */
} wh_table_t;

void wh_init(wh_table_t *t);
/* A window starts: frames count when sent to bssid */
void wh_window_start(wh_table_t *t, const uint8_t bssid[6], const uint8_t own[6], uint8_t channel);
/* One received 802.11 frame (from its first header byte) and its signal. Returns true if it counted. */
bool wh_frame(wh_table_t *t, const uint8_t *frame, size_t len, int rssi);
/* The window is over: each device heard in it gets its average */
void wh_window_end(wh_table_t *t, int64_t now);
/* What the hub knows of addresses: fills in ip for this hardware address */
void wh_set_ip(wh_table_t *t, const uint8_t mac[6], uint32_t ip);
/* {"channel","last_window","windows","devices":[{"mac","ip"?,"rssi","min","max","frames","at"}]} strongest first */
struct cJSON *wh_json(const wh_table_t *t);

#ifdef __cplusplus
}
#endif
