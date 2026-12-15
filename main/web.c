#include "web.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "lwip/sockets.h"
#include <time.h>
#include "esp_ota_ops.h"
#include "camsetup.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "mbedtls/base64.h"
#include "nvs.h"
#include "backup.h"
#include "cam.h"
#include "scan.h"
#include "wifisniff.h"
#include "weather.h"
#include "clock.h"
#include <ctype.h>
#include "kasa.h"
#include "netplug.h"
#include "tuya.h"
#include "presence.h"
#include "diag.h"
#include "notify.h"
#include "mesh.h"
#include "cJSON.h"
#include "cam_model.h"
#include "fullbackup.h"
#include "storage.h"
#include "zw_driver.h"
#include "wifi.h"
#include "c6.h"

static const char *TAG = "web";
#define NS_WEB "web"
#define MAX_BODY (32 * 1024) /* settings import with all rules */

extern const char index_gz_start[] asm("_binary_index_html_gz_start");
extern const char index_gz_end[] asm("_binary_index_html_gz_end");
extern const char home_gz_start[] asm("_binary_home_html_gz_start");
extern const char home_gz_end[] asm("_binary_home_html_gz_end");
extern const char qr_gz_start[] asm("_binary_qr_js_gz_start");
extern const char qr_gz_end[] asm("_binary_qr_js_gz_end");

/* A page (gzip'd at build time) with an ETag: a browser that has it gets "304 Not Modified"
 * (a few bytes) instead of the whole page again. */
static esp_err_t send_gz(httpd_req_t *req, const char *type, const char *start, const char *end, char *etag,
                         size_t etag_len)
{
    if (!etag[0]) {
        uint32_t h = 2166136261u; /* FNV-1a of the compressed page */
        for (const char *p = start; p < end; p++) h = (h ^ (uint8_t)*p) * 16777619u;
        snprintf(etag, etag_len, "\"%08lx\"", (unsigned long)h);
    }
    char have[16] = "";
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache"); /* use it, but ask whether it changed */
    httpd_resp_set_hdr(req, "ETag", etag);
    if (httpd_req_get_hdr_value_str(req, "If-None-Match", have, sizeof(have)) == ESP_OK && !strcmp(have, etag)) {
        httpd_resp_set_status(req, "304 Not Modified");
        return httpd_resp_send(req, NULL, 0);
    }
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip"); /* every browser takes it */
    httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");
    return httpd_resp_send(req, start, end - start);
}

static esp_err_t send_page(httpd_req_t *req, const char *start, const char *end, char *etag, size_t etag_len)
{
    return send_gz(req, "text/html; charset=utf-8", start, end, etag, etag_len);
}

static char s_auth[128]; /* expected "Basic ..." header, empty = no auth */

static void load_auth(void)
{
    char pw[64] = {0};
    char auth[sizeof(s_auth)] = {0};
    esp_err_t err = storage_get_str(NS_WEB, "password", pw, sizeof(pw));
    if (err == ESP_OK && pw[0]) {
        char plain[80];
        snprintf(plain, sizeof(plain), "admin:%s", pw);
        size_t olen = 0;
        strcpy(auth, "Basic ");
        mbedtls_base64_encode((unsigned char *)auth + 6, sizeof(auth) - 7, &olen,
                              (const unsigned char *)plain, strlen(plain));
        auth[6 + olen] = 0;
    } else if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        /* a password is set but unreadable: stay locked rather than open */
        ESP_LOGE(TAG, "can't read web password (%s): web UI locked", esp_err_to_name(err));
        strcpy(auth, "\x01locked");
    }
    memcpy(s_auth, auth, sizeof(s_auth));
}

esp_err_t web_set_password(const char *password)
{
    if (password && strlen(password) > 63) return ESP_ERR_INVALID_SIZE;
    esp_err_t err = (password && *password) ? storage_set_str(NS_WEB, "password", password)
                                            : storage_erase_key(NS_WEB, "password");
    load_auth();
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

static bool authorized(httpd_req_t *req)
{
    if (!s_auth[0]) return true;
    char hdr[128];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK &&
        strcmp(hdr, s_auth) == 0) {
        return true;
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"EspDomo\"");
    httpd_resp_sendstr(req, "authentication required");
    return false;
}

static esp_err_t index_get(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    static char etag[12];
    return send_page(req, index_gz_start, index_gz_end, etag, sizeof(etag));
}

static const char *status_line(int code)
{
    switch (code) {
    case 200: return "200 OK";
    case 400: return "400 Bad Request";
    case 401: return "401 Unauthorized";
    case 403: return "403 Forbidden";
    case 404: return "404 Not Found";
    case 405: return "405 Method Not Allowed";
    case 409: return "409 Conflict";
    case 415: return "415 Unsupported Media Type";
    case 503: return "503 Service Unavailable";
    default: return "500 Internal Server Error";
    }
}

static esp_err_t json_reply(httpd_req_t *req, const char *status, const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

/* CSRF guard. Another web page can make the browser POST here only with a "simple" content
 * type (text/plain, form, multipart, or none) unless we allow it via CORS, which we never
 * do. So a POST must carry the type our own UI sends: application/json, or
 * application/octet-stream for uploads. Otherwise 415. */
static bool post_type_ok(httpd_req_t *req, const char *want)
{
    if (req->method != HTTP_POST) return true;
    char ct[96];
    size_t n = strlen(want);
    if (httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof(ct)) == ESP_OK &&
        strncasecmp(ct, want, n) == 0 && (ct[n] == 0 || ct[n] == ';' || ct[n] == ' ')) {
        return true;
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "{\"error\":\"Content-Type must be %s\"}", want);
    json_reply(req, "415 Unsupported Media Type", msg);
    return false;
}

static esp_err_t api_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    char *body = NULL;
    if (req->content_len > 0) {
        if (req->content_len > MAX_BODY) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body too large");
            return ESP_OK;
        }
        body = heap_caps_calloc_prefer(1, req->content_len + 1, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
        if (!body) return httpd_resp_send_500(req);
        size_t got = 0;
        while (got < req->content_len) {
            int r = httpd_req_recv(req, body + got, req->content_len - got);
            if (r <= 0) {
                free(body);
                return ESP_FAIL;
            }
            got += (size_t)r;
        }
    }
    const char *method = req->method == HTTP_GET ? "GET" : req->method == HTTP_POST ? "POST" : "OTHER";
    /* someone is working in the UI: an automatic backup now would turn the radio off on them */
    if (req->method == HTTP_POST) backup_note_activity();
    char *out = NULL;
    int code = zw_driver_api(method, req->uri, body, &out);
    free(body);
    httpd_resp_set_status(req, status_line(code));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, out ? out : "{}");
    free(out);
    return err;
}

