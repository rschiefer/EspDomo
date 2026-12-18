#include "cam.h"
#include "camsetup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "cJSON.h"
#include "cam_model.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "storage.h"
#include "zw_driver.h"

static const char *TAG = "cam";

/* snapshot URLs: cam_snapshot_path (each camera's size and quality; 1280x720 is the camera's
 * largest and widest view, 640x480 and 320x240 are crops of its middle) */
#define INFO_PATH     "/util/query.cgi"
#define SIGNAL_PATH   "/adm/wireless_status.cgi" /* the camera's own Wi-Fi signal */
#define SIGNAL_EVERY_MS (5 * 60 * 1000)
#define MAX_JPEG      (512 * 1024)
#define LIVE_MS       5000   /* a live view asked within this: fetch back to back */
#define VIEWED_MS     20000  /* a dashboard asked within this: every VIEWED_EVERY_MS */
#define VIEWED_EVERY_MS 4000
#define IDLE_EVERY_MS 60000

typedef struct {
    char id[16];
    uint8_t *jpg; /* PSRAM */
    size_t len;
    uint32_t frame;
    int64_t tried, viewed, live; /* ms */
    int64_t stuck_since, restarted; /* ms: its picture service answering 503; when we last restarted it */
    bool want_info;
    bool want_motion_check; /* see that the camera still sends motion to our address */
    int64_t sig_tried;      /* ms: last time its Wi-Fi signal was asked */
} slot_t;

static EXT_RAM_BSS_ATTR cam_list_t s_cams;
EXT_RAM_BSS_ATTR static slot_t s_slots[CAM_MAX];
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static int64_t now_s(void) { return esp_timer_get_time() / 1000000; }
static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

/* the slot of a camera id, made if missing; slots of deleted cameras are freed. Under lock. */
static slot_t *slot_of(const char *id)
{
    slot_t *free_slot = NULL;
    for (int i = 0; i < CAM_MAX; i++) {
        slot_t *s = &s_slots[i];
        if (s->id[0] && !cam_find(&s_cams, s->id)) {
            free(s->jpg);
            memset(s, 0, sizeof(*s));
        }
        if (s->id[0] && !strcmp(s->id, id)) return s;
        if (!s->id[0] && !free_slot) free_slot = s;
    }
    if (!free_slot || !cam_find(&s_cams, id)) return NULL;
    snprintf(free_slot->id, sizeof(free_slot->id), "%s", id);
    free_slot->want_info = true;
    free_slot->want_motion_check = true;
    return free_slot;
}

static void save(void)
{
    cJSON *a = cam_list_json(&s_cams, true);
    char *s = cJSON_PrintUnformatted(a);
    cJSON_Delete(a);
    if (s) storage_save_cams(s);
    cJSON_free(s);
}

/* ---- provider: called on the driver task ---- */

static int p_count(void *ctx)
{
    lock();
    int n = cam_device_count(&s_cams);
    unlock();
    return n;
}
static int p_device(void *ctx, int i, hub_device_t *d, hub_entity_t *e, int max)
{
    lock();
    int n = cam_device(&s_cams, i, d, e, max);
    unlock();
    return n;
}
static bool p_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    lock();
    bool ok = cam_state(&s_cams, id, st, len, attrs);
    unlock();
    return ok;
}
static hub_result_t p_service(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    lock();
    hub_result_t r = cam_service(&s_cams, id, svc, data);
    unlock();
    return r;
}
static const hub_provider_t s_provider = {.prefix = "cam_", .device_count = p_count, .device = p_device,
                                          .state = p_state, .service = p_service};

/* ---- HTTP to the camera ---- */

typedef struct {
    char host[CAM_HOST_LEN];
    char auth[160];
} target_t;

/* the camera answers but its picture service doesn't (it hangs now and then): restarted after
 * STUCK_MS of that, at most once every RESTART_EVERY_MS */
static const char ERR_STUCK[] = "the camera's picture service is stuck";
#define STUCK_MS         (3 * 60 * 1000)
#define RESTART_EVERY_MS (30 * 60 * 1000)

