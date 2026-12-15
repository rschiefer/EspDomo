/*
 * Notifications (notify.h): the list (hub_notify.h) under a lock, saved in NVS, and a "notify"
 * task that pushes new ones to the configured target, one at a time.
 *
 * Push targets:
 *   ntfy:    POST <url> (https://ntfy.sh/<topic> or a self-hosted server), body = message,
 *            header Title. The topic name is the secret: the API never shows it back.
 *   webhook: POST <url> with {"title", "message", "time"}.
 */
#include "notify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hub_notify.h"
#include "mqtt.h"
#include "storage.h"

static const char *TAG = "notify";

typedef struct {
    char kind[12]; /* "", "ntfy", "webhook" */
    char url[200];
} push_cfg_t;

static EXT_RAM_BSS_ATTR hub_notify_t s_list;
static EXT_RAM_BSS_ATTR push_cfg_t s_cfg;
/* waiting to be pushed: copies, so the list can move on */
#define PUSH_Q 4
static EXT_RAM_BSS_ATTR hub_note_t s_q[PUSH_Q];
static int s_q_head, s_q_n;
static char s_last_error[96];
static int64_t s_last_ok;
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static int64_t unix_now(void)
{
    time_t t = time(NULL);
    return t > 1700000000 ? (int64_t)t : 0;
}

/* under the lock */
static void save_list(void)
{
    char *s = hub_notify_export(&s_list);
    if (s) storage_save_blob("notes", s);
    free(s);
}
static void save_cfg(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "kind", s_cfg.kind);
    cJSON_AddStringToObject(o, "url", s_cfg.url);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (s) storage_save_blob("notifycfg", s);
    free(s);
}

static const char *cfg_problem(const char *kind, const char *url)
{
    if (!kind || (!*kind && (!url || !*url))) return NULL; /* off */
    if (strcmp(kind, "ntfy") && strcmp(kind, "webhook")) return "kind must be ntfy or webhook";
    if (!url || strlen(url) >= sizeof(s_cfg.url)) return "the address is up to 199 characters";
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return "the address starts with http:// or https://";
    const char *host = strstr(url, "://") + 3;
    if (!*host || *host == '/') return "the address needs a server";
    for (const char *p = url; *p; p++)
        if ((unsigned char)*p <= ' ') return "no spaces in the address";
    return NULL;
}

/* ---- pushing ---- */

static esp_err_t post(const push_cfg_t *c, const hub_note_t *n, int *status)
{
    esp_http_client_config_t hc = {.url = c->url, .method = HTTP_METHOD_POST, .timeout_ms = 8000,
                                   .crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 1024,
                                   .buffer_size_tx = 1024};
    esp_http_client_handle_t h = esp_http_client_init(&hc);
    if (!h) return ESP_ERR_NO_MEM;
    char *body = NULL;
    if (!strcmp(c->kind, "ntfy")) {
        esp_http_client_set_header(h, "Title", n->title);
        esp_http_client_set_header(h, "Tags", "house");
        esp_http_client_set_header(h, "Content-Type", "text/plain; charset=utf-8");
        body = strdup(n->message);
    } else {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "title", n->title);
        cJSON_AddStringToObject(o, "message", n->message);
        cJSON_AddNumberToObject(o, "time", (double)n->t);
        body = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        esp_http_client_set_header(h, "Content-Type", "application/json");
    }
    esp_err_t err = body ? ESP_OK : ESP_ERR_NO_MEM;
    if (!err) err = esp_http_client_set_post_field(h, body, (int)strlen(body));
    if (!err) err = esp_http_client_perform(h);
    *status = err ? 0 : esp_http_client_get_status_code(h);
    esp_http_client_cleanup(h);
    free(body);
    return err;
}

static void notify_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            hub_note_t n;
            push_cfg_t c;
            lock();
            bool have = s_q_n > 0;
            if (have) {
                n = s_q[s_q_head];
                s_q_head = (s_q_head + 1) % PUSH_Q;
                s_q_n--;
            }
            c = s_cfg;
            unlock();
            if (!have) break;
            if (!c.kind[0] || !c.url[0]) continue;
            int status = 0;
            ESP_LOGI(TAG, "pushing \"%s\" (internal free %u)", n.title, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            esp_err_t err = post(&c, &n, &status);
            lock();
            if (err) snprintf(s_last_error, sizeof(s_last_error), "couldn't send: %s", esp_err_to_name(err));
            else if (status < 200 || status >= 300) snprintf(s_last_error, sizeof(s_last_error), "the server said HTTP %d", status);
            else s_last_error[0] = 0, s_last_ok = unix_now();
            unlock();
            if (s_last_error[0]) ESP_LOGW(TAG, "push failed: %s", s_last_error);
        }
    }
}

/* ---- public ---- */