/* a camera picture as a JPEG */
static esp_err_t send_snapshot(httpd_req_t *req, const char *id, bool live)
{
    uint8_t *jpg;
    size_t len;
    uint32_t frame;
    if (!cam_snapshot(id, live, 3000, &jpg, &len, &frame))
        return json_reply(req, "404 Not Found", "{\"error\":\"no picture from this camera\"}");
    char fr[12];
    snprintf(fr, sizeof(fr), "%lu", (unsigned long)frame);
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame", fr);
    esp_err_t err = httpd_resp_send(req, (const char *)jpg, (ssize_t)len);
    free(jpg);
    return err;
}

typedef struct {
    httpd_req_t *req; /* the async copy */
    char id[16];
    bool live;
} snap_job_t;
static QueueHandle_t s_snapq;

/* sends queued snapshots; its stack is in PSRAM (it never writes flash) */
static void snap_worker(void *arg)
{
    snap_job_t j;
    for (;;) {
        if (xQueueReceive(s_snapq, &j, portMAX_DELAY) != pdTRUE) continue;
        send_snapshot(j.req, j.id, j.live);
        httpd_req_async_handler_complete(j.req);
    }
}

static void snap_workers_start(void)
{
    if (s_snapq) return;
    s_snapq = xQueueCreate(6, sizeof(snap_job_t));
    if (!s_snapq) return;
    for (int i = 0; i < 2; i++)
        if (xTaskCreatePinnedToCoreWithCaps(snap_worker, "snap", 4096, NULL, 4, NULL, tskNO_AFFINITY,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
            ESP_LOGW(TAG, "snapshot worker %d not started", i);
}

/* /api/cams...: the camera list (cam.c), and /api/cams/<id>/snapshot[?live=1] as a JPEG */
static esp_err_t cams_handler(httpd_req_t *req)
{
    /* a motion event from a camera: it can't log in, the per-camera key in the URL is the secret */
    const char *m = strstr(req->uri, "/motion?");
    if (m && !strncmp(req->uri, "/api/cams/", 10) && (size_t)(m - req->uri) - 10 < 16) {
        char id[16], key[CAM_KEY_LEN] = "";
        size_t n = (size_t)(m - req->uri) - 10;
        memcpy(id, req->uri + 10, n);
        id[n] = 0;
        httpd_query_key_value(m + 8, "key", key, sizeof(key));
        int code = cam_motion_event(id, key);
        return json_reply(req, status_line(code), code == 200 ? "{\"result\":\"ok\"}" : "{\"error\":\"refused\"}");
    }
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    char path[96];
    if (strlen(req->uri) >= sizeof(path)) return json_reply(req, "404 Not Found", "{\"error\":\"unknown camera request\"}");
    memcpy(path, req->uri, strlen(req->uri) + 1);
    char *q = strchr(path, '?');
    bool live = q && strstr(q, "live=1");
    if (q) *q = 0;
    size_t pl = strlen(path);
    if (req->method == HTTP_GET && pl > 19 && !strncmp(path, "/api/cams/", 10) && !strcmp(path + pl - 9, "/snapshot")) {
        snap_job_t j = {.live = live};
        size_t n = pl - 9 - 10; /* "/api/cams/" */
        if (n >= sizeof(j.id)) return json_reply(req, "404 Not Found", "{\"error\":\"no such camera\"}");
        memcpy(j.id, path + 10, n);
        j.id[n] = 0;
        /* sent by a snapshot worker: a picture (up to a few hundred KB, or a wait for the first
         * one) doesn't hold up the server's other requests */
        if (s_snapq && httpd_req_async_handler_begin(req, &j.req) == ESP_OK) {
            if (xQueueSend(s_snapq, &j, 0) == pdTRUE) return ESP_OK;
            send_snapshot(j.req, j.id, j.live); /* workers busy: here after all */
            httpd_req_async_handler_complete(j.req);
            return ESP_OK;
        }
        return send_snapshot(req, j.id, live);
    }
    char *body = NULL;
    if (req->content_len > 0) {
        if (req->content_len > 1024) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
        body = calloc(1, req->content_len + 1);
        if (!body) return httpd_resp_send_500(req);
        size_t got = 0;
        while (got < req->content_len) {
            int r = httpd_req_recv(req, body + got, req->content_len - got);
            if (r <= 0) {
                free(body);
                return ESP_FAIL;
            }
            got += (size_t)r;
        }
    }
    char *out = NULL;
    int code = cam_api(req->method == HTTP_GET ? "GET" : "POST", path, body, &out);
    free(body);
    esp_err_t err = json_reply(req, status_line(code), out ? out : "{}");
    free(out);
    return err;
}

/* /api/kasa...: TP-Link Kasa plugs (kasa.c) */
static esp_err_t kasa_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    char path[64];
    size_t ul = strcspn(req->uri, "?");
    if (ul >= sizeof(path)) return json_reply(req, "404 Not Found", "{\"error\":\"unknown plug request\"}");
    memcpy(path, req->uri, ul);
    path[ul] = 0;
    char body[256] = "";
    if (req->content_len >= sizeof(body)) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
    for (size_t got = 0; got < req->content_len;) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    char *out = NULL;
    int code = kasa_api(req->method == HTTP_GET ? "GET" : "POST", path, req->content_len ? body : NULL, &out);
    esp_err_t err = json_reply(req, status_line(code), out ? out : "{}");
    free(out);
    return err;
}

/* /api/plugs...: Tasmota and Shelly relays (netplug.c) */
static esp_err_t plugs_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    char path[64];
    size_t ul = strcspn(req->uri, "?");
    if (ul >= sizeof(path)) return json_reply(req, "404 Not Found", "{\"error\":\"unknown request\"}");
    memcpy(path, req->uri, ul);
    path[ul] = 0;
    char body[256] = "";
    if (req->content_len >= sizeof(body)) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
    for (size_t got = 0; got < req->content_len;) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    char *out = NULL;
    int code = netplug_api(req->method == HTTP_GET ? "GET" : "POST", path, req->content_len ? body : NULL, &out);
    esp_err_t err = json_reply(req, status_line(code), out ? out : "{}");
    free(out);
    return err;
}

