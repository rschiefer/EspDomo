#include "mqtt.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_random.h"
#include "mosq_broker.h"
#include "mqtt_client.h"
#include "hub_mqtt.h"
#include "hub_provider.h"
#include "hub_registry.h"
#include "storage.h"
#include "zw_driver.h"
#include "zw_defs.h"
#include "zw_mqtt.h"

static const char *TAG = "mqtt";
#define NS "mqtt"
#define RING_SIZE (64 * 1024)
#define MAX_NODE_ID 4096

typedef struct {
    char uri[128], user[64], pass[64], prefix[32];
    bool discovery;
} mqtt_cfg_t;

static mqtt_cfg_t s_cfg;

/* ---- the broker on the hub itself (optional): Home Assistant connects to it, and so does the
 * hub's own client (over loopback). One login for both, made up on first use. ---- */
#define BROKER_PORT 1883
#define BROKER_USER "espdomo"
#define BROKER_URI "mqtt://127.0.0.1:1883"
static bool s_broker_on;            /* setting */
static volatile int s_broker_state; /* 0 = never started, 1 = running, 2 = stopped (restart to start again) */
static char s_broker_pass[25];

static void broker_task(void *arg)
{
    (void)arg;
    struct mosq_broker_config bc = {.host = "0.0.0.0", .port = BROKER_PORT, .tls_cfg = NULL};
    ESP_LOGI(TAG, "broker listening on port %d", BROKER_PORT);
    int rc = mosq_broker_run(&bc);
    ESP_LOGW(TAG, "broker ended (%d)", rc);
    s_broker_state = 2;
    vTaskDeleteWithCaps(NULL); /* stack in PSRAM: the broker never writes flash */
}

static void broker_load(void)
{
    char v[4] = "0";
    storage_get_str(NS, "broker", v, sizeof(v));
    s_broker_on = v[0] == '1';
    if (storage_get_str(NS, "bpass", s_broker_pass, sizeof(s_broker_pass)) != ESP_OK || strlen(s_broker_pass) < 16) {
        static const char A[] = "abcdefghijkmnpqrstuvwxyzABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        for (int i = 0; i < 20; i++) s_broker_pass[i] = A[esp_random() % (sizeof(A) - 1)];
        s_broker_pass[20] = 0;
        storage_set_str(NS, "bpass", s_broker_pass);
    }
}

static void broker_apply(void)
{
    if (s_broker_on) mosq_broker_set_login(BROKER_USER, s_broker_pass);
    if (s_broker_on && s_broker_state == 0) {
        s_broker_state = 1;
        /* stack in PSRAM: the broker never writes flash */
        if (xTaskCreatePinnedToCoreWithCaps(broker_task, "broker", 6144, NULL, 4, NULL, tskNO_AFFINITY,
                                            MALLOC_CAP_SPIRAM) != pdPASS) {
            s_broker_state = 0;
            ESP_LOGE(TAG, "broker: no memory to start");
        }
    } else if (!s_broker_on && s_broker_state == 1) {
        mosq_broker_stop();
    }
}
static esp_mqtt_client_handle_t s_client;
static SemaphoreHandle_t s_lock; /* guards s_client/s_cfg against reconfigure */
static RingbufHandle_t s_ring;
static volatile bool s_connected;
static volatile bool s_enabled;
static bool s_warned;
static char s_last_err[112];    /* why the last connect failed, for the UI ("" = none) */
static zw_ctrl_state_t s_prev_state = ZW_CTRL_DISCONNECTED; /* driver task only */
static uint32_t s_dropped, s_published, s_sets, s_sets_dropped;
/* Per node: which value slots have had their discovery config published (driver task only). */
static EXT_RAM_BSS_ATTR uint64_t s_announced[MAX_NODE_ID];
static EXT_RAM_BSS_ATTR uint8_t s_avail[MAX_NODE_ID]; /* published availability: 0 none, 1 online, 2 offline */
static EXT_RAM_BSS_ATTR uint64_t s_ann_scale[MAX_NODE_ID][2]; /* 2 bits per value: the scale (unit) it was announced with */
static EXT_RAM_BSS_ATTR uint32_t s_devsig[MAX_NODE_ID]; /* zw_mqtt_device_signature of the announced configs */
static EXT_RAM_BSS_ATTR uint8_t s_extras[MAX_NODE_ID];  /* node diagnostics/buttons announced */
static EXT_RAM_BSS_ATTR uint8_t s_diag_st[MAX_NODE_ID]; /* published diag: status + 1 (0 = none) */
static EXT_RAM_BSS_ATTR int8_t s_diag_rssi[MAX_NODE_ID];
static uint16_t s_pub_next;     /* publish_all: next node id (driver task only) */
static uint8_t s_pub_val;       /* ... and value index within it */
static atomic_bool s_pub_more;  /* publish_all paused until the ring drains */
static atomic_bool s_republish; /* a full publish_all could not be queued yet: publisher retries */
static SemaphoreHandle_t s_cfg_lock; /* serialises mqtt_configure */
#define PUB_ROOM (4 * 1024)     /* free ring space needed to queue one more value */

static void publish_all_fn(zw_ctrl_t *c, void *arg);
static void gateway_state_fn(zw_ctrl_t *c, void *arg);

/* The other providers' entities (Kasa, cameras' motion, the bulb, phones, groups, helpers, scenes,
 * the alarm) announced to Home Assistant: driver task only. */
