#include "console.h"

#include "backup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_console.h"
#include "esp_http_client.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "selftest_mqtt.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt.h"
#include "storage.h"
#include "web.h"
#include "wifi.h"
#include "zw_defs.h"
#include "zw_driver.h"

static int run_api(const char *method, const char *path, const char *body, cJSON **json_out)
{
    char *out = NULL;
    int code = zw_driver_api(method, path, body, &out);
    if (json_out) {
        *json_out = out ? cJSON_Parse(out) : NULL;
    } else {
        cJSON *j = out ? cJSON_Parse(out) : NULL;
        char *pretty = j ? cJSON_Print(j) : NULL;
        printf("%s\n", pretty ? pretty : (out ? out : ""));
        free(pretty);
        cJSON_Delete(j);
    }
    free(out);
    if (code != 200) printf("(HTTP %d)\n", code);
    return code == 200 ? 0 : 1;
}

static int node_action(int argc, char **argv, const char *action)
{
    if (argc < 2) {
        printf("usage: %s <node>\n", argv[0]);
        return 1;
    }
    char path[64];
    snprintf(path, sizeof(path), "/api/nodes/%s/%s", argv[1], action);
    return run_api("POST", path, NULL, NULL);
}

static int set_value(const char *node, int cc, long value, int ep, int prop, int size)
{
    char path[48], body[128];
    snprintf(path, sizeof(path), "/api/nodes/%s/set", node);
    snprintf(body, sizeof(body), "{\"cc\":%d,\"value\":%ld,\"ep\":%d,\"prop\":%d,\"size\":%d}", cc, value, ep,
             prop, size);
    return run_api("POST", path, body, NULL);
}

/* ---- commands ---- */

static int cmd_status(int argc, char **argv) { return run_api("GET", "/api/status", NULL, NULL); }

static int cmd_nodes(int argc, char **argv)
{
    cJSON *j = NULL;
    if (run_api("GET", "/api/nodes", NULL, &j) || !cJSON_IsArray(j)) {
        cJSON_Delete(j);
        return 1;
    }
    printf("%-5s %-18s %-13s %-8s %-20s %s\n", "id", "name", "state", "status", "class", "values");
    cJSON *n;
    cJSON_ArrayForEach(n, j)
    {
        char vals[160] = "";
        size_t k = 0;
        cJSON *v;
        cJSON_ArrayForEach(v, cJSON_GetObjectItem(n, "values"))
        {
            int ep = cJSON_GetObjectItem(v, "ep")->valueint;
            char epbuf[8] = "";
            if (ep) snprintf(epbuf, sizeof(epbuf), "[%d]", ep);
            k += (size_t)snprintf(vals + k, sizeof(vals) - k, "%s%s%s=%s", k ? ", " : "",
                                  cJSON_GetObjectItem(v, "label")->valuestring, epbuf,
                                  cJSON_GetObjectItem(v, "display")->valuestring);
            if (k >= sizeof(vals) - 1) break;
        }
        const char *state = cJSON_GetObjectItem(n, "state")->valuestring;
        cJSON *stage = cJSON_GetObjectItem(n, "interview_stage");
        char st[32];
        snprintf(st, sizeof(st), "%s", state);
        if (stage) snprintf(st, sizeof(st), "iv:%s", stage->valuestring);
        printf("%-5d %-18.18s %-13.13s %-8s %-20.20s %s\n", cJSON_GetObjectItem(n, "id")->valueint,
               cJSON_GetObjectItem(n, "name")->valuestring, st, cJSON_GetObjectItem(n, "status")->valuestring,
               cJSON_GetObjectItem(n, "device_class")->valuestring, vals);
    }
    if (cJSON_GetArraySize(j) == 0) printf("(no nodes - use 'include' to add a device)\n");
    cJSON_Delete(j);
    return 0;
}

static int cmd_node(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: node <id>\n");
        return 1;
    }
    char path[32];
    snprintf(path, sizeof(path), "/api/nodes/%s", argv[1]);
    return run_api("GET", path, NULL, NULL);
}

static int cmd_include(int argc, char **argv)
{
    int r = run_api("POST", "/api/inclusion/start", NULL, NULL);
    if (!r) printf("Inclusion started for 60 s: put the device in inclusion mode (usually press its button).\n");
    return r;
}

