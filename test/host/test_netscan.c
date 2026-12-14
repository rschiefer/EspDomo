/* netscan: makers, guesses and JSON for the hub's network / Wi-Fi / Bluetooth scan. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "netscan.h"
#include "netscan_oui.h"
#include "wifiheard.h"
#include "testing.h"

static uint32_t port_bit(uint16_t port)
{
    for (unsigned i = 0; i < NETSCAN_PORT_COUNT; i++) {
        if (NETSCAN_PORTS[i] == port) return 1u << i;
    }
    return 0;
}

TEST(netscan_vendor_lookup)
{
    CHECK(NETSCAN_OUI_COUNT > 1000);
    for (unsigned i = 1; i < NETSCAN_OUI_COUNT; i++) {
        if ((NETSCAN_OUI[i - 1] >> 8) >= (NETSCAN_OUI[i] >> 8)) { CHECK(!"table sorted, no repeats"); break; }
    }
    const uint8_t apple[6] = {0x00, 0x03, 0x93, 1, 2, 3}, esp[6] = {0x24, 0x0a, 0xc4, 1, 2, 3};
    const uint8_t priv[6] = {0x02, 0x00, 0x00, 0xaa, 0xbb, 0x01}, none[6] = {0x00, 0x00, 0x01, 0, 0, 0};
    CHECK_STR(netscan_vendor(apple), "Apple");
    CHECK(!strncmp(netscan_vendor(esp), "Espressif", 9));
    CHECK_STR(netscan_vendor(priv), "Private address");
    CHECK(netscan_vendor(none) == NULL);
    /* first and last entries are found */
    uint8_t m[6] = {0};
    m[0] = NETSCAN_OUI[0] >> 24; m[1] = NETSCAN_OUI[0] >> 16; m[2] = NETSCAN_OUI[0] >> 8;
    CHECK(netscan_vendor(m) != NULL);
    uint32_t last = NETSCAN_OUI[NETSCAN_OUI_COUNT - 1];
    m[0] = last >> 24; m[1] = last >> 16; m[2] = last >> 8;
    CHECK(netscan_vendor(m) != NULL || (m[0] & 2));
}

TEST(netscan_host_guesses)
{
    netscan_result_t *r = calloc(1, sizeof(*r));
    const uint8_t self[4] = {192, 168, 1, 50}, gw[4] = {192, 168, 1, 1};
    memcpy(r->self_ip, self, 4);
    memcpy(r->gateway, gw, 4);
    const char *k, *p;
    struct { uint8_t last; uint32_t ports; const char *svc; const char *kind, *proto; } cases[] = {
        {50, 0, NULL, "EspDomo (this hub)", NULL},
        {1, port_bit(80), NULL, "Router", NULL},
        {20, port_bit(6668), NULL, "Tuya / Smart Life device", "Wi-Fi (Tuya local)"},
        {21, port_bit(9999) | port_bit(80), NULL, "TP-Link Kasa device", "Wi-Fi (Kasa local)"},
        {22, port_bit(4070) | port_bit(55443), "matter", "Amazon Echo", "Wi-Fi + Matter"},
        {23, port_bit(8009), NULL, "Google Cast device (Chromecast, Nest, TV)", NULL},
        {24, port_bit(62078), NULL, "iPhone or iPad", NULL},
        {25, port_bit(554) | port_bit(80), NULL, "Camera (video stream)", NULL},
        {26, port_bit(3480), NULL, "Vera hub", "Wi-Fi / Ethernet + Z-Wave"},
        {27, 0, "ipp", "Printer", NULL},
        {28, 0, "hue", "Philips Hue bridge", "Wi-Fi / Ethernet + Zigbee"},
        {29, 0, NULL, "Unknown", NULL},
        {30, port_bit(80), NULL, "Device with a web page", NULL},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint8_t ip[4] = {192, 168, 1, cases[i].last};
        netscan_host_t *h = netscan_host(r, ip);
        h->ports = cases[i].ports;
        if (cases[i].svc) netscan_host_add_service(h, cases[i].svc);
        netscan_host_guess(r, h, &k, &p);
        CHECK_STR(k, cases[i].kind);
        CHECK_STR(p, cases[i].proto ? cases[i].proto : "Wi-Fi / Ethernet");
    }
    /* by maker when nothing else says */
    uint8_t ip[4] = {192, 168, 1, 40};
    netscan_host_t *h = netscan_host(r, ip);
    const uint8_t esp[6] = {0x24, 0x0a, 0xc4, 1, 2, 3}, priv[6] = {0x06, 0, 0, 1, 2, 3}, apple[6] = {0x00, 0x03, 0x93, 1, 2, 3};
    memcpy(h->mac, esp, 6); h->has_mac = true;
    netscan_host_guess(r, h, &k, &p);
    CHECK(!strncmp(k, "Espressif", 9));
    memcpy(h->mac, priv, 6);
    netscan_host_guess(r, h, &k, &p);
    CHECK_STR(k, "Phone, tablet or laptop (private address)");
    memcpy(h->mac, apple, 6);
    h->ports = port_bit(7000);
    netscan_host_guess(r, h, &k, &p);
    CHECK_STR(k, "Mac or Apple TV");
    /* the same address twice is one host; services are not repeated */
    CHECK(netscan_host(r, ip) == h);
    netscan_host_add_service(h, "airplay");
    netscan_host_add_service(h, "air");
    netscan_host_add_service(h, "airplay");
    CHECK_STR(h->services, "airplay,air");
    /* full */
    int n = r->n_hosts;
    for (int i = n; i < NETSCAN_MAX_HOSTS; i++) {
        uint8_t x[4] = {10, 0, (uint8_t)(i >> 8), (uint8_t)i};
        CHECK(netscan_host(r, x) != NULL);
    }
    uint8_t more[4] = {10, 1, 0, 0};
    CHECK(netscan_host(r, more) == NULL);
    free(r);
}

