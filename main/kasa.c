/* TP-Link Kasa plugs (kasa_model.h): the "kasa" task polls each plug every few seconds and
 * sends what was asked for (on / off) as soon as it is asked, over TCP port 9999. */
#include "kasa.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kasa_model.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "storage.h"
#include "zw_driver.h"

static const char *TAG = "kasa";

#define POLL_MS 10000
#define REPLY_MAX 4096

static EXT_RAM_BSS_ATTR kasa_list_t s_list;
EXT_RAM_BSS_ATTR static struct { char id[16]; int64_t polled; } s_poll[KASA_MAX];
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }
static void kick(void) { if (s_task) xTaskNotifyGive(s_task); }

static void save(void)
{
    cJSON *a = kasa_list_json(&s_list, true);
    char *s = cJSON_PrintUnformatted(a);
    cJSON_Delete(a);
    if (s) storage_save_kasa(s);
    cJSON_free(s);
}

/* when a plug was last read (under lock); slots of deleted plugs are reused */
static int64_t *polled_of(const char *id)
{
    int free_i = -1;
    for (int i = 0; i < KASA_MAX; i++) {
        if (s_poll[i].id[0] && !kasa_find(&s_list, s_poll[i].id)) s_poll[i].id[0] = 0;
        if (s_poll[i].id[0] && !strcmp(s_poll[i].id, id)) return &s_poll[i].polled;
        if (!s_poll[i].id[0] && free_i < 0) free_i = i;
    }
    if (free_i < 0) return NULL;
    snprintf(s_poll[free_i].id, sizeof(s_poll[free_i].id), "%s", id);
    s_poll[free_i].polled = 0;
    return &s_poll[free_i].polled;
}

/* ---- provider: called on the driver task ---- */

static int p_count(void *ctx)
{
    lock();
    int n = kasa_device_count(&s_list);
    unlock();
    return n;
}
static int p_device(void *ctx, int i, hub_device_t *d, hub_entity_t *e, int max)
{
    lock();
    int n = kasa_device(&s_list, i, d, e, max);
    unlock();
    return n;
}
static bool p_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    lock();
    bool ok = kasa_state(&s_list, id, st, len, attrs);
    unlock();
    return ok;
}
static hub_result_t p_service(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    lock();
    hub_result_t r = kasa_service(&s_list, id, svc, data);
    unlock();
    if (r == HUB_OK) kick();
    return r;
}
static const hub_provider_t s_provider = {.prefix = "kasa_", .device_count = p_count, .device = p_device,
                                          .state = p_state, .service = p_service};

/* ---- talking to a plug ---- */

static bool read_all(int s, uint8_t *buf, size_t n)
{
    for (size_t got = 0; got < n;) {
        int r = recv(s, buf + got, n - got, 0);
        if (r <= 0) return false;
        got += (size_t)r;
    }
    return true;
}

/* One request, one reply (text into reply). Returns "" or what went wrong. */
static const char *rpc(const char *host, const char *cmd, char *reply, size_t cap)
{
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(KASA_PORT)};
    if (!inet_aton(host, &a.sin_addr)) {
        struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
        if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return "unknown host name";
        a.sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return "out of sockets";
    struct linger lg = {.l_onoff = 1, .l_linger = 0}; /* no TIME_WAIT left behind */
    setsockopt(s, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    const char *err = "";
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        if (errno != EINPROGRESS) { err = "no answer from the plug"; goto done; }
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        struct timeval tv = {.tv_sec = 4}; /* a first SYN may wait on ARP; lwIP resends at 3 s */
        int e = 0;
        socklen_t l = sizeof(e);
        if (select(s + 1, NULL, &w, NULL, &tv) <= 0 || getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &l) || e) {
            err = "no answer from the plug";
            goto done;
        }
    }
    fcntl(s, F_SETFL, fl & ~O_NONBLOCK);
    struct timeval to = {.tv_sec = 3};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof(to));
    uint8_t out[160];
    size_t n = kasa_encode(cmd, out, sizeof(out));
    if (!n || send(s, out, n, 0) != (int)n) { err = "the plug stopped answering"; goto done; }
    uint8_t hdr[4];
    if (!read_all(s, hdr, 4)) { err = "the plug stopped answering"; goto done; }
    size_t len = (size_t)hdr[0] << 24 | (size_t)hdr[1] << 16 | (size_t)hdr[2] << 8 | hdr[3];
    if (len == 0 || len >= cap) { err = "reply too large"; goto done; }
    uint8_t *body = malloc(len);
    if (!body) { err = "out of memory"; goto done; }
    if (!read_all(s, body, len)) err = "the plug stopped answering";
    else kasa_decode(body, len, reply, cap);
    free(body);