#define HUB_MAX 96
typedef struct {
    char id[HUB_ID_LEN];
    char topic[128];       /* its discovery config topic */
    const char *domain;    /* static */
    uint32_t cfg_sig;      /* hash of the config sent, 0 = none */
    uint32_t st_sig;       /* hash of the state sent */
    bool seen;             /* still there in this sweep */
} hub_pub_t;
static EXT_RAM_BSS_ATTR hub_pub_t s_hubpub[HUB_MAX];
static int s_hubpub_n;

/* ---- queue (driver task -> publisher task) ---- */

/* item: retain byte, topic, NUL, payload (no NUL) */
static bool push(const char *topic, const char *payload, size_t plen, bool retain)
{
    if (!s_ring || !s_connected) return false;
    size_t tl = strlen(topic);
    size_t n = 1 + tl + 1 + plen;
    void *item = NULL;
    if (xRingbufferSendAcquire(s_ring, &item, n, 0) != pdTRUE) {
        s_dropped++;
        return false;
    }
    uint8_t *b = item;
    b[0] = retain;
    memcpy(b + 1, topic, tl + 1);
    memcpy(b + 2 + tl, payload, plen);
    xRingbufferSendComplete(s_ring, item);
    return true;
}

void mqtt_publish_notification(const char *json)
{
    if (!s_connected || !s_cfg.prefix[0]) return;
    char topic[48];
    snprintf(topic, sizeof(topic), "%s/notify", s_cfg.prefix);
    push(topic, json, strlen(json), false);
}

static void publisher_task(void *arg)
{
    for (;;) {
        size_t n;
        uint8_t *b = xRingbufferReceive(s_ring, &n, pdMS_TO_TICKS(200));
        static TickType_t last_state;
        if (s_connected && atomic_exchange(&s_republish, false) && zw_driver_post(publish_all_fn, NULL) != ESP_OK) {
            atomic_store(&s_republish, true);
        }
        if (s_connected && xTaskGetTickCount() - last_state >= pdMS_TO_TICKS(60000)) {
            last_state = xTaskGetTickCount();
            zw_driver_post(gateway_state_fn, NULL);
        }
        if (!b) {
            /* ring drained: let the driver continue a paced publish_all */
            if (atomic_exchange(&s_pub_more, false) && zw_driver_post(publish_all_fn, (void *)1) != ESP_OK) {
                atomic_store(&s_pub_more, true);
            }
            continue;
        }
        const char *topic = (const char *)b + 1;
        size_t tl = strlen(topic);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_client && s_connected) {
            int plen = (int)(n - 2 - tl);
            /* len 0 makes the client strlen() the data: give it a real empty string */
            esp_mqtt_client_publish(s_client, topic, plen ? (const char *)b + 2 + tl : "", plen, 0, b[0]);
            s_published++;
        }
        xSemaphoreGive(s_lock);
        vRingbufferReturnItem(s_ring, b);
    }
}

/* ---- controller side (driver task) ---- */

/* The name and room the user gave the device in the hub (Devices › settings), over the Z-Wave
 * node's own: Home Assistant should show the same names as the hub. */
static void use_hub_names(const zw_ctrl_t *c, uint16_t node, cJSON *cfg)
{
    cJSON *dev = cJSON_GetObjectItem(cfg, "device");
    const cJSON *devs = cJSON_GetObjectItem(hub_registry_root(zw_driver_registry()), "devices");
    if (!dev || !devs) return;
    char id[32];
    snprintf(id, sizeof(id), "zwave_%08lx_%u", (unsigned long)c->info.home_id, node);
    const cJSON *e = cJSON_GetObjectItem(devs, id);
    const cJSON *name = cJSON_GetObjectItem(e, "name"), *area = cJSON_GetObjectItem(e, "area");
    if (cJSON_IsString(name) && name->valuestring[0]) cJSON_ReplaceItemInObject(dev, "name", cJSON_CreateString(name->valuestring));
    if (cJSON_IsString(area) && area->valuestring[0]) {
        cJSON_DeleteItemFromObject(dev, "suggested_area");
        cJSON_AddStringToObject(dev, "suggested_area", area->valuestring);
    }
}