/* /api/tuya...: Tuya devices heard on the network (tuya.c) */
static esp_err_t tuya_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    char path[64];
    size_t ul = strcspn(req->uri, "?");
    if (ul >= sizeof(path)) return json_reply(req, "404 Not Found", "{\"error\":\"unknown request\"}");
    memcpy(path, req->uri, ul);
    path[ul] = 0;
    char body[512] = "";
    if (req->content_len >= sizeof(body)) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
    for (size_t got = 0; got < req->content_len;) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    char *out = NULL;
    int code = tuya_api(req->method == HTTP_GET ? "GET" : "POST", path, req->content_len ? body : NULL, &out);
    esp_err_t err = json_reply(req, status_line(code), out ? out : "{}");
    free(out);
    return err;
}

/* /api/presence...: tracked phones (presence.c) */
static esp_err_t presence_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    char path[64];
    size_t ul = strcspn(req->uri, "?");
    if (ul >= sizeof(path)) return json_reply(req, "404 Not Found", "{\"error\":\"unknown presence request\"}");
    memcpy(path, req->uri, ul);
    path[ul] = 0;
    char body[256] = "";
    if (req->content_len >= sizeof(body)) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
    for (size_t got = 0; got < req->content_len;) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    char *out = NULL;
    int code = presence_api(req->method == HTTP_GET ? "GET" : "POST", path, req->content_len ? body : NULL, &out);
    esp_err_t err = json_reply(req, status_line(code), out ? out : "{}");
    free(out);
    return err;
}

/* /api/notify...: notifications and where they are pushed (notify.c) */
static esp_err_t notify_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    char path[64];
    size_t ul = strcspn(req->uri, "?");
    if (ul >= sizeof(path)) return json_reply(req, "404 Not Found", "{\"error\":\"unknown notify request\"}");
    memcpy(path, req->uri, ul);
    path[ul] = 0;
    char body[512] = "";
    if (req->content_len >= sizeof(body)) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
    for (size_t got = 0; got < req->content_len;) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    char *out = NULL;
    int code = notify_api(req->method == HTTP_GET ? "GET" : "POST", path, req->content_len ? body : NULL, &out);
    esp_err_t err = json_reply(req, status_line(code), out ? out : "{}");
    free(out);
    return err;
}

/* ---- who asks for pages the hub doesn't have (other devices probing for cameras, routers...) ---- */

typedef struct {
    char ip[40];
    char ua[96];
    char path[64]; /* the first one asked for */
    char last[64]; /* the latest */
    uint32_t count;
    int64_t first, seen;
} probe_t;
#define PROBE_SLOTS 16
EXT_RAM_BSS_ATTR static probe_t s_probes[PROBE_SLOTS];
static portMUX_TYPE s_probe_mux = portMUX_INITIALIZER_UNLOCKED;

static void peer_ip(httpd_req_t *req, char *out, size_t len)
{
    struct sockaddr_storage a;
    socklen_t al = sizeof(a);
    snprintf(out, len, "?");
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&a, &al) != 0) return;
    if (a.ss_family == AF_INET) {
        inet_ntop(AF_INET, &((struct sockaddr_in *)&a)->sin_addr, out, len);
    } else if (a.ss_family == AF_INET6) {
        struct sockaddr_in6 *a6 = (struct sockaddr_in6 *)&a;
        const uint8_t *b = (const uint8_t *)&a6->sin6_addr;
        static const uint8_t v4map[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (!memcmp(b, v4map, 12)) snprintf(out, len, "%u.%u.%u.%u", b[12], b[13], b[14], b[15]);
        else inet_ntop(AF_INET6, &a6->sin6_addr, out, len);
    }
}

static esp_err_t not_found(httpd_req_t *req, httpd_err_code_t code)
{
    (void)code;
    char ip[40], ua[96] = "";
    peer_ip(req, ip, sizeof(ip));
    httpd_req_get_hdr_value_str(req, "User-Agent", ua, sizeof(ua));
    const char *m = http_method_str(req->method);
    int64_t now = (int64_t)time(NULL);
    bool fresh = false;
    portENTER_CRITICAL(&s_probe_mux);
    probe_t *p = NULL, *slot = NULL;
    for (size_t i = 0; i < PROBE_SLOTS; i++) {
        probe_t *x = &s_probes[i];
        if (x->count && !strcmp(x->ip, ip) && !strcmp(x->ua, ua)) p = x;
        /* a free slot, else the one heard from longest ago */
        if (!slot || (slot->count && (!x->count || x->seen < slot->seen))) slot = x;
    }
    if (!p) {
        p = slot;
        memset(p, 0, sizeof(*p));
        snprintf(p->ip, sizeof(p->ip), "%s", ip);
        snprintf(p->ua, sizeof(p->ua), "%s", ua);
        snprintf(p->path, sizeof(p->path), "%.7s %.55s", m, req->uri);
        p->first = now;
        fresh = true;
    }
    p->count++;
    p->seen = now;
    snprintf(p->last, sizeof(p->last), "%.7s %.55s", m, req->uri);
    portEXIT_CRITICAL(&s_probe_mux);
    /* one line per new asker, not per request (some ask hundreds of times) */
    if (fresh) ESP_LOGW("probe", "%s asks for %s %s (User-Agent: %s)", ip, m, req->uri, ua[0] ? ua : "none");
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    return ESP_FAIL; /* close the connection */
}

/* {"probes":[{ip,user_agent,first_path,last_path,count,first,seen}]} most recent first */
static char *probes_json(void)
{
    EXT_RAM_BSS_ATTR static probe_t copy[PROBE_SLOTS];
    portENTER_CRITICAL(&s_probe_mux);
    memcpy(copy, s_probes, sizeof(copy));
    portEXIT_CRITICAL(&s_probe_mux);
    cJSON *o = cJSON_CreateObject(), *arr = cJSON_AddArrayToObject(o, "probes");
    for (;;) {
        probe_t *b = NULL;
        for (size_t i = 0; i < PROBE_SLOTS; i++)
            if (copy[i].count && (!b || copy[i].seen > b->seen)) b = &copy[i];
        if (!b) break;
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "ip", b->ip);
        cJSON_AddStringToObject(x, "user_agent", b->ua);
        cJSON_AddStringToObject(x, "first_path", b->path);
        cJSON_AddStringToObject(x, "last_path", b->last);
        cJSON_AddNumberToObject(x, "count", b->count);
        cJSON_AddNumberToObject(x, "first", (double)b->first);
        cJSON_AddNumberToObject(x, "seen", (double)b->seen);
        cJSON_AddItemToArray(arr, x);
        b->count = 0;
    }
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

