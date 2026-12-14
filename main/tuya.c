/* Tuya devices (tuya.h): listening for their discovery broadcasts, and the "tuya" task that reads
 * and controls the ones added (tuya_model.h) over TCP 6668, protocol 3.3, one connection per
 * exchange (a device takes only a few connections at once; its own app may hold one). */
#include "tuya.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <errno.h>
#include <fcntl.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#include "mbedtls/gcm.h"
#include "storage.h"
#include "tuya_model.h"
#include "zw_driver.h"

static const char *TAG = "tuya";

#define FOUND_MAX 24

typedef struct {
    tuya_found_t f;
    int64_t heard; /* seconds since boot */
} found_t;

static found_t s_found[FOUND_MAX];
static int s_nfound;
static SemaphoreHandle_t s_lock; /* the broadcasts heard */

#define POLL_MS 20000
#define BUF_MAX 2048

static EXT_RAM_BSS_ATTR ty_list_t s_list; /* the devices added */
static SemaphoreHandle_t s_dlock;
static TaskHandle_t s_task;
/* per device, by id: what to send, and when it was last read */
EXT_RAM_BSS_ATTR static struct {
    char id[16];
    cJSON *want;
    int64_t polled;
    bool device22; /* answers queries only as "control new" with the data points named */
} s_ctl[TY_MAX];

static int64_t now_s(void) { return esp_timer_get_time() / 1000000; }

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* protocol 3.5 broadcasts: 00006699 frames, AES-GCM with the shared discovery key */
static bool decode_6699(const uint8_t *p, size_t len, tuya_found_t *out)
{
    if (len < 18 + 12 + 16 + 4) return false;
    size_t n = get32(p + 14);
    if (n < 12 + 16 + 1 || 18 + n > len) return false;
    const uint8_t *iv = p + 18, *ct = p + 18 + 12, *tag = p + 18 + n - 16;
    size_t ctl = n - 12 - 16;
    uint8_t *plain = malloc(ctl + 1);
    if (!plain) return false;
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    bool ok = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, TUYA_UDP_KEY, 128) == 0 &&
              mbedtls_gcm_auth_decrypt(&g, ctl, iv, 12, p + 4, 14, tag, 16, ct, plain) == 0;
    mbedtls_gcm_free(&g);
    if (ok) {
        plain[ctl] = 0;
        const char *j = (const char *)plain;
        if (j[0] != '{' && ctl > 4) j += 4; /* a return code first */
        ok = tuya_discovery_json(j, out);
    }
    free(plain);
    return ok;
}

static void remember(const tuya_found_t *f)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = 0;
    while (i < s_nfound && strcmp(s_found[i].f.id, f->id)) i++;
    if (i == s_nfound) {
        if (s_nfound < FOUND_MAX) s_nfound++;
        else { /* full: the one not heard from longest */
            i = 0;
            for (int k = 1; k < FOUND_MAX; k++)
                if (s_found[k].heard < s_found[i].heard) i = k;
        }
        const char *name = tuya_product_name(f->product);
        ESP_LOGI(TAG, "heard %s at %s (protocol %s%s%s)", f->id, f->ip, f->version[0] ? f->version : "?",
                 name ? ", " : "", name ? name : "");
    }
    s_found[i].f = *f;
    s_found[i].heard = now_s();
    xSemaphoreGive(s_lock);
}

static int udp_socket(int port)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(s);
        return -1;
    }
    return s;
}

/* its stack is in PSRAM: it never writes flash */
static void listen_task(void *arg)
{
    int socks[2] = {udp_socket(TUYA_UDP_PLAIN), udp_socket(TUYA_UDP_ENCRYPTED)};
    if (socks[0] < 0 && socks[1] < 0) {
        ESP_LOGE(TAG, "can't listen for Tuya broadcasts");
        vTaskDelete(NULL);
        return;
    }
    static uint8_t buf[1024];
    for (;;) {
        fd_set rd;
        FD_ZERO(&rd);
        int mx = -1;
        for (int i = 0; i < 2; i++)
            if (socks[i] >= 0) {
                FD_SET(socks[i], &rd);
                if (socks[i] > mx) mx = socks[i];
            }
        if (select(mx + 1, &rd, NULL, NULL, NULL) <= 0) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        for (int i = 0; i < 2; i++) {
            if (socks[i] < 0 || !FD_ISSET(socks[i], &rd)) continue;
            int n = recv(socks[i], buf, sizeof(buf), 0);
            if (n <= 0) continue;
            tuya_found_t f;
            bool ok = n >= 4 && get32(buf) == 0x00006699 ? decode_6699(buf, (size_t)n, &f)
                                                          : tuya_discovery_decode(buf, (size_t)n, &f);
            if (ok) remember(&f);
        }
    }
}


