/* Tasmota and Shelly relays (netplug_model.h): the "netplug" task reads each device every 10 s
 * and sends what was asked for (on / off) as soon as it is asked, over HTTP port 80.
 * The task's stack is in PSRAM, so it never writes flash: saving happens on the web server task. */
#include "netplug.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "netplug_model.h"
#include "storage.h"
#include "zw_driver.h"

static const char *TAG = "netplug";

#define POLL_MS   10000
#define REPLY_MAX 8192

static EXT_RAM_BSS_ATTR np_list_t s_list;
EXT_RAM_BSS_ATTR static struct { char id[16]; int64_t polled; } s_poll[NP_MAX];
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }
static void kick(void) { if (s_task) xTaskNotifyGive(s_task); }
static char *big_alloc(size_t n)
{
    char *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    return p ? p : malloc(n);
}

/* (under lock; web server task only: it writes flash) */
static void save(void)
{
    cJSON *a = np_list_json(&s_list, true);
    char *s = cJSON_PrintUnformatted(a);
    cJSON_Delete(a);
    if (s) storage_save_plugs(s);
    cJSON_free(s);
}

static int64_t *polled_of(const char *id)
{
    int free_i = -1;
    for (int i = 0; i < NP_MAX; i++) {
        if (s_poll[i].id[0] && !np_find(&s_list, s_poll[i].id)) s_poll[i].id[0] = 0;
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
    int n = np_device_count(&s_list);
    unlock();
    return n;
}
static int p_device(void *ctx, int i, hub_device_t *d, hub_entity_t *e, int max)
{
    lock();
    int n = np_device(&s_list, i, d, e, max);
    unlock();
    return n;
}
static bool p_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    lock();
    bool ok = np_state(&s_list, id, st, len, attrs);
    unlock();
    return ok;
}
static hub_result_t p_service(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    lock();
    hub_result_t r = np_service(&s_list, id, svc, data);
    unlock();
    if (r == HUB_OK) kick();
    return r;
}
static const hub_provider_t s_provider = {.prefix = "plug_", .device_count = p_count, .device = p_device,
                                          .state = p_state, .service = p_service};

/* ---- HTTP ---- */

/* in-place: a chunked body to a plain one */
static void dechunk(char *b)
{
    char *in = b, *out = b;
    for (;;) {
        char *end;
        long n = strtol(in, &end, 16);
        if (end == in || n <= 0) break;
        char *nl = strstr(end, "\r\n");
        if (!nl) break;
        in = nl + 2;
        size_t have = strlen(in);
        if ((size_t)n > have) n = (long)have;
        memmove(out, in, (size_t)n);
        out += n;
        in += n;
        if (!strncmp(in, "\r\n", 2)) in += 2;
    }
    *out = 0;
}

/* GET path from host port 80 (basic auth "admin:pass" when pass isn't ""). The body goes into
 * buf, *status gets the HTTP status. Returns "" or what went wrong. */
static const char *http_get(const char *host, const char *path, const char *pass, char *buf, size_t cap,
                            int *status, int timeout_s)
{
    *status = 0;
    buf[0] = 0;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(80)};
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
        if (errno != EINPROGRESS) { err = "no answer from the device"; goto done; }
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        struct timeval tv = {.tv_sec = timeout_s};
        int e = 0;
        socklen_t l = sizeof(e);
        if (select(s + 1, NULL, &w, NULL, &tv) <= 0 || getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &l) || e) {
            err = "no answer from the device";
            goto done;
        }
    }
    fcntl(s, F_SETFL, fl & ~O_NONBLOCK);
    struct timeval to = {.tv_sec = timeout_s};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof(to));
    char auth[140] = "";
    if (pass && pass[0]) {
        char up[NP_PASS_LEN + 8];
        int ul = snprintf(up, sizeof(up), "admin:%s", pass);
        unsigned char b64[110];
        size_t bl = 0;
        if (ul > 0 && mbedtls_base64_encode(b64, sizeof(b64) - 1, &bl, (const unsigned char *)up, (size_t)ul) == 0) {
            b64[bl] = 0;
            snprintf(auth, sizeof(auth), "Authorization: Basic %s\r\n", (const char *)b64);
        }
    }
    int n = snprintf(buf, cap, "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n%s\r\n", path, host, auth);
    if (n <= 0 || (size_t)n >= cap || send(s, buf, (size_t)n, 0) != n) { err = "the device stopped answering"; goto done; }
    size_t got = 0;
    for (;;) {
        if (got + 1 >= cap) { err = "reply too large"; goto done; }
        int r = recv(s, buf + got, cap - 1 - got, 0);
        if (r < 0) { err = got ? "" : "the device stopped answering"; break; }
        if (r == 0) break;
        got += (size_t)r;
    }
    buf[got] = 0;
    if (sscanf(buf, "HTTP/%*s %d", status) != 1) { err = "not a web server"; buf[0] = 0; goto done; }
    char *body = strstr(buf, "\r\n\r\n");
    if (!body) { buf[0] = 0; goto done; }
    *body = 0;
    bool chunked = strcasestr(buf, "transfer-encoding: chunked") != NULL;
    body += 4;
    memmove(buf, body, strlen(body) + 1);
    if (chunked) dechunk(buf);