static int cmd_exclude(int argc, char **argv)
{
    int r = run_api("POST", "/api/exclusion/start", NULL, NULL);
    if (!r) printf("Exclusion started for 60 s: press the device's button.\n");
    return r;
}

static int cmd_stop(int argc, char **argv) { return run_api("POST", "/api/inclusion/stop", NULL, NULL); }

static int cmd_on(int argc, char **argv)
{
    if (argc < 2) { printf("usage: on <node> [ep]\n"); return 1; }
    return set_value(argv[1], CC_SWITCH_BINARY, 1, argc > 2 ? atoi(argv[2]) : 0, 0, 0);
}

static int cmd_off(int argc, char **argv)
{
    if (argc < 2) { printf("usage: off <node> [ep]\n"); return 1; }
    return set_value(argv[1], CC_SWITCH_BINARY, 0, argc > 2 ? atoi(argv[2]) : 0, 0, 0);
}

static int cmd_dim(int argc, char **argv)
{
    if (argc < 3) { printf("usage: dim <node> <0-99|255> [ep]\n"); return 1; }
    return set_value(argv[1], CC_SWITCH_MULTILEVEL, atol(argv[2]), argc > 3 ? atoi(argv[3]) : 0, 0, 0);
}

static int cmd_set(int argc, char **argv)
{
    if (argc < 4) { printf("usage: set <node> <cc> <value> [ep] [prop] [size]\n"); return 1; }
    return set_value(argv[1], (int)strtol(argv[2], NULL, 0), strtol(argv[3], NULL, 0),
                     argc > 4 ? atoi(argv[4]) : 0, argc > 5 ? atoi(argv[5]) : 0, argc > 6 ? atoi(argv[6]) : 0);
}

static int cmd_config(int argc, char **argv)
{
    if (argc < 5) { printf("usage: config <node> <param> <value> <size 1|2|4>\n"); return 1; }
    return set_value(argv[1], CC_CONFIGURATION, strtol(argv[3], NULL, 0), 0, atoi(argv[2]), atoi(argv[4]));
}

static int cmd_ping(int argc, char **argv) { return node_action(argc, argv, "ping"); }
static int cmd_heal(int argc, char **argv)
{
    if (argc < 2) return run_api("POST", "/api/network/heal", NULL, NULL);
    return node_action(argc, argv, "heal");
}
static int cmd_refresh(int argc, char **argv) { return node_action(argc, argv, "refresh"); }
static int cmd_interview(int argc, char **argv) { return node_action(argc, argv, "interview"); }
static int cmd_remove_failed(int argc, char **argv) { return node_action(argc, argv, "remove-failed"); }

static int cmd_name(int argc, char **argv)
{
    if (argc < 3) { printf("usage: name <node> <name> [location]\n"); return 1; }
    cJSON *b = cJSON_CreateObject();
    cJSON_AddStringToObject(b, "name", argv[2]);
    if (argc > 3) cJSON_AddStringToObject(b, "location", argv[3]);
    char *body = cJSON_PrintUnformatted(b);
    cJSON_Delete(b);
    char path[48];
    snprintf(path, sizeof(path), "/api/nodes/%s/name", argv[1]);
    int r = run_api("POST", path, body, NULL);
    free(body);
    return r;
}

static int cmd_raw(int argc, char **argv)
{
    if (argc < 3) { printf("usage: raw <node> <hex e.g. 2502> [ep]\n"); return 1; }
    char path[48], body[160];
    snprintf(path, sizeof(path), "/api/nodes/%s/raw", argv[1]);
    snprintf(body, sizeof(body), "{\"data\":\"%s\",\"ep\":%d}", argv[2], argc > 3 ? atoi(argv[3]) : 0);
    return run_api("POST", path, body, NULL);
}

static int cmd_events(int argc, char **argv)
{
    char path[48];
    snprintf(path, sizeof(path), "/api/events?since=%s", argc > 1 ? argv[1] : "0");
    cJSON *j = NULL;
    if (run_api("GET", path, NULL, &j)) {
        cJSON_Delete(j);
        return 1;
    }
    cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(j, "events"))
    {
        cJSON *node = cJSON_GetObjectItem(e, "node");
        char nb[8] = "";
        if (node) snprintf(nb, sizeof(nb), "%d", node->valueint);
        printf("%5d %7ds %-12s %4s %s\n", cJSON_GetObjectItem(e, "seq")->valueint,
               cJSON_GetObjectItem(e, "t")->valueint, cJSON_GetObjectItem(e, "type")->valuestring, nb,
               cJSON_GetObjectItem(e, "text")->valuestring);
    }
    cJSON_Delete(j);
    return 0;
}

