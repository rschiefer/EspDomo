/* What is around the hub: devices on the home network (ARP sweep, a few TCP ports, mDNS
 * names), nearby Wi-Fi networks, and Bluetooth LE devices. Runs in its own task on
 * request; components/netscan names and classifies what it finds. */
#include "scan.h"
#include "tuya.h"
#include "cJSON.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/etharp.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "lwip/priv/tcpip_priv.h"
#include "lwip/tcpip.h"
#include "mdns.h"
#include "lan.h"
#include "cam.h"
#include "kasa.h"
#include "netplug.h"
#include "mesh.h"
#include "netscan.h"
#include "notify.h"
#include "presence.h"
#include "storage.h"
#include "zw_driver.h"

#if CONFIG_BT_NIMBLE_ENABLED
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#endif

static const char *TAG = "scan";

static netscan_result_t *s_res;
static SemaphoreHandle_t s_lock;
static bool s_want_net, s_want_wifi, s_want_ble;

#define LOCK() xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)

static void set_phase(const char *p)
{
    LOCK();
    strlcpy(s_res->phase, p, sizeof(s_res->phase));
    UNLOCK();
}

static uint32_t now_unix(void)
{
    time_t t = time(NULL);
    return t > 1600000000 ? (uint32_t)t : 0;
}

/* ---- network: ARP sweep (lan.c) ---- */

static void be_bytes(uint32_t ip, uint8_t out[4]) { lan_be_bytes(ip, out); }

static void sweep_found(const lan_entry_t *e, void *ctx)
{
    uint8_t b[4];
    be_bytes(e->ip, b);
    LOCK();
    netscan_host_t *h = netscan_host(s_res, b);
    if (h) {
        memcpy(h->mac, e->mac, 6);
        h->has_mac = true;
    }
    UNLOCK();
}

/* ---- network: TCP ports ---- */

static uint32_t probe_ports(uint32_t ip_host)
{
    uint32_t open = 0;
    const unsigned PAR = 4;
    for (unsigned base = 0; base < NETSCAN_PORT_COUNT; base += PAR) {
        int fds[4] = {-1, -1, -1, -1};
        for (unsigned k = 0; k < PAR && base + k < NETSCAN_PORT_COUNT; k++) {
            int s = socket(AF_INET, SOCK_STREAM, 0);
            if (s < 0) break;
            fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
            /* close with a reset: no connection left waiting (TIME_WAIT) in scarce internal RAM */
            struct linger lg = {.l_onoff = 1, .l_linger = 0};
            setsockopt(s, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
            struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(NETSCAN_PORTS[base + k])};
            a.sin_addr.s_addr = htonl(ip_host);
            int r = connect(s, (struct sockaddr *)&a, sizeof(a));
            if (r == 0) {
                open |= 1u << (base + k);
                close(s);
            } else if (errno == EINPROGRESS) {
                fds[k] = s;
            } else {
                close(s);
            }
        }
        TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(800);
        for (;;) {
            fd_set w;
            FD_ZERO(&w);
            int maxfd = -1;
            for (unsigned k = 0; k < PAR; k++) {
                if (fds[k] >= 0) { FD_SET(fds[k], &w); if (fds[k] > maxfd) maxfd = fds[k]; }
            }
            TickType_t t = xTaskGetTickCount();
            if (maxfd < 0 || t >= end) break;
            uint32_t ms = pdTICKS_TO_MS(end - t);
            struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
            if (select(maxfd + 1, NULL, &w, NULL, &tv) <= 0) break;
            for (unsigned k = 0; k < PAR; k++) {
                if (fds[k] < 0 || !FD_ISSET(fds[k], &w)) continue;
                int err = 0;
                socklen_t l = sizeof(err);
                getsockopt(fds[k], SOL_SOCKET, SO_ERROR, &err, &l);
                if (!err) open |= 1u << (base + k);
                close(fds[k]);
                fds[k] = -1;
            }
        }
        for (unsigned k = 0; k < PAR; k++) {
            if (fds[k] >= 0) close(fds[k]);
        }
    }
    return open;
}

/* ---- network: mDNS names ---- */

static bool hexish(const char *s)
{
    int hex = 0, n = 0;
    for (; *s; s++, n++) {
        if ((*s >= '0' && *s <= '9') || (*s >= 'A' && *s <= 'F') || (*s >= 'a' && *s <= 'f') || *s == '-') hex++;
    }
    return n && hex == n;
}