done:
    close(s);
    return err;
}

/* Tasmota takes its password in the query */
static void tasmota_auth(char *path, size_t len, const char *pass)
{
    if (!pass || !pass[0]) return;
    size_t l = strlen(path);
    l += (size_t)snprintf(path + l, len > l ? len - l : 0, "&user=admin&password=");
    for (const unsigned char *p = (const unsigned char *)pass; *p && l + 4 < len; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("-_.~", *p))
            path[l++] = (char)*p;
        else
            l += (size_t)snprintf(path + l, len - l, "%%%02X", *p);
    }
    path[l < len ? l : len - 1] = 0;
}

static const char *get_for(const np_dev_t *d, const char *path, char *buf, size_t cap, int timeout_s)
{
    char p[200];
    snprintf(p, sizeof(p), "%s", path);
    if (d->kind == NP_TASMOTA) tasmota_auth(p, sizeof(p), d->pass);
    int st;
    const char *err = http_get(d->host, p, d->kind == NP_SHELLY1 ? d->pass : "", buf, cap, &st, timeout_s);
    if (*err) return err;
    if (st == 401) return d->pass[0] ? "wrong password" : "the device has a password";
    if (st != 200) return "the device refused the request";
    return "";
}

/* What answers at host: replies to /shelly (and a Gen2+ status) or Tasmota's Status 0. The
 * result says why not when it isn't one. */
static const char *identify(const char *host, const char *pass, char *buf, size_t cap, np_info_t *info, int timeout_s)
{
    memset(info, 0, sizeof(*info));
    int st;
    const char *err = http_get(host, "/shelly", "", buf, cap, &st, timeout_s);
    if (*err) return err;
    if (st == 200 && buf[0] == '{') {
        cJSON *o = cJSON_Parse(buf);
        const cJSON *gen = cJSON_GetObjectItemCaseSensitive(o, "gen");
        bool gen2 = cJSON_IsNumber(gen) && gen->valueint >= 2;
        cJSON_Delete(o);
        char *shelly = strdup(buf);
        if (!shelly) return "out of memory";
        char *status = NULL;
        if (gen2 && !*http_get(host, "/rpc/Shelly.GetStatus", "", buf, cap, &st, timeout_s) && st == 200) status = buf;
        bool ok = np_identify(shelly, NULL, status, info);
        free(shelly);
        if (ok) return "";
        if (info->kind == NP_NONE) return "that Shelly has no relay to switch";
    }
    char p[200] = "/cm?cmnd=Status%200";
    tasmota_auth(p, sizeof(p), pass);
    err = http_get(host, p, "", buf, cap, &st, timeout_s);
    if (*err) return err;
    if (st == 401 || strstr(buf, "\"WARNING\":\"Need user")) {
        info->kind = NP_TASMOTA;
        info->needs_pass = true;
        return pass && pass[0] ? "wrong password" : "the device has a password";
    }
    if (st == 200 && np_identify(NULL, buf, NULL, info)) return "";
    return "that device is not a Tasmota or Shelly relay";
}

/* ---- the task ---- */

static bool have_ip(void)
{
    esp_netif_ip_info_t ip;
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    return sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr;
}