static int cmd_api(int argc, char **argv)
{
    if (argc < 3) { printf("usage: api <GET|POST> <path> [json]\n"); return 1; }
    return run_api(argv[1], argv[2], argc > 3 ? argv[3] : NULL, NULL);
}

static int cmd_trace(int argc, char **argv)
{
    bool on = argc > 1 && !strcmp(argv[1], "on");
    zw_driver_set_trace(on);
    printf("serial frame trace %s\n", on ? "on" : "off");
    return 0;
}

static void restart_soon(void)
{
    printf("rebooting...\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(500));
    ota_confirm_if_pending(); /* a reboot the user asked for must not roll back a fresh update */
    esp_restart();
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2) {
        char line[160];
        wifi_status_line(line, sizeof(line));
        printf("%s\nusage: wifi <ssid> [password]   (saves and reboots)\n", line);
        return 0;
    }
    esp_err_t err = wifi_set_credentials(argv[1], argc > 2 ? argv[2] : "");
    if (err != ESP_OK) {
        printf("error: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("saved WiFi \"%s\"\n", argv[1]);
    restart_soon();
    return 0;
}

static int cmd_wifi_forget(int argc, char **argv)
{
    wifi_forget();
    printf("WiFi credentials erased\n");
    restart_soon();
    return 0;
}

static int cmd_webpass(int argc, char **argv)
{
    esp_err_t err = web_set_password(argc > 1 ? argv[1] : NULL);
    printf(err == ESP_OK ? (argc > 1 ? "web password set (user: admin)\n" : "web password removed\n") : "error\n");
    return err != ESP_OK;
}

static int cmd_region(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: region <n>   0=EU 1=US 2=ANZ 3=HK 5=IN 6=IL 7=RU 8=CN 9=US-LR 11=EU-LR 32=JP 33=KR\n");
        return 1;
    }
    char body[32];
    snprintf(body, sizeof(body), "{\"region\":%ld}", strtol(argv[1], NULL, 0));
    return run_api("POST", "/api/controller/region", body, NULL);
}

static int cmd_softreset(int argc, char **argv) { return run_api("POST", "/api/controller/soft-reset", NULL, NULL); }

typedef struct {
    uint8_t state;
    uint32_t size, read;
    uint32_t sum;
    uint8_t head[16];
    char error[48];
} nvm_info_t;

static void nvm_info_fn(zw_ctrl_t *c, void *arg)
{
    nvm_info_t *o = arg;
    o->state = c->nvm.state;
    o->size = c->nvm.size;
    o->read = c->nvm.offset;
    snprintf(o->error, sizeof(o->error), "%s", c->nvm.error);
    if (c->nvm.state == ZW_NVM_DONE && c->nvm.buf) {
        for (uint32_t i = 0; i < c->nvm.size; i++) o->sum = o->sum * 31 + c->nvm.buf[i];
        memcpy(o->head, c->nvm.buf, c->nvm.size < 16 ? c->nvm.size : 16);
    }
}