bool tuya_lookup(const char *ip, tuya_found_t *out)
{
    if (!s_lock || !ip) return false;
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_nfound && !ok; i++)
        if (!strcmp(s_found[i].f.ip, ip)) *out = s_found[i].f, ok = true;
    xSemaphoreGive(s_lock);
    return ok;
}



/* what a device id's broadcast said (product, version, address), false = nothing heard */
static bool lookup_id(const char *dev_id, tuya_found_t *out)
{
    if (!s_lock || !dev_id) return false;
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_nfound && !ok; i++)
        if (!strcmp(s_found[i].f.id, dev_id)) *out = s_found[i].f, ok = true;
    xSemaphoreGive(s_lock);
    return ok;
}

/* ---- the devices added ---- */

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static void dlock(void) { xSemaphoreTake(s_dlock, portMAX_DELAY); }
static void dunlock(void) { xSemaphoreGive(s_dlock); }
static void kick(void) { if (s_task) xTaskNotifyGive(s_task); }

static void save(void)
{
    cJSON *a = ty_list_json(&s_list, true);
    char *s = cJSON_PrintUnformatted(a);
    cJSON_Delete(a);
    if (s) storage_save_tuya(s);
    cJSON_free(s);
}

/* a device's slot in s_ctl (under dlock); slots of deleted devices are freed */
static int ctl_of(const char *id)
{
    int free_i = -1;
    for (int i = 0; i < TY_MAX; i++) {
        if (s_ctl[i].id[0] && !ty_find(&s_list, s_ctl[i].id)) {
            cJSON_Delete(s_ctl[i].want);
            memset(&s_ctl[i], 0, sizeof(s_ctl[i]));
        }
        if (s_ctl[i].id[0] && !strcmp(s_ctl[i].id, id)) return i;
        if (!s_ctl[i].id[0] && free_i < 0) free_i = i;
    }
    if (free_i >= 0) snprintf(s_ctl[free_i].id, sizeof(s_ctl[free_i].id), "%s", id);
    return free_i;
}

/* ---- provider: called on the driver task ---- */

static int p_count(void *ctx)
{
    dlock();
    int n = ty_device_count(&s_list);
    dunlock();
    return n;
}
static int p_device(void *ctx, int i, hub_device_t *d, hub_entity_t *e, int max)
{
    dlock();
    int n = ty_device(&s_list, i, d, e, max);
    dunlock();
    return n;
}
static bool p_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    dlock();
    bool ok = ty_state(&s_list, id, st, len, attrs);
    dunlock();
    return ok;
}
static hub_result_t p_service(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    cJSON *dps = NULL;
    char dev[16];
    dlock();
    hub_result_t r = ty_service(&s_list, id, svc, data, &dps, dev, sizeof(dev));
    if (r == HUB_OK) {
        int c = ctl_of(dev);
        if (c < 0) r = HUB_ERR_BUSY;
        else if (!s_ctl[c].want) s_ctl[c].want = dps, dps = NULL;
        else { /* merge with what is still waiting */
            cJSON *x = dps->child;
            while (x) {
                cJSON *next = x->next;
                cJSON_DeleteItemFromObjectCaseSensitive(s_ctl[c].want, x->string);
                cJSON_AddItemToObject(s_ctl[c].want, x->string, cJSON_DetachItemViaPointer(dps, x));
                x = next;
            }
        }
    }
    dunlock();
    cJSON_Delete(dps);
    if (r == HUB_OK) kick();
    return r;
}
static const hub_provider_t s_provider = {.prefix = "tuya_", .device_count = p_count, .device = p_device,
                                          .state = p_state, .service = p_service};