/* the node's details plus the hub's name and room for it: a change means announce again */
static uint32_t device_sig(const zw_ctrl_t *c, const zw_node_t *n)
{
    uint32_t h = zw_mqtt_device_signature(n);
    const cJSON *devs = cJSON_GetObjectItem(hub_registry_root(zw_driver_registry()), "devices");
    char id[32];
    snprintf(id, sizeof(id), "zwave_%08lx_%u", (unsigned long)c->info.home_id, n->info.id);
    const cJSON *e = devs ? cJSON_GetObjectItem(devs, id) : NULL;
    const char *parts[2] = {cJSON_GetStringValue(cJSON_GetObjectItem(e, "name")), cJSON_GetStringValue(cJSON_GetObjectItem(e, "area"))};
    for (int i = 0; i < 2; i++)
        for (const char *p = parts[i] ? parts[i] : ""; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    return h;
}

/* the climate entity's target / low / high for the thermostat's current mode */
static void publish_climate(const zw_node_t *n, uint8_t ep)
{
    char t[24], lo[24], hi[24], topic[96];
    zw_mqtt_climate_payloads(n, ep, t, lo, hi, sizeof(t));
    const char *which[] = {"target", "low", "high"}, *pl[] = {t, lo, hi};
    for (int i = 0; i < 3; i++) {
        zw_mqtt_climate_topic(s_cfg.prefix, n->info.id, ep, which[i], topic, sizeof(topic));
        push(topic, pl[i], strlen(pl[i]), true);
    }
}

static void announce(zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *v)
{
    if (!s_cfg.discovery || n->info.id >= MAX_NODE_ID) return;
    int idx = (int)(v - n->values);
    if (idx < 0 || idx >= 64 || (s_announced[n->info.id] >> idx) & 1) return;
    char topic[160];
    cJSON *cfg = zw_mqtt_discovery(c, s_cfg.prefix, "homeassistant", n, v, topic, sizeof(topic));
    if (!cfg) return;
    use_hub_names(c, n->info.id, cfg);
    char *s = cJSON_PrintUnformatted(cfg);
    cJSON_Delete(cfg);
    /* marked only once queued: a full ring retries on the next publish of this value */
    bool ok = s && push(topic, s, strlen(s), true);
    if (ok) {
        s_announced[n->info.id] |= 1ull << idx;
        uint64_t *sc = &s_ann_scale[n->info.id][idx / 32];
        *sc = (*sc & ~(3ull << (idx % 32 * 2))) | ((uint64_t)(v->scale & 3) << (idx % 32 * 2));
        s_devsig[n->info.id] = device_sig(c, n);
    }
    free(s);
    /* The thermostat's climate entity names its setpoint/temperature/state topics: announce it
     * again once one of those values exists. */
    if (ok && zw_mqtt_climate_input(v)) {
        const zw_value_t *mode = zw_node_value(n, v->endpoint, CC_THERMOSTAT_MODE, 0, 0);
        int mi = mode ? (int)(mode - n->values) : -1;
        if (mi >= 0 && mi < 64 && (s_announced[n->info.id] >> mi) & 1) {
            s_announced[n->info.id] &= ~(1ull << mi);
            announce(c, n, mode);
        }
    }
}

/* The node's diagnostics and buttons (status, signal, identify, refresh, battery low). */
static void announce_extras(zw_ctrl_t *c, const zw_node_t *n)
{
    uint16_t id = n->info.id;
    if (!s_cfg.discovery || id >= MAX_NODE_ID || s_extras[id]) return;
    bool ok = true;
    for (int i = 0; i < ZW_MQTT_NODE_EXTRAS; i++) {
        char topic[160];
        cJSON *cfg = zw_mqtt_node_extra(c, s_cfg.prefix, "homeassistant", n, i, topic, sizeof(topic));
        if (!cfg) continue;
        use_hub_names(c, n->info.id, cfg);
        char *s = cJSON_PrintUnformatted(cfg);
        cJSON_Delete(cfg);
        ok = s && push(topic, s, strlen(s), true) && ok;
        free(s);
    }
    s_extras[id] = ok; /* retried on the next node update if the ring was full */
}

/* {"status","rssi"}: on status changes, and when the signal moves by 3 dB or more. */
static void publish_diag(const zw_node_t *n, bool force)
{
    uint16_t id = n->info.id;
    if (id >= MAX_NODE_ID) return;
    uint8_t st = (uint8_t)(n->status + 1);
    int8_t rssi = n->rssi_valid ? n->rssi : 127;
    int diff = rssi - s_diag_rssi[id];
    if (!force && s_diag_st[id] == st && diff > -3 && diff < 3) return;
    cJSON *o = zw_mqtt_node_diag(n);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    char topic[64];
    zw_mqtt_node_diag_topic(s_cfg.prefix, id, topic, sizeof(topic));
    if (s && push(topic, s, strlen(s), true)) {
        s_diag_st[id] = st;
        s_diag_rssi[id] = rssi;
    }
    free(s);
}

/* Name, location or device details changed (rename, interview finished): announce the node's
 * configs again so Home Assistant's device block follows. Not on alive/dead updates. */
static void reannounce_if_changed(zw_ctrl_t *c, const zw_node_t *n)
{
    uint16_t id = n->info.id;
    if (id >= MAX_NODE_ID || !s_announced[id] || s_devsig[id] == device_sig(c, n)) return;
    s_announced[id] = 0;
    s_extras[id] = 0;
    for (int i = 0; i < n->value_count; i++) announce(c, n, &n->values[i]);
    announce_extras(c, n);
}

static void publish_avail(const zw_node_t *n, bool force)
{
    if (n->info.id >= MAX_NODE_ID) return;
    const char *p = zw_mqtt_node_status_payload(n);
    uint8_t code = p[1] == 'n' ? 1 : 2; /* "online" / "offline" */
    if (!force && s_avail[n->info.id] == code) return;
    char topic[64];
    zw_mqtt_node_status_topic(s_cfg.prefix, n->info.id, topic, sizeof(topic));
    if (push(topic, p, strlen(p), true)) s_avail[n->info.id] = code;
}

/* live: a value event (vs. the full republish after connecting) */
static void publish_value(zw_ctrl_t *c, const zw_node_t *n, const zw_value_t *v, bool live)
{
    char topic[96], payload[24];
    /* The device switched units (a sensor set from °C to °F): Home Assistant reads the number in
     * the unit it was told, so tell it again before the new value goes out. */
    int idx = (int)(v - n->values);
    if (n->info.id < MAX_NODE_ID && idx >= 0 && idx < 64 && (s_announced[n->info.id] >> idx) & 1 &&
        ((s_ann_scale[n->info.id][idx / 32] >> (idx % 32 * 2)) & 3) != (uint64_t)(v->scale & 3))
        s_announced[n->info.id] &= ~(1ull << idx);
    announce(c, n, v);
    bool retained = zw_mqtt_value_retained(v);
    if (!retained && !live) return; /* never replay an old key press */
    zw_mqtt_state_topic(s_cfg.prefix, n->info.id, v, topic, sizeof(topic));
    zw_mqtt_state_payload(v, payload, sizeof(payload));
    push(topic, payload, strlen(payload), retained);
    if ((v->cc == CC_THERMOSTAT_MODE && v->prop == 0) || v->cc == CC_THERMOSTAT_SETPOINT) publish_climate(n, v->endpoint);
}

/* The controller's own HA device: diagnostics + buttons (driver task). */
static void publish_gateway_state(zw_ctrl_t *c)
{
    cJSON *o = zw_mqtt_gateway_state(c);
    if (!o) return;
    cJSON_AddNumberToObject(o, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(o, "heap_kb", (double)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) cJSON_AddNumberToObject(o, "rssi", ap.rssi);
    else cJSON_AddNullToObject(o, "rssi");
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    char topic[64];
    zw_mqtt_gateway_state_topic(s_cfg.prefix, topic, sizeof(topic));
    if (s) push(topic, s, strlen(s), true);
    free(s);
}

static void hub_sweep(zw_ctrl_t *c, bool force);
static void gateway_state_fn(zw_ctrl_t *c, void *arg)
{
    if (s_connected) publish_gateway_state(c);
    hub_sweep(c, false); /* new or renamed devices, deleted helpers... */
}

static void announce_gateway(zw_ctrl_t *c)
{
    if (!s_cfg.discovery) return;
    const char *ver = esp_app_get_description()->version;
    for (int i = 0; i < ZW_MQTT_GATEWAY_ENTITIES; i++) {
        char topic[160];
        cJSON *cfg = zw_mqtt_gateway_discovery(c, s_cfg.prefix, "homeassistant", i, ver, topic, sizeof(topic));
        if (!cfg) return;
        char *s = cJSON_PrintUnformatted(cfg);
        cJSON_Delete(cfg);
        if (s) push(topic, s, strlen(s), true);
        free(s);
    }
}

static uint32_t fnv(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h ? h : 1;
}

static hub_pub_t *hubpub_find(const char *id)
{
    for (int i = 0; i < s_hubpub_n; i++)
        if (!strcmp(s_hubpub[i].id, id)) return &s_hubpub[i];
    return NULL;
}

static void hub_ctx(const zw_ctrl_t *c, hub_mqtt_ctx_t *x, char *hub_id, size_t len)
{
    if (c->info.home_id) snprintf(hub_id, len, "espdomo_%08lx", (unsigned long)c->info.home_id);
    else hub_id[0] = 0;
    *x = (hub_mqtt_ctx_t){.prefix = s_cfg.prefix, .disc_prefix = "homeassistant", .hub_id = hub_id};
}

static void hub_publish_state(hub_pub_t *h, const hub_entity_t *e, const char *st, const cJSON *attrs, bool force)
{
    char *s = hub_mqtt_state_payload(e, st, attrs);
    if (!s) return;
    uint32_t sig = fnv(s);
    if (force || sig != h->st_sig) {
        char topic[128];
        hub_mqtt_state_topic(s_cfg.prefix, h->id, topic, sizeof(topic));
        char pt[128], pp[16];
        bool ok = push(topic, s, strlen(s), true);
        if (ok && hub_mqtt_plain_state(s_cfg.prefix, e, st, pt, sizeof(pt), pp, sizeof(pp))) ok = push(pt, pp, strlen(pp), true);
        if (ok) h->st_sig = sig;
    }
    free(s);
}

/* Announce what's new or changed (names, rooms, options), withdraw what's gone, publish states.
 * force: send everything again (a new connection). */
static void hub_sweep(zw_ctrl_t *c, bool force)
{
    if (!s_connected || !s_cfg.prefix[0]) return;
    const hub_provider_t *const *list;
    int np = zw_driver_providers(&list);
    hub_entity_t *ents = malloc(sizeof(hub_entity_t) * 16);
    hub_device_t *d = malloc(sizeof(*d));
    cJSON *attrs = NULL;
    if (!ents || !d) goto out;
    hub_registry_t *reg = zw_driver_registry();
    hub_mqtt_ctx_t x;
    char hub_id[32];
    hub_ctx(c, &x, hub_id, sizeof(hub_id));
    for (int i = 0; i < s_hubpub_n; i++) s_hubpub[i].seen = false;
    for (int k = 0; k < np; k++) {
        const hub_provider_t *p = list[k];
        for (int i = 0, nd = p->device_count(p->ctx); i < nd; i++) {
            int ne = p->device(p->ctx, i, d, ents, 16);
            for (int j = 0; j < ne; j++) {
                hub_entity_t *e = &ents[j];
                if (!hub_mqtt_component(e)) continue;
                hub_pub_t *h = hubpub_find(e->unique_id);
                if (!h) {
                    if (s_hubpub_n >= HUB_MAX) continue;
                    h = &s_hubpub[s_hubpub_n++];
                    memset(h, 0, sizeof(*h));
                    snprintf(h->id, sizeof(h->id), "%s", e->unique_id);
                }
                h->seen = true;
                h->domain = e->domain;
                char st[48] = "unknown";
                cJSON_Delete(attrs);
                attrs = cJSON_CreateObject();
                if (!p->state(p->ctx, e->unique_id, st, sizeof(st), attrs)) snprintf(st, sizeof(st), "unknown");
                if (s_cfg.discovery) {
                    const char *cls = hub_registry_entity_class(reg, e);
                    if (cls && *cls) e->device_class = cls;
                    char topic[128];
                    cJSON *cfg = hub_mqtt_discovery(&x, d, e, hub_registry_entity_name(reg, e), hub_registry_device_name(reg, d),
                                                    hub_registry_entity_area(reg, e, d), attrs, topic, sizeof(topic));
                    char *cs = cfg ? cJSON_PrintUnformatted(cfg) : NULL;
                    cJSON_Delete(cfg);
                    uint32_t sig = cs ? fnv(cs) : 0;
                    if (cs && (force || sig != h->cfg_sig)) {
                        if (h->cfg_sig && strcmp(h->topic, topic)) push(h->topic, "", 0, true); /* moved: drop the old */
                        if (push(topic, cs, strlen(cs), true)) {
                            h->cfg_sig = sig;
                            snprintf(h->topic, sizeof(h->topic), "%s", topic);
                        }
                    }
                    free(cs);
                }
                hub_publish_state(h, e, st, attrs, force);
            }
        }
    }
    /* gone (a plug removed, a helper deleted): withdraw from HA, forget */
    for (int i = 0; i < s_hubpub_n;) {
        hub_pub_t *h = &s_hubpub[i];
        if (h->seen) {
            i++;
            continue;
        }
        if (h->cfg_sig && h->topic[0]) push(h->topic, "", 0, true);
        char topic[128];
        hub_mqtt_state_topic(s_cfg.prefix, h->id, topic, sizeof(topic));
        push(topic, "", 0, true);
        hub_entity_t ge = {.domain = h->domain};
        snprintf(ge.unique_id, sizeof(ge.unique_id), "%s", h->id);
        if (hub_mqtt_plain_state(s_cfg.prefix, &ge, "", topic, sizeof(topic), NULL, 0)) push(topic, "", 0, true);
        *h = s_hubpub[--s_hubpub_n];
    }
out:
    cJSON_Delete(attrs);
    free(ents);
    free(d);
}

void mqtt_on_hub_state(const char *id, const char *st, const cJSON *attrs)
{
    if (!s_enabled || !s_connected || !id || !strncmp(id, "zwave_", 6)) return;
    hub_pub_t *h = hubpub_find(id);
    if (!h) return; /* not announced yet: the next sweep sends it */
    hub_entity_t e = {.domain = h->domain};
    snprintf(e.unique_id, sizeof(e.unique_id), "%s", h->id);
    hub_publish_state(h, &e, st, attrs, false);
}

/* a command from HA for one of them: the hub service it means (driver task) */
static bool hub_command(const char *topic, const char *payload, size_t len)
{
    char id[HUB_ID_LEN], svc[48];
    if (!hub_mqtt_command_entity(s_cfg.prefix, topic, id, sizeof(id))) return false;
    hub_pub_t *h = hubpub_find(id);
    const hub_provider_t *const *list;
    int np = zw_driver_providers(&list);
    const hub_provider_t *p = hub_provider_for(list, np, id);
    hub_entity_t e = {.domain = h ? h->domain : NULL};
    snprintf(e.unique_id, sizeof(e.unique_id), "%s", id);
    cJSON *data = NULL;
    if (!h || !p || !hub_mqtt_command(&e, payload, len, svc, sizeof(svc), &data)) {
        ESP_LOGW(TAG, "command for %s '%.*s' not understood", id, (int)len, payload);
        return true;
    }
    cJSON_AddStringToObject(data, "entity_id", id);
    hub_result_t r = p->service(p->ctx, id, svc, data);
    if (r != HUB_OK) ESP_LOGW(TAG, "%s on %s: %s", svc, id, hub_result_str(r));
    cJSON_Delete(data);
    return true;
}

/* Publish every node, lowest id first, a node at a time while the ring has room; the
 * publisher task re-posts this (arg != NULL) once the ring drains. */
static void publish_all_fn(zw_ctrl_t *c, void *arg)
{
    if (!arg) {
        memset(s_announced, 0, sizeof(s_announced));
        memset(s_extras, 0, sizeof(s_extras));
        s_pub_next = 0;
        s_pub_val = 0;
        if (s_connected) {
            announce_gateway(c);
            publish_gateway_state(c);
            hub_sweep(c, true);
        }
    }
    for (;;) {
        if (!s_connected) return;
        const zw_node_t *n = NULL;
        for (int i = 0; i < c->node_count; i++) {
            const zw_node_t *x = c->nodes[i];
            if (x->info.id >= s_pub_next && (!n || x->info.id < n->info.id)) n = x;
        }
        if (!n) return;
        if (n->info.id != s_pub_next) s_pub_val = 0; /* a node was removed meanwhile */
        if (s_pub_val == 0) {
            publish_avail(n, true);
            announce_extras(c, n);
            publish_diag(n, true);
        }
        while (s_pub_val < n->value_count) {
            if (xRingbufferGetCurFreeSize(s_ring) < PUB_ROOM) {
                s_pub_next = n->info.id;
                atomic_store(&s_pub_more, true);
                return;
            }
            publish_value(c, n, &n->values[s_pub_val++], false);
        }
        s_pub_next = n->info.id + 1;
        s_pub_val = 0;
    }
}

void mqtt_on_event(zw_ctrl_t *c, const zw_event_t *ev)
{
    bool became_ready = false;
    if (ev->type == ZW_EVT_CTRL_STATE) {
        /* CTRL_STATE is also sent for heal/backup progress while staying READY */
        became_ready = c->state == ZW_CTRL_READY && s_prev_state != ZW_CTRL_READY;
        s_prev_state = c->state;
    }
    if (!s_enabled || !s_connected) return;
    const zw_node_t *n = ev->node_id ? zw_ctrl_node(c, ev->node_id) : NULL;
    switch (ev->type) {
    case ZW_EVT_VALUE:
        if (n && ev->value) publish_value(c, n, ev->value, true);
        if (n) publish_diag(n, false); /* signal strength of the frame that carried it */
        break;
    case ZW_EVT_NODE_ADDED:
    case ZW_EVT_NODE_UPDATED:
        if (n && n->value_count == 0 && n->info.id < MAX_NODE_ID) {
            s_announced[n->info.id] = 0; /* re-interview: values and command classes may change */
            s_extras[n->info.id] = 0;
        }
        if (n) reannounce_if_changed(c, n);
        if (n) {
            publish_avail(n, false); /* dead <-> alive */
            announce_extras(c, n);
            publish_diag(n, false);
        }
        break;
    case ZW_EVT_NODE_REMOVED:
        if (ev->node_id < MAX_NODE_ID) {
            s_announced[ev->node_id] = s_avail[ev->node_id] = 0;
            s_extras[ev->node_id] = s_diag_st[ev->node_id] = 0;
        }
        publish_gateway_state(c);
        break;
    case ZW_EVT_INCLUSION:
        publish_gateway_state(c);
        break;
    case ZW_EVT_CTRL_STATE:
        /* Startup loads nodes without events, and the home id may have changed (NVM restore):
         * republish everything when the controller becomes ready, not on every heal or backup
         * message (that would resend all discovery configs each time). */
        if (became_ready && zw_driver_post(publish_all_fn, NULL) != ESP_OK) atomic_store(&s_republish, true);
        else publish_gateway_state(c); /* healing flag etc. */
        break;
    default:
        break;
    }
}

void mqtt_on_node_deleting(const zw_ctrl_t *c, const zw_node_t *n)
{
    uint16_t id = n->info.id;
    if (id < MAX_NODE_ID) {
        s_announced[id] = s_avail[id] = 0;
        s_extras[id] = s_diag_st[id] = 0;
    }
    if (!s_enabled || !s_connected) return;
    /* empty retained messages delete what the broker keeps for this node */
    char topic[160];
    for (int i = 0; i < n->value_count; i++) {
        const zw_value_t *v = &n->values[i];
        if (zw_mqtt_discovery_topic(c, "homeassistant", n, v, topic, sizeof(topic))) push(topic, "", 0, true);
        if (zw_mqtt_value_retained(v)) {
            zw_mqtt_state_topic(s_cfg.prefix, id, v, topic, sizeof(topic));
            push(topic, "", 0, true);
        }
    }
    for (int i = 0; i < ZW_MQTT_NODE_EXTRAS; i++) {
        cJSON *cfg = zw_mqtt_node_extra(c, s_cfg.prefix, "homeassistant", n, i, topic, sizeof(topic));
        if (!cfg) continue;
        cJSON_Delete(cfg);
        push(topic, "", 0, true);
    }
    zw_mqtt_node_diag_topic(s_cfg.prefix, id, topic, sizeof(topic));
    push(topic, "", 0, true);
    zw_mqtt_node_status_topic(s_cfg.prefix, id, topic, sizeof(topic));
    push(topic, "", 0, true);
}

typedef struct {
    char topic[128];
    char payload[208]; /* a light's JSON command, an option's name */
    size_t len;
} set_msg_t;

static void set_fn(zw_ctrl_t *c, void *arg)
{
    set_msg_t *m = arg;
    if (hub_command(m->topic, m->payload, m->len)) {
        free(m);
        return;
    }
    zw_status_t st = zw_mqtt_handle_set(c, s_cfg.prefix, m->topic, m->payload, m->len);
    if (st != ZW_OK) ESP_LOGW(TAG, "set %s '%.*s' rejected: %s", m->topic, (int)m->len, m->payload, zw_status_str(st));
    free(m);
}

/* ---- MQTT client (its own task) ---- */

static void on_mqtt(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t e = data;
    char t[64];
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected to %s", s_cfg.uri);
        s_connected = true;
        s_warned = false;
        s_last_err[0] = 0;
        snprintf(t, sizeof(t), "%s/status", s_cfg.prefix);
        esp_mqtt_client_publish(e->client, t, "online", 6, 1, 1);
        snprintf(t, sizeof(t), "%s/+/+/set", s_cfg.prefix);
        esp_mqtt_client_subscribe(e->client, t, 0);
        /* the driver publishes everything; never block this task on the driver (if its queue
         * is full right now, the publisher task posts it later) */
        atomic_store(&s_republish, zw_driver_post(publish_all_fn, NULL) != ESP_OK);
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (s_connected) ESP_LOGW(TAG, "disconnected");
        s_connected = false;
        break;
    case MQTT_EVENT_DATA: {
        /* A retained command is replayed by the broker on every (re)connect: it would start add
         * mode, a heal or a backup, or move a dimmer back, each time. Commands are one-shot. */
        if (e->retain) {
            ESP_LOGW(TAG, "ignored retained command on %.*s (publish set commands without retain)",
                     e->topic_len > 0 ? e->topic_len : 0, e->topic);
            break;
        }
        /* set payloads are tiny: anything fragmented or oversized is not ours, never truncate */
        if (e->current_data_offset != 0 || e->data_len != e->total_data_len || e->topic_len <= 0 ||
            e->topic_len >= (int)sizeof(((set_msg_t *)0)->topic) ||
            e->data_len >= (int)sizeof(((set_msg_t *)0)->payload)) {
            ESP_LOGW(TAG, "ignored oversized message on %.*s", e->topic_len > 0 ? e->topic_len : 0, e->topic);
            break;
        }
        set_msg_t *m = calloc(1, sizeof(*m));
        if (!m) break;
        memcpy(m->topic, e->topic, e->topic_len);
        m->len = (size_t)e->data_len;
        memcpy(m->payload, e->data, m->len);
        s_sets++;
        /* This task may wait a little for the driver (a burst of commands from a scene can
         * outrun it while it logs reports); the driver never waits on this task. */
        if (zw_driver_post_wait(set_fn, m, 250) != ESP_OK) {
            s_sets_dropped++;
            ESP_LOGW(TAG, "driver busy: dropped command on %s", m->topic);
            free(m);
        }
        break;
    }
    case MQTT_EVENT_ERROR: {
        /* the client's own logs are silenced (main.c): say here what went wrong */
        const esp_mqtt_error_codes_t *er = e->error_handle;
        bool tls = !strncmp(s_cfg.uri, "mqtts://", 8);
        if (er && er->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            snprintf(s_last_err, sizeof(s_last_err), "broker refused the connection (code %d): check user and password",
                     (int)er->connect_return_code);
        } else if (er && er->esp_tls_last_esp_err) {
            snprintf(s_last_err, sizeof(s_last_err), "can't connect: %s%s", esp_err_to_name(er->esp_tls_last_esp_err),
                     tls && er->esp_tls_stack_err ? " (TLS: is the broker certificate signed by a public CA?)" : "");
        } else {
            snprintf(s_last_err, sizeof(s_last_err), "can't reach the broker");
        }
        if (!s_warned) {
            ESP_LOGW(TAG, "%s: %s (retrying every 10 s)", s_cfg.uri, s_last_err);
            s_warned = true;
        }
        break;
    }
    default:
        break;
    }
}

static void load_cfg(mqtt_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    if (storage_get_str(NS, "uri", cfg->uri, sizeof(cfg->uri)) != ESP_OK) cfg->uri[0] = 0;
    if (storage_get_str(NS, "user", cfg->user, sizeof(cfg->user)) != ESP_OK) cfg->user[0] = 0;
    if (storage_get_str(NS, "pass", cfg->pass, sizeof(cfg->pass)) != ESP_OK) cfg->pass[0] = 0;
    if (storage_get_str(NS, "prefix", cfg->prefix, sizeof(cfg->prefix)) != ESP_OK || !cfg->prefix[0]) {
        strcpy(cfg->prefix, "zwave");
    }
    char d[4] = "1";
    storage_get_str(NS, "disc", d, sizeof(d));
    cfg->discovery = d[0] != '0';
}

static void client_stop(void)
{
    if (!s_client) return;
    if (s_connected) {
        /* a clean disconnect doesn't trigger the last will: say offline ourselves, or HA keeps
         * every entity under the old prefix "available" */
        char t[64];
        snprintf(t, sizeof(t), "%s/status", s_cfg.prefix);
        esp_mqtt_client_publish(s_client, t, "offline", 7, 1, 1);
    }
    esp_mqtt_client_stop(s_client);
    esp_mqtt_client_destroy(s_client);
    s_client = NULL;
    s_connected = false;
    s_last_err[0] = 0;
}

static esp_err_t client_start(void)
{
    s_enabled = s_cfg.uri[0] != 0;
    if (!s_enabled) {
        ESP_LOGI(TAG, "not configured (console: mqtt mqtt://broker:1883 [user] [password])");
        return ESP_OK;
    }
    static char lwt[64];
    snprintf(lwt, sizeof(lwt), "%s/status", s_cfg.prefix);
    esp_mqtt_client_config_t mc = {
        .broker.address.uri = s_cfg.uri,
        .credentials.username = s_cfg.user[0] ? s_cfg.user : NULL,
        .credentials.authentication.password = s_cfg.pass[0] ? s_cfg.pass : NULL,
        .session.last_will = {.topic = lwt, .msg = "offline", .msg_len = 7, .qos = 1, .retain = 1},
        .session.keepalive = 30,
        .network.reconnect_timeout_ms = 10000,
        .buffer.size = 2048,
    };
    if (!strncmp(s_cfg.uri, "mqtts://", 8)) {
        /* esp-tls refuses to connect without a way to check the server: use the public CA bundle */
        mc.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    }
    s_client = esp_mqtt_client_init(&mc);
    if (!s_client) return ESP_FAIL;
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, on_mqtt, NULL);
    ESP_LOGI(TAG, "connecting to %s (topics %s/...)", s_cfg.uri, s_cfg.prefix);
    return esp_mqtt_client_start(s_client);
}