static void mdns_names(uint32_t first, int count)
{
    static const char *const SVCS[] = {"_airplay", "_googlecast", "_matter", "_ipp", "_hap", "_amzn-wplay", "_hue",
                                       "_sonos", "_spotify-connect", "_esphomelib", "_shelly", "_home-assistant"};
    for (size_t i = 0; i < sizeof(SVCS) / sizeof(SVCS[0]); i++) {
        mdns_result_t *res = NULL;
        if (mdns_query_ptr(SVCS[i], "_tcp", 1500, 24, &res) != ESP_OK) continue;
        LOCK();
        for (mdns_result_t *r = res; r; r = r->next) {
            esp_ip_addr_t looked = {0};
            mdns_ip_addr_t one = {.addr = looked, .next = NULL};
            mdns_ip_addr_t *addrs = r->addr;
            if (!addrs && r->hostname) { /* the answer named the host but left out its address */
                esp_ip4_addr_t a4;
                UNLOCK();
                bool ok = mdns_query_a(r->hostname, 1000, &a4) == ESP_OK;
                LOCK();
                if (ok) {
                    one.addr.type = ESP_IPADDR_TYPE_V4;
                    one.addr.u_addr.ip4.addr = a4.addr;
                    addrs = &one;
                }
            }
            for (mdns_ip_addr_t *a = addrs; a; a = a->next) {
                if (a->addr.type != ESP_IPADDR_TYPE_V4) continue;
                uint32_t ip = lwip_ntohl(a->addr.u_addr.ip4.addr);
                if (ip < first || ip >= first + (uint32_t)count) continue;
                uint8_t b[4];
                be_bytes(ip, b);
                netscan_host_t *h = netscan_host(s_res, b);
                if (!h) continue;
                netscan_host_add_service(h, SVCS[i] + 1);
                const char *name = NULL;
                for (size_t t = 0; t < r->txt_count; t++) {
                    if (!strcmp(r->txt[t].key, "fn") && r->txt[t].value && r->txt[t].value[0]) name = r->txt[t].value;
                }
                if (!name && r->instance_name && !hexish(r->instance_name)) name = r->instance_name;
                /* Amazon and Spotify instance names are ids or "SpotifyConnect #2", not names */
                if (!strcmp(SVCS[i], "_amzn-wplay") || !strcmp(SVCS[i], "_spotify-connect") || !strcmp(SVCS[i], "_matter")) name = NULL;
                if (name && !h->name[0]) snprintf(h->name, sizeof(h->name), "%s", name);
            }
        }
        UNLOCK();
        mdns_query_results_free(res);
    }
}

/* a web page and nothing that says it's something else (TV, printer, camera, other plug...) */
static bool web_relay_candidate(const netscan_host_t *h)
{
    static const uint16_t OTHER[] = {443, 554, 631, 3480, 4070, 6668, 7000, 8009, 8123, 9100, 9999, 55443, 62078};
    bool web = false;
    for (unsigned k = 0; k < NETSCAN_PORT_COUNT; k++) {
        if (!((h->ports >> k) & 1)) continue;
        if (NETSCAN_PORTS[k] == 80) web = true;
        for (size_t o = 0; o < sizeof(OTHER) / sizeof(OTHER[0]); o++)
            if (NETSCAN_PORTS[k] == OTHER[o]) return false;
    }
    if (!web) return false;
    static const char *const NOT[] = {"googlecast", "airplay", "ipp", "hap", "hue", "sonos", "esphomelib", "home-assistant", "amzn-wplay"};
    for (size_t i = 0; i < sizeof(NOT) / sizeof(NOT[0]); i++)
        if (strstr(h->services, NOT[i])) return false;
    return true;
}