/* ---- talking to a device ---- */

typedef struct {
    int s;
    uint8_t key[16];
    char dev_id[TUYA_ID_LEN];
    uint32_t seq;
    uint8_t *buf; /* BUF_MAX */
    size_t have;
} conn_t;

static const char *open_conn(conn_t *c, const char *ip)
{
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(TUYA_PORT)};
    if (!inet_aton(ip, &a.sin_addr)) return "bad address";
    c->s = socket(AF_INET, SOCK_STREAM, 0);
    if (c->s < 0) return "out of sockets";
    struct linger lg = {.l_onoff = 1, .l_linger = 0};
    setsockopt(c->s, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
    int fl = fcntl(c->s, F_GETFL, 0);
    fcntl(c->s, F_SETFL, fl | O_NONBLOCK);
    if (connect(c->s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(c->s, &w);
        struct timeval tv = {.tv_sec = 4};
        int e = 0;
        socklen_t l = sizeof(e);
        if (errno != EINPROGRESS || select(c->s + 1, NULL, &w, NULL, &tv) <= 0 ||
            getsockopt(c->s, SOL_SOCKET, SO_ERROR, &e, &l) || e) {
            close(c->s);
            c->s = -1;
            return "no answer from the device";
        }
    }
    fcntl(c->s, F_SETFL, fl & ~O_NONBLOCK);
    struct timeval to = {.tv_sec = 3};
    setsockopt(c->s, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof(to));
    c->have = 0;
    return "";
}

static bool send_msg(conn_t *c, uint32_t cmd, const cJSON *dps)
{
    uint8_t out[512];
    size_t n = tuya_message33(c->key, ++c->seq, cmd, c->dev_id, (uint32_t)time(NULL), dps, out, sizeof(out));
    return n && send(c->s, out, n, 0) == (int)n;
}

/* The next frame's JSON within ms: 1 = *json (free() it) for cmd *cmd, 0 = a frame with none,
 * -1 = nothing more (timeout or closed), -2 = a frame that can't be decrypted (wrong key). */
static int next_msg(conn_t *c, int ms, uint32_t *cmd, char **json)
{
    int64_t end = now_ms() + ms;
    for (;;) {
        tuya_frame_t f;
        int n = tuya_frame_parse(c->buf, c->have, &f);
        if (n < 0) { /* skip a byte */
            memmove(c->buf, c->buf + 1, --c->have);
            continue;
        }
        if (n > 0) {
            *cmd = f.cmd;
            *json = tuya_payload33(c->key, &f);
            bool had = f.plen > 8; /* more than a return code */
            memmove(c->buf, c->buf + n, c->have - (size_t)n);
            c->have -= (size_t)n;
            if (*json) return 1;
            return had && f.cmd != TUYA_CMD_CONTROL ? -2 : 0;
        }
        if (c->have >= BUF_MAX) c->have = 0; /* a frame too big for us: drop it */
        int left = (int)(end - now_ms());
        if (left <= 0) return -1;
        struct timeval to = {.tv_sec = left / 1000, .tv_usec = (left % 1000) * 1000};
        setsockopt(c->s, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to));
        int r = recv(c->s, c->buf + c->have, BUF_MAX - c->have, 0);
        if (r <= 0) return -1;
        c->have += (size_t)r;
    }
}

/* the data points a "device22" is asked for: the ones it has shown, else the usual ones */
static cJSON *dps_query22(const ty_dev_t *d)
{
    cJSON *o = cJSON_CreateObject();
    char k[12];
    for (int i = 0; i < d->ndp; i++) {
        snprintf(k, sizeof(k), "%d", d->dp[i].id);
        cJSON_AddNullToObject(o, k);
    }
    static const int usual[] = {1, 4, 8, 14, 15, 20, 21, 24, 25, 26, 27, 28, 29, 102, 103};
    if (!d->ndp)
        for (size_t i = 0; i < sizeof(usual) / sizeof(usual[0]); i++) {
            snprintf(k, sizeof(k), "%d", usual[i]);
            cJSON_AddNullToObject(o, k);
        }
    return o;
}