esp_err_t mqtt_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_cfg_lock = xSemaphoreCreateMutex();
    s_ring = xRingbufferCreateWithCaps(RING_SIZE, RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM);
    if (!s_lock || !s_cfg_lock || !s_ring) return ESP_ERR_NO_MEM;
    /* publishing runs mbedtls_ssl_write on this stack for mqtts:// */
    /* stack in PSRAM: this task never writes flash */
    xTaskCreatePinnedToCoreWithCaps(publisher_task, "mqtt_pub", 6144, NULL, 4, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    broker_load();
    broker_apply();
    load_cfg(&s_cfg);
    return client_start();
}

typedef struct {
    mqtt_cfg_t cfg;
} reconf_t;

/* swapped in the driver task, which reads s_cfg while publishing */
static void swap_cfg_fn(zw_ctrl_t *c, void *arg) { s_cfg = *(const mqtt_cfg_t *)arg; }

static void reconfigure_task(void *arg)
{
    reconf_t *r = arg;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    client_stop(); /* the MQTT task no longer runs: only the driver reads s_cfg now */
    zw_driver_call(swap_cfg_fn, &r->cfg, 5000);
    esp_err_t err = client_start();
    xSemaphoreGive(s_lock);
    if (err != ESP_OK) ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(err));
    free(r);
    vTaskDelete(NULL);
}