TEST(netscan_ble_parse_and_guess)
{
    netscan_result_t *r = calloc(1, sizeof(*r));
    const uint8_t a1[6] = {0x5a, 1, 2, 3, 4, 5};
    netscan_ble_t *b = netscan_ble(r, a1, true);
    /* flags, Apple Find My manufacturer data, short then complete name */
    const uint8_t adv[] = {2, 0x01, 0x06, 5, 0xFF, 0x4C, 0x00, 0x12, 0x19, 4, 0x08, 'T', 'a', 'g',
                           6, 0x09, 'K', 'e', 'y', 's', 0x01};
    netscan_ble_parse(b, adv, sizeof(adv));
    CHECK_EQ(b->company, 0x004C);
    CHECK_STR(b->name, "Keys ");
    const char *k, *p;
    netscan_ble_guess(b, &k, &p);
    CHECK_STR(k, "Find My beacon (AirTag or Apple device)");
    CHECK_STR(p, "Bluetooth LE");
    CHECK(netscan_ble(r, a1, true) == b && netscan_ble(r, a1, false) != b);
    /* Matter commissioning service data wins */
    const uint8_t a2[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    netscan_ble_t *m = netscan_ble(r, a2, false);
    const uint8_t madv[] = {2, 0x01, 0x06, 0x0B, 0x16, 0xF6, 0xFF, 0x00, 0x00, 0x0F, 0xF1, 0xFF, 0x01, 0x80, 0x00,
                            3, 0x03, 0x0F, 0x18};
    netscan_ble_parse(m, madv, sizeof(madv));
    CHECK_EQ(m->n_uuids, 2);
    netscan_ble_guess(m, &k, &p);
    CHECK_STR(k, "Matter device waiting to be set up");
    CHECK_STR(p, "Bluetooth LE (Matter setup)");
    /* broken lengths stop the parse without reading past the end */
    netscan_ble_t *z = netscan_ble(r, (const uint8_t[6]){9, 9, 9, 9, 9, 9}, false);
    const uint8_t bad[] = {9, 0x09, 'a', 'b'};
    netscan_ble_parse(z, bad, sizeof(bad));
    CHECK_STR(z->name, "");
    const uint8_t longname[] = {40, 0x09, 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x',
                                'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x',
                                'x', 'x', 'x', 'x'};
    netscan_ble_parse(z, longname, sizeof(longname));
    CHECK_EQ((int)strlen(z->name), 31);
    netscan_ble_guess(z, &k, &p);
    CHECK_STR(k, "Named device");
    /* a public address from a known maker */
    netscan_ble_t *e = netscan_ble(r, (const uint8_t[6]){0x24, 0x0a, 0xc4, 1, 2, 3}, false);
    netscan_ble_guess(e, &k, &p);
    CHECK_STR(k, "ESP32 device");
    free(r);
}

TEST(netscan_json_output)
{
    netscan_result_t *r = calloc(1, sizeof(*r));
    memcpy(r->self_ip, (uint8_t[4]){192, 168, 1, 50}, 4);
    memcpy(r->gateway, (uint8_t[4]){192, 168, 1, 1}, 4);
    snprintf(r->phase, sizeof(r->phase), "done");
    r->started = 1000; r->finished = 1060;
    netscan_host_t *h = netscan_host(r, (uint8_t[4]){192, 168, 1, 21});
    h->ports = port_bit(9999) | port_bit(80);
    memcpy(h->mac, (uint8_t[6]){0x00, 0x03, 0x93, 0xaa, 0xbb, 0x01}, 6);
    h->has_mac = true;
    snprintf(h->name, sizeof(h->name), "Lamp \"plug\"");
    netscan_host(r, (uint8_t[4]){192, 168, 1, 1});
    netscan_ap_t *a = &r->aps[r->n_aps++];
    snprintf(a->ssid, sizeof(a->ssid), "Home");
    a->rssi = -40; a->channel = 6; a->auth = 3; a->connected = true;
    netscan_ap_t *a2 = &r->aps[r->n_aps++];
    a2->rssi = -80; a2->auth = 9;
    netscan_ble_t *b = netscan_ble(r, (uint8_t[6]){1, 2, 3, 4, 5, 6}, false);
    b->rssi = -60; b->company = 0x0171;
    netscan_ble_t *b2 = netscan_ble(r, (uint8_t[6]){0x40, 2, 3, 4, 5, 6}, true);
    b2->rssi = -50;
    snprintf(r->error_bluetooth, sizeof(r->error_bluetooth), "no radio");
    char *s = netscan_json(r);
    cJSON *o = cJSON_Parse(s);
    CHECK(o != NULL);
    cJSON *hosts = cJSON_GetObjectItem(o, "hosts");
    CHECK_EQ(cJSON_GetArraySize(hosts), 2);
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(hosts, 0), "ip")->valuestring, "192.168.1.1"); /* sorted */
    cJSON *k = cJSON_GetArrayItem(hosts, 1);
    CHECK_STR(cJSON_GetObjectItem(k, "kind")->valuestring, "TP-Link Kasa device");
    CHECK_STR(cJSON_GetObjectItem(k, "mac")->valuestring, "00:03:93:aa:bb:01");
    CHECK_STR(cJSON_GetObjectItem(k, "vendor")->valuestring, "Apple");
    CHECK_STR(cJSON_GetObjectItem(k, "name")->valuestring, "Lamp \"plug\"");
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(k, "ports")), 2);
    cJSON *wifi = cJSON_GetObjectItem(o, "wifi");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(wifi, 0), "security")->valuestring, "WPA2"); /* strongest first */
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetArrayItem(wifi, 0), "connected")));
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(wifi, 1), "security")->valuestring, "other");
    cJSON *bt = cJSON_GetObjectItem(o, "bluetooth");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetArrayItem(bt, 0), "random")));
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(bt, 1), "maker")->valuestring, "Amazon");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "errors"), "bluetooth")->valuestring, "no radio");
    CHECK(!cJSON_GetObjectItem(cJSON_GetObjectItem(o, "errors"), "wifi"));
    CHECK_EQ(cJSON_GetObjectItem(o, "finished")->valueint, 1060);
    cJSON_Delete(o);
    free(s);
    /* empty */
    memset(r, 0, sizeof(*r));
    s = netscan_json(r);
    CHECK(s && strstr(s, "\"hosts\":[]") && strstr(s, "\"bluetooth\":[]"));
    free(s);
    free(r);
}