static int cmd_backup(int argc, char **argv)
{
    int rc = run_api("POST", "/api/controller/nvm-backup", NULL, NULL);
    if (rc) return rc;
    nvm_info_t o;
    for (int i = 0; i < 300; i++) {
        memset(&o, 0, sizeof(o));
        if (zw_driver_call(nvm_info_fn, &o, 1000) != ESP_OK) return 1;
        if (o.state != ZW_NVM_RUNNING) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (o.state != ZW_NVM_DONE) {
        printf("backup %s: %s\n", zw_nvm_state_str((zw_nvm_state_t)o.state), o.error);
        return 1;
    }
    printf("backup done: %lu bytes, hash %08lx, starts", (unsigned long)o.size, (unsigned long)o.sum);
    for (int i = 0; i < 16; i++) printf(" %02x", o.head[i]);
    printf("\nDownload: http://<ip>/api/controller/nvm-backup.bin\n");
    return 0;
}

static int cmd_backups(int argc, char **argv)
{
    cJSON *o = backup_list_json();
    if (!o) return 1;
    if (!cJSON_IsTrue(cJSON_GetObjectItem(o, "available"))) {
        printf("backup storage not mounted (yet)\n");
    } else {
        cJSON *b;
        int n = 0;
        cJSON_ArrayForEach(b, cJSON_GetObjectItem(o, "backups")) {
            const char *name = cJSON_GetObjectItem(b, "name")->valuestring;
            size_t len = 0;
            uint8_t *buf = backup_read(name, &len);
            uint32_t sum = 0;
            for (size_t i = 0; buf && i < len; i++) sum = sum * 31 + buf[i];
            free(buf);
            printf("%-28s %6u bytes  hash %08lx  home %s\n", name, (unsigned)len, (unsigned long)sum,
                   cJSON_GetObjectItem(b, "home_id")->valuestring);
            n++;
        }
        printf("%d saved backup(s), %d of %d KB used\n", n, cJSON_GetObjectItem(o, "used_kb")->valueint,
               cJSON_GetObjectItem(o, "total_kb")->valueint);
    }
    cJSON_Delete(o);
    return 0;
}

static int cmd_mqtt(int argc, char **argv)
{
    if (argc < 2) {
        cJSON *o = cJSON_CreateObject();
        mqtt_status_json(o);
        char *s = cJSON_Print(o);
        printf("%s\n", s);
        free(s);
        cJSON_Delete(o);
        return 0;
    }
    bool off = !strcmp(argv[1], "off");
    const char *uri = off ? "" : argv[1], *user = argc > 2 ? argv[2] : "", *pass = argc > 3 ? argv[3] : "";
    const char *prefix = argc > 4 ? argv[4] : "zwave";
    const char *why = mqtt_config_problem(uri, user, pass, prefix);
    if (why) {
        printf("invalid settings: %s\n", why);
        return 1;
    }
    esp_err_t err = mqtt_configure(uri, user, pass, prefix, true);
    if (err != ESP_OK) {
        printf("%s\n", err == ESP_ERR_INVALID_STATE ? "MQTT not available (no network at boot)" : esp_err_to_name(err));
        return 1;
    }
    printf(off ? "MQTT disabled\n" : "MQTT settings saved, connecting\n");
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    restart_soon();
    return 0;
}

static int cmd_forget_nodes(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "yes")) {
        printf("Erases the host-side node registry (names, interview data). The stick's network is\n"
               "untouched; nodes are re-interviewed on next start. Run: forget-nodes yes\n");
        return 1;
    }
    storage_clear_nodes();
    restart_soon();
    return 0;
}