/* GET http://host/path into a malloc'd (PSRAM) buffer, NUL-terminated. Returns "" or an error. */
static const char *http_get(const target_t *t, const char *path, bool want_jpeg, uint8_t **out, size_t *len)
{
    *out = NULL;
    *len = 0;
    char url[CAM_HOST_LEN + 360];
    if (snprintf(url, sizeof(url), "http://%s%s", t->host, path) >= (int)sizeof(url)) return "request too long";
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = 4000, .disable_auto_redirect = true, .buffer_size = 2048};
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    if (!h) return "out of memory";
    if (t->auth[0]) esp_http_client_set_header(h, "Authorization", t->auth);
    const char *err = "";
    uint8_t *buf = NULL;
    size_t n = 0;
    if (esp_http_client_open(h, 0) != ESP_OK) {
        err = "no answer from the camera";
        goto done;
    }
    int64_t cl = esp_http_client_fetch_headers(h);
    int status = esp_http_client_get_status_code(h);
    if (status == 401) {
        err = "wrong user name or password";
        goto done;
    }
    if (status == 503) {
        err = ERR_STUCK;
        goto done;
    }
    if (status != 200) {
        err = "the camera refused the request";
        goto done;
    }
    /* (esp_http_client can't show response headers here: the JPEG's own start marks it) */
    size_t cap = cl > 0 && cl < MAX_JPEG ? (size_t)cl + 1 : 64 * 1024;
    buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    while (buf) {
        if (n + 1 >= cap) {
            if (cap >= MAX_JPEG) {
                err = "image too large";
                break;
            }
            size_t ncap = cap * 2 > MAX_JPEG ? MAX_JPEG : cap * 2;
            uint8_t *b = heap_caps_realloc(buf, ncap, MALLOC_CAP_SPIRAM);
            if (!b) break;
            buf = b;
            cap = ncap;
        }
        int r = esp_http_client_read(h, (char *)buf + n, (int)(cap - n - 1));
        if (r < 0) {
            err = "the camera stopped answering";
            break;
        }
        if (r == 0) break;
        n += (size_t)r;
    }
    if (!buf) err = "out of memory";
    else if (!*err && want_jpeg && (n < 4 || buf[0] != 0xFF || buf[1] != 0xD8)) err = "not a camera snapshot";
done:
    esp_http_client_cleanup(h);
    if (*err) {
        free(buf);
        return err;
    }
    buf[n] = 0;
    *out = buf;
    *len = n;
    return "";
}

static void target_of(const cam_t *c, target_t *t)
{
    snprintf(t->host, sizeof(t->host), "%s", c->host);
    cam_auth_header(c, t->auth, sizeof(t->auth));
}

/* ---- motion: the camera's HTTP_NOTIFY points at us ---- */

static void url_encode(const char *in, char *out, size_t len)
{
    static const char HEX[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *in && o + 4 < len; in++) {
        unsigned char ch = (unsigned char)*in;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("-_.~", ch)) {
            out[o++] = (char)ch;
        } else {
            out[o++] = '%';
            out[o++] = HEX[ch >> 4];
            out[o++] = HEX[ch & 15];
        }
    }
    out[o] = 0;
}

/* http://<our address>/api/cams/<id>/motion?key=..., false when we have no address */
static bool motion_url(const cam_t *c, char *out, size_t len)
{
    esp_netif_ip_info_t ip;
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!sta || esp_netif_get_ip_info(sta, &ip) != ESP_OK || !ip.ip.addr) return false;
    char path[96];
    cam_motion_path(c, path, sizeof(path));
    snprintf(out, len, "http://" IPSTR "%s", IP2STR(&ip.ip), path);
    return true;
}

/* value of key= in a get_group.cgi answer */
static void group_value(const char *text, const char *key, char *out, size_t len)
{
    out[0] = 0;
    size_t kl = strlen(key);
    for (const char *p = text; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            p += kl + 1;
            size_t n = strcspn(p, "\r\n");
            if (n >= len) n = len - 1;
            memcpy(out, p, n);
            out[n] = 0;
            return;
        }
    }
}

/* Points the camera's HTTP notification at url. The camera must already have a motion event
 * that notifies (et=2 with httpn:1: what Vera set up). prev gets the address it had. */
static const char *point_camera(const target_t *t, const char *url, char *prev, size_t prev_len)
{
    uint8_t *text;
    size_t len;
    const char *err = http_get(t, "/adm/get_group.cgi?group=EVENT", false, &text, &len);
    if (*err) return err;
    bool has_event = false;
    for (const char *p = (const char *)text; (p = strstr(p, "et=2|")) != NULL; p++) {
        const char *eol = strchr(p, '\n');
        const char *h = strstr(p, "httpn:1");
        if (h && (!eol || h < eol)) has_event = true;
    }
    free(text);
    if (!has_event) return "the camera has no motion event that sends a notification";
    err = http_get(t, "/adm/get_group.cgi?group=HTTP_NOTIFY", false, &text, &len);
    if (*err) return err;
    group_value((const char *)text, "http_url", prev, prev_len);
    free(text);
    char enc[256], path[320];
    url_encode(url, enc, sizeof(enc));
    snprintf(path, sizeof(path), "/adm/set_group.cgi?group=HTTP_NOTIFY&http_notify=1&http_url=%s", enc);
    err = http_get(t, path, false, &text, &len);
    if (*err) return err;
    free(text);
    /* read it back */
    err = http_get(t, "/adm/get_group.cgi?group=HTTP_NOTIFY", false, &text, &len);
    if (*err) return err;
    char now[200];
    group_value((const char *)text, "http_url", now, sizeof(now));
    free(text);
    return strcmp(now, url) ? "the camera didn't keep the new address" : "";
}