/* One exchange with a device: sends want (if any), then reads its data points into *got (a new
 * object). Returns "" or what went wrong. */
static const char *exchange(const ty_dev_t *snap, const cJSON *want, bool *device22, uint8_t *buf, cJSON **got)
{
    *got = NULL;
    conn_t c = {.s = -1, .buf = buf, .seq = 0};
    memcpy(c.key, snap->key, 16);
    snprintf(c.dev_id, sizeof(c.dev_id), "%s", snap->dev_id);
    const char *err = open_conn(&c, snap->ip);
    if (*err) return err;
    cJSON *all = cJSON_CreateObject();
    uint32_t cmd;
    char *json;
    int r;
    if (want) {
        if (!send_msg(&c, TUYA_CMD_CONTROL, want)) { err = "the device stopped answering"; goto done; }
        /* its answer, and the new values it reports */
        while ((r = next_msg(&c, 1500, &cmd, &json)) >= 0) {
            if (r == 1) {
                cJSON *j = cJSON_Parse(json);
                cJSON *dps = cJSON_GetObjectItemCaseSensitive(j, "dps");
                for (cJSON *x = dps ? dps->child : NULL; x; x = x->next) {
                    cJSON_DeleteItemFromObjectCaseSensitive(all, x->string);
                    cJSON_AddItemToObject(all, x->string, cJSON_Duplicate(x, 1));
                }
                cJSON_Delete(j);
                free(json);
            }
        }
        if (r == -2) { err = "wrong local key"; goto done; }
    }
    for (int attempt = 0; attempt < 2; attempt++) {
        cJSON *q = *device22 ? dps_query22(snap) : NULL;
        bool sent = send_msg(&c, *device22 ? 0x0d : TUYA_CMD_DP_QUERY, q);
        cJSON_Delete(q);
        if (!sent) { err = "the device stopped answering"; goto done; }
        bool done_q = false, retry = false;
        while (!done_q && (r = next_msg(&c, 3000, &cmd, &json)) >= 0) {
            if (r != 1) continue;
            if (strstr(json, "data unvalid")) { /* this one is a "device22" */
                retry = !*device22;
                *device22 = true;
                free(json);
                break;
            }
            cJSON *j = cJSON_Parse(json);
            free(json);
            cJSON *dps = cJSON_GetObjectItemCaseSensitive(j, "dps");
            for (cJSON *x = dps ? dps->child : NULL; x; x = x->next) {
                cJSON_DeleteItemFromObjectCaseSensitive(all, x->string);
                cJSON_AddItemToObject(all, x->string, cJSON_Duplicate(x, 1));
            }
            cJSON_Delete(j);
            /* a query's answer ends it; a device22's values come as status reports */
            if (cmd == TUYA_CMD_DP_QUERY || (*device22 && dps)) done_q = true;
        }
        if (r == -2) { err = "wrong local key"; goto done; }
        if (!retry) break;
    }
    if (!all->child) err = "the device didn't say its state";
done:
    if (c.s >= 0) close(c.s);
    if (*err) cJSON_Delete(all);
    else *got = all;
    return err;
}

/* the hub has an address on the home network */
static bool have_ip(void)
{
    esp_netif_ip_info_t ip;
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    return sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr;
}