static void scan_network(void)
{
    lan_info_t li;
    if (!lan_info(&li)) {
        LOCK();
        snprintf(s_res->error_network, sizeof(s_res->error_network), "not connected to the home network");
        UNLOCK();
        return;
    }
    uint32_t ip = li.ip, gw = li.gw, first = li.first;
    int count = li.count;
    LOCK();
    be_bytes(ip, s_res->self_ip);
    be_bytes(gw, s_res->gateway);
    netscan_host(s_res, s_res->self_ip);
    UNLOCK();
    set_phase("finding devices");
    lan_lock();
    lan_entry_t known[10];
    int nk = lan_arp_read(li.netif, known, 10); /* what the table already knows */
    for (int i = 0; i < nk; i++)
        if (known[i].ip >= first && known[i].ip < first + (uint32_t)count) sweep_found(&known[i], NULL);
    lan_arp_sweep(li.netif, first, count, 2, sweep_found, NULL); /* twice: sleeping phones */
    lan_unlock();
    set_phase("looking up names");
    mdns_names(first, count);
    /* the hub's own address */
    LOCK();
    for (int i = 0; i < s_res->n_hosts; i++) {
        if (!memcmp(s_res->hosts[i].ip, s_res->self_ip, 4)) {
            esp_wifi_get_mac(WIFI_IF_STA, s_res->hosts[i].mac);
            s_res->hosts[i].has_mac = true;
        }
    }
    int n = s_res->n_hosts;
    UNLOCK();
    for (int i = 0; i < n; i++) {
        char ph[48];
        snprintf(ph, sizeof(ph), "checking %d of %d", (i + 1) & 0xFF, n & 0xFF);
        set_phase(ph);
        LOCK();
        uint8_t b[4];
        memcpy(b, s_res->hosts[i].ip, 4);
        UNLOCK();
        uint32_t h = (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
        if (h == ip) continue;
        uint32_t open = probe_ports(h);
        LOCK();
        s_res->hosts[i].ports = open;
        bool web_only = h != gw && web_relay_candidate(&s_res->hosts[i]);
        UNLOCK();
        if (web_only) { /* a Tasmota or Shelly relay answers on its web page */
            char ip_s[16], name[48];
            snprintf(ip_s, sizeof(ip_s), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
            const char *what = netplug_probe(ip_s, name, sizeof(name));
            if (what) {
                LOCK();
                netscan_host_add_service(&s_res->hosts[i], what);
                if (name[0] && !s_res->hosts[i].name[0])
                    snprintf(s_res->hosts[i].name, sizeof(s_res->hosts[i].name), "%s", name);
                UNLOCK();
            }
        }
    }
}

/* ---- Wi-Fi networks ---- */

static uint8_t auth_code(wifi_auth_mode_t m)
{
    switch (m) {
    case WIFI_AUTH_OPEN: return 0;
    case WIFI_AUTH_WEP: return 1;
    case WIFI_AUTH_WPA_PSK: return 2;
    case WIFI_AUTH_WPA2_PSK: return 3;
    case WIFI_AUTH_WPA_WPA2_PSK: return 4;
    case WIFI_AUTH_WPA3_PSK: return 5;
    case WIFI_AUTH_WPA2_WPA3_PSK: return 6;
    case WIFI_AUTH_WPA2_ENTERPRISE:
    case WIFI_AUTH_WPA3_ENTERPRISE:
    case WIFI_AUTH_WPA2_WPA3_ENTERPRISE: return 7;
    default: return 8;
    }
}

static void scan_wifi(void)
{
    set_phase("Wi-Fi networks");
    wifi_scan_config_t cfg = {.show_hidden = true};
    esp_err_t e = esp_wifi_scan_start(&cfg, true);
    if (e != ESP_OK) {
        LOCK();
        snprintf(s_res->error_wifi, sizeof(s_res->error_wifi), "scan failed: %s", esp_err_to_name(e));
        UNLOCK();
        return;
    }
    uint16_t n = NETSCAN_MAX_AP;
    wifi_ap_record_t *recs = heap_caps_calloc(n, sizeof(*recs), MALLOC_CAP_SPIRAM);
    if (!recs) { esp_wifi_clear_ap_list(); return; }
    esp_wifi_scan_get_ap_records(&n, recs);
    wifi_ap_record_t cur;
    bool have = esp_wifi_sta_get_ap_info(&cur) == ESP_OK;
    LOCK();
    s_res->n_aps = 0;
    for (int i = 0; i < n && s_res->n_aps < NETSCAN_MAX_AP; i++) {
        netscan_ap_t *a = &s_res->aps[s_res->n_aps++];
        memset(a, 0, sizeof(*a));
        memcpy(a->ssid, recs[i].ssid, sizeof(a->ssid) - 1);
        memcpy(a->bssid, recs[i].bssid, 6);
        a->rssi = recs[i].rssi;
        a->channel = recs[i].primary;
        a->auth = auth_code(recs[i].authmode);
        a->connected = have && !memcmp(cur.bssid, recs[i].bssid, 6);
    }
    UNLOCK();
    free(recs);
}

/* ---- Bluetooth LE ---- */

#if CONFIG_BT_NIMBLE_ENABLED
static SemaphoreHandle_t s_ble_sync, s_ble_done;

static void ble_on_sync(void) { xSemaphoreGive(s_ble_sync); }

static void ble_host_task(void *p)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static int ble_gap_cb(struct ble_gap_event *ev, void *arg)
{
    if (ev->type == BLE_GAP_EVENT_DISC) {
        uint8_t a[6];
        for (int i = 0; i < 6; i++) a[i] = ev->disc.addr.val[5 - i];
        LOCK();
        netscan_ble_t *b = netscan_ble(s_res, a, ev->disc.addr.type != BLE_ADDR_PUBLIC);
        if (b) {
            b->rssi = ev->disc.rssi;
            if (ev->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND || ev->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND)
                b->connectable = true;
            netscan_ble_parse(b, ev->disc.data, ev->disc.length_data);
            if (b->seen < 0xFFFF) b->seen++;
        }
        UNLOCK();
    } else if (ev->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        xSemaphoreGive(s_ble_done);
    }
    return 0;
}

static void ble_error(const char *what, int rc)
{
    LOCK();
    snprintf(s_res->error_bluetooth, sizeof(s_res->error_bluetooth), "%s (%d)", what, rc);
    UNLOCK();
}

/* the same, through the running Bluetooth Mesh stack */
static void mesh_adv(const uint8_t a[6], bool random, bool connectable, int8_t rssi, const uint8_t *data, int len, void *ctx)
{
    LOCK();
    netscan_ble_t *b = netscan_ble(s_res, a, random);
    if (b) {
        b->rssi = rssi;
        if (connectable) b->connectable = true;
        netscan_ble_parse(b, data, len);
        if (b->seen < 0xFFFF) b->seen++;
    }
    UNLOCK();
}

static void scan_ble(void)
{
    set_phase("Bluetooth");
    mesh_bt_lock();
    if (mesh_running()) {
        mesh_bt_unlock();
        if (!mesh_ble_scan(mesh_adv, NULL, 10000)) ble_error("Bluetooth scan failed", 0);
        return;
    }
    if (!s_ble_sync) s_ble_sync = xSemaphoreCreateBinary();
    if (!s_ble_done) s_ble_done = xSemaphoreCreateBinary();
    xSemaphoreTake(s_ble_sync, 0);
    xSemaphoreTake(s_ble_done, 0);
    ESP_LOGI(TAG, "bluetooth on; heap %u internal", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    esp_err_t e = nimble_port_init();
    if (e != ESP_OK) { ble_error("Bluetooth would not start", e); mesh_bt_unlock(); return; }
    ble_hs_cfg.sync_cb = ble_on_sync;
    nimble_port_freertos_init(ble_host_task);
    if (xSemaphoreTake(s_ble_sync, pdMS_TO_TICKS(5000)) != pdTRUE) {
        ble_error("Bluetooth did not get ready", 0);
    } else {
        uint8_t own;
        int rc = ble_hs_id_infer_auto(0, &own);
        struct ble_gap_disc_params dp = {.itvl = 0x60, .window = 0x30, .passive = 0, .filter_duplicates = 0};
        if (!rc) rc = ble_gap_disc(own, 10000, &dp, ble_gap_cb, NULL);
        if (rc) ble_error("Bluetooth scan failed", rc);
        else xSemaphoreTake(s_ble_done, pdMS_TO_TICKS(13000));
        ESP_LOGI(TAG, "bluetooth scan done; heap %u internal", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
    nimble_port_stop();
    nimble_port_deinit();
    mesh_bt_unlock();
}
#else
static void scan_ble(void)
{
    LOCK();
    snprintf(s_res->error_bluetooth, sizeof(s_res->error_bluetooth), "Bluetooth is not in this firmware");
    UNLOCK();
}
#endif

/* ---- discovery: new devices the hub could add ---- */

/* already in EspDomo? (netscan_known_fn) */
static bool known(const char *add, const char *ip, const char *mac, void *ctx)
{
    (void)ctx;
    if (!strcmp(add, "kasa")) return kasa_knows(ip, mac);
    if (!strcmp(add, "tasmota") || !strcmp(add, "shelly")) return netplug_knows(ip, mac);
    if (!strcmp(add, "camera")) return cam_knows(ip, mac);
    if (!strcmp(add, "tuya")) return tuya_knows(ip);
    if (!strcmp(add, "presence")) return mac[0] && presence_knows(mac);
    return false;
}

#define DISC_NS "disc"
#define SEEN_MAX 64 /* hardware addresses already told about, newest last */

/* Runs in the driver task after each scan: one notification for devices the hub can add that it
 * hasn't told about before. Phones are left to the Add device list (no notification). */
static void discover_fn(zw_ctrl_t *c, void *arg)
{
    (void)c;
    (void)arg;
    static char seen[SEEN_MAX * 13 + 1]; /* "aabbccddeeff," x n (driver task only) */
    if (storage_get_str(DISC_NS, "seen", seen, sizeof(seen)) != ESP_OK) seen[0] = 0;
    static char what[160], one_name[48]; /* driver task only: its stack is tight */
    what[0] = one_name[0] = 0;
    int n_new = 0;
    bool changed = false;
    LOCK();
    for (int i = 0; i < s_res->n_hosts + s_res->n_ble; i++) {
        const char *add, *label;
        char key[13], ip[16] = "", mac[18] = "";
        const char *name = "";
        if (i < s_res->n_hosts) {
            const netscan_host_t *h = &s_res->hosts[i];
            add = netscan_host_add(s_res, h);
            if (!add || !h->has_mac) continue;
            snprintf(ip, sizeof(ip), "%u.%u.%u.%u", h->ip[0], h->ip[1], h->ip[2], h->ip[3]);
            const uint8_t *m = h->mac;
            snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
            snprintf(key, sizeof(key), "%02x%02x%02x%02x%02x%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
            name = h->name;
        } else {
            const netscan_ble_t *b = &s_res->ble[i - s_res->n_hosts];
            add = netscan_ble_add(b);
            if (!add) continue;
            const uint8_t *m = b->addr;
            snprintf(key, sizeof(key), "%02x%02x%02x%02x%02x%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
        }
        if (!strcmp(add, "kasa")) label = "a TP-Link Kasa plug";
        else if (!strcmp(add, "camera")) label = "a camera";
        else if (!strcmp(add, "tasmota")) label = "a Tasmota device";
        else if (!strcmp(add, "shelly")) label = "a Shelly device";
        else if (!strcmp(add, "mesh_light")) label = "a Bluetooth light";
        else continue; /* phones, and kinds the hub can't add yet */
        if (ip[0] && known(add, ip, mac, NULL)) continue;
        if (strstr(seen, key)) continue;
        /* remember it (dropping the oldest when full) */
        size_t len = strlen(seen);
        if (len + 13 >= sizeof(seen)) {
            memmove(seen, seen + 13, len - 13 + 1);
            len -= 13;
        }
        snprintf(seen + len, sizeof(seen) - len, "%s,", key);
        changed = true;
        if (n_new++ < 3) {
            size_t wl = strlen(what);
            snprintf(what + wl, sizeof(what) - wl, "%s%s", wl ? ", " : "", label);
        }
        if (n_new == 1) snprintf(one_name, sizeof(one_name), "%s", name);
    }
    UNLOCK();
    if (changed) storage_set_str(DISC_NS, "seen", seen);
    if (!n_new) return;
    static char msg[320];
    if (n_new == 1) {
        snprintf(msg, sizeof(msg), "Found %s%s%s%s. Press + Add device on the dashboard to add it.", what,
                 one_name[0] ? " (" : "", one_name, one_name[0] ? ")" : "");
    } else {
        snprintf(msg, sizeof(msg), "Found %d devices the hub can add: %s%s. Press + Add device on the dashboard.", n_new,
                 what, n_new > 3 ? " and more" : "");
    }
    ESP_LOGI(TAG, "%s", msg);
    notify_send(n_new == 1 ? "New device found" : "New devices found", msg);
}

/* the quiet network-only scan: 2 minutes after start, then every 6 hours. Its own small task,
 * stack in PSRAM (it never writes flash): the timer task's 2 KB stack is too small for starting
 * a scan. */
static void autoscan_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(120 * 1000));
    for (;;) {
        if (hubscan_start(true, false, false) == ESP_OK) ESP_LOGI(TAG, "looking for new devices");
        /* an hour at a time: pdMS_TO_TICKS(6 h) overflows 32-bit ticks at 1000 Hz and came out as ~2 min */
        for (int h = 0; h < 6; h++) vTaskDelay(pdMS_TO_TICKS(3600 * 1000));
    }
}

esp_err_t hubscan_auto_start(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    return xTaskCreatePinnedToCoreWithCaps(autoscan_task, "autoscan", 3072, NULL, 2, NULL, tskNO_AFFINITY,
                                           MALLOC_CAP_SPIRAM) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ---- task and API ---- */

static void hubscan_task(void *arg)
{
    /* Bluetooth first: starting it needs the most internal RAM, best before the network part */
    if (s_want_ble) scan_ble();
    if (s_want_wifi) scan_wifi();
    if (s_want_net) scan_network();
    LOCK();
    s_res->running = false;
    s_res->finished = now_unix();
    snprintf(s_res->phase, sizeof(s_res->phase), "done");
    ESP_LOGI(TAG, "done: %d devices, %d networks, %d bluetooth", s_res->n_hosts, s_res->n_aps, s_res->n_ble);
    UNLOCK();
    /* tell about new devices: notifying writes flash, which this task (PSRAM stack) must not */
    zw_driver_post(discover_fn, NULL);
    vTaskDeleteWithCaps(NULL); /* the stack is in PSRAM: this task never writes flash */
}

esp_err_t hubscan_start(bool network, bool wifi, bool bluetooth)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_res) s_res = heap_caps_calloc(1, sizeof(*s_res), MALLOC_CAP_SPIRAM);
    if (!s_lock || !s_res) return ESP_ERR_NO_MEM;
    LOCK();
    if (s_res->running) { UNLOCK(); return ESP_ERR_INVALID_STATE; }
    memset(s_res, 0, sizeof(*s_res));
    s_res->running = true;
    s_res->started = now_unix();
    snprintf(s_res->phase, sizeof(s_res->phase), "starting");
    UNLOCK();
    s_want_net = network;
    s_want_wifi = wifi;
    s_want_ble = bluetooth;
    if (xTaskCreatePinnedToCoreWithCaps(hubscan_task, "scan", 6144, NULL, 3, NULL, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        LOCK();
        s_res->running = false;
        UNLOCK();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

char *hubscan_json(void)
{
    if (!s_lock || !s_res) return strdup("{\"running\":false,\"phase\":\"\",\"hosts\":[],\"wifi\":[],\"bluetooth\":[],\"errors\":{}}");
    LOCK();
    char *s = netscan_json_ex(s_res, known, NULL);
    UNLOCK();
    /* what Tuya devices said in their broadcasts (tuya.c): their id, and the product when known */
    cJSON *o = s ? cJSON_Parse(s) : NULL;
    cJSON *h, *hosts = cJSON_GetObjectItemCaseSensitive(o, "hosts");
    bool changed = false;
    cJSON_ArrayForEach(h, hosts)
    {
        const cJSON *ip = cJSON_GetObjectItemCaseSensitive(h, "ip");
        tuya_found_t f;
        if (!cJSON_IsString(ip) || !tuya_lookup(ip->valuestring, &f)) continue;
        cJSON *t = cJSON_AddObjectToObject(h, "tuya");
        cJSON_AddStringToObject(t, "id", f.id);
        cJSON_AddStringToObject(t, "product", f.product);
        cJSON_AddStringToObject(t, "version", f.version);
        const char *name = tuya_product_name(f.product);
        if (name) {
            cJSON_DeleteItemFromObjectCaseSensitive(h, "kind");
            cJSON_AddStringToObject(h, "kind", name);
        }
        changed = true;
    }
    if (changed) {
        char *n = cJSON_PrintUnformatted(o);
        if (n) {
            free(s);
            s = n;
        }
    }
    cJSON_Delete(o);
    return s;
}

bool hubscan_running(void)
{
    if (!s_lock || !s_res) return false;
    LOCK();
    bool r = s_res->running;
    UNLOCK();
    return r;
}

void hubscan_addresses(void (*cb)(const uint8_t mac[6], uint32_t ip, void *ctx), void *ctx)
{
    if (!s_lock || !s_res) return;
    LOCK();
    for (int i = 0; i < s_res->n_hosts; i++) {
        const netscan_host_t *h = &s_res->hosts[i];
        if (!h->has_mac) continue;
        cb(h->mac, (uint32_t)h->ip[0] << 24 | (uint32_t)h->ip[1] << 16 | (uint32_t)h->ip[2] << 8 | h->ip[3], ctx);
    }
    UNLOCK();
}