static int cmd_heap(int argc, char **argv)
{
    printf("internal free %u (min %u), psram free %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return 0;
}

static int cmd_cpu(int argc, char **argv)
{
    /* Two snapshots of FreeRTOS run-time counters, N seconds apart. */
    int secs = argc > 1 ? atoi(argv[1]) : 5;
    if (secs < 1 || secs > 60) secs = 5;
    UBaseType_t n = uxTaskGetNumberOfTasks() + 8;
    TaskStatus_t *a = calloc(n, sizeof(*a)), *b = calloc(n, sizeof(*b));
    if (!a || !b) { free(a); free(b); printf("out of memory\n"); return 1; }
    configRUN_TIME_COUNTER_TYPE ta = 0, tb = 0;
    UBaseType_t na = uxTaskGetSystemState(a, n, &ta);
    vTaskDelay(pdMS_TO_TICKS(secs * 1000));
    UBaseType_t nb = uxTaskGetSystemState(b, n, &tb);
    uint64_t span = (uint64_t)(tb - ta) * portNUM_PROCESSORS; /* both cores */
    if (!span) span = 1;
    uint64_t idle = 0;
    printf("%-16s %6s %8s %6s\n", "task", "cpu%", "stack", "core");
    for (UBaseType_t i = 0; i < nb; i++) {
        configRUN_TIME_COUNTER_TYPE prev = 0;
        for (UBaseType_t j = 0; j < na; j++)
            if (a[j].xHandle == b[i].xHandle) { prev = a[j].ulRunTimeCounter; break; }
        uint64_t d = b[i].ulRunTimeCounter - prev;
        if (!strncmp(b[i].pcTaskName, "IDLE", 4)) idle += d;
        BaseType_t core = xTaskGetCoreID(b[i].xHandle);
        printf("%-16s %5.1f%% %8u %6s\n", b[i].pcTaskName, 100.0 * d / span,
               (unsigned)b[i].usStackHighWaterMark, core == tskNO_AFFINITY ? "any" : (core ? "1" : "0"));
    }
    printf("busy %.1f%% of both cores over %d s (stack = bytes never used)\n", 100.0 - 100.0 * idle / span, secs);
    free(a); free(b);
    return 0;
}

static int cmd_log(int argc, char **argv)
{
    if (argc < 2) { printf("usage: log <none|error|warn|info|debug> [tag]\n"); return 1; }
    static const char *lv[] = {"none", "error", "warn", "info", "debug", "verbose"};
    for (int i = 0; i < 6; i++) {
        if (!strcmp(argv[1], lv[i])) {
            esp_log_level_set(argc > 2 ? argv[2] : "*", (esp_log_level_t)i);
            return 0;
        }
    }
    printf("unknown level\n");
    return 1;
}

/* ---- selftest: the web server, through lwIP loopback (no WiFi client needed) ---- */

typedef struct {
    size_t len;
    char head[48];
} http_body_t;

static esp_err_t http_ev(esp_http_client_event_t *e)
{
    http_body_t *b = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b) {
        size_t room = sizeof(b->head) - 1 - (b->len < sizeof(b->head) - 1 ? b->len : sizeof(b->head) - 1);
        if (room) memcpy(b->head + (sizeof(b->head) - 1 - room), e->data, (size_t)e->data_len < room ? (size_t)e->data_len : room);
        b->len += (size_t)e->data_len;
    }
    return ESP_OK;
}

static const char *s_selftest_pass; /* web password for selftest, NULL = none */

static bool http_check(const char *method, const char *path, const char *ctype, const char *body, size_t blen,
                       int want_status, const char *want_text, size_t min_len)
{
    char url[96];
    snprintf(url, sizeof(url), "http://127.0.0.1%s", path);
    http_body_t b = {0};
    esp_http_client_config_t cfg = {.url = url, .event_handler = http_ev, .user_data = &b, .timeout_ms = 15000,
                                    .method = strcmp(method, "POST") ? HTTP_METHOD_GET : HTTP_METHOD_POST};
    if (s_selftest_pass) {
        cfg.username = "admin";
        cfg.password = s_selftest_pass;
        cfg.auth_type = HTTP_AUTH_TYPE_BASIC;
    }
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    if (!h) return false;
    if (ctype) esp_http_client_set_header(h, "Content-Type", ctype);
    if (body) esp_http_client_set_post_field(h, body, (int)blen);
    esp_err_t err = esp_http_client_perform(h);
    int st = err == ESP_OK ? esp_http_client_get_status_code(h) : -1;
    esp_http_client_cleanup(h);
    bool ok = st == want_status && b.len >= min_len && (!want_text || strstr(b.head, want_text));
    printf("%s %-4s %-34s -> %d, %u bytes%s%s\n", ok ? "ok  " : "FAIL", method, path, st, (unsigned)b.len,
           ok ? "" : "  got: ", ok ? "" : b.head);
    return ok;
}