/* /api/diag...: the System page (diag.c); coredump.elf is the crash report as a file */
static esp_err_t diag_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    char path[64];
    size_t ul = strcspn(req->uri, "?");
    if (ul >= sizeof(path)) return json_reply(req, "404 Not Found", "{\"error\":\"unknown diagnostics request\"}");
    memcpy(path, req->uri, ul);
    path[ul] = 0;
    if (req->method == HTTP_GET && !strcmp(path, "/api/diag/coredump.elf")) {
        size_t size = diag_coredump_size();
        if (!size) return json_reply(req, "404 Not Found", "{\"error\":\"no crash report\"}");
        httpd_resp_set_type(req, "application/octet-stream");
        httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"espdomo-coredump.elf\"");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        char *buf = malloc(2048);
        if (!buf) return ESP_FAIL;
        esp_err_t err = ESP_OK;
        for (size_t off = 0; off < size && err == ESP_OK;) {
            size_t n = size - off < 2048 ? size - off : 2048;
            err = diag_coredump_read(off, buf, n);
            if (err == ESP_OK) err = httpd_resp_send_chunk(req, buf, (ssize_t)n);
            off += n;
        }
        free(buf);
        if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
        return err;
    }
    if (req->method == HTTP_GET && !strcmp(path, "/api/diag/probes")) {
        char *j = probes_json();
        esp_err_t err = json_reply(req, "200 OK", j ? j : "{\"probes\":[]}");
        cJSON_free(j);
        return err;
    }
    /* no body needed: drain whatever came */
    char sink[64];
    for (size_t got = 0; got < req->content_len;) {
        int r = httpd_req_recv(req, sink, req->content_len - got < sizeof(sink) ? req->content_len - got : sizeof(sink));
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    char *out = NULL;
    const char *q = strchr(req->uri, '?');
    int code = diag_api(req->method == HTTP_GET ? "GET" : "POST", path, q ? q + 1 : NULL, &out);
    esp_err_t err = json_reply(req, status_line(code), out ? out : "{}");
    free(out);
    return err;
}

/* /api/mesh...: Bluetooth Mesh lights (mesh.c) */
static esp_err_t mesh_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    char path[64];
    size_t ul = strcspn(req->uri, "?");
    if (ul >= sizeof(path)) return json_reply(req, "404 Not Found", "{\"error\":\"unknown light request\"}");
    memcpy(path, req->uri, ul);
    path[ul] = 0;
    char body[256] = "";
    if (req->content_len >= sizeof(body)) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
    for (size_t got = 0; got < req->content_len;) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    char *out = NULL;
    int code = mesh_api(req->method == HTTP_GET ? "GET" : "POST", path, req->content_len ? body : NULL, &out);
    esp_err_t err = json_reply(req, status_line(code), out ? out : "{}");
    free(out);
    return err;
}

/* GET /api/scan: the latest results. POST /api/scan {"network","wifi","bluetooth": bool, default
 * true}: start a scan of what is around the hub. */
static esp_err_t scan_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    if (req->method == HTTP_POST) {
        char body[128] = "";
        if (req->content_len >= sizeof(body)) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
        size_t got = 0;
        while (got < req->content_len) {
            int r = httpd_req_recv(req, body + got, req->content_len - got);
            if (r <= 0) return ESP_FAIL;
            got += (size_t)r;
        }
        cJSON *b = cJSON_Parse(body);
        bool net = !cJSON_IsFalse(cJSON_GetObjectItem(b, "network"));
        bool wifi = !cJSON_IsFalse(cJSON_GetObjectItem(b, "wifi"));
        bool ble = !cJSON_IsFalse(cJSON_GetObjectItem(b, "bluetooth"));
        cJSON_Delete(b);
        esp_err_t e = hubscan_start(net, wifi, ble);
        if (e == ESP_ERR_INVALID_STATE) return json_reply(req, "409 Conflict", "{\"error\":\"a scan is already running\"}");
        if (e != ESP_OK) return json_reply(req, "503 Service Unavailable", "{\"error\":\"no memory for a scan\"}");
    }
    char *out = hubscan_json();
    esp_err_t err = json_reply(req, "200 OK", out ? out : "{}");
    free(out);
    return err;
}

/* GET /api/wifi/heard: how strongly the hub hears each Wi-Fi device (wifisniff.c) */
static esp_err_t heard_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    char *out = wifisniff_json();
    esp_err_t err = json_reply(req, "200 OK", out ? out : "{\"devices\":[]}");
    free(out);
    return err;
}

/* GET /api/weather: the weather at the hub's location. GET /api/weather/places?q=: places with
 * that name (for Settings). POST /api/weather {"place","unit":"F"|"C","lat","lon"}: save them
 * (lat/lon also set the hub's location, as POST /api/system/time does). */
static void url_unescape(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = {s[1], s[2], 0};
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

static esp_err_t weather_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    if (req->method == HTTP_GET && !strncmp(req->uri, "/api/weather/places", 19)) {
        char qs[200] = "", q[128] = "";
        httpd_req_get_url_query_str(req, qs, sizeof(qs));
        httpd_query_key_value(qs, "q", q, sizeof(q));
        url_unescape(q);
        const char *why = NULL;
        char *out = weather_places(q, &why);
        if (!out) {
            char e[128];
            snprintf(e, sizeof(e), "{\"error\":\"%s\"}", why ? why : "failed");
            return json_reply(req, "502 Bad Gateway", e);
        }
        esp_err_t err = json_reply(req, "200 OK", out);
        free(out);
        return err;
    }
    if (strcmp(req->uri, "/api/weather")) return json_reply(req, "404 Not Found", "{\"error\":\"not found\"}");
    if (req->method == HTTP_POST) {
        char body[256] = "";
        if (req->content_len >= sizeof(body)) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
        size_t got = 0;
        while (got < req->content_len) {
            int r = httpd_req_recv(req, body + got, req->content_len - got);
            if (r <= 0) return ESP_FAIL;
            got += (size_t)r;
        }
        cJSON *b = cJSON_Parse(body);
        if (!cJSON_IsObject(b)) {
            cJSON_Delete(b);
            return json_reply(req, "400 Bad Request", "{\"error\":\"expected a JSON object\"}");
        }
        const cJSON *lat = cJSON_GetObjectItem(b, "lat"), *lon = cJSON_GetObjectItem(b, "lon");
        const char *place = cJSON_GetStringValue(cJSON_GetObjectItem(b, "place"));
        const char *unit = cJSON_GetStringValue(cJSON_GetObjectItem(b, "unit"));
        const char *why = NULL;
        if (cJSON_IsNumber(lat) && cJSON_IsNumber(lon) && clock_set_location(lat->valuedouble, lon->valuedouble) != ESP_OK)
            why = "latitude is -90 to 90 and longitude -180 to 180";
        if (!why) why = weather_set(place, unit);
        cJSON_Delete(b);
        if (why) {
            char e[128];
            snprintf(e, sizeof(e), "{\"error\":\"%s\"}", why);
            return json_reply(req, "400 Bad Request", e);
        }
    }
    char *out = weather_json();
    esp_err_t err = json_reply(req, "200 OK", out ? out : "{}");
    free(out);
    return err;
}