done:
    close(s);
    return err;
}

/* ---- the task ---- */

/* the hub has an address on the home network (else every plug would look offline) */
static bool have_ip(void)
{
    esp_netif_ip_info_t ip;
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    return sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr;
}

static void kasa_task(void *arg)
{
    char *reply = malloc(REPLY_MAX);
    if (!reply) {
        ESP_LOGE(TAG, "no memory");
        vTaskDelete(NULL);
    }
    for (;;) {
        if (!have_ip()) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        char id[16] = "", host[KASA_HOST_LEN];
        int want = -1;
        bool emeter = false;
        int64_t now = now_ms();
        lock();
        /* a plug with a command waiting first, then the one read longest ago */
        int pick = -1;
        int64_t oldest = 0;
        for (int i = 0; i < s_list.count; i++) {
            kasa_t *k = &s_list.plugs[i];
            int64_t *p = polled_of(k->id);
            if (k->want >= 0) { pick = i; break; }
            if (p && (!*p || now - *p >= POLL_MS) && (pick < 0 || *p < oldest)) pick = i, oldest = *p;
        }
        if (pick >= 0) {
            kasa_t *k = &s_list.plugs[pick];
            snprintf(id, sizeof(id), "%s", k->id);
            snprintf(host, sizeof(host), "%s", k->host);
            want = k->want;
            k->want = -1;
            emeter = k->emeter;
            int64_t *p = polled_of(k->id);
            if (p) *p = now;
        }
        unlock();
        if (!id[0]) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }
        const char *err = "";
        if (want >= 0) {
            err = rpc(host, want ? KASA_CMD_ON : KASA_CMD_OFF, reply, REPLY_MAX);
            if (*err) ESP_LOGW(TAG, "%s: switching failed: %s", id, err);
        }
        if (!*err) err = rpc(host, emeter ? KASA_CMD_INFO_POWER : KASA_CMD_INFO, reply, REPLY_MAX);
        int ch = 0;
        lock();
        kasa_t *k = kasa_find(&s_list, id);
        if (k && !strcmp(k->host, host)) {
            if (*err) ch = kasa_set_offline(k, err);
            else {
                char before[HUB_NAME_LEN];
                snprintf(before, sizeof(before), "%s", k->alias);
                ch = kasa_set_reply(k, reply);
                if (ch < 0) ch = kasa_set_offline(k, "not a Kasa plug");
                else if (strcmp(before, k->alias)) save(); /* its own name, kept for the next start */
            }
        }
        unlock();
        if (ch & KASA_CHANGED_DEVICE) zw_driver_provider_changed(id, ZW_PROVIDER_DEVICE);
        else if (ch & KASA_CHANGED_STATE) zw_driver_provider_changed(id, ZW_PROVIDER_STATES);
        if (ch && *err) ESP_LOGW(TAG, "%s: %s", id, err);
    }
}

/* ---- public ---- */

const hub_provider_t *kasa_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    kasa_list_init(&s_list);
    char *saved = storage_load_kasa();
    cJSON *a = saved ? cJSON_Parse(saved) : NULL;
    if (saved && !kasa_list_load(&s_list, a)) ESP_LOGW(TAG, "saved plugs unreadable");
    cJSON_Delete(a);
    free(saved);
    if (s_list.count) ESP_LOGI(TAG, "%d plug(s)", s_list.count);
    return &s_provider;
}