static int cmd_selftest(int argc, char **argv)
{
    int fail = 0;
    s_selftest_pass = argc > 1 ? argv[1] : NULL;
    static const char junk[16] = "not an nvm file";
    fail += !http_check("GET", "/", NULL, NULL, 0, 200, NULL, 10000);
    fail += !http_check("GET", "/api/status", NULL, NULL, 0, 200, "{", 200);
    fail += !http_check("GET", "/api/nodes", NULL, NULL, 0, 200, "[", 2);
    fail += !http_check("GET", "/api/rules", NULL, NULL, 0, 200, "[", 2);
    fail += !http_check("GET", "/api/nodes/999", NULL, NULL, 0, 404, NULL, 1);
    fail += !http_check("POST", "/api/rules", "application/json", "{\"bad\":1}", 9, 400, NULL, 1);
    fail += !http_check("POST", "/api/controller/nvm-restore", "application/octet-stream", junk, sizeof(junk), 400,
                        "size", 1); /* refused before anything reaches the stick */
    nvm_info_t ni = {0};
    zw_driver_call(nvm_info_fn, &ni, 1000);
    bool held = ni.state == ZW_NVM_DONE && ni.size;
    fail += !http_check("GET", "/api/controller/nvm-backup.bin", NULL, NULL, 0, held ? 200 : 404, NULL, held ? 64 : 1);
    fail += !http_check("GET", "/api/backups", NULL, NULL, 0, 200, "\"available\":true", 1);
    fail += !http_check("GET", "/api/backups/nvm-zz.bin", NULL, NULL, 0, 404, NULL, 1);
    fail += !http_check("GET", "/api/backups/..%2findex.html", NULL, NULL, 0, 404, NULL, 1);
    fail += !http_check("POST", "/api/backups/nvm-00000000-1.bin/restore", "application/json", NULL, 0, 404, NULL, 1);
    /* CSRF guard: what another web page could send (text/plain, a form, no type) is refused */
    fail += !http_check("POST", "/api/inclusion/stop", "text/plain", "{}", 2, 415, "Content-Type", 1);
    fail += !http_check("POST", "/api/inclusion/stop", NULL, NULL, 0, 415, "Content-Type", 1);
    fail += !http_check("POST", "/api/system/ota", "application/x-www-form-urlencoded", "a=b", 3, 415, NULL, 1);
    fail += !http_check("POST", "/api/backups/nvm-00000000-1.bin/delete", "text/plain", NULL, 0, 415, NULL, 1);
    cJSON *bl = backup_list_json();
    cJSON *first = cJSON_GetArrayItem(cJSON_GetObjectItem(bl, "backups"), 0);
    if (first) {
        char path[80];
        snprintf(path, sizeof(path), "/api/backups/%s", cJSON_GetObjectItem(first, "name")->valuestring);
        fail += !http_check("GET", path, NULL, NULL, 0, 200, NULL, 1);
    }
    cJSON_Delete(bl);
    printf("%s (%d failed)\n", fail ? "SELFTEST FAILED" : "selftest passed", fail);
    return fail ? 1 : 0;
}

static int cmd_selftest_mqtt(int argc, char **argv) { return selftest_mqtt(); }

/* OTA end to end: stream the running app image to our own /api/system/ota (loopback). The
 * server validates it, switches the boot slot and reboots into the same firmware. */
static int cmd_selftest_ota(int argc, char **argv)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_image_metadata_t meta;
    const esp_partition_pos_t pos = {.offset = run->address, .size = run->size};
    if (esp_image_get_metadata(&pos, &meta) != ESP_OK) {
        printf("FAIL can't read the running image\n");
        return 1;
    }
    printf("sending %s image (%lu bytes) to /api/system/ota...\n", run->label, (unsigned long)meta.image_len);
    esp_http_client_config_t cfg = {.url = "http://127.0.0.1/api/system/ota", .method = HTTP_METHOD_POST,
                                    .timeout_ms = 60000};
    if (argc > 1) {
        cfg.username = "admin";
        cfg.password = argv[1];
        cfg.auth_type = HTTP_AUTH_TYPE_BASIC;
    }
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    char *buf = malloc(4096);
    if (h) esp_http_client_set_header(h, "Content-Type", "application/octet-stream");
    esp_err_t err = h && buf ? esp_http_client_open(h, (int)meta.image_len) : ESP_ERR_NO_MEM;
    for (uint32_t off = 0; err == ESP_OK && off < meta.image_len;) {
        uint32_t n = meta.image_len - off < 4096 ? meta.image_len - off : 4096;
        err = esp_partition_read(run, off, buf, n);
        if (err == ESP_OK && esp_http_client_write(h, buf, (int)n) != (int)n) err = ESP_FAIL;
        off += n;
    }
    int st = -1;
    char resp[96] = {0};
    if (err == ESP_OK && esp_http_client_fetch_headers(h) >= 0) {
        st = esp_http_client_get_status_code(h);
        esp_http_client_read(h, resp, sizeof(resp) - 1);
    }
    free(buf);
    if (h) esp_http_client_cleanup(h);
    bool ok = st == 200 && strstr(resp, "rebooting");
    printf("%s OTA upload -> %d %s%s\n", ok ? "ok  " : "FAIL", st, resp, ok ? " (rebooting into the other slot)" : "");
    return ok ? 0 : 1;
}