typedef struct {
    uint8_t *buf;
    uint32_t size;
    uint32_t home_id;
} nvm_copy_t;

static void nvm_copy_fn(zw_ctrl_t *c, void *arg)
{
    nvm_copy_t *o = arg;
    if (c->nvm.state != ZW_NVM_DONE || !c->nvm.buf) return;
    o->buf = heap_caps_malloc_prefer(c->nvm.size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
    if (!o->buf) return;
    memcpy(o->buf, c->nvm.buf, c->nvm.size);
    o->size = c->nvm.size;
    o->home_id = c->nvm.home_id;
}

/* GET the last controller NVM backup as a file (start one with POST /api/controller/nvm-backup) */
static esp_err_t nvm_download(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    nvm_copy_t o = {0};
    if (zw_driver_call(nvm_copy_fn, &o, 2000) != ESP_OK || !o.buf) {
        free(o.buf);
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"error\":\"no backup available\"}");
    }
    char disp[80];
    snprintf(disp, sizeof(disp), "attachment; filename=\"zwave-nvm-%08lx.bin\"", (unsigned long)o.home_id);
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Content-Disposition", disp);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, (const char *)o.buf, o.size);
    free(o.buf);
    return err;
}

typedef struct {
    const uint8_t *data;
    size_t len;
    zw_status_t st;
} nvm_restore_t;

static void nvm_restore_fn(zw_ctrl_t *c, void *arg)
{
    nvm_restore_t *r = arg;
    r->st = zw_ctrl_nvm_restore(c, r->data, r->len); /* copies the data */
}

/* POST a raw NVM backup (application/octet-stream) to write it back to the stick. */
static esp_err_t nvm_restore_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/octet-stream")) return ESP_OK;
    httpd_resp_set_type(req, "application/json");
    if (req->content_len < 64 || req->content_len > 0x10000) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"error\":\"not an NVM backup (size)\"}");
    }
    uint8_t *buf = heap_caps_malloc(req->content_len, MALLOC_CAP_SPIRAM);
    if (!buf) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"error\":\"out of memory\"}");
    }
    size_t got = 0;
    int timeouts = 0;
    while (got < (size_t)req->content_len) {
        int r = httpd_req_recv(req, (char *)buf + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
        if (r <= 0) break;
        timeouts = 0;
        got += (size_t)r;
    }
    nvm_restore_t a = {.data = buf, .len = got, .st = ZW_ERR_INVALID};
    if (got == (size_t)req->content_len) zw_driver_call(nvm_restore_fn, &a, 5000);
    free(buf);
    if (a.st != ZW_OK) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, got == (size_t)req->content_len
                                           ? "{\"error\":\"controller busy or not ready\"}"
                                           : "{\"error\":\"upload incomplete\"}");
    }
    ESP_LOGW(TAG, "NVM restore: writing %u bytes to the stick", (unsigned)got);
    return httpd_resp_sendstr(req, "{\"result\":\"ok\"}");
}

/* Backups saved on the ESP32 flash:
 *   GET  /api/backups                list
 *   GET  /api/backups/<name>         download
 *   POST /api/backups/<name>/restore write it to the stick
 *   POST /api/backups/<name>/delete */
static esp_err_t backups_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    const char *rest = req->uri + strlen("/api/backups");
    if (*rest == 0 || !strcmp(rest, "/")) {
        if (req->method != HTTP_GET) return json_reply(req, "405 Method Not Allowed", "{\"error\":\"use GET\"}");
        cJSON *o = backup_list_json();
        char *out = o ? cJSON_PrintUnformatted(o) : NULL;
        cJSON_Delete(o);
        esp_err_t err = json_reply(req, out ? "200 OK" : "500 Internal Server Error", out ? out : "{}");
        free(out);
        return err;
    }
    char name[40], action[12] = "";
    const char *slash = strchr(rest + 1, '/');
    size_t nlen = slash ? (size_t)(slash - rest - 1) : strlen(rest + 1);
    if (nlen >= sizeof(name)) return json_reply(req, "404 Not Found", "{\"error\":\"no such backup\"}");
    memcpy(name, rest + 1, nlen);
    name[nlen] = 0;
    if (slash) snprintf(action, sizeof(action), "%s", slash + 1);
    if (!backup_valid_name(name)) return json_reply(req, "404 Not Found", "{\"error\":\"no such backup\"}");

    if (req->method == HTTP_POST && !strcmp(action, "delete")) {
        return backup_delete(name) ? json_reply(req, "200 OK", "{\"result\":\"ok\"}")
                                   : json_reply(req, "404 Not Found", "{\"error\":\"no such backup\"}");
    }
    size_t len = 0;
    if (req->method == HTTP_GET && !action[0]) {
        uint8_t *buf = backup_read(name, &len);
        if (!buf) return json_reply(req, "404 Not Found", "{\"error\":\"no such backup\"}");
        char disp[80];
        snprintf(disp, sizeof(disp), "attachment; filename=\"%s\"", name);
        httpd_resp_set_type(req, "application/octet-stream");
        httpd_resp_set_hdr(req, "Content-Disposition", disp);
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        esp_err_t err = httpd_resp_send(req, (const char *)buf, len);
        free(buf);
        return err;
    }
    if (req->method == HTTP_POST && !strcmp(action, "restore")) {
        uint8_t *buf = backup_read(name, &len);
        if (!buf) return json_reply(req, "404 Not Found", "{\"error\":\"no such backup\"}");
        nvm_restore_t a = {.data = buf, .len = len, .st = ZW_ERR_INVALID};
        zw_driver_call(nvm_restore_fn, &a, 5000);
        free(buf);
        if (a.st != ZW_OK) return json_reply(req, "409 Conflict", "{\"error\":\"controller busy or not ready\"}");
        ESP_LOGW(TAG, "NVM restore from %s: writing %u bytes to the stick", name, (unsigned)len);
        return json_reply(req, "200 OK", "{\"result\":\"ok\"}");
    }
    return json_reply(req, "404 Not Found", "{\"error\":\"not found\"}");
}