static bool known_kasa_21(const char *add, const char *ip, const char *mac, void *ctx)
{
    (*(int *)ctx)++;
    return !strcmp(add, "kasa") && !strcmp(ip, "192.168.1.21") && !strcmp(mac, "00:03:93:aa:bb:01");
}

TEST(netscan_add_actions)
{
    netscan_result_t *r = calloc(1, sizeof(*r));
    memcpy(r->self_ip, (uint8_t[4]){192, 168, 1, 50}, 4);
    memcpy(r->gateway, (uint8_t[4]){192, 168, 1, 1}, 4);
    struct { uint8_t last; uint32_t ports; const char *svc; bool priv; const char *add; } cases[] = {
        {50, port_bit(9999), NULL, false, NULL},             /* the hub itself */
        {1, port_bit(80), NULL, false, NULL},                /* the router */
        {21, port_bit(9999) | port_bit(80), NULL, false, "kasa"},
        {20, port_bit(6668), NULL, false, "tuya"},
        {22, port_bit(80), "shelly", false, "shelly"},
        {23, 0, "esphomelib", false, "esphome"},
        {24, port_bit(554) | port_bit(80), NULL, false, "camera"},
        {25, port_bit(62078), NULL, false, "presence"},
        {26, 0, NULL, true, "presence"},                     /* private address, nothing else */
        {27, port_bit(8009), NULL, true, NULL},              /* private address, but a Cast device */
        {28, 0, "airplay", true, NULL},
        {29, port_bit(3480) | port_bit(554), NULL, false, NULL}, /* a Vera with a camera port */
        {30, 0, "matter", false, "matter"},
        {32, port_bit(4070) | port_bit(55443), "matter", false, NULL}, /* an Echo: a Matter controller */
        {33, port_bit(8009), "googlecast,matter", false, NULL},
        {31, port_bit(80), NULL, false, NULL},
        {34, port_bit(80), "tasmota", false, "tasmota"},
        {35, port_bit(80), "shelly,tasmota", false, "tasmota"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        netscan_host_t h = {.ip = {192, 168, 1, cases[i].last}, .ports = cases[i].ports};
        if (cases[i].svc) snprintf(h.services, sizeof(h.services), "%s", cases[i].svc);
        if (cases[i].priv) {
            memcpy(h.mac, (uint8_t[6]){0x02, 0x11, 0x22, 0x33, 0x44, 0x55}, 6);
            h.has_mac = true;
        }
        const char *a = netscan_host_add(r, &h);
        if (cases[i].add) CHECK(a && !strcmp(a, cases[i].add));
        else CHECK(a == NULL);
    }
    /* Bluetooth: a mesh beacon (AD type 0x2B, beacon type 0 = unprovisioned) and PB-GATT (0x1827) */
    netscan_ble_t b = {.company = 0xFFFF};
    const uint8_t beacon[] = {0x02, 0x01, 0x06, 0x14, 0x2B, 0x00, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 0x00, 0x00};
    netscan_ble_parse(&b, beacon, sizeof(beacon));
    CHECK_STR(netscan_ble_add(&b), "mesh_light");
    const char *k, *p;
    netscan_ble_guess(&b, &k, &p);
    CHECK_STR(k, "Bluetooth Mesh light waiting to be set up");
    netscan_ble_t g = {.company = 0xFFFF};
    const uint8_t gatt[] = {0x03, 0x03, 0x27, 0x18};
    netscan_ble_parse(&g, gatt, sizeof(gatt));
    CHECK_STR(netscan_ble_add(&g), "mesh_light");
    netscan_ble_t s = {.company = 0xFFFF};
    const uint8_t secure[] = {0x02, 0x2B, 0x01, 0};  /* a secure network beacon: already in a mesh */
    netscan_ble_parse(&s, secure, 3);
    CHECK(netscan_ble_add(&s) == NULL);
    /* JSON: "add" on both, "known" from the callback */
    netscan_host_t *h = netscan_host(r, (uint8_t[4]){192, 168, 1, 21});
    h->ports = port_bit(9999);
    memcpy(h->mac, (uint8_t[6]){0x00, 0x03, 0x93, 0xaa, 0xbb, 0x01}, 6);
    h->has_mac = true;
    netscan_host(r, (uint8_t[4]){192, 168, 1, 24})->ports = port_bit(554);
    netscan_host(r, (uint8_t[4]){192, 168, 1, 40}); /* nothing to add: never asked */
    *netscan_ble(r, (uint8_t[6]){9, 9, 9, 9, 9, 9}, false) = g;
    int calls = 0;
    char *js = netscan_json_ex(r, known_kasa_21, &calls);
    cJSON *o = cJSON_Parse(js);
    cJSON *hosts = cJSON_GetObjectItem(o, "hosts");
    CHECK_EQ(cJSON_GetArraySize(hosts), 3);
    CHECK_EQ(calls, 2);
    cJSON *x = cJSON_GetArrayItem(hosts, 0);
    CHECK_STR(cJSON_GetObjectItem(x, "add")->valuestring, "kasa");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(x, "known")));
    x = cJSON_GetArrayItem(hosts, 1);
    CHECK_STR(cJSON_GetObjectItem(x, "add")->valuestring, "camera");
    CHECK(!cJSON_GetObjectItem(x, "known"));
    CHECK(!cJSON_GetObjectItem(cJSON_GetArrayItem(hosts, 2), "add"));
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(o, "bluetooth"), 0), "add")->valuestring, "mesh_light");
    cJSON_Delete(o);
    free(js);
    free(r);
}