static void netplug_task(void *arg)
{
    char *reply = big_alloc(REPLY_MAX);
    np_dev_t *d = calloc(1, sizeof(*d)); /* a copy to work from, off the lock */
    if (!reply || !d) {
        ESP_LOGE(TAG, "no memory");
        vTaskDeleteWithCaps(NULL);
    }
    for (;;) {
        if (!have_ip()) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        int64_t now = now_ms();
        bool picked = false;
        lock();
        int pick = -1;
        int64_t oldest = 0;
        for (int i = 0; i < s_list.count; i++) {
            np_dev_t *k = &s_list.devs[i];
            int64_t *p = polled_of(k->id);
            bool waiting = false;
            for (int c = 0; c < NP_CH_MAX; c++) waiting |= k->want[c] >= 0;
            if (waiting) { pick = i; break; }
            if (p && (!*p || now - *p >= POLL_MS) && (pick < 0 || *p < oldest)) pick = i, oldest = *p;
        }
        if (pick >= 0) {
            np_dev_t *k = &s_list.devs[pick];
            *d = *k;
            for (int c = 0; c < NP_CH_MAX; c++) k->want[c] = -1;
            int64_t *p = polled_of(k->id);
            if (p) *p = now;
            picked = true;
        }
        unlock();
        if (!picked) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }
        const char *err = "";
        for (int c = 0; c < d->n_ch && !*err; c++) {
            char p[96];
            if (d->want[c] < 0 || !np_switch_path(d, c, d->want[c] > 0, p, sizeof(p))) continue;
            err = get_for(d, p, reply, REPLY_MAX, 4);
            if (*err) ESP_LOGW(TAG, "%s: switching failed: %s", d->id, err);
        }
        if (!*err) err = get_for(d, np_status_path(d), reply, REPLY_MAX, 4);
        int ch = 0;
        lock();
        np_dev_t *k = np_find(&s_list, d->id);
        if (k && !strcmp(k->host, d->host) && k->kind == d->kind) {
            if (*err) ch = np_set_offline(k, err);
            else if ((ch = np_set_reply(k, reply)) < 0) ch = np_set_offline(k, "unexpected reply");
        }
        unlock();
        if (ch & NP_CHANGED_DEVICE) zw_driver_provider_changed(d->id, ZW_PROVIDER_DEVICE);
        else if (ch & NP_CHANGED_STATE) zw_driver_provider_changed(d->id, ZW_PROVIDER_STATES);
        if (ch && *err) ESP_LOGW(TAG, "%s: %s", d->id, err);
    }
}

/* ---- public ---- */

const hub_provider_t *netplug_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    np_list_init(&s_list);
    char *saved = storage_load_plugs();
    cJSON *a = saved ? cJSON_Parse(saved) : NULL;
    if (saved && !np_list_load(&s_list, a)) ESP_LOGW(TAG, "saved devices unreadable");
    cJSON_Delete(a);
    free(saved);
    if (s_list.count) ESP_LOGI(TAG, "%d device(s)", s_list.count);
    return &s_provider;
}

esp_err_t netplug_start(void)
{
    if (s_task) return ESP_OK;
    return xTaskCreatePinnedToCoreWithCaps(netplug_task, "netplug", 4096, NULL, 3, &s_task, tskNO_AFFINITY,
                                           MALLOC_CAP_SPIRAM) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

const char *netplug_probe(const char *ip, char *name, size_t name_len)
{
    if (name_len) name[0] = 0;
    char *buf = big_alloc(REPLY_MAX);
    if (!buf) return NULL;
    np_info_t info;
    const char *err = identify(ip, "", buf, REPLY_MAX, &info, 2);
    free(buf);
    if (*err && !info.needs_pass) return NULL;
    if (name_len) snprintf(name, name_len, "%s", info.label);
    return info.kind == NP_TASMOTA ? "tasmota" : info.kind != NP_NONE ? "shelly" : NULL;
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

/* POST /api/plugs {"host","name"?,"pass"?}: adds a device after asking it what it is;
 * {"id","name"?,"pass"?,"host"?}: changes one. A device with a password answers
 * {"error", "needs_pass":true}. */
static int add_dev(cJSON *body, char **out)
{
    const cJSON *idj = cJSON_GetObjectItemCaseSensitive(body, "id");
    const cJSON *host = cJSON_GetObjectItemCaseSensitive(body, "host");
    const cJSON *pass = cJSON_GetObjectItemCaseSensitive(body, "pass");
    bool change = cJSON_IsString(idj);
    np_info_t info = {0};
    bool have_info = false;
    if (!change || cJSON_IsString(host) || cJSON_IsString(pass)) {
        char h[NP_HOST_LEN] = "", pw[NP_PASS_LEN] = "";
        if (cJSON_IsString(host)) snprintf(h, sizeof(h), "%s", host->valuestring);
        if (cJSON_IsString(pass)) snprintf(pw, sizeof(pw), "%s", pass->valuestring);
        if (change) {
            lock();
            np_dev_t *d = np_find(&s_list, idj->valuestring);
            if (d && !h[0]) snprintf(h, sizeof(h), "%s", d->host);
            if (d && !cJSON_IsString(pass)) snprintf(pw, sizeof(pw), "%s", d->pass);
            unlock();
            if (!d) return reply_msg(out, 404, "error", "no such device");
        }
        if (!h[0] || (cJSON_IsString(host) && strlen(host->valuestring) >= NP_HOST_LEN))
            return reply_msg(out, 400, "error", "host must be an address like 192.168.1.20");
        /* the same checks as saving, before any network */
        np_list_t *tmp = heap_caps_calloc(1, sizeof(*tmp), MALLOC_CAP_SPIRAM);
        if (!tmp) return reply_msg(out, 503, "error", "out of memory");
        np_list_init(tmp);
        np_info_t fake = {.kind = NP_TASMOTA, .n_ch = 1};
        cJSON *probe = cJSON_Duplicate(body, true);
        cJSON_DeleteItemFromObjectCaseSensitive(probe, "id");
        const char *bad = np_put(tmp, probe, &fake, NULL, 0);
        cJSON_Delete(probe);
        free(tmp);
        if (bad && cJSON_IsString(host)) return reply_msg(out, 400, "error", bad);
        char *buf = big_alloc(REPLY_MAX);
        if (!buf) return reply_msg(out, 503, "error", "out of memory");
        const char *err = identify(h, pw, buf, REPLY_MAX, &info, 4);
        free(buf);
        if (!*err && info.needs_pass && info.kind == NP_SHELLY2)
            err = "this Shelly has a password: turn it off in the Shelly app (Settings, Authentication)";
        if (!*err && info.needs_pass && info.kind == NP_SHELLY1 && !pw[0]) err = "the device has a password";
        if (*err) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "error", err);
            if (info.needs_pass && info.kind != NP_SHELLY2) cJSON_AddBoolToObject(o, "needs_pass", true);
            return reply_obj(out, 400, o);
        }
        have_info = true;
    }
    char id[16] = "";
    lock();
    const char *err = np_put(&s_list, body, have_info ? &info : NULL, id, sizeof(id));
    if (!err) {
        np_dev_t *d = np_find(&s_list, id);
        if (d) d->checked = false;
        save();
    }
    unlock();
    if (err) return reply_msg(out, 400, "error", err);
    zw_driver_provider_changed(id, ZW_PROVIDER_DEVICE);
    lock();
    int64_t *p = polled_of(id);
    if (p) *p = 0; /* read it now */
    unlock();
    kick();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", "ok");
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddStringToObject(o, "kind", have_info ? np_kind_str(info.kind) : "");
    return reply_obj(out, 200, o);
}