/* One-file backup of the hub:
 *   GET  /api/backup/full           download (JSON)
 *   POST /api/backup/full/restore   upload it (application/json): writes the stick, then the
 *                                   device records, automations and settings come back */
#define MAX_FULL_BACKUP (512 * 1024)
static esp_err_t full_backup_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/json")) return ESP_OK;
    if (req->method == HTTP_GET && !strcmp(req->uri, "/api/backup/full")) {
        const char *err = NULL, *need = NULL;
        bool settings_only = false;
        char fname[48], disp[96];
        char *out = fullbackup_build(&err, &need, &settings_only, fname, sizeof(fname));
        if (!out) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "error", err);
            if (need) cJSON_AddStringToObject(o, "need", need);
            char *js = cJSON_PrintUnformatted(o);
            cJSON_Delete(o);
            esp_err_t e = json_reply(req, "409 Conflict", js ? js : "{}");
            cJSON_free(js);
            return e;
        }
        snprintf(disp, sizeof(disp), "attachment; filename=\"%s\"", fname);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "X-Backup-Kind", settings_only ? "settings" : "full");
        httpd_resp_set_hdr(req, "Content-Disposition", disp);
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        esp_err_t e = httpd_resp_send(req, out, (ssize_t)strlen(out));
        free(out);
        return e;
    }
    static const char RESTORE[] = "/api/backup/full/restore";
    if (req->method != HTTP_POST || strncmp(req->uri, RESTORE, sizeof(RESTORE) - 1) ||
        (req->uri[sizeof(RESTORE) - 1] && req->uri[sizeof(RESTORE) - 1] != '?')) {
        return json_reply(req, "404 Not Found", "{\"error\":\"not found\"}");
    }
    if (req->content_len < 2 || req->content_len > MAX_FULL_BACKUP) {
        return json_reply(req, "400 Bad Request", "{\"error\":\"not a backup file (size)\"}");
    }
    char *buf = heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM);
    if (!buf) return json_reply(req, "500 Internal Server Error", "{\"error\":\"out of memory\"}");
    size_t got = 0;
    int timeouts = 0;
    while (got < (size_t)req->content_len) {
        int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
        if (r <= 0) break;
        timeouts = 0;
        got += (size_t)r;
    }
    buf[got] = 0;
    if (got != (size_t)req->content_len) {
        free(buf);
        return json_reply(req, "400 Bad Request", "{\"error\":\"upload incomplete\"}");
    }
    backup_note_activity();
    char msg[160], q[32] = "";
    httpd_req_get_url_query_str(req, q, sizeof(q));
    bool replace = strstr(q, "replace=1") != NULL; /* the user agreed to overwrite the stick's network */
    const char *need = NULL;
    fullbackup_zw_t zw;
    int code = fullbackup_restore(buf, replace, msg, sizeof(msg), &need, &zw);
    free(buf);
    cJSON *o = cJSON_CreateObject();
    if (code == 200) {
        cJSON_AddStringToObject(o, "result", "ok");
        static const char *const zws[] = {"skipped", "reloaded", "replaced"};
        cJSON_AddStringToObject(o, "zwave", zws[zw]);
    } else {
        cJSON_AddStringToObject(o, "error", msg);
        if (need) cJSON_AddStringToObject(o, "need", need);
    }
    char *out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    esp_err_t e = json_reply(req, status_line(code), out ? out : "{}");
    free(out);
    return e;
}

void ota_confirm_if_pending(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t ost;
    if (run && esp_ota_get_state_partition(run, &ost) == ESP_OK && ost == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        if (err == ESP_OK) ESP_LOGI(TAG, "new firmware confirmed");
        else ESP_LOGE(TAG, "could not confirm the new firmware: %s", esp_err_to_name(err));
    }
}

static void restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

/* Checks the start of an uploaded image: an app for this chip, from this project (not a
 * firmware for another board, or the .elf). NULL = fine. */
static const char *check_image(const uint8_t *p, size_t n)
{
    const size_t desc_ofs = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
    if (n < desc_ofs + sizeof(esp_app_desc_t)) return "image too small";
    const esp_image_header_t *ih = (const esp_image_header_t *)p;
    if (ih->magic != ESP_IMAGE_HEADER_MAGIC) return "not a firmware image (use espdomo.bin, not the .elf)";
    if (ih->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) return "this image is for another kind of chip";
    const esp_app_desc_t *d = (const esp_app_desc_t *)(p + desc_ofs);
    if (d->magic_word != ESP_APP_DESC_MAGIC_WORD) return "the image has no app description";
    if (strncmp(d->project_name, esp_app_get_description()->project_name, sizeof(d->project_name)))
        return "this image is another project's firmware";
    return NULL;
}

/* POST raw firmware image (application/octet-stream) */
static esp_err_t ota_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    if (!post_type_ok(req, "application/octet-stream")) return ESP_OK;
    if (camsetup_busy()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "a camera is being set up: update when it is done");
        return ESP_OK;
    }
    /* still on probation after the last update (main.c), yet its web UI works well enough to
     * upload another image: keep it, or esp_ota_begin refuses */
    ota_confirm_if_pending();
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || req->content_len < 4096 || req->content_len > part->size) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad image size");
        return ESP_OK;
    }
    char *buf = malloc(4096);
    if (!buf) return httpd_resp_send_500(req);
    ESP_LOGI(TAG, "OTA: receiving %d bytes into %s", req->content_len, part->label);
    int64_t t0 = esp_timer_get_time();
    esp_ota_handle_t ota = 0;
    const char *bad = NULL;
    esp_err_t err = ESP_OK;
    size_t done = 0, total = req->content_len;
    int timeouts = 0, last_pct = -1;
    while (done < total && err == ESP_OK && !bad) {
        /* the first 4 KB whole, to check it before erasing anything */
        size_t want = total - done < 4096 ? total - done : 4096, got = 0;
        while (got < want && err == ESP_OK) {
            int r = httpd_req_recv(req, buf + got, want - got);
            /* up to a minute without data: the link is slow while Bluetooth shares the radio */
            if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 12) continue;
            if (r <= 0) err = r == HTTPD_SOCK_ERR_TIMEOUT ? ESP_ERR_TIMEOUT : ESP_FAIL;
            else got += (size_t)r, timeouts = 0;
            if (done > 0) break; /* after the first block: write what came */
        }
        if (err != ESP_OK) break;
        if (done == 0) {
            if ((bad = check_image((const uint8_t *)buf, got))) break;
            /* erased as it is written, not all up front (that stalls the web server for seconds) */
            err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
            if (err != ESP_OK) break;
        }
        err = esp_ota_write(ota, buf, got);
        done += got;
        int pct = (int)(done * 4 / total) * 25;
        if (pct != last_pct) {
            last_pct = pct;
            ESP_LOGI(TAG, "OTA: %d%%", pct);
        }
    }
    free(buf);
    if (bad || err != ESP_OK) {
        if (ota) esp_ota_abort(ota);
        const char *msg = bad ? bad : esp_err_to_name(err);
        ESP_LOGE(TAG, "OTA refused or failed: %s", msg);
        httpd_resp_send_err(req, bad ? HTTPD_400_BAD_REQUEST : HTTPD_500_INTERNAL_SERVER_ERROR, msg);
        return ESP_OK;
    }
    err = esp_ota_end(ota);
    if (err == ESP_OK) err = esp_ota_set_boot_partition(part);
    if (err != ESP_OK) {
        const char *msg = err == ESP_ERR_OTA_VALIDATE_FAILED ? "the image is damaged (check failed)" : esp_err_to_name(err);
        ESP_LOGE(TAG, "OTA failed: %s", msg);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, msg);
        return ESP_OK;
    }
    ESP_LOGW(TAG, "OTA: %u bytes into %s in %.1f s, rebooting", (unsigned)total, part->label,
             (esp_timer_get_time() - t0) / 1e6);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"result\":\"ok\",\"rebooting\":true}");
    xTaskCreate(restart_task, "restart", 4096, NULL, 5, NULL);
    return ESP_OK;
}