/* its stack is in PSRAM: it never writes flash (addresses learnt are not saved) */
static void ctl_task(void *arg)
{
    uint8_t *buf = heap_caps_malloc(BUF_MAX, MALLOC_CAP_SPIRAM);
    ty_dev_t *snap = heap_caps_malloc(sizeof(ty_dev_t), MALLOC_CAP_SPIRAM);
    if (!buf || !snap) {
        ESP_LOGE(TAG, "no memory");
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        if (!have_ip()) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        int64_t now = now_ms();
        cJSON *want = NULL;
        bool d22 = false, found = false;
        int changed = 0;
        char changed_id[16] = "";
        dlock();
        /* a device with a command waiting first, then the one read longest ago */
        int pick = -1, pc = -1;
        int64_t oldest = 0;
        for (int i = 0; i < s_list.count; i++) {
            ty_dev_t *d = &s_list.devs[i];
            tuya_found_t f;
            if (lookup_id(d->dev_id, &f)) { /* what its broadcast says */
                if (strcmp(d->ip, f.ip) || strcmp(d->product, f.product) || strcmp(d->version, f.version)) {
                    snprintf(d->ip, sizeof(d->ip), "%s", f.ip);
                    snprintf(d->product, sizeof(d->product), "%s", f.product);
                    snprintf(d->version, sizeof(d->version), "%s", f.version);
                    changed |= TY_CHANGED_DEVICE;
                    snprintf(changed_id, sizeof(changed_id), "%s", d->id);
                }
            }
            int c = ctl_of(d->id);
            if (c < 0 || !d->ip[0]) continue;
            if (s_ctl[c].want) { pick = i, pc = c; break; }
            if ((!s_ctl[c].polled || now - s_ctl[c].polled >= POLL_MS) && (pick < 0 || s_ctl[c].polled < oldest))
                pick = i, pc = c, oldest = s_ctl[c].polled;
        }
        if (pick >= 0) {
            *snap = s_list.devs[pick];
            want = s_ctl[pc].want;
            s_ctl[pc].want = NULL;
            s_ctl[pc].polled = now;
            d22 = s_ctl[pc].device22;
            found = true;
        }
        dunlock();
        if (changed) zw_driver_provider_changed(changed_id, ZW_PROVIDER_DEVICE);
        if (!found) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
            continue;
        }
        if (snap->version[0] && strcmp(snap->version, "3.3")) {
            cJSON_Delete(want);
            dlock();
            ty_dev_t *d = ty_find(&s_list, snap->id);
            int ch = d ? ty_set_offline(d, "this device speaks a Tuya protocol not supported yet") : 0;
            dunlock();
            if (ch) zw_driver_provider_changed(snap->id, ZW_PROVIDER_DEVICE);
            continue;
        }
        cJSON *got = NULL;
        const char *err = exchange(snap, want, &d22, buf, &got);
        if (want && *err) ESP_LOGW(TAG, "%s: sending failed: %s", snap->id, err);
        cJSON_Delete(want);
        int ch = 0;
        dlock();
        ty_dev_t *d = ty_find(&s_list, snap->id);
        int c = d ? ctl_of(d->id) : -1;
        if (c >= 0) s_ctl[c].device22 = d22;
        if (d && !strcmp(d->dev_id, snap->dev_id)) {
            if (*err) ch = ty_set_offline(d, err);
            else ch = ty_set_dps(d, got, time(NULL));
        }
        dunlock();
        cJSON_Delete(got);
        if (ch & TY_CHANGED_DEVICE) zw_driver_provider_changed(snap->id, ZW_PROVIDER_DEVICE);
        else if (ch & TY_CHANGED_STATE) zw_driver_provider_changed(snap->id, ZW_PROVIDER_STATES);
        if (ch && *err) ESP_LOGW(TAG, "%s: %s", snap->id, err);
    }
}

/* ---- public ---- */

const hub_provider_t *tuya_init(void)
{
    s_dlock = xSemaphoreCreateMutex();
    ty_list_init(&s_list);
    char *saved = storage_load_tuya();
    cJSON *a = saved ? cJSON_Parse(saved) : NULL;
    if (saved && !ty_list_load(&s_list, a)) ESP_LOGW(TAG, "saved devices unreadable");
    cJSON_Delete(a);
    free(saved);
    if (s_list.count) ESP_LOGI(TAG, "%d device(s)", s_list.count);
    return &s_provider;
}