/* the motion entity changes for a camera, on any task but the driver's */
static void motion_changed(const char *id)
{
    zw_driver_provider_changed(id, ZW_PROVIDER_STATES);
}

int cam_motion_event(const char *id, const char *key)
{
    bool changed = false, ok = false, found;
    lock();
    cam_t *c = cam_find(&s_cams, id);
    found = c != NULL;
    if (c) ok = cam_motion(c, key, now_s(), &changed);
    unlock();
    if (changed) {
        ESP_LOGI(TAG, "%s: motion", id);
        motion_changed(id);
    }
    return !found ? 404 : ok ? 200 : 403;
}

/* ---- the fetch task ---- */

static void cam_task(void *arg)
{
    int rr = 0; /* round robin start */
    for (;;) {
        char gone[CAM_MAX][16];
        lock();
        int ng = cam_motion_expire(&s_cams, now_s(), gone, CAM_MAX);
        unlock();
        for (int i = 0; i < ng; i++) motion_changed(gone[i]);

        int64_t now = now_ms();
        target_t t;
        char id[16] = "";
        bool info = false, mcheck = false, sig = false;
        char murl[200] = "", spath[64] = "";
        lock();
        for (int k = 0; k < s_cams.count && !id[0]; k++) {
            cam_t *c = &s_cams.cams[(rr + k) % s_cams.count];
            slot_t *s = slot_of(c->id);
            if (!s) continue;
            int64_t every = now - s->live < LIVE_MS ? 0 : now - s->viewed < VIEWED_MS ? VIEWED_EVERY_MS : IDLE_EVERY_MS;
            if (c->online && c->fails && every > CAM_RETRY_MS) every = CAM_RETRY_MS; /* missed one: try again soon */
            if (s->tried && now - s->tried < every) continue;
            s->tried = now;
            cam_snapshot_path(c, now - s->live < LIVE_MS, spath, sizeof(spath));
            snprintf(id, sizeof(id), "%s", c->id);
            target_of(c, &t);
            info = s->want_info;
            mcheck = s->want_motion_check && c->motion_on && motion_url(c, murl, sizeof(murl));
            sig = !c->signal_unsupported && (!s->sig_tried || now - s->sig_tried >= SIGNAL_EVERY_MS);
            rr = (rr + k + 1) % s_cams.count;
        }
        unlock();
        if (!id[0]) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
            continue;
        }

        uint8_t *jpg, *text = NULL;
        size_t len, tlen;
        const char *err = http_get(&t, spath, true, &jpg, &len);
        if (!*err && info && *http_get(&t, INFO_PATH, false, &text, &tlen)) text = NULL;
        uint8_t *stext = NULL;
        size_t slen;
        const char *serr = "";
        if (!*err && sig && *(serr = http_get(&t, SIGNAL_PATH, false, &stext, &slen))) stext = NULL;
        bool mdone = false;
        if (!*err && mcheck) {
            /* after a restart our address may have changed: fix the camera if it still points
             * at a hub motion URL (not if the user pointed it somewhere else) */
            uint8_t *g;
            size_t gl;
            if (!*http_get(&t, "/adm/get_group.cgi?group=HTTP_NOTIFY", false, &g, &gl)) {
                char cur[200];
                group_value((const char *)g, "http_url", cur, sizeof(cur));
                free(g);
                mdone = true;
                if (strcmp(cur, murl) && strstr(cur, "/motion?key=")) {
                    char prev[200];
                    const char *e2 = point_camera(&t, murl, prev, sizeof(prev));
                    if (*e2) {
                        ESP_LOGW(TAG, "%s: motion address not updated: %s", id, e2);
                        mdone = false;
                    } else {
                        ESP_LOGI(TAG, "%s: motion address updated to %s", id, murl);
                    }
                }
            }
        }

        int what = -1;
        bool restart = false;
        lock();
        cam_t *c = cam_find(&s_cams, id);
        slot_t *s = c ? slot_of(id) : NULL;
        if (c && s && !strcmp(c->host, t.host)) {
            if (err != ERR_STUCK) s->stuck_since = 0;
            else if (!s->stuck_since) s->stuck_since = now;
            else if (now - s->stuck_since >= STUCK_MS && (!s->restarted || now - s->restarted >= RESTART_EVERY_MS)) {
                restart = true;
                s->restarted = now;
                s->stuck_since = 0;
            }
            if (cam_set_result(c, !*err, err, (int64_t)time(NULL))) what = ZW_PROVIDER_STATES;
            else if (*err && c->online) ESP_LOGI(TAG, "%s: missed a check (%s), %d in a row: trying again soon", id, err, c->fails);
            if (!*err) {
                free(s->jpg);
                s->jpg = jpg;
                s->len = len;
                s->frame++;
                jpg = NULL;
            } else {
                s->want_info = true; /* it may be another camera when it comes back */
            }
            if (mdone) s->want_motion_check = false;
            if (!*err && sig) {
                s->sig_tried = now;
                if (stext) {
                    cam_set_signal(c, (const char *)stext, (int64_t)time(NULL));
                } else if (!strcmp(serr, "the camera refused the request") && !c->signal_unsupported) {
                    c->signal_unsupported = true; /* no such page on this camera: don't ask again */
                    ESP_LOGI(TAG, "%s: the camera doesn't report its Wi-Fi signal", id);
                }
            }
            if (text) {
                s->want_info = false;
                char mac[sizeof(c->mac)];
                memcpy(mac, c->mac, sizeof(mac));
                if (cam_set_info(c, (const char *)text)) what = ZW_PROVIDER_DEVICE;
                if (strcmp(mac, c->mac)) save(); /* kept, to know the camera at another address */
            }
        }
        unlock();
        free(jpg);
        free(text);
        free(stext); /* also held the network name and WPS PIN: not kept */
        if (restart) {
            uint8_t *r;
            size_t rl;
            const char *e2 = http_get(&t, "/adm/reboot.cgi", false, &r, &rl);
            free(r);
            ESP_LOGW(TAG, "%s: picture service stuck for %d min: restarting the camera%s%s", id, STUCK_MS / 60000,
                     *e2 ? ": " : "", e2);
        }
        if (what >= 0) {
            if (*err) ESP_LOGW(TAG, "%s: %s", id, err);
            else ESP_LOGI(TAG, "%s online", id);
            zw_driver_provider_changed(id, what);
        }
    }
}