/* ---- brand files (docs/brand, made by tools/gen_brand.py): public, nothing secret in them ---- */

#define BRAND_FILE(sym) extern const uint8_t _binary_##sym##_start[] asm("_binary_" #sym "_start"); \
                        extern const uint8_t _binary_##sym##_end[] asm("_binary_" #sym "_end");
BRAND_FILE(logo_svg)
BRAND_FILE(favicon_svg)
BRAND_FILE(icon_svg)
BRAND_FILE(apple_touch_icon_png)
BRAND_FILE(icon_512_png)

static const struct {
    const char *name, *type;
    const uint8_t *start, *end;
} BRAND[] = {
    {"logo.svg", "image/svg+xml", _binary_logo_svg_start, _binary_logo_svg_end},
    {"favicon.svg", "image/svg+xml", _binary_favicon_svg_start, _binary_favicon_svg_end},
    {"icon.svg", "image/svg+xml", _binary_icon_svg_start, _binary_icon_svg_end},
    {"apple-touch-icon.png", "image/png", _binary_apple_touch_icon_png_start, _binary_apple_touch_icon_png_end},
    {"icon-512.png", "image/png", _binary_icon_512_png_start, _binary_icon_512_png_end},
};

/* GET /brand/<file>, and /favicon.ico (browsers that ask for it get the SVG icon) */
static esp_err_t brand_get(httpd_req_t *req)
{
    const char *name = !strncmp(req->uri, "/brand/", 7) ? req->uri + 7 : "favicon.svg";
    size_t n = strcspn(name, "?");
    for (size_t i = 0; i < sizeof(BRAND) / sizeof(BRAND[0]); i++) {
        if (strlen(BRAND[i].name) != n || strncmp(BRAND[i].name, name, n)) continue;
        httpd_resp_set_type(req, BRAND[i].type);
        httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=86400");
        return httpd_resp_send(req, (const char *)BRAND[i].start, BRAND[i].end - BRAND[i].start);
    }
    httpd_resp_send_404(req);
    return ESP_OK;
}

/* GET /manifest.webmanifest: "Add to Home screen" opens the dashboard as an app */
static esp_err_t manifest_get(httpd_req_t *req)
{
    static const char M[] =
        "{\"name\":\"EspDomo\",\"short_name\":\"EspDomo\",\"start_url\":\"/\",\"display\":\"standalone\","
        "\"background_color\":\"#14284B\",\"theme_color\":\"#14284B\",\"icons\":["
        "{\"src\":\"/brand/icon.svg\",\"sizes\":\"any\",\"type\":\"image/svg+xml\",\"purpose\":\"any\"},"
        "{\"src\":\"/brand/icon-512.png\",\"sizes\":\"512x512\",\"type\":\"image/png\",\"purpose\":\"maskable\"},"
        "{\"src\":\"/brand/apple-touch-icon.png\",\"sizes\":\"180x180\",\"type\":\"image/png\",\"purpose\":\"any\"}]}";
    httpd_resp_set_type(req, "application/manifest+json");
    httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=86400");
    return httpd_resp_send(req, M, sizeof(M) - 1);
}

/* the dashboard: entities by room (hub model, any radio) */
static esp_err_t home_get(httpd_req_t *req);

/* "/": the EspDomo dashboard; the Z-Wave page (with the WiFi form) while in setup mode */
static esp_err_t root_get(httpd_req_t *req)
{
    return wifi_setup_ap_on() ? index_get(req) : home_get(req);
}

static esp_err_t home_get(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    static char etag[12];
    return send_page(req, home_gz_start, home_gz_end, etag, sizeof(etag));
}

/* The ESP32-C6 radio on the USB hub:
 *   GET  /api/c6[?log]        what it reports: {state, firmware, channels, networks, programming?, log?}
 *   POST /api/c6/cmd          {"line":"dwell 8000"}: a command to its firmware
 *   POST /api/c6/flash        application/octet-stream: a merged ESP32-C6 image (written at 0) */
