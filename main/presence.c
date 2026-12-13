/* Presence (presence_model.h): every few seconds the "presence" task asks, by ARP, whether
 * each tracked device still answers at its address, and now and then sweeps the whole network
 * for those that moved or went quiet. A phone that answers is home; one silent for its
 * away_after is away. */
#include "presence.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lan.h"
#include "presence_model.h"
#include "storage.h"
#include "zw_driver.h"

static const char *TAG = "presence";

#define CHECK_S        15   /* how often the known addresses are asked */
#define QUIET_S        120  /* silent this long (or address unknown): look for it everywhere */
#define SWEEP_EVERY_S  300  /* but sweep at most this often */

static EXT_RAM_BSS_ATTR pres_list_t s_list;
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;

static int64_t now_s(void) { return esp_timer_get_time() / 1000000; }
static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }
static void kick(void) { if (s_task) xTaskNotifyGive(s_task); }

static int64_t unix_now(void)
{
    time_t t = time(NULL);
    return t > 1600000000 ? (int64_t)t : 0; /* 0 until the clock is set */
}

static void save(void)
{
    cJSON *a = pres_list_json(&s_list, true);
    char *s = cJSON_PrintUnformatted(a);
    cJSON_Delete(a);
    if (s) storage_save_presence(s);
    cJSON_free(s);
}

/* ---- provider: called on the driver task ---- */

static int p_count(void *ctx)
{
    lock();
    int n = pres_device_count(&s_list);
    unlock();
    return n;
}
static int p_device(void *ctx, int i, hub_device_t *d, hub_entity_t *e, int max)
{
    lock();
    int n = pres_device(&s_list, i, d, e, max);
    unlock();
    return n;
}
static bool p_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    lock();
    bool ok = pres_state(&s_list, id, st, len, attrs);
    unlock();
    return ok;
}
static hub_result_t p_service(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    lock();
    hub_result_t r = pres_service(&s_list, id, svc, data);
    unlock();
    return r;
}
static const hub_provider_t s_provider = {.prefix = "presence_", .device_count = p_count, .device = p_device,
                                          .state = p_state, .service = p_service};

/* ---- the task ---- */

typedef struct {
    uint8_t macs[PRES_MAX][6];
    int nmacs;
    lan_entry_t hits[PRES_MAX];
    int nhits;
} look_t;

static void note(const lan_entry_t *e, void *ctx)
{
    look_t *l = ctx;
    for (int i = 0; i < l->nmacs; i++) {
        if (memcmp(l->macs[i], e->mac, 6)) continue;
        for (int j = 0; j < l->nhits; j++)
            if (!memcmp(l->hits[j].mac, e->mac, 6)) return;
        if (l->nhits < PRES_MAX) l->hits[l->nhits++] = *e;
        return;
    }
}

static void look(const lan_info_t *li, look_t *lk, const uint32_t *ips, int nips, bool sweep)
{
    lan_entry_t e[10];
    lan_lock();
    lan_arp_flush(li->netif); /* what is in the table after this answered just now */
    /* twice: a phone in power save may miss the first */
    for (int pass = 0; pass < 2 && nips; pass++) {
        for (int i = 0; i < nips; i += LAN_ARP_BATCH) {
            int n = nips - i < LAN_ARP_BATCH ? nips - i : LAN_ARP_BATCH;
            lan_arp_request(li->netif, ips + i, n);
            vTaskDelay(pdMS_TO_TICKS(pass ? 1200 : 600));
            int got = lan_arp_read(li->netif, e, 10);
            for (int k = 0; k < got; k++) note(&e[k], lk);
        }
        if (lk->nhits == nips) break;
    }
    if (sweep) lan_arp_sweep(li->netif, li->first, li->count, 1, note, lk);
    lan_unlock();
}

static void presence_task(void *arg)
{
    int64_t started = 0, swept = -SWEEP_EVERY_S;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(started ? CHECK_S * 1000 : 3000));
        lan_info_t li;
        if (!lan_info(&li)) continue;
        int64_t now = now_s();
        if (!started) started = now;

        /* what to look for */
        look_t *lk = calloc(1, sizeof(*lk));
        if (!lk) continue;
        uint32_t ips[PRES_MAX];
        int nips = 0;
        bool want_sweep = false;
        lock();
        for (int i = 0; i < s_list.count; i++) {
            pres_t *p = &s_list.devs[i];
            memcpy(lk->macs[lk->nmacs++], p->mac, 6);
            uint32_t ip = (uint32_t)p->ip[0] << 24 | p->ip[1] << 16 | p->ip[2] << 8 | p->ip[3];
            bool on_lan = p->have_ip && ip >= li.first && ip < li.first + (uint32_t)li.count && ip != li.ip;
            if (on_lan) ips[nips++] = ip;
            if (!on_lan || !p->seen || now - p->seen > QUIET_S) want_sweep = true;
        }
        unlock();
        if (!lk->nmacs) {
            free(lk);
            continue;
        }
        bool sweep = want_sweep && now - swept >= SWEEP_EVERY_S;
        if (sweep) swept = now;
        look(&li, lk, ips, nips, sweep);

        /* what was seen, then who went quiet */
        char changed[PRES_MAX * 2][20];
        int nch = 0;
        bool moved = false;
        int64_t t = now_s(), tu = unix_now();
        lock();
        for (int i = 0; i < lk->nhits; i++) {
            pres_t *p = pres_by_mac(&s_list, lk->hits[i].mac);
            if (!p) continue;
            uint8_t ip[4];
            lan_be_bytes(lk->hits[i].ip, ip);
            if (!p->have_ip || memcmp(p->ip, ip, 4)) moved = true;
            if (pres_seen(p, ip, t, tu) && nch < PRES_MAX * 2) snprintf(changed[nch++], 20, "%s", p->id);
        }
        nch += pres_tick(&s_list, t, started, changed + nch, PRES_MAX * 2 - nch);
        if (moved) save(); /* the address, to ask it straight away after a restart */
        unlock();
        free(lk);
        for (int i = 0; i < nch; i++) {
            ESP_LOGI(TAG, "%s changed", changed[i]);
            zw_driver_provider_changed(changed[i], ZW_PROVIDER_STATES);
        }
    }
}

