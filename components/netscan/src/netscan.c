#include "netscan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "netscan_oui.h"

/* web, web (TLS), camera video, printer, MQTT, Vera, Spotify Connect (Echo), Tuya, AirPlay,
 * Google Cast, Home Assistant, printer (raw), TP-Link Kasa, Amazon, Apple mobile device */
const uint16_t NETSCAN_PORTS[] = {80, 443, 554, 631, 1883, 3480, 4070, 6668, 7000, 8009, 8123, 9100, 9999, 55443, 62078};
const unsigned NETSCAN_PORT_COUNT = sizeof(NETSCAN_PORTS) / sizeof(NETSCAN_PORTS[0]);

static bool has_port(const netscan_host_t *h, uint16_t port)
{
    for (unsigned i = 0; i < NETSCAN_PORT_COUNT; i++) {
        if (NETSCAN_PORTS[i] == port) return (h->ports >> i) & 1;
    }
    return false;
}

const char *netscan_vendor(const uint8_t mac[6])
{
    if (mac[0] & 0x02) return "Private address";
    uint32_t key = (uint32_t)mac[0] << 16 | (uint32_t)mac[1] << 8 | mac[2];
    unsigned lo = 0, hi = NETSCAN_OUI_COUNT;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        uint32_t k = NETSCAN_OUI[mid] >> 8;
        if (k == key) {
            unsigned i = NETSCAN_OUI[mid] & 0xFF;
            return i < NETSCAN_OUI_NAME_COUNT ? NETSCAN_OUI_NAMES[i] : NULL;
        }
        if (k < key) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

netscan_host_t *netscan_host(netscan_result_t *r, const uint8_t ip[4])
{
    for (int i = 0; i < r->n_hosts; i++) {
        if (!memcmp(r->hosts[i].ip, ip, 4)) return &r->hosts[i];
    }
    if (r->n_hosts >= NETSCAN_MAX_HOSTS) return NULL;
    netscan_host_t *h = &r->hosts[r->n_hosts++];
    memset(h, 0, sizeof(*h));
    memcpy(h->ip, ip, 4);
    return h;
}

netscan_ble_t *netscan_ble(netscan_result_t *r, const uint8_t addr[6], bool random)
{
    for (int i = 0; i < r->n_ble; i++) {
        if (!memcmp(r->ble[i].addr, addr, 6) && r->ble[i].random == random) return &r->ble[i];
    }
    if (r->n_ble >= NETSCAN_MAX_BLE) return NULL;
    netscan_ble_t *b = &r->ble[r->n_ble++];
    memset(b, 0, sizeof(*b));
    memcpy(b->addr, addr, 6);
    b->random = random;
    b->company = 0xFFFF;
    return b;
}

void netscan_host_add_service(netscan_host_t *h, const char *service)
{
    size_t n = strlen(service), have = strlen(h->services);
    for (const char *p = h->services; (p = strstr(p, service)); p += n) {
        if ((p == h->services || p[-1] == ',') && (p[n] == ',' || !p[n])) return;
    }
    if (have + n + 2 > sizeof(h->services)) return;
    if (have) h->services[have++] = ',';
    memcpy(h->services + have, service, n + 1);
}

static bool host_has_service(const netscan_host_t *h, const char *service)
{
    size_t n = strlen(service);
    for (const char *p = h->services; (p = strstr(p, service)); p += n) {
        if ((p == h->services || p[-1] == ',') && (p[n] == ',' || !p[n])) return true;
    }
    return false;
}

static void add_uuid(netscan_ble_t *b, uint16_t u)
{
    for (int i = 0; i < b->n_uuids; i++) {
        if (b->uuids[i] == u) return;
    }
    if (b->n_uuids < NETSCAN_MAX_UUIDS) b->uuids[b->n_uuids++] = u;
}

void netscan_ble_parse(netscan_ble_t *b, const uint8_t *d, int len)
{
    int i = 0;
    while (i < len) {
        int l = d[i];
        if (l == 0 || i + 1 + l > len) break;
        uint8_t type = d[i + 1];
        const uint8_t *v = d + i + 2;
        int vl = l - 1;
        switch (type) {
        case 0x08: /* shortened name: a complete one wins */
        case 0x09:
            if (type == 0x09 || !b->name[0]) {
                int n = vl < (int)sizeof(b->name) - 1 ? vl : (int)sizeof(b->name) - 1;
                memcpy(b->name, v, n);
                b->name[n] = 0;
                for (int k = 0; k < n; k++) {
                    if ((unsigned char)b->name[k] < 0x20) b->name[k] = ' ';
                }
            }
            break;
        case 0x02: /* 16-bit service UUIDs */
        case 0x03:
            for (int k = 0; k + 1 < vl; k += 2) add_uuid(b, (uint16_t)(v[k] | v[k + 1] << 8));
            break;
        case 0x2B: /* Bluetooth Mesh beacon: type 0 = a device waiting to be set up (PB-ADV) */
            if (vl >= 1 && v[0] == 0x00) add_uuid(b, 0x1827);
            break;
        case 0x16: /* service data, 16-bit UUID */
            if (vl >= 2) add_uuid(b, (uint16_t)(v[0] | v[1] << 8));
            break;
        case 0xFF: /* manufacturer data: company id (little endian), then its own bytes */
            if (vl >= 2) {
                b->company = (uint16_t)(v[0] | v[1] << 8);
                b->mfg_len = (uint8_t)(vl - 2 < (int)sizeof(b->mfg) ? vl - 2 : (int)sizeof(b->mfg));
                memcpy(b->mfg, v + 2, b->mfg_len);
            }
            break;
        default:
            break;
        }
        i += 1 + l;
    }
}

const char *netscan_ble_company(uint16_t company)
{
    switch (company) {
    case 0x004C: return "Apple";
    case 0x0006: return "Microsoft";
    case 0x00E0: return "Google";
    case 0x0075: return "Samsung";
    case 0x0171: return "Amazon";
    case 0x0087: return "Garmin";
    case 0x0059: return "Nordic";
    case 0x02E5: return "Espressif";
    case 0x000D: return "Texas Instruments";
    case 0x038F: return "Xiaomi";
    case 0x009E: return "Bose";
    case 0x012D: return "Sony";
    case 0x00C4: return "LG";
    default: return NULL;
    }
}

static bool has_uuid(const netscan_ble_t *b, uint16_t u)
{
    for (int i = 0; i < b->n_uuids; i++) {
        if (b->uuids[i] == u) return true;
    }
    return false;
}

void netscan_ble_guess(const netscan_ble_t *b, const char **kind, const char **protocol)
{
    *protocol = "Bluetooth LE";
    if (has_uuid(b, 0xFFF6)) { *kind = "Matter device waiting to be set up"; *protocol = "Bluetooth LE (Matter setup)"; return; }
    if (has_uuid(b, 0x1827)) { *kind = "Bluetooth Mesh light waiting to be set up"; *protocol = "Bluetooth Mesh"; return; }
    if (has_uuid(b, 0xFCD2)) { *kind = "BTHome sensor"; return; }
    if (has_uuid(b, 0xFE95)) { *kind = "Xiaomi device"; return; }
    if (has_uuid(b, 0xFEED) || has_uuid(b, 0xFEEC)) { *kind = "Tile tracker"; return; }
    if (has_uuid(b, 0xFD6F)) { *kind = "Phone (exposure notifications)"; return; }
    if (has_uuid(b, 0xFE2C)) { *kind = "Google Fast Pair device (earbuds, speaker)"; return; }
    if (has_uuid(b, 0xFEAA)) { *kind = "Eddystone beacon"; return; }
    if (has_uuid(b, 0xFE9F)) { *kind = "Google device"; return; }
    if (has_uuid(b, 0xFE07)) { *kind = "Sonos speaker"; return; }
    switch (b->company) {
    case 0x004C:
        switch (b->mfg_len ? b->mfg[0] : 0) {
        case 0x02: *kind = "iBeacon"; return;
        case 0x07: *kind = "AirPods / Beats"; return;
        case 0x09: *kind = "Apple TV / AirPlay"; return;
        case 0x10: *kind = "iPhone, iPad, Mac or Watch"; return;
        case 0x12: *kind = "Find My beacon (AirTag or Apple device)"; return;
        default: *kind = "Apple device"; return;
        }
    case 0x0006: *kind = "Windows PC or Microsoft device"; return;
    case 0x0171: *kind = "Amazon device (Echo, Fire TV, Ring)"; return;
    case 0x00E0: *kind = "Google device"; return;
    case 0x0075: *kind = "Samsung device"; return;
    case 0x0087: *kind = "Garmin watch or device"; return;
    case 0x02E5: *kind = "ESP32 device"; return;
    default: break;
    }
    const char *c = netscan_ble_company(b->company);
    const char *v = !c && !b->random ? netscan_vendor(b->addr) : NULL;
    if (v && !strncmp(v, "Espressif", 9)) v = "ESP32 device";
    *kind = c ? c : v ? v : b->name[0] ? "Named device" : "Unknown";
}

void netscan_host_guess(const netscan_result_t *r, const netscan_host_t *h, const char **kind, const char **protocol)
{
    const char *v = h->has_mac ? netscan_vendor(h->mac) : NULL;
    bool amazon = v && !strcmp(v, "Amazon"), apple = v && !strcmp(v, "Apple");
    *protocol = "Wi-Fi / Ethernet";
    if (!memcmp(h->ip, r->self_ip, 4)) { *kind = "EspDomo (this hub)"; return; }
    if (!memcmp(h->ip, r->gateway, 4)) { *kind = "Router"; return; }
    if (host_has_service(h, "matter")) *protocol = "Wi-Fi + Matter";
    if (has_port(h, 6668)) { *kind = "Tuya / Smart Life device"; *protocol = "Wi-Fi (Tuya local)"; return; }
    if (has_port(h, 9999)) { *kind = "TP-Link Kasa device"; *protocol = "Wi-Fi (Kasa local)"; return; }
    if (has_port(h, 3480)) { *kind = "Vera hub"; *protocol = "Wi-Fi / Ethernet + Z-Wave"; return; }
    if (has_port(h, 8123)) { *kind = "Home Assistant"; return; }
    if (has_port(h, 4070) && has_port(h, 55443)) { *kind = "Amazon Echo"; return; }
    if ((amazon || host_has_service(h, "amzn-wplay")) && (has_port(h, 8009) || has_port(h, 7000))) { *kind = "Amazon Fire TV"; return; }
    if (has_port(h, 8009) || host_has_service(h, "googlecast")) { *kind = "Google Cast device (Chromecast, Nest, TV)"; return; }
    if (has_port(h, 62078)) { *kind = "iPhone or iPad"; return; }
    if (host_has_service(h, "hap")) { *kind = "HomeKit accessory"; return; }
    if (has_port(h, 7000) || host_has_service(h, "airplay")) { *kind = apple ? "Mac or Apple TV" : "AirPlay receiver"; return; }
    if (has_port(h, 554)) { *kind = "Camera (video stream)"; return; }
    if (has_port(h, 631) || has_port(h, 9100) || host_has_service(h, "ipp")) { *kind = "Printer"; return; }
    if (host_has_service(h, "esphomelib")) { *kind = "ESPHome device"; return; }
    if (host_has_service(h, "shelly")) { *kind = "Shelly device"; return; }
    if (host_has_service(h, "tasmota")) { *kind = "Tasmota device"; return; }
    if (host_has_service(h, "hue")) { *kind = "Philips Hue bridge"; *protocol = "Wi-Fi / Ethernet + Zigbee"; return; }
    if (host_has_service(h, "sonos")) { *kind = "Sonos speaker"; return; }
    if (has_port(h, 1883)) { *kind = "MQTT broker"; return; }
    if (v && strcmp(v, "Private address")) { *kind = v; return; }
    if (v) { *kind = "Phone, tablet or laptop (private address)"; return; }
    if (has_port(h, 80) || has_port(h, 443)) { *kind = "Device with a web page"; return; }
    *kind = "Unknown";
}

const char *netscan_host_add(const netscan_result_t *r, const netscan_host_t *h)
{
    if (!memcmp(h->ip, r->self_ip, 4) || !memcmp(h->ip, r->gateway, 4)) return NULL;
    const char *v = h->has_mac ? netscan_vendor(h->mac) : NULL;
    if (has_port(h, 9999)) return "kasa";
    if (host_has_service(h, "tasmota")) return "tasmota";
    if (host_has_service(h, "shelly")) return "shelly";
    if (has_port(h, 6668)) return "tuya";
    if (host_has_service(h, "esphomelib")) return "esphome";
    if (host_has_service(h, "hue")) return "hue";
    if (has_port(h, 3480) || has_port(h, 8123)) return NULL; /* other hubs */
    if (has_port(h, 554)) return "camera";
    if (host_has_service(h, "matter")) {
        /* Echos, Cast speakers and Apple TVs announce Matter as controllers: not devices to add */
        const char *kind, *proto;
        netscan_host_guess(r, h, &kind, &proto);
        bool controller = has_port(h, 4070) || has_port(h, 8009) || has_port(h, 7000) ||
                          (v && (!strcmp(v, "Amazon") || !strcmp(v, "Apple") || !strncmp(v, "Google", 6))) ||
                          strstr(kind, "Echo") || strstr(kind, "Cast") || strstr(kind, "Apple TV");
        return controller ? NULL : "matter";
    }
    /* a phone: answers like an iPhone, or uses a private (per-network) address and isn't
     * a TV, speaker or printer */
    if (has_port(h, 62078)) return "presence";
    if (v && !strcmp(v, "Private address") && !has_port(h, 8009) && !has_port(h, 7000) &&
        !has_port(h, 631) && !has_port(h, 9100) && !h->services[0]) {
        return "presence";
    }
    return NULL;
}

const char *netscan_ble_add(const netscan_ble_t *b)
{
    if (has_uuid(b, 0x1827)) return "mesh_light";
    if (has_uuid(b, 0xFFF6)) return "matter";
    return NULL;
}

static void ip_str(const uint8_t ip[4], char *buf, size_t len)
{
    snprintf(buf, len, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

static void mac_str(const uint8_t m[6], char *buf, size_t len)
{
    snprintf(buf, len, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static int cmp_ip(const void *a, const void *b)
{
    const netscan_host_t *x = a, *y = b;
    return memcmp(x->ip, y->ip, 4);
}

static int cmp_ap(const void *a, const void *b)
{
    return ((const netscan_ap_t *)b)->rssi - ((const netscan_ap_t *)a)->rssi;
}

static int cmp_ble(const void *a, const void *b)
{
    return ((const netscan_ble_t *)b)->rssi - ((const netscan_ble_t *)a)->rssi;
}

static void err_field(cJSON *errs, const char *key, const char *msg)
{
    if (msg[0]) cJSON_AddStringToObject(errs, key, msg);
}

char *netscan_json(const netscan_result_t *r) { return netscan_json_ex(r, NULL, NULL); }

char *netscan_json_ex(const netscan_result_t *r, netscan_known_fn known, void *ctx)
{
    static const char *const AUTH[] = {"open", "WEP", "WPA", "WPA2", "WPA/WPA2", "WPA3", "WPA2/WPA3", "enterprise"};
    char buf[24];
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "running", r->running);
    cJSON_AddStringToObject(o, "phase", r->phase);
    if (r->started) cJSON_AddNumberToObject(o, "started", r->started);
    if (r->finished) cJSON_AddNumberToObject(o, "finished", r->finished);

    netscan_host_t *hosts = r->n_hosts ? malloc(sizeof(*hosts) * r->n_hosts) : NULL;
    int nh = hosts ? r->n_hosts : 0;
    if (nh) memcpy(hosts, r->hosts, sizeof(*hosts) * nh);
    if (nh) qsort(hosts, nh, sizeof(*hosts), cmp_ip);
    cJSON *ha = cJSON_AddArrayToObject(o, "hosts");
    for (int i = 0; i < nh; i++) {
        const netscan_host_t *h = &hosts[i];
        const char *kind, *proto;
        netscan_host_guess(r, h, &kind, &proto);
        cJSON *x = cJSON_CreateObject();
        ip_str(h->ip, buf, sizeof(buf));
        cJSON_AddStringToObject(x, "ip", buf);
        if (h->has_mac) {
            mac_str(h->mac, buf, sizeof(buf));
            cJSON_AddStringToObject(x, "mac", buf);
            const char *v = netscan_vendor(h->mac);
            if (v) cJSON_AddStringToObject(x, "vendor", v);
        }
        if (h->name[0]) cJSON_AddStringToObject(x, "name", h->name);
        cJSON_AddStringToObject(x, "kind", kind);
        cJSON_AddStringToObject(x, "protocol", proto);
        cJSON *ports = cJSON_AddArrayToObject(x, "ports");
        for (unsigned k = 0; k < NETSCAN_PORT_COUNT; k++) {
            if ((h->ports >> k) & 1) cJSON_AddItemToArray(ports, cJSON_CreateNumber(NETSCAN_PORTS[k]));
        }
        if (h->services[0]) cJSON_AddStringToObject(x, "services", h->services);
        const char *add = netscan_host_add(r, h);
        if (add) {
            cJSON_AddStringToObject(x, "add", add);
            char ip[16], mac[18] = "";
            ip_str(h->ip, ip, sizeof(ip));
            if (h->has_mac) mac_str(h->mac, mac, sizeof(mac));
            if (known && known(add, ip, mac, ctx)) cJSON_AddBoolToObject(x, "known", true);
        }
        cJSON_AddItemToArray(ha, x);
    }
    free(hosts);

    netscan_ap_t *aps = r->n_aps ? malloc(sizeof(*aps) * r->n_aps) : NULL;
    int na = aps ? r->n_aps : 0;
    if (na) memcpy(aps, r->aps, sizeof(*aps) * na);
    if (na) qsort(aps, na, sizeof(*aps), cmp_ap);
    cJSON *wa = cJSON_AddArrayToObject(o, "wifi");
    for (int i = 0; i < na; i++) {
        const netscan_ap_t *a = &aps[i];
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "ssid", a->ssid);
        mac_str(a->bssid, buf, sizeof(buf));
        cJSON_AddStringToObject(x, "bssid", buf);
        const char *v = netscan_vendor(a->bssid);
        if (v) cJSON_AddStringToObject(x, "vendor", v);
        cJSON_AddNumberToObject(x, "rssi", a->rssi);
        cJSON_AddNumberToObject(x, "channel", a->channel);
        cJSON_AddStringToObject(x, "security", a->auth < 8 ? AUTH[a->auth] : "other");
        if (a->connected) cJSON_AddBoolToObject(x, "connected", true);
        cJSON_AddItemToArray(wa, x);
    }
    free(aps);

    netscan_ble_t *ble = r->n_ble ? malloc(sizeof(*ble) * r->n_ble) : NULL;
    int nb = ble ? r->n_ble : 0;
    if (nb) memcpy(ble, r->ble, sizeof(*ble) * nb);
    if (nb) qsort(ble, nb, sizeof(*ble), cmp_ble);
    cJSON *ba = cJSON_AddArrayToObject(o, "bluetooth");
    for (int i = 0; i < nb; i++) {
        const netscan_ble_t *b = &ble[i];
        const char *kind, *proto;
        netscan_ble_guess(b, &kind, &proto);
        cJSON *x = cJSON_CreateObject();
        mac_str(b->addr, buf, sizeof(buf));
        cJSON_AddStringToObject(x, "address", buf);
        if (b->random) cJSON_AddBoolToObject(x, "random", true);
        cJSON_AddNumberToObject(x, "rssi", b->rssi);
        if (b->name[0]) cJSON_AddStringToObject(x, "name", b->name);
        const char *c = netscan_ble_company(b->company);
        if (c) cJSON_AddStringToObject(x, "maker", c);
        else if (!b->random) {
            const char *v = netscan_vendor(b->addr);
            if (v) cJSON_AddStringToObject(x, "maker", v);
        }
        cJSON_AddStringToObject(x, "kind", kind);
        cJSON_AddStringToObject(x, "protocol", proto);
        const char *add = netscan_ble_add(b);
        if (add) cJSON_AddStringToObject(x, "add", add);
        if (b->n_uuids) {
            cJSON *u = cJSON_AddArrayToObject(x, "uuids");
            for (int k = 0; k < b->n_uuids; k++) {
                snprintf(buf, sizeof(buf), "%04x", b->uuids[k]);
                cJSON_AddItemToArray(u, cJSON_CreateString(buf));
            }
        }
        cJSON_AddItemToArray(ba, x);
    }
    free(ble);

    cJSON *errs = cJSON_AddObjectToObject(o, "errors");
    err_field(errs, "network", r->error_network);
    err_field(errs, "wifi", r->error_wifi);
    err_field(errs, "bluetooth", r->error_bluetooth);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}