static esp_err_t c6_handler(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_OK;
    char path[32];
    size_t ul = strcspn(req->uri, "?");
    if (ul >= sizeof(path)) return json_reply(req, "404 Not Found", "{\"error\":\"unknown\"}");
    memcpy(path, req->uri, ul);
    path[ul] = 0;
    if (req->method == HTTP_GET && !strcmp(path, "/api/c6")) {
        cJSON *o = c6_json(strstr(req->uri, "log") != NULL);
        char *out = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        esp_err_t e = json_reply(req, "200 OK", out ? out : "{}");
        free(out);
        return e;
    }
    if (req->method == HTTP_POST && !strcmp(path, "/api/c6/cmd")) {
        if (!post_type_ok(req, "application/json")) return ESP_OK;
        char body[128] = "";
        if (req->content_len >= sizeof(body)) return json_reply(req, "400 Bad Request", "{\"error\":\"body too large\"}");
        for (size_t got = 0; got < req->content_len;) {
            int r = httpd_req_recv(req, body + got, req->content_len - got);
            if (r <= 0) return ESP_FAIL;
            got += (size_t)r;
        }
        cJSON *j = cJSON_Parse(body);
        const char *line = cJSON_GetStringValue(cJSON_GetObjectItem(j, "line"));
        esp_err_t e = line && strlen(line) < 48 && !strpbrk(line, "\r\n") ? c6_send(line) : ESP_ERR_INVALID_ARG;
        cJSON_Delete(j);
        return e == ESP_OK ? json_reply(req, "200 OK", "{\"result\":\"ok\"}")
             : json_reply(req, e == ESP_ERR_INVALID_ARG ? "400 Bad Request" : "409 Conflict",
                          e == ESP_ERR_INVALID_ARG ? "{\"error\":\"line: one short command\"}" : "{\"error\":\"the C6 isn't connected\"}");
    }
    if (req->method == HTTP_POST && !strcmp(path, "/api/c6/flash")) {
        if (!post_type_ok(req, "application/octet-stream")) return ESP_OK;
        size_t len = req->content_len;
        if (len < 0x10000 || len > 4 * 1024 * 1024) return json_reply(req, "400 Bad Request", "{\"error\":\"bad image size\"}");
        uint8_t *img = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
        if (!img) return json_reply(req, "507 Insufficient Storage", "{\"error\":\"no room for the image\"}");
        int timeouts = 0;
        for (size_t got = 0; got < len;) {
            int r = httpd_req_recv(req, (char *)img + got, len - got);
            if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
            if (r <= 0) {
                heap_caps_free(img);
                return ESP_FAIL;
            }
            got += (size_t)r;
        }
        /* a merged image starts with the bootloader's image header: magic 0xE9, chip id 13 (C6) */
        if (img[0] != 0xE9 || (img[12] | img[13] << 8) != 13) {
            heap_caps_free(img);
            return json_reply(req, "400 Bad Request", "{\"error\":\"not an ESP32-C6 image (merged, starting with the bootloader)\"}");
        }
        if (c6_program(img, len) != ESP_OK) return json_reply(req, "409 Conflict", "{\"error\":\"already programming\"}");
        return json_reply(req, "202 Accepted", "{\"result\":\"programming\"}");
    }
    return json_reply(req, "404 Not Found", "{\"error\":\"unknown C6 request\"}");
}

/* GET /qr.js: the QR code scanner (jsQR, Apache-2.0, + main/web/qrscan.js), only fetched when used.
 * Public like /brand: no secrets in it, and the pages that load it are behind the login anyway. */
static esp_err_t qr_get(httpd_req_t *req)
{
    static char etag[12];
    return send_gz(req, "text/javascript; charset=utf-8", qr_gz_start, qr_gz_end, etag, sizeof(etag));
}

esp_err_t web_start(void)
{
    load_auth();
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = 40;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) return err;
    snap_workers_start();

    const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = root_get},
        {.uri = "/zwave", .method = HTTP_GET, .handler = index_get},
        {.uri = "/index.html", .method = HTTP_GET, .handler = index_get},
        {.uri = "/home", .method = HTTP_GET, .handler = home_get},
        {.uri = "/brand/*", .method = HTTP_GET, .handler = brand_get},
        {.uri = "/qr.js", .method = HTTP_GET, .handler = qr_get},
        {.uri = "/api/c6*", .method = HTTP_ANY, .handler = c6_handler},
        {.uri = "/favicon.ico", .method = HTTP_GET, .handler = brand_get},
        {.uri = "/manifest.webmanifest", .method = HTTP_GET, .handler = manifest_get},
        {.uri = "/api/system/ota", .method = HTTP_POST, .handler = ota_handler},
        {.uri = "/api/controller/nvm-backup.bin", .method = HTTP_GET, .handler = nvm_download},
        {.uri = "/api/controller/nvm-restore", .method = HTTP_POST, .handler = nvm_restore_handler},
        {.uri = "/api/backup/full*", .method = HTTP_GET, .handler = full_backup_handler},
        {.uri = "/api/backup/full*", .method = HTTP_POST, .handler = full_backup_handler},
        {.uri = "/api/backups*", .method = HTTP_GET, .handler = backups_handler},
        {.uri = "/api/backups*", .method = HTTP_POST, .handler = backups_handler},
        {.uri = "/api/cams*", .method = HTTP_GET, .handler = cams_handler},
        {.uri = "/api/cams*", .method = HTTP_POST, .handler = cams_handler},
        {.uri = "/api/kasa*", .method = HTTP_GET, .handler = kasa_handler},
        {.uri = "/api/kasa*", .method = HTTP_POST, .handler = kasa_handler},
        {.uri = "/api/plugs*", .method = HTTP_GET, .handler = plugs_handler},
        {.uri = "/api/plugs*", .method = HTTP_POST, .handler = plugs_handler},
        {.uri = "/api/tuya*", .method = HTTP_GET, .handler = tuya_handler},
        {.uri = "/api/tuya*", .method = HTTP_POST, .handler = tuya_handler},
        {.uri = "/api/presence*", .method = HTTP_GET, .handler = presence_handler},
        {.uri = "/api/presence*", .method = HTTP_POST, .handler = presence_handler},
        {.uri = "/api/notify*", .method = HTTP_GET, .handler = notify_handler},
        {.uri = "/api/notify*", .method = HTTP_POST, .handler = notify_handler},
        {.uri = "/api/mesh*", .method = HTTP_GET, .handler = mesh_handler},
        {.uri = "/api/mesh*", .method = HTTP_POST, .handler = mesh_handler},
        {.uri = "/api/diag*", .method = HTTP_GET, .handler = diag_handler},
        {.uri = "/api/diag*", .method = HTTP_POST, .handler = diag_handler},
        {.uri = "/api/scan", .method = HTTP_GET, .handler = scan_handler},
        {.uri = "/api/wifi/heard", .method = HTTP_GET, .handler = heard_handler},
        {.uri = "/api/weather*", .method = HTTP_GET, .handler = weather_handler},
        {.uri = "/api/weather*", .method = HTTP_POST, .handler = weather_handler},
        {.uri = "/api/scan", .method = HTTP_POST, .handler = scan_handler},
        {.uri = "/api/*", .method = HTTP_GET, .handler = api_handler},
        {.uri = "/api/*", .method = HTTP_POST, .handler = api_handler},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(srv, &uris[i]);
    httpd_register_err_handler(srv, HTTPD_404_NOT_FOUND, not_found);
    ESP_LOGI(TAG, "web server on port 80%s", s_auth[0] ? " (password protected)" : "");
    return ESP_OK;
}