const char *mqtt_config_problem(const char *uri, const char *user, const char *pass, const char *prefix)
{
    if (uri && *uri &&
        ((strncmp(uri, "mqtt://", 7) && strncmp(uri, "mqtts://", 8) && strncmp(uri, "ws://", 5)) ||
         strlen(uri) >= sizeof(s_cfg.uri))) {
        return "URI must be under 128 characters and start with mqtt://, mqtts:// or ws://";
    }
    if ((user && strlen(user) >= sizeof(s_cfg.user)) || (pass && strlen(pass) >= sizeof(s_cfg.pass))) {
        return "user and password must be under 64 characters";
    }
    if (prefix && (strlen(prefix) >= sizeof(s_cfg.prefix) || strchr(prefix, '+') || strchr(prefix, '#'))) {
        return "prefix must be under 32 characters without + or #";
    }
    return NULL;
}

esp_err_t mqtt_broker_configure(bool on, const char *prefix, bool discovery)
{
    if (!s_cfg_lock) return ESP_ERR_INVALID_STATE;
    storage_set_str(NS, "broker", on ? "1" : "0");
    broker_load(); /* the setting, and the password (a restored backup may have brought one) */
    broker_apply();
    /* the hub's own client talks to it; off: MQTT off too */
    return on ? mqtt_configure(BROKER_URI, BROKER_USER, s_broker_pass, prefix, discovery)
              : mqtt_configure("", "", "", prefix, discovery);
}