esp_err_t console_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "zwave>";
    rc.max_cmdline_length = 256;
    rc.task_stack_size = 6144; /* internal RAM (it saves settings): commands use under 2 KB */
    esp_console_dev_uart_config_t uc = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&uc, &rc, &repl));
    esp_console_register_help_command();

    const esp_console_cmd_t cmds[] = {
        {.command = "status", .help = "Controller, WiFi and system status", .func = cmd_status},
        {.command = "nodes", .help = "List nodes and their values", .func = cmd_nodes},
        {.command = "node", .help = "node <id>: details", .func = cmd_node},
        {.command = "include", .help = "Start inclusion (add a device)", .func = cmd_include},
        {.command = "exclude", .help = "Start exclusion (remove/reset a device)", .func = cmd_exclude},
        {.command = "stop", .help = "Stop inclusion/exclusion", .func = cmd_stop},
        {.command = "on", .help = "on <node> [ep]: binary switch on", .func = cmd_on},
        {.command = "off", .help = "off <node> [ep]: binary switch off", .func = cmd_off},
        {.command = "dim", .help = "dim <node> <0-99|255> [ep]: multilevel switch", .func = cmd_dim},
        {.command = "set", .help = "set <node> <cc> <value> [ep] [prop] [size]", .func = cmd_set},
        {.command = "config", .help = "config <node> <param> <value> <size>", .func = cmd_config},
        {.command = "ping", .help = "ping <node>", .func = cmd_ping},
        {.command = "heal", .help = "heal [node]: rediscover neighbors of one node, or all", .func = cmd_heal},
        {.command = "refresh", .help = "refresh <node>: re-read values", .func = cmd_refresh},
        {.command = "interview", .help = "interview <node>: re-interview", .func = cmd_interview},
        {.command = "remove-failed", .help = "remove-failed <node>: remove a dead node", .func = cmd_remove_failed},
        {.command = "name", .help = "name <node> <name> [location]", .func = cmd_name},
        {.command = "raw", .help = "raw <node> <hex> [ep]: send a raw command", .func = cmd_raw},
        {.command = "events", .help = "events [since]: event log", .func = cmd_events},
        {.command = "api", .help = "api <GET|POST> <path> [json]: call the REST API", .func = cmd_api},
        {.command = "trace", .help = "trace on|off: log Serial API frames", .func = cmd_trace},
        {.command = "wifi", .help = "wifi [<ssid> [password]]: show / set WiFi (reboots)", .func = cmd_wifi},
        {.command = "wifi-forget", .help = "Erase WiFi credentials (reboots)", .func = cmd_wifi_forget},
        {.command = "webpass", .help = "webpass [password]: set/clear web UI password (user admin)", .func = cmd_webpass},
        {.command = "region", .help = "region <n>: set RF region (soft-resets stick)", .func = cmd_region},
        {.command = "mqtt", .help = "mqtt [<mqtt://host:1883> [user] [password] [prefix] | off]: show / set broker",
         .func = cmd_mqtt},
        {.command = "backup", .help = "Back up the stick's NVM (also saved on the ESP32 flash)", .func = cmd_backup},
        {.command = "backups", .help = "List controller backups saved on the ESP32 flash", .func = cmd_backups},
        {.command = "softreset", .help = "Soft-reset the Z-Wave stick", .func = cmd_softreset},
        {.command = "forget-nodes", .help = "Erase host node registry", .func = cmd_forget_nodes},
        {.command = "heap", .help = "Memory usage", .func = cmd_heap},
        {.command = "cpu", .help = "cpu [seconds]: processor use and free stack per task", .func = cmd_cpu},
        {.command = "selftest-ota", .help = "selftest-ota [web password]: reinstall this firmware via the OTA endpoint",
         .func = cmd_selftest_ota},
        {.command = "selftest-mqtt", .help = "Run the MQTT client against a loopback test broker",
         .func = cmd_selftest_mqtt},
        {.command = "selftest", .help = "selftest [web password]: exercise the web server over loopback", .func = cmd_selftest},
        {.command = "log", .help = "log <level> [tag]: set log level", .func = cmd_log},
        {.command = "reboot", .help = "Restart the ESP32", .func = cmd_reboot},
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
    return esp_console_start_repl(repl);
}