/* ---- public ---- */

const hub_provider_t *presence_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    pres_list_init(&s_list);
    char *saved = storage_load_presence();
    cJSON *a = saved ? cJSON_Parse(saved) : NULL;
    if (saved && !pres_list_load(&s_list, a)) ESP_LOGW(TAG, "saved devices unreadable");
    cJSON_Delete(a);
    free(saved);
    if (s_list.count) ESP_LOGI(TAG, "%d tracked device(s)", s_list.count);
    return &s_provider;
}

esp_err_t presence_start(void)
{
    if (s_task) return ESP_OK;
    return xTaskCreate(presence_task, "presence", 4096, NULL, 2, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

static int reply_obj(char **out, int code, cJSON *o)
{
    *out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return code;
}

static int reply_msg(char **out, int code, const char *key, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, key, msg);
    return reply_obj(out, code, o);
}

int presence_api(const char *method, const char *path, const char *body_str, char **out)
{
    bool get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    const char *rest = path + strlen("/api/presence");
    if (*rest == '/') rest++;
    if (!*rest && get) {
        cJSON *o = cJSON_CreateObject();
        lock();
        cJSON_AddItemToObject(o, "devices", pres_list_json(&s_list, false));
        unlock();
        return reply_obj(out, 200, o);
    }
    if (!post) return reply_msg(out, 405, "error", "use POST");
    int code;
    if (!*rest) {
        /* {"name","mac","ip"?,"away_after"?}, or with "id" a change */
        cJSON *body = body_str ? cJSON_Parse(body_str) : NULL;
        char id[20] = "";
        lock();
        const char *err = pres_put(&s_list, body, id, sizeof(id));
        if (!err) save();
        unlock();
        cJSON_Delete(body);
        if (err) return reply_msg(out, 400, "error", err);
        zw_driver_provider_changed(id, ZW_PROVIDER_DEVICE);
        kick();
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "result", "ok");
        cJSON_AddStringToObject(o, "id", id);
        code = reply_obj(out, 200, o);
    } else {
        char id[20];
        const char *slash = strchr(rest, '/');
        size_t n = slash ? (size_t)(slash - rest) : 0;
        if (!slash || n >= sizeof(id) || strcmp(slash, "/delete")) {
            code = reply_msg(out, 404, "error", "unknown presence request");
        } else {
            memcpy(id, rest, n);
            id[n] = 0;
            lock();
            bool ok = pres_delete(&s_list, id);
            if (ok) save();
            unlock();
            if (ok) zw_driver_provider_changed(id, ZW_PROVIDER_REMOVED);
            code = ok ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no such device");
        }
    }
    return code;
}

cJSON *presence_backup_json(void)
{
    lock();
    cJSON *a = pres_list_json(&s_list, true);
    unlock();
    return a;
}

bool presence_restore_json(const cJSON *arr)
{
    pres_list_t *n = calloc(1, sizeof(*n));
    if (!n) return false;
    char gone[PRES_MAX][20], kept[PRES_MAX][20];
    int ngone = 0, nkept = 0;
    lock();
    bool ok = pres_list_load(n, arr);
    if (ok) {
        for (int i = 0; i < s_list.count; i++)
            if (!pres_find(n, s_list.devs[i].id)) snprintf(gone[ngone++], 20, "%s", s_list.devs[i].id);
        s_list = *n;
        save();
        for (int i = 0; i < s_list.count; i++) snprintf(kept[nkept++], 20, "%s", s_list.devs[i].id);
    }
    unlock();
    free(n);
    for (int i = 0; i < ngone; i++) zw_driver_provider_changed(gone[i], ZW_PROVIDER_REMOVED);
    for (int i = 0; i < nkept; i++) zw_driver_provider_changed(kept[i], ZW_PROVIDER_DEVICE);
    kick();
    return ok;
}

bool presence_knows(const char *mac)
{
    uint8_t m[6];
    if (!s_lock || !pres_parse_mac(mac, m)) return false;
    lock();
    bool found = pres_by_mac(&s_list, m) != NULL;
    unlock();
    return found;
}