esp_err_t notify_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    hub_notify_init(&s_list);
    char *s = storage_load_blob("notes");
    if (s && !hub_notify_load(&s_list, s)) ESP_LOGW(TAG, "saved notifications unreadable");
    free(s);
    s = storage_load_blob("notifycfg");
    cJSON *o = s ? cJSON_Parse(s) : NULL;
    free(s);
    if (o) notify_restore_json(o);
    cJSON_Delete(o);
    if (xTaskCreatePinnedToCoreWithCaps(notify_task, "notify", 6144, NULL, 3, &s_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void notify_send(const char *title, const char *message) { notify_send_event(title, message, "notification", NULL); }

void notify_send_event(const char *title, const char *message, const char *event_type, const char *device)
{
    if (!s_lock || !message || !*message) return;
    lock();
    const hub_note_t *n = hub_notify_add(&s_list, title, message, unix_now());
    hub_note_t copy = *n;
    save_list();
    bool push = s_cfg.kind[0] && s_cfg.url[0];
    if (push) {
        if (s_q_n == PUSH_Q) s_q_head = (s_q_head + 1) % PUSH_Q, s_q_n--; /* drop the oldest waiting */
        s_q[(s_q_head + s_q_n++) % PUSH_Q] = copy;
    }
    unlock();
    ESP_LOGI(TAG, "%s: %s", copy.title, copy.message);
    /* MQTT, if it is set up and connected */
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "event_type", event_type ? event_type : "notification");
    cJSON_AddStringToObject(o, "title", copy.title);
    cJSON_AddStringToObject(o, "message", copy.message);
    cJSON_AddNumberToObject(o, "time", (double)copy.t);
    if (device) cJSON_AddStringToObject(o, "device", device);
    char *j = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (j) mqtt_publish_notification(j);
    free(j);
    if (push && s_task) xTaskNotifyGive(s_task);
}

unsigned notify_seq(void)
{
    if (!s_lock) return 0;
    lock();
    unsigned s = s_list.seq;
    unlock();
    return s;
}

/* the url without its path: enough to recognise it, without showing an ntfy topic */
static void url_hint(const char *url, char *out, size_t len)
{
    const char *h = strstr(url, "://");
    h = h ? h + 3 : url;
    size_t n = strcspn(h, "/?");
    snprintf(out, len, "%.*s%s", (int)n, h, h[n] ? "/…" : "");
}

static cJSON *status_json(void)
{
    cJSON *o = hub_notify_json(&s_list);
    cJSON *p = cJSON_AddObjectToObject(o, "push");
    cJSON_AddStringToObject(p, "kind", s_cfg.kind);
    char hint[80] = "";
    if (s_cfg.url[0]) url_hint(s_cfg.url, hint, sizeof(hint));
    cJSON_AddStringToObject(p, "target", hint);
    if (s_last_error[0]) cJSON_AddStringToObject(p, "error", s_last_error);
    if (s_last_ok) cJSON_AddNumberToObject(p, "last_ok", (double)s_last_ok);
    return o;
}

static int reply(char **out, int code, cJSON *o)
{
    *out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return code;
}
static int msg(char **out, int code, const char *k, const char *v)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, k, v);
    return reply(out, code, o);
}

int notify_api(const char *method, const char *path, const char *body, char **out)
{
    bool get = !strcmp(method, "GET");
    const char *rest = path + strlen("/api/notify");
    if (*rest == '/') rest++;
    if (get && !*rest) {
        lock();
        cJSON *o = status_json();
        unlock();
        return reply(out, 200, o);
    }
    if (get) return msg(out, 405, "error", "use POST");
    cJSON *b = body ? cJSON_Parse(body) : NULL;
    int code = 200;
    const char *err = NULL;
    if (!*rest) {
        /* {"kind": "ntfy"|"webhook"|"", "url": "..."}: url left out or "" keeps the saved one */
        const cJSON *k = cJSON_GetObjectItemCaseSensitive(b, "kind"), *u = cJSON_GetObjectItemCaseSensitive(b, "url");
        const char *kind = cJSON_IsString(k) ? k->valuestring : NULL;
        lock();
        const char *url = cJSON_IsString(u) && *u->valuestring ? u->valuestring : s_cfg.url;
        if (!kind) err = "kind required";
        else if (*kind && (err = cfg_problem(kind, url))) {
        } else {
            snprintf(s_cfg.kind, sizeof(s_cfg.kind), "%s", kind);
            if (!*kind) s_cfg.url[0] = 0;
            else if (url != s_cfg.url) snprintf(s_cfg.url, sizeof(s_cfg.url), "%s", url);
            s_last_error[0] = 0;
            save_cfg();
        }
        unlock();
    } else if (!strcmp(rest, "test")) {
        notify_send("EspDomo", "Test notification: if you can read this on your phone, it works.");
    } else if (!strcmp(rest, "read")) {
        lock();
        hub_notify_mark_read(&s_list);
        save_list();
        unlock();
    } else if (!strcmp(rest, "clear")) {
        lock();
        hub_notify_clear(&s_list);
        save_list();
        unlock();
    } else {
        char *end;
        unsigned long id = strtoul(rest, &end, 10);
        if (end != rest && !strcmp(end, "/dismiss")) {
            lock();
            bool ok = hub_notify_dismiss(&s_list, (uint32_t)id);
            if (ok) save_list();
            unlock();
            if (!ok) code = 404, err = "no such notification";
        } else {
            code = 404, err = "unknown notify request";
        }
    }
    cJSON_Delete(b);
    if (err) return msg(out, code == 200 ? 400 : code, "error", err);
    lock();
    cJSON *o = status_json();
    unlock();
    return reply(out, 200, o);
}

cJSON *notify_backup_json(void)
{
    cJSON *o = cJSON_CreateObject();
    lock();
    cJSON_AddStringToObject(o, "kind", s_cfg.kind);
    cJSON_AddStringToObject(o, "url", s_cfg.url);
    unlock();
    return o;
}

bool notify_restore_json(const cJSON *o)
{
    const cJSON *k = cJSON_GetObjectItemCaseSensitive(o, "kind"), *u = cJSON_GetObjectItemCaseSensitive(o, "url");
    if (!cJSON_IsString(k) || !cJSON_IsString(u) || cfg_problem(k->valuestring, u->valuestring)) return false;
    bool locked = s_task != NULL; /* at start (notify_init) nothing else runs yet */
    if (locked) lock();
    snprintf(s_cfg.kind, sizeof(s_cfg.kind), "%s", k->valuestring);
    snprintf(s_cfg.url, sizeof(s_cfg.url), "%s", k->valuestring[0] ? u->valuestring : "");
    if (locked) {
        save_cfg();
        unlock();
    }
    return true;
}