int netplug_api(const char *method, const char *path, const char *body_str, char **out)
{
    bool get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    const char *rest = path + strlen("/api/plugs");
    if (*rest == '/') rest++;
    if (!*rest && get) {
        cJSON *o = cJSON_CreateObject();
        lock();
        cJSON_AddItemToObject(o, "plugs", np_list_json(&s_list, false));
        unlock();
        return reply_obj(out, 200, o);
    }
    if (!post) return reply_msg(out, 405, "error", "use POST");
    cJSON *body = body_str ? cJSON_Parse(body_str) : NULL;
    int code;
    if (!*rest) {
        code = add_dev(body, out);
    } else {
        char id[16];
        const char *slash = strchr(rest, '/');
        size_t n = slash ? (size_t)(slash - rest) : 0;
        if (!slash || n >= sizeof(id) || strcmp(slash, "/delete")) {
            code = reply_msg(out, 404, "error", "unknown request");
        } else {
            memcpy(id, rest, n);
            id[n] = 0;
            lock();
            bool ok = np_delete(&s_list, id);
            if (ok) save();
            unlock();
            if (ok) zw_driver_provider_changed(id, ZW_PROVIDER_REMOVED);
            code = ok ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no such device");
        }
    }
    cJSON_Delete(body);
    return code;
}

cJSON *netplug_backup_json(void)
{
    lock();
    cJSON *a = np_list_json(&s_list, true);
    unlock();
    return a;
}

bool netplug_restore_json(const cJSON *arr)
{
    np_list_t *n = heap_caps_calloc(1, sizeof(*n), MALLOC_CAP_SPIRAM);
    char (*gone)[16] = calloc(NP_MAX * 2, 16), (*kept)[16] = gone ? gone + NP_MAX : NULL;
    if (!n || !gone) {
        free(n);
        free(gone);
        return false;
    }
    int ngone = 0, nkept = 0;
    lock();
    bool ok = np_list_load(n, arr);
    if (ok) {
        for (int i = 0; i < s_list.count; i++)
            if (!np_find(n, s_list.devs[i].id)) snprintf(gone[ngone++], 16, "%s", s_list.devs[i].id);
        s_list = *n;
        memset(s_poll, 0, sizeof(s_poll));
        save();
        for (int i = 0; i < s_list.count; i++) snprintf(kept[nkept++], 16, "%s", s_list.devs[i].id);
    }
    unlock();
    free(n);
    for (int i = 0; i < ngone; i++) zw_driver_provider_changed(gone[i], ZW_PROVIDER_REMOVED);
    for (int i = 0; i < nkept; i++) zw_driver_provider_changed(kept[i], ZW_PROVIDER_DEVICE);
    free(gone);
    kick();
    return ok;
}

bool netplug_knows(const char *ip, const char *mac)
{
    if (!s_lock) return false;
    bool found = false;
    lock();
    for (int i = 0; i < s_list.count && !found; i++) {
        const np_dev_t *k = &s_list.devs[i];
        found = !strcmp(k->host, ip) || (mac[0] && k->mac[0] && !strcasecmp(k->mac, mac));
    }
    unlock();
    return found;
}