esp_err_t mqtt_configure(const char *uri, const char *user, const char *pass, const char *prefix, bool discovery)
{
    if (mqtt_config_problem(uri, user, pass, prefix)) return ESP_ERR_INVALID_ARG;
    if (!s_cfg_lock) return ESP_ERR_INVALID_STATE; /* mqtt_start never ran (no network) */
    reconf_t *r = calloc(1, sizeof(*r));
    if (!r) return ESP_ERR_NO_MEM;
    xSemaphoreTake(s_cfg_lock, portMAX_DELAY);
    storage_set_str(NS, "uri", uri ? uri : "");
    storage_set_str(NS, "user", user ? user : "");
    if (pass) storage_set_str(NS, "pass", pass); /* NULL keeps the stored password */
    storage_set_str(NS, "prefix", prefix && *prefix ? prefix : "zwave");
    storage_set_str(NS, "disc", discovery ? "1" : "0");
    load_cfg(&r->cfg); /* what we just stored; the task swaps it in */
    xSemaphoreGive(s_cfg_lock);
    /* client_stop() blocks until the MQTT task ends: never do that in the driver task */
    /* 6144 like mqtt_pub: client_stop publishes "offline" on this task (a TLS write for mqtts) */
    if (xTaskCreate(reconfigure_task, "mqtt_cfg", 6144, r, 5, NULL) != pdPASS) {
        free(r);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void mqtt_status_json(cJSON *o)
{
    cJSON_AddBoolToObject(o, "configured", s_enabled);
    cJSON_AddBoolToObject(o, "connected", s_connected);
    if (s_enabled && !s_connected && s_last_err[0]) cJSON_AddStringToObject(o, "error", s_last_err);
    cJSON_AddStringToObject(o, "uri", s_cfg.uri);
    cJSON_AddStringToObject(o, "user", s_cfg.user);
    cJSON_AddStringToObject(o, "prefix", s_cfg.prefix);
    cJSON_AddBoolToObject(o, "discovery", s_cfg.discovery);
    cJSON_AddNumberToObject(o, "published", s_published);
    cJSON_AddNumberToObject(o, "sets", s_sets);
    cJSON_AddNumberToObject(o, "sets_dropped", s_sets_dropped);
    cJSON_AddNumberToObject(o, "dropped", s_dropped);
    cJSON *b = cJSON_AddObjectToObject(o, "broker");
    cJSON_AddBoolToObject(b, "on", s_broker_on);
    cJSON_AddBoolToObject(b, "running", s_broker_state == 1);
    if (s_broker_on && s_broker_state == 2) cJSON_AddBoolToObject(b, "restart_needed", true);
    cJSON_AddNumberToObject(b, "port", BROKER_PORT);
    if (s_broker_on) {
        cJSON_AddStringToObject(b, "user", BROKER_USER);
        cJSON_AddStringToObject(b, "password", s_broker_pass);
    }
}