esp_err_t tuya_start(void)
{
    if (s_lock) return ESP_OK;
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCoreWithCaps(listen_task, "tuya_udp", 4096, NULL, 2, NULL, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCoreWithCaps(ctl_task, "tuya", 4096, NULL, 3, &s_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}

static int reply(char **out, int code, cJSON *o)
{
    *out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return code;
}

static int reply_msg(char **out, int code, const char *key, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, key, msg);
    return reply(out, code, o);
}

/* POST /api/tuya {"dev_id","key","name"?,"ip"?}: adds a device after checking that it answers
 * with that key; with "id": renames it or changes its key / address (checked again). */
static int put_device(cJSON *body, char **out)
{
    if (!cJSON_IsObject(body)) return reply_msg(out, 400, "error", "expected an object");
    /* the same checks as saving, before any network */
    ty_list_t *tmp = heap_caps_calloc(1, sizeof(*tmp), MALLOC_CAP_SPIRAM);
    ty_dev_t *probe = heap_caps_calloc(1, sizeof(*probe), MALLOC_CAP_SPIRAM);
    uint8_t *buf = heap_caps_malloc(BUF_MAX, MALLOC_CAP_SPIRAM);
    int code;
    if (!tmp || !probe || !buf) {
        code = reply_msg(out, 503, "error", "out of memory");
        goto done;
    }
    const cJSON *idj = cJSON_GetObjectItemCaseSensitive(body, "id");
    dlock();
    *tmp = s_list;
    dunlock();
    char id[16] = "";
    const char *bad = ty_put(tmp, body, id, sizeof(id));
    if (bad) {
        code = reply_msg(out, cJSON_IsString(idj) && !strcmp(bad, "no such device") ? 404 : 400, "error", bad);
        goto done;
    }
    *probe = *ty_find(tmp, id);
    bool check = !cJSON_IsString(idj) || cJSON_GetObjectItemCaseSensitive(body, "key") ||
                 cJSON_GetObjectItemCaseSensitive(body, "ip") || cJSON_GetObjectItemCaseSensitive(body, "dev_id");
    cJSON *got = NULL;
    if (check) {
        tuya_found_t f;
        if (lookup_id(probe->dev_id, &f)) {
            if (!probe->ip[0] || !cJSON_GetObjectItemCaseSensitive(body, "ip")) snprintf(probe->ip, sizeof(probe->ip), "%s", f.ip);
            snprintf(probe->product, sizeof(probe->product), "%s", f.product);
            snprintf(probe->version, sizeof(probe->version), "%s", f.version);
        }
        if (!probe->ip[0]) {
            code = reply_msg(out, 400, "error", "the device hasn't been heard on the network: give its address");
            goto done;
        }
        if (probe->version[0] && strcmp(probe->version, "3.3")) {
            code = reply_msg(out, 400, "error", "this device speaks a Tuya protocol not supported yet");
            goto done;
        }
        bool d22 = false;
        const char *err = exchange(probe, NULL, &d22, buf, &got);
        if (*err) {
            code = reply_msg(out, 400, "error", err);
            goto done;
        }
    }
    dlock();
    const char *err = ty_put(&s_list, body, id, sizeof(id));
    ty_dev_t *d = err ? NULL : ty_find(&s_list, id);
    if (d && check) {
        snprintf(d->ip, sizeof(d->ip), "%s", probe->ip);
        snprintf(d->product, sizeof(d->product), "%s", probe->product);
        snprintf(d->version, sizeof(d->version), "%s", probe->version);
        ty_set_dps(d, got, time(NULL));
    }
    if (!err) save();
    dunlock();
    cJSON_Delete(got);
    if (err) {
        code = reply_msg(out, 400, "error", err);
        goto done;
    }
    zw_driver_provider_changed(id, ZW_PROVIDER_DEVICE);
    kick();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", "ok");
    cJSON_AddStringToObject(o, "id", id);
    code = reply(out, 200, o);
done:
    free(tmp);
    free(probe);
    free(buf);
    return code;
}

int tuya_api(const char *method, const char *path, const char *body_str, char **out)
{
    bool get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    const char *rest = path + strlen("/api/tuya");
    if (*rest == '/') rest++;
    if (!*rest && get) {
        cJSON *o = cJSON_CreateObject(), *a = cJSON_AddArrayToObject(o, "heard");
        if (s_lock) {
            int64_t now = now_s();
            xSemaphoreTake(s_lock, portMAX_DELAY);
            for (int i = 0; i < s_nfound; i++) {
                const tuya_found_t *f = &s_found[i].f;
                cJSON *d = cJSON_CreateObject();
                cJSON_AddStringToObject(d, "ip", f->ip);
                cJSON_AddStringToObject(d, "dev_id", f->id);
                cJSON_AddStringToObject(d, "product", f->product);
                cJSON_AddStringToObject(d, "version", f->version);
                const char *name = tuya_product_name(f->product);
                if (name) cJSON_AddStringToObject(d, "name", name);
                cJSON_AddNumberToObject(d, "heard_s", (double)(now - s_found[i].heard));
                cJSON_AddItemToArray(a, d);
            }
            xSemaphoreGive(s_lock);
        }
        dlock();
        cJSON *added = ty_list_json(&s_list, false);
        dunlock();
        /* which heard ones are added */
        cJSON *h, *x;
        cJSON_ArrayForEach(h, a)
        {
            const char *dev = cJSON_GetObjectItem(h, "dev_id")->valuestring;
            cJSON_ArrayForEach(x, added)
            {
                const cJSON *xd = cJSON_GetObjectItem(x, "dev_id");
                if (cJSON_IsString(xd) && !strcmp(xd->valuestring, dev))
                    cJSON_AddStringToObject(h, "added", cJSON_GetObjectItem(x, "id")->valuestring);
            }
        }
        cJSON_AddItemToObject(o, "devices", added);
        return reply(out, 200, o);
    }
    if (!post) return reply_msg(out, 405, "error", "use POST");
    cJSON *body = body_str ? cJSON_Parse(body_str) : NULL;
    int code;
    if (!*rest) {
        code = put_device(body, out);
    } else {
        char id[16];
        const char *slash = strchr(rest, '/');
        size_t n = slash ? (size_t)(slash - rest) : 0;
        if (!slash || n >= sizeof(id) || strcmp(slash, "/delete")) {
            code = reply_msg(out, 404, "error", "unknown Tuya request");
        } else {
            memcpy(id, rest, n);
            id[n] = 0;
            dlock();
            bool ok = ty_delete(&s_list, id);
            if (ok) save();
            dunlock();
            if (ok) zw_driver_provider_changed(id, ZW_PROVIDER_REMOVED);
            code = ok ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no such device");
        }
    }
    cJSON_Delete(body);
    return code;
}

cJSON *tuya_backup_json(void)
{
    dlock();
    cJSON *a = ty_list_json(&s_list, true);
    dunlock();
    return a;
}

bool tuya_restore_json(const cJSON *arr)
{
    ty_list_t *n = heap_caps_calloc(1, sizeof(*n), MALLOC_CAP_SPIRAM);
    if (!n) return false;
    char gone[TY_MAX][16], kept[TY_MAX][16];
    int ngone = 0, nkept = 0;
    dlock();
    bool ok = ty_list_load(n, arr);
    if (ok) {
        for (int i = 0; i < s_list.count; i++)
            if (!ty_find(n, s_list.devs[i].id)) snprintf(gone[ngone++], 16, "%s", s_list.devs[i].id);
        s_list = *n;
        for (int i = 0; i < TY_MAX; i++) {
            cJSON_Delete(s_ctl[i].want);
            memset(&s_ctl[i], 0, sizeof(s_ctl[i]));
        }
        save();
        for (int i = 0; i < s_list.count; i++) snprintf(kept[nkept++], 16, "%s", s_list.devs[i].id);
    }
    dunlock();
    free(n);
    for (int i = 0; i < ngone; i++) zw_driver_provider_changed(gone[i], ZW_PROVIDER_REMOVED);
    for (int i = 0; i < nkept; i++) zw_driver_provider_changed(kept[i], ZW_PROVIDER_DEVICE);
    kick();
    return ok;
}

bool tuya_knows(const char *ip)
{
    if (!s_dlock || !ip) return false;
    tuya_found_t f;
    bool heard = tuya_lookup(ip, &f);
    bool found = false;
    dlock();
    for (int i = 0; i < s_list.count && !found; i++)
        found = !strcmp(s_list.devs[i].ip, ip) || (heard && !strcmp(s_list.devs[i].dev_id, f.id));
    dunlock();
    return found;
}