/* the hub's Wi-Fi listening: only frames a device sends to our router count */
static size_t frame(uint8_t *f, uint8_t fc0, uint8_t fc1, const uint8_t a1[6], const uint8_t a2[6])
{
    memset(f, 0, 32);
    f[0] = fc0, f[1] = fc1;
    memcpy(f + 4, a1, 6);
    memcpy(f + 10, a2, 6);
    return 32;
}

TEST(wifiheard_window)
{
    static const uint8_t AP[6] = {0x10, 1, 2, 3, 4, 5}, HUB[6] = {0x20, 1, 1, 1, 1, 1};
    static const uint8_t P1[6] = {0x30, 9, 9, 9, 9, 1}, P2[6] = {0x30, 9, 9, 9, 9, 2}, OTHER_AP[6] = {0x40, 0, 0, 0, 0, 1};
    static const uint8_t BCAST[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    wh_table_t *t = malloc(sizeof(*t));
    wh_init(t);
    wh_window_start(t, AP, HUB, 6);
    uint8_t f[32];
    CHECK(wh_frame(t, f, frame(f, 0x08, 0x01, AP, P1), -60));  /* data, to-DS */
    CHECK(wh_frame(t, f, frame(f, 0x88, 0x41, AP, P1), -66));  /* QoS data, protected */
    CHECK(wh_frame(t, f, frame(f, 0x08, 0x01, AP, P2), -81));
    CHECK(!wh_frame(t, f, frame(f, 0x08, 0x02, P1, AP), -40)); /* from the router: its signal, not P1's */
    CHECK(!wh_frame(t, f, frame(f, 0x08, 0x01, OTHER_AP, P1), -50)); /* to someone else's router */
    CHECK(!wh_frame(t, f, frame(f, 0x40, 0x00, BCAST, P1), -50));    /* probe request (management) */
    CHECK(!wh_frame(t, f, frame(f, 0x08, 0x01, AP, HUB), -20));      /* our own */
    CHECK(!wh_frame(t, f, 10, -50));                                 /* too short */
    wh_window_end(t, 1000);
    wh_set_ip(t, P2, 0xC0A8014B);
    cJSON *j = wh_json(t);
    cJSON *d = cJSON_GetObjectItem(j, "devices");
    CHECK_EQ(cJSON_GetArraySize(d), 2);
    cJSON *a = cJSON_GetArrayItem(d, 0), *b = cJSON_GetArrayItem(d, 1);
    CHECK_STR(cJSON_GetObjectItem(a, "mac")->valuestring, "30:09:09:09:09:01");
    CHECK_EQ(cJSON_GetObjectItem(a, "rssi")->valueint, -63);
    CHECK_EQ(cJSON_GetObjectItem(a, "min")->valueint, -66);
    CHECK_EQ(cJSON_GetObjectItem(a, "frames")->valueint, 2);
    CHECK_STR(cJSON_GetObjectItem(b, "ip")->valuestring, "192.168.1.75");
    CHECK_EQ(cJSON_GetObjectItem(j, "channel")->valueint, 6);
    cJSON_Delete(j);

    /* a later window without P2: P2 keeps its last reading and time */
    wh_window_start(t, AP, HUB, 6);
    CHECK(wh_frame(t, f, frame(f, 0x08, 0x01, AP, P1), -70));
    wh_window_end(t, 1300);
    CHECK_EQ(t->d[0].rssi, -70);
    CHECK(t->d[0].at == 1300 && t->d[1].at == 1000);

    /* full table: the one heard longest ago makes room */
    for (int i = 0; i < WH_MAX; i++) {
        uint8_t m[6] = {0x50, 0, 0, 0, 0, (uint8_t)i};
        wh_window_start(t, AP, HUB, 6);
        wh_frame(t, f, frame(f, 0x08, 0x01, AP, m), -50);
        wh_window_end(t, 2000 + i);
    }
    CHECK_EQ(t->count, WH_MAX);
    bool p1 = false;
    for (int i = 0; i < t->count; i++) p1 |= !memcmp(t->d[i].mac, P1, 6);
    CHECK(!p1);
    free(t);
}
