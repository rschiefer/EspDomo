#pragma once
/* What is around the hub: devices on the home network (address, maker, open services),
 * nearby Wi-Fi networks and Bluetooth LE devices, each with a guess of what it is and
 * the protocol it speaks. Portable: the firmware (main/netscan.c) fills the results;
 * this file names, classifies and turns them into JSON. */
#include <stdbool.h>
#include <stdint.h>

#define NETSCAN_MAX_HOSTS 96
#define NETSCAN_MAX_AP 48
#define NETSCAN_MAX_BLE 128
#define NETSCAN_MAX_UUIDS 6

/* TCP ports tried on each network device; ports is a bit mask over this list */
extern const uint16_t NETSCAN_PORTS[];
extern const unsigned NETSCAN_PORT_COUNT;

typedef struct {
    uint8_t ip[4];
    uint8_t mac[6];
    bool has_mac;
    uint32_t ports;     /* open ports, bit i = NETSCAN_PORTS[i] */
    char name[48];      /* from mDNS, e.g. "Living room TV" */
    char services[64];  /* mDNS service types seen, comma separated: "airplay,matter" */
} netscan_host_t;

typedef struct {
    char ssid[33];
    uint8_t bssid[6];
    int8_t rssi;
    uint8_t channel;
    uint8_t auth;       /* 0 open, 1 WEP, 2 WPA, 3 WPA2, 4 WPA/WPA2, 5 WPA3, 6 WPA2/WPA3, 7 enterprise */
    bool connected;
} netscan_ap_t;

typedef struct {
    uint8_t addr[6];    /* as printed: addr[0] first */
    bool random;        /* random (private) address */
    int8_t rssi;
    bool connectable;
    char name[32];
    uint16_t company;   /* Bluetooth SIG company id of the manufacturer data, 0xFFFF = none */
    uint8_t mfg[4];     /* first bytes of the manufacturer data after the company id */
    uint8_t mfg_len;
    uint16_t uuids[NETSCAN_MAX_UUIDS]; /* 16-bit service UUIDs (listed or with service data) */
    uint8_t n_uuids;
    uint16_t seen;      /* advertisements heard */
} netscan_ble_t;

typedef struct {
    bool running;
    char phase[32];
    uint32_t started, finished; /* unix time, 0 = unknown */
    uint8_t self_ip[4], gateway[4];
    netscan_host_t hosts[NETSCAN_MAX_HOSTS];
    int n_hosts;
    netscan_ap_t aps[NETSCAN_MAX_AP];
    int n_aps;
    netscan_ble_t ble[NETSCAN_MAX_BLE];
    int n_ble;
    char error_network[64], error_wifi[64], error_bluetooth[64];
} netscan_result_t;

/* Maker of a hardware address; "Private address" for a randomized (locally administered)
 * one; NULL when not in the table. */
const char *netscan_vendor(const uint8_t mac[6]);

/* Find or add (NULL when full) */
netscan_host_t *netscan_host(netscan_result_t *r, const uint8_t ip[4]);
netscan_ble_t *netscan_ble(netscan_result_t *r, const uint8_t addr[6], bool random);

/* Add an mDNS service type ("airplay") to a host's list */
void netscan_host_add_service(netscan_host_t *h, const char *service);

/* Read a BLE advertisement (or scan response) payload into b: name, manufacturer data,
 * 16-bit service UUIDs. */
void netscan_ble_parse(netscan_ble_t *b, const uint8_t *data, int len);

/* What it probably is and how it talks, in plain words */
void netscan_host_guess(const netscan_result_t *r, const netscan_host_t *h, const char **kind, const char **protocol);
void netscan_ble_guess(const netscan_ble_t *b, const char **kind, const char **protocol);
const char *netscan_ble_company(uint16_t company);

/* What EspDomo can do with it, for the "Add device" list: "kasa", "camera", "presence" (a phone,
 * home / away), "tasmota" and "shelly" (Wi-Fi relays) can be added; "tuya", "esphome", "hue",
 * "matter" are recognised but not handled yet; NULL = nothing (the hub itself, the router, TVs, other hubs...). */
const char *netscan_host_add(const netscan_result_t *r, const netscan_host_t *h);
/* "mesh_light" (a Bluetooth Mesh light waiting to be set up), "matter", or NULL */
const char *netscan_ble_add(const netscan_ble_t *b);

/* Is this already in EspDomo? (add is netscan_host_add's answer; mac "" when unknown) */
typedef bool (*netscan_known_fn)(const char *add, const char *ip, const char *mac, void *ctx);

/* The results as JSON (caller frees). Hosts and Bluetooth devices EspDomo could take get
 * "add"; with a known function, hosts already in EspDomo also get "known":true. */
char *netscan_json(const netscan_result_t *r);
char *netscan_json_ex(const netscan_result_t *r, netscan_known_fn known, void *ctx);