esp_err_t kasa_start(void)
{
    if (s_task) return ESP_OK;
    return xTaskCreate(kasa_task, "kasa", 4096, NULL, 3, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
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

/* POST /api/kasa {"host","name"?}: adds a plug after checking that one answers there;
 * with "id": renames (or moves) it. */
static int add_plug(cJSON *body, char **out)
{
    const cJSON *host = cJSON_GetObjectItemCaseSensitive(body, "host");
    bool rename = cJSON_IsString(cJSON_GetObjectItemCaseSensitive(body, "id")) && !cJSON_IsString(host);
    char *reply = NULL;
    if (!rename) {
        if (!cJSON_IsString(host) || strlen(host->valuestring) >= KASA_HOST_LEN)
            return reply_msg(out, 400, "error", "host must be an address like 192.168.1.20");
        /* the same checks as saving, before any network */
        kasa_list_t *tmp = calloc(1, sizeof(*tmp));
        if (!tmp) return reply_msg(out, 503, "error", "out of memory");
        kasa_list_init(tmp);
        const char *bad = kasa_put(tmp, body, NULL, 0);
        free(tmp);
        if (bad && strcmp(bad, "no such plug")) return reply_msg(out, 400, "error", bad);
        reply = malloc(REPLY_MAX);
        if (!reply) return reply_msg(out, 503, "error", "out of memory");
        const char *err = rpc(host->valuestring, KASA_CMD_INFO, reply, REPLY_MAX);
        char alias[HUB_NAME_LEN], model[24];
        if (*err || !kasa_probe_reply(reply, alias, sizeof(alias), model, sizeof(model))) {
            free(reply);
            return reply_msg(out, 400, "error", *err ? err : "that device is not a Kasa plug or switch");
        }
    }
    char id[16] = "";
    lock();
    const char *err = kasa_put(&s_list, body, id, sizeof(id));
    if (!err) {
        kasa_t *k = kasa_find(&s_list, id);
        if (reply && k) kasa_set_reply(k, reply);
        save();
    }
    unlock();
    free(reply);
    if (err) return reply_msg(out, 400, "error", err);
    zw_driver_provider_changed(id, ZW_PROVIDER_DEVICE);
    kick();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", "ok");
    cJSON_AddStringToObject(o, "id", id);
    return reply_obj(out, 200, o);
}

int kasa_api(const char *method, const char *path, const char *body_str, char **out)
{
    bool get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    const char *rest = path + strlen("/api/kasa");
    if (*rest == '/') rest++;
    if (!*rest && get) {
        cJSON *o = cJSON_CreateObject();
        lock();
        cJSON_AddItemToObject(o, "plugs", kasa_list_json(&s_list, false));
        unlock();
        return reply_obj(out, 200, o);
    }
    if (!post) return reply_msg(out, 405, "error", "use POST");
    cJSON *body = body_str ? cJSON_Parse(body_str) : NULL;
    int code;
    if (!*rest) {
        code = add_plug(body, out);
    } else {
        char id[16];
        const char *slash = strchr(rest, '/');
        size_t n = slash ? (size_t)(slash - rest) : 0;
        if (!slash || n >= sizeof(id) || strcmp(slash, "/delete")) {
            code = reply_msg(out, 404, "error", "unknown plug request");
        } else {
            memcpy(id, rest, n);
            id[n] = 0;
            lock();
            bool ok = kasa_delete(&s_list, id);
            if (ok) save();
            unlock();
            if (ok) zw_driver_provider_changed(id, ZW_PROVIDER_REMOVED);
            code = ok ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no such plug");
        }
    }
    cJSON_Delete(body);
    return code;
}

cJSON *kasa_backup_json(void)
{
    lock();
    cJSON *a = kasa_list_json(&s_list, true);
    unlock();
    return a;
}

bool kasa_restore_json(const cJSON *arr)
{
    kasa_list_t *n = calloc(1, sizeof(*n));
    if (!n) return false;
    char gone[KASA_MAX][16], kept[KASA_MAX][16];
    int ngone = 0, nkept = 0;
    lock();
    bool ok = kasa_list_load(n, arr);
    if (ok) {
        for (int i = 0; i < s_list.count; i++)
            if (!kasa_find(n, s_list.plugs[i].id)) snprintf(gone[ngone++], 16, "%s", s_list.plugs[i].id);
        s_list = *n;
        memset(s_poll, 0, sizeof(s_poll));
        save();
        for (int i = 0; i < s_list.count; i++) snprintf(kept[nkept++], 16, "%s", s_list.plugs[i].id);
    }
    unlock();
    free(n);
    for (int i = 0; i < ngone; i++) zw_driver_provider_changed(gone[i], ZW_PROVIDER_REMOVED);
    for (int i = 0; i < nkept; i++) zw_driver_provider_changed(kept[i], ZW_PROVIDER_DEVICE);
    kick();
    return ok;
}

bool kasa_knows(const char *ip, const char *mac)
{
    if (!s_lock) return false;
    bool found = false;
    lock();
    for (int i = 0; i < s_list.count && !found; i++) {
        const kasa_t *k = &s_list.plugs[i];
        found = !strcmp(k->host, ip) || (mac[0] && !strcasecmp(k->mac, mac));
    }
    unlock();
    return found;
}