/* ---- public ---- */

const hub_provider_t *cam_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    cam_list_init(&s_cams);
    char *saved = storage_load_cams();
    cJSON *a = saved ? cJSON_Parse(saved) : NULL;
    if (saved && !cam_list_load(&s_cams, a, NULL)) ESP_LOGW(TAG, "saved cameras unreadable");
    cJSON_Delete(a);
    free(saved);
    if (s_cams.count) ESP_LOGI(TAG, "%d camera(s)", s_cams.count);
    return &s_provider;
}

esp_err_t cam_start(void)
{
    if (s_task) return ESP_OK;
    return xTaskCreate(cam_task, "cam", 6144, NULL, 3, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

static void kick(void)
{
    if (s_task) xTaskNotifyGive(s_task);
}

bool cam_snapshot(const char *id, bool live, uint32_t wait_ms, uint8_t **jpg, size_t *len, uint32_t *frame)
{
    *jpg = NULL;
    for (int64_t until = now_ms() + wait_ms;;) {
        lock();
        slot_t *s = slot_of(id);
        if (!s) {
            unlock();
            return false;
        }
        int64_t now = now_ms();
        s->viewed = now;
        if (live) {
            if (now - s->live >= LIVE_MS) s->tried = 0; /* starting a live view: fetch now */
            s->live = now;
        }
        if (s->jpg) {
            *jpg = malloc(s->len);
            if (*jpg) memcpy(*jpg, s->jpg, s->len);
            *len = s->len;
            *frame = s->frame;
        }
        unlock();
        kick();
        if (*jpg || now_ms() >= until) return *jpg != NULL;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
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

/* POST /api/cams/test {"host","user","pass"} or {"id"} (stored login): can we reach it? */
static int test_camera(const cJSON *body, char **out)
{
    cam_t c = {0};
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(body, "id");
    if (cJSON_IsString(id)) {
        lock();
        cam_t *k = cam_find(&s_cams, id->valuestring);
        if (k) c = *k;
        unlock();
    }
    const cJSON *x;
    if (cJSON_IsString(x = cJSON_GetObjectItemCaseSensitive(body, "host"))) snprintf(c.host, sizeof(c.host), "%s", x->valuestring);
    if (cJSON_IsString(x = cJSON_GetObjectItemCaseSensitive(body, "user"))) snprintf(c.user, sizeof(c.user), "%s", x->valuestring);
    if (cJSON_IsString(x = cJSON_GetObjectItemCaseSensitive(body, "pass"))) snprintf(c.pass, sizeof(c.pass), "%s", x->valuestring);
    /* the same checks as saving, on a scratch list */
    cam_list_t *tmp = calloc(1, sizeof(*tmp));
    if (!tmp) return reply_msg(out, 503, "error", "out of memory");
    cam_list_init(tmp);
    cJSON *probe = cJSON_CreateObject();
    cJSON_AddStringToObject(probe, "host", c.host);
    const char *bad = cam_put(tmp, probe, NULL, 0);
    cJSON_Delete(probe);
    free(tmp);
    if (bad) return reply_msg(out, 400, "error", bad);

    target_t t;
    target_of(&c, &t);
    uint8_t *jpg, *text = NULL;
    size_t len, tlen;
    char spath[64];
    cam_snapshot_path(&c, false, spath, sizeof(spath));
    const char *err = http_get(&t, spath, true, &jpg, &len);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", !*err);
    if (*err) cJSON_AddStringToObject(o, "error", err);
    else {
        cJSON_AddNumberToObject(o, "image_bytes", (double)len);
        free(jpg);
        if (!*http_get(&t, INFO_PATH, false, &text, &tlen)) {
            cam_t info = {0};
            cam_set_info(&info, (const char *)text);
            if (info.model[0]) cJSON_AddStringToObject(o, "model", info.model);
            free(text);
        }
    }
    return reply(out, 200, o);
}

/* POST /api/cams/<id>/motion {"enable":true}: the camera sends its motion events to us.
 * Turning it off only stops listening (the camera's setting is left as it is). */
static int set_motion(const char *id, bool enable, char **out)
{
    lock();
    cam_t *c = cam_find(&s_cams, id);
    cam_t copy_c = c ? *c : (cam_t){0};
    unlock();
    if (!c) return reply_msg(out, 404, "error", "no such camera");
    char prev[200] = "";
    if (enable) {
        if (!copy_c.key[0]) {
            uint8_t r[8];
            esp_fill_random(r, sizeof(r));
            for (int i = 0; i < 8; i++) snprintf(copy_c.key + 2 * i, 3, "%02x", r[i]);
        }
        char url[200];
        if (!motion_url(&copy_c, url, sizeof(url))) return reply_msg(out, 503, "error", "the hub has no network address");
        target_t t;
        target_of(&copy_c, &t);
        const char *err = point_camera(&t, url, prev, sizeof(prev));
        if (*err) return reply_msg(out, 400, "error", err);
        ESP_LOGI(TAG, "%s: motion now sent to the hub (was %s)", id, prev);
    }
    bool changed = false;
    lock();
    c = cam_find(&s_cams, id);
    if (c) {
        changed = cam_set_motion(c, enable, copy_c.key);
        if (changed) save();
    }
    unlock();
    if (changed) zw_driver_provider_changed(id, ZW_PROVIDER_DEVICE);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", "ok");
    if (prev[0]) cJSON_AddStringToObject(o, "previous_address", prev);
    return reply(out, 200, o);
}

/* a stored camera's login, or false */
static bool target_by_id(const char *id, target_t *t, cam_t *copy_out)
{
    lock();
    cam_t *c = cam_find(&s_cams, id);
    if (c) {
        target_of(c, t);
        if (copy_out) *copy_out = *c;
    }
    unlock();
    return c != NULL;
}

/* the camera's own settings, read from it, into o; "" or an error */
static const char *read_camera_settings(const target_t *t, cJSON *o)
{
    for (int g = 0; g < 2; g++) {
        char path[64], *text = NULL;
        size_t len;
        snprintf(path, sizeof(path), "/adm/get_group.cgi?group=%s", CAM_SETTING_GROUPS[g]);
        const char *err = http_get(t, path, false, (uint8_t **)&text, &len);
        if (*err) return err;
        cam_settings_json(CAM_SETTING_GROUPS[g], text, o);
        free(text);
    }
    return "";
}

static void add_picture(cJSON *o, const char *id)
{
    lock();
    cam_t *c = cam_find(&s_cams, id);
    if (c) {
        cJSON_AddNumberToObject(o, "size", cam_size(c));
        cJSON_AddNumberToObject(o, "quality", cam_quality(c));
    }
    unlock();
}

/* GET /api/cams/<id>/settings: {"size","quality"} (the hub's) and {"camera":{...}} read from
 * the camera ("camera_error" when it can't be read) */
static int get_settings(const char *id, char **out)
{
    target_t t;
    if (!target_by_id(id, &t, NULL)) return reply_msg(out, 404, "error", "no such camera");
    cJSON *o = cJSON_CreateObject();
    add_picture(o, id);
    cJSON *cam = cJSON_AddObjectToObject(o, "camera");
    const char *err = read_camera_settings(&t, cam);
    if (*err) cJSON_AddStringToObject(o, "camera_error", err);
    return reply(out, 200, o);
}

/* POST /api/cams/<id>/settings {"size"?,"quality"?, camera settings...}: the picture settings are
 * kept by the hub, the rest is written to the camera (cam_model.h lists them) */
static int put_settings(const char *id, const cJSON *body, char **out)
{
    target_t t;
    cam_t c;
    if (!cJSON_IsObject(body)) return reply_msg(out, 400, "error", "expected an object");
    if (!target_by_id(id, &t, &c)) return reply_msg(out, 404, "error", "no such camera");
    char q[2][256];
    for (int g = 0; g < 2; g++) {
        const char *bad = cam_settings_query(CAM_SETTING_GROUPS[g], body, q[g], sizeof(q[g]));
        if (bad) return reply_msg(out, 400, "error", bad);
    }
    const cJSON *sz = cJSON_GetObjectItemCaseSensitive(body, "size"), *ql = cJSON_GetObjectItemCaseSensitive(body, "quality");
    if (sz || ql) {
        cJSON *b = cJSON_CreateObject();
        cJSON_AddStringToObject(b, "id", id);
        cJSON_AddStringToObject(b, "host", c.host);
        if (sz) cJSON_AddItemToObject(b, "size", cJSON_Duplicate(sz, 1));
        if (ql) cJSON_AddItemToObject(b, "quality", cJSON_Duplicate(ql, 1));
        lock();
        const char *bad = cam_put(&s_cams, b, NULL, 0);
        if (!bad) {
            slot_t *s = slot_of(id);
            if (s) s->tried = 0; /* a new picture with the new settings */
            save();
        }
        unlock();
        cJSON_Delete(b);
        if (bad) return reply_msg(out, 400, "error", bad);
        kick();
    }
    for (int g = 0; g < 2; g++) {
        if (!q[g][0]) continue;
        char path[320], *text = NULL;
        size_t len;
        snprintf(path, sizeof(path), "/adm/set_group.cgi?group=%s&%s", CAM_SETTING_GROUPS[g], q[g]);
        const char *err = http_get(&t, path, false, (uint8_t **)&text, &len);
        free(text);
        if (*err) return reply_msg(out, 502, "error", err);
        ESP_LOGI(TAG, "%s: camera settings %s %s", id, CAM_SETTING_GROUPS[g], q[g]);
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", "ok");
    add_picture(o, id);
    cJSON *cam = cJSON_AddObjectToObject(o, "camera");
    const char *err = read_camera_settings(&t, cam);
    if (*err) cJSON_AddStringToObject(o, "camera_error", err);
    return reply(out, 200, o);
}

/* POST /api/cams/<id>/password {"pass"}: sets the camera's administrator password and logs in
 * with it from then on. "protected": the camera now refuses a request without it. */
static int set_password(const char *id, const cJSON *body, char **out)
{
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(body, "pass");
    if (!cJSON_IsString(p)) return reply_msg(out, 400, "error", "give the new password as pass");
    size_t pl = strlen(p->valuestring);
    if (pl >= CAM_PASS_LEN) return reply_msg(out, 400, "error", "password too long");
    for (const char *k = p->valuestring; *k; k++)
        if ((unsigned char)*k < 0x21 || (unsigned char)*k > 0x7e) return reply_msg(out, 400, "error", "use letters, digits and symbols only (no spaces)");
    target_t t;
    cam_t c;
    if (!target_by_id(id, &t, &c)) return reply_msg(out, 404, "error", "no such camera");
    char enc[3 * CAM_PASS_LEN + 1], path[300], *text = NULL;
    size_t len;
    url_encode(p->valuestring, enc, sizeof(enc));
    snprintf(path, sizeof(path), "/adm/set_group.cgi?group=USER&admin_name=administrator&admin_password=%s", enc);
    const char *err = http_get(&t, path, false, (uint8_t **)&text, &len);
    free(text);
    if (*err) return reply_msg(out, 502, "error", err);
    /* from now on with the new login */
    cJSON *b = cJSON_CreateObject();
    cJSON_AddStringToObject(b, "id", id);
    cJSON_AddStringToObject(b, "host", c.host);
    cJSON_AddStringToObject(b, "user", "administrator");
    cJSON_AddStringToObject(b, "pass", p->valuestring);
    lock();
    const char *bad = cam_put(&s_cams, b, NULL, 0);
    if (!bad) save();
    cam_t *k = cam_find(&s_cams, id);
    if (k) target_of(k, &t);
    unlock();
    cJSON_Delete(b);
    if (bad) return reply_msg(out, 400, "error", bad);
    ESP_LOGI(TAG, "%s: camera password %s", id, pl ? "set" : "removed");
    /* check: the new login works, and no login is refused */
    char spath[64];
    cam_snapshot_path(&c, false, spath, sizeof(spath));
    uint8_t *jpg = NULL;
    err = http_get(&t, spath, true, &jpg, &len);
    free(jpg);
    target_t anon = t;
    anon.auth[0] = 0;
    jpg = NULL;
    const char *aerr = http_get(&anon, spath, true, &jpg, &len);
    free(jpg);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", *err ? "error" : "ok");
    if (*err) cJSON_AddStringToObject(o, "error", err);
    cJSON_AddBoolToObject(o, "protected", *aerr != 0);
    return reply(out, *err ? 502 : 200, o);
}

int cam_api(const char *method, const char *path, const char *body_str, char **out)
{
    bool get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    const char *rest = path + strlen("/api/cams");
    if (*rest == '/') rest++;
    if (!strncmp(rest, "setup", 5) && (!rest[5] || rest[5] == '/')) return camsetup_api(method, rest + 5, body_str, out);
    if (!*rest && get) {
        cJSON *o = cJSON_CreateObject();
        lock();
        cJSON_AddItemToObject(o, "cameras", cam_list_json(&s_cams, false));
        unlock();
        return reply(out, 200, o);
    }
    {
        /* <id>/settings (GET and POST), <id>/password */
        const char *slash = strchr(rest, '/');
        char sid[16];
        size_t n = slash ? (size_t)(slash - rest) : 0;
        if (slash && n && n < sizeof(sid) && (!strcmp(slash, "/settings") || !strcmp(slash, "/password"))) {
            memcpy(sid, rest, n);
            sid[n] = 0;
            if (get && !strcmp(slash, "/settings")) return get_settings(sid, out);
            if (!post) return reply_msg(out, 405, "error", "use POST");
            cJSON *b = body_str ? cJSON_Parse(body_str) : NULL;
            int code = !strcmp(slash, "/settings") ? put_settings(sid, b, out) : set_password(sid, b, out);
            cJSON_Delete(b);
            return code;
        }
    }
    if (!post) return reply_msg(out, 405, "error", "use POST");
    cJSON *body = body_str ? cJSON_Parse(body_str) : NULL;
    int code;
    if (!strcmp(rest, "test")) {
        code = test_camera(body, out);
    } else if (!*rest) {
        char id[16] = "";
        lock();
        const char *err = cam_put(&s_cams, body, id, sizeof(id));
        if (!err) {
            slot_t *s = slot_of(id);
            if (s) s->tried = 0, s->want_info = true;
            save();
        }
        unlock();
        if (err) code = reply_msg(out, 400, "error", err);
        else {
            zw_driver_provider_changed(id, ZW_PROVIDER_DEVICE);
            kick();
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "result", "ok");
            cJSON_AddStringToObject(o, "id", id);
            code = reply(out, 200, o);
        }
    } else {
        char id[16];
        const char *slash = strchr(rest, '/');
        size_t n = slash ? (size_t)(slash - rest) : 0;
        if (slash && n < sizeof(id) && !strcmp(slash, "/motion")) {
            memcpy(id, rest, n);
            id[n] = 0;
            code = set_motion(id, cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(body, "enable")), out);
        } else if (!slash || n >= sizeof(id) || strcmp(slash, "/delete")) {
            code = reply_msg(out, 404, "error", "unknown camera request");
        } else {
            memcpy(id, rest, n);
            id[n] = 0;
            lock();
            bool ok = cam_delete(&s_cams, id);
            if (ok) {
                slot_of(id); /* frees the deleted camera's slot */
                save();
            }
            unlock();
            if (ok) zw_driver_provider_changed(id, ZW_PROVIDER_REMOVED);
            code = ok ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no such camera");
        }
    }
    cJSON_Delete(body);
    return code;
}

const char *cam_http_text(const char *host, const char *user, const char *pass, const char *path, char **out, size_t *len)
{
    cam_t c = {0};
    snprintf(c.host, sizeof(c.host), "%s", host);
    snprintf(c.user, sizeof(c.user), "%s", user ? user : "");
    snprintf(c.pass, sizeof(c.pass), "%s", pass ? pass : "");
    target_t t;
    target_of(&c, &t);
    return http_get(&t, path, false, (uint8_t **)out, len);
}

const char *cam_setup_place(const char *replace_id, const char *ip, const char *mac, const char *model, char *id_out,
                            size_t id_len)
{
    cJSON *b = cJSON_CreateObject();
    lock();
    const char *id = NULL;
    if (replace_id && *replace_id && cam_find(&s_cams, replace_id)) id = replace_id;
    for (int i = 0; !id && i < s_cams.count; i++)
        if (mac[0] && !strcasecmp(s_cams.cams[i].mac, mac)) id = s_cams.cams[i].id;
    /* another entry at that address is a camera that isn't there any more */
    for (int i = 0; i < s_cams.count; i++)
        if (!strcmp(s_cams.cams[i].host, ip) && (!id || strcmp(s_cams.cams[i].id, id))) snprintf(s_cams.cams[i].host, CAM_HOST_LEN, "0.0.0.0");
    if (id) cJSON_AddStringToObject(b, "id", id);
    else cJSON_AddStringToObject(b, "name", model && *model ? model : "Camera");
    cJSON_AddStringToObject(b, "host", ip);
    cJSON_AddStringToObject(b, "user", "administrator");
    cJSON_AddStringToObject(b, "pass", ""); /* just reset: no password */
    char got[16] = "";
    const char *err = cam_put(&s_cams, b, got, sizeof(got));
    if (!err) {
        cam_t *c = cam_find(&s_cams, got);
        snprintf(c->mac, sizeof(c->mac), "%s", mac);
        slot_t *s = slot_of(got);
        if (s) s->tried = 0, s->want_info = true;
        save();
    }
    unlock();
    cJSON_Delete(b);
    if (err) return err;
    snprintf(id_out, id_len, "%s", got);
    zw_driver_provider_changed(got, ZW_PROVIDER_DEVICE);
    kick();
    return NULL;
}

cJSON *cam_backup_json(void)
{
    /* with passwords, like the MQTT settings in the same file: a restore must work alone */
    lock();
    cJSON *a = cam_list_json(&s_cams, true);
    unlock();
    return a;
}

bool cam_restore_json(const cJSON *arr)
{
    cam_list_t *n = calloc(1, sizeof(*n));
    if (!n) return false;
    char gone[CAM_MAX][16];
    int ngone = 0;
    lock();
    bool ok = cam_list_load(n, arr, &s_cams);
    if (ok) {
        for (int i = 0; i < s_cams.count; i++)
            if (!cam_find(n, s_cams.cams[i].id)) snprintf(gone[ngone++], 16, "%s", s_cams.cams[i].id);
        s_cams = *n;
        for (int i = 0; i < CAM_MAX; i++) s_slots[i].tried = 0, s_slots[i].want_info = true;
        save();
    }
    char kept[CAM_MAX][16];
    int nkept = 0;
    for (int i = 0; ok && i < s_cams.count; i++) snprintf(kept[nkept++], 16, "%s", s_cams.cams[i].id);
    unlock();
    free(n);
    for (int i = 0; i < ngone; i++) zw_driver_provider_changed(gone[i], ZW_PROVIDER_REMOVED);
    for (int i = 0; i < nkept; i++) zw_driver_provider_changed(kept[i], ZW_PROVIDER_DEVICE);
    kick();
    return ok;
}

bool cam_knows(const char *ip, const char *mac)
{
    if (!s_lock) return false;
    bool found = false;
    size_t n = strlen(ip);
    lock();
    for (int i = 0; i < s_cams.count && !found; i++) {
        const cam_t *c = &s_cams.cams[i];
        /* host may carry a port: "192.168.1.10:8080" */
        found = (!strncmp(c->host, ip, n) && (!c->host[n] || c->host[n] == ':')) || (mac[0] && !strcasecmp(c->mac, mac));
    }
    unlock();
    return found;
}
