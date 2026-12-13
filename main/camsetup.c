/*
 * Setting up a camera over Wi-Fi with nothing but the camera and the hub (no router button,
 * no cable): the hub opens a hotspot with WPS push-button (wifi_device_ap_start), the camera
 * joins it when its WPS button is pressed, the hub logs in (a reset camera has no password)
 * and gives it the home network's name and password, closes the hotspot, then finds the
 * camera on the home network by its MAC and adds it (or puts it in place of an old entry).
 *
 * Cameras: Sercomm / VistaCam (/adm/get_group.cgi and /adm/set_group.cgi, group WIRELESS).
 * "hold" stops once the camera is on the hotspot, for looking at it with /raw first.
 */
#include "camsetup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "cam.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lan.h"
#include "wifi.h"

static const char *TAG = "camsetup";

#define JOIN_WAIT_MS   (5 * 60 * 1000) /* for the camera to join the hotspot */
#define FIND_WAIT_MS   (3 * 60 * 1000) /* for it to show up on the home network */
#define USER           "administrator"
#define DUMP_LEN       2048

typedef enum { ST_IDLE, ST_WAITING, ST_JOINED, ST_HOLD, ST_CONFIGURING, ST_MOVING, ST_DONE, ST_FAILED } state_t;
static const char *const STATE_WORD[] = {"idle", "waiting", "joined", "hold", "configuring", "moving", "done", "failed"};

static SemaphoreHandle_t s_lock;
static struct {
    state_t state;
    char step[120];   /* what is happening, in words */
    char error[120];
    char hotspot[40];
    char replace[16]; /* camera entry to put it in place of, "" = by MAC or new */
    char pass[64];    /* the camera's password, if it wasn't reset */
    bool hold, go, cancel;
    int join_secs; /* testing: a shorter wait for the camera */
    bool no_wps;   /* testing: the hotspot without WPS */
    char mac[18];
    char ip[16];      /* on the hotspot */
    char home_ip[16]; /* on the home network */
    char model[32];
    char id[16];
    char *dump;       /* the camera's WIRELESS settings as read (PSRAM) */
} s;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static void set_state(state_t st, const char *step)
{
    lock();
    s.state = st;
    snprintf(s.step, sizeof(s.step), "%s", step);
    unlock();
    ESP_LOGI(TAG, "%s", step);
}

static void fail(const char *why)
{
    lock();
    s.state = ST_FAILED;
    snprintf(s.error, sizeof(s.error), "%s", why);
    unlock();
    ESP_LOGW(TAG, "%s", why);
}

static bool cancelled(void)
{
    lock();
    bool c = s.cancel;
    unlock();
    return c;
}

/* the value of key= in get_group.cgi output (lines of key=value) */
static bool group_has(const char *text, const char *key, char *val, size_t len)
{
    size_t kl = strlen(key);
    for (const char *p = text; p && *p;) {
        while (*p == '\r' || *p == '\n' || *p == ' ') p++;
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            p += kl + 1;
            size_t n = strcspn(p, "\r\n");
            if (val) {
                if (n >= len) n = len - 1;
                memcpy(val, p, n);
                val[n] = 0;
            }
            return true;
        }
        p = strchr(p, '\n');
    }
    return false;
}

static const char *first_key(const char *text, const char *const *keys)
{
    for (; *keys; keys++)
        if (group_has(text, *keys, NULL, 0)) return *keys;
    return NULL;
}

static void url_enc(const char *in, char *out, size_t len)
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

static const char *cam_get(const char *path, char **text)
{
    char ip[16], pass[64];
    lock();
    snprintf(ip, sizeof(ip), "%s", s.ip);
    snprintf(pass, sizeof(pass), "%s", s.pass);
    unlock();
    size_t len;
    return cam_http_text(ip, USER, pass, path, text, &len);
}

/* gives the camera the home network; "" or what went wrong */
static const char *configure(void)
{
    char ssid[33], pass[65];
    if (wifi_home_credentials(ssid, sizeof(ssid), pass, sizeof(pass)) != ESP_OK) return "the hub has no home network set";
    char *text = NULL;
    const char *err = cam_get("/adm/get_group.cgi?group=WIRELESS", &text);
    if (*err) return err;
    lock();
    if (s.dump) snprintf(s.dump, DUMP_LEN, "%s", text);
    unlock();
    static const char *const SSID_KEYS[] = {"wlan_essid", "essid", "ssid", NULL};
    static const char *const PASS_KEYS[] = {"wpa_ascii", "wpa_psk", "wlan_psk", "psk", "wpa_key", "passphrase", NULL};
    const char *sk = first_key(text, SSID_KEYS), *pk = first_key(text, PASS_KEYS);
    free(text);
    if (!sk || (pass[0] && !pk)) return "the camera's Wi-Fi settings aren't ones EspDomo knows";
    char es[100], ep[200], path[400];
    url_enc(ssid, es, sizeof(es));
    url_enc(pass, ep, sizeof(ep));
    /* the camera joined the hotspot by WPS, so its security is already WPA2-PSK like the home's */
    if (pk) snprintf(path, sizeof(path), "/adm/set_group.cgi?group=WIRELESS&%s=%s&%s=%s", sk, es, pk, ep);
    else snprintf(path, sizeof(path), "/adm/set_group.cgi?group=WIRELESS&%s=%s", sk, es);
    err = cam_get(path, &text);
    if (*err) return err;
    free(text);
    /* read it back */
    err = cam_get("/adm/get_group.cgi?group=WIRELESS", &text);
    if (*err) return err;
    char now[40] = "";
    group_has(text, sk, now, sizeof(now));
    free(text);
    return strcmp(now, ssid) ? "the camera didn't keep the home network's name" : "";
}

/* looks for mac on the home network; its address into ip */
typedef struct {
    uint8_t mac[6];
    uint32_t found;
} find_t;
static void on_entry(const lan_entry_t *e, void *ctx)
{
    find_t *f = ctx;
    if (!memcmp(e->mac, f->mac, 6)) f->found = e->ip;
}
static bool find_home(const uint8_t mac[6], char *ip, size_t len)
{
    lan_info_t li;
    if (!lan_info(&li)) return false;
    find_t f = {.found = 0};
    memcpy(f.mac, mac, 6);
    lan_lock();
    lan_arp_sweep(li.netif, li.first, li.count, 1, on_entry, &f);
    lan_unlock();
    if (!f.found) return false;
    uint8_t b[4];
    lan_be_bytes(f.found, b);
    snprintf(ip, len, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return true;
}

static void setup_task(void *arg)
{
    int64_t until = esp_timer_get_time() / 1000 + (s.join_secs ? s.join_secs * 1000 : JOIN_WAIT_MS);
    uint8_t mac[6];
    uint32_t ip = 0;
    int last_wps = -1;
    lock();
    bool use_wps = !s.no_wps;
    unlock();
    vTaskDelay(pdMS_TO_TICKS(1500)); /* the reply to "start" gets out first: WPS stops the hub's traffic */
    if (use_wps && wifi_device_wps_on() != ESP_OK) {
        fail("The hub couldn't start WPS");
        goto out;
    }
    /* 1. the camera joins the hotspot */
    while (!cancelled()) {
        int wps = wifi_device_ap_state(mac, &ip);
        if (ip) break;
        if (wps != last_wps) {
            last_wps = wps;
            if (wps == WIFI_DEV_WPS_DONE || wps == WIFI_DEV_WPS_TIMEOUT) wifi_device_wps_off(); /* the hub back online */
            if (wps == WIFI_DEV_WPS_TIMEOUT) {
                fail("No camera answered within 2 minutes. Reset it, wait until it has started, then try again.");
                goto out;
            }
            if (wps == WIFI_DEV_WPS_DONE) set_state(ST_WAITING, "The camera got the hotspot's details; waiting for it to join");
            else if (wps == WIFI_DEV_WPS_OVERLAP) set_state(ST_WAITING, "Two devices pressed WPS at once: press only one camera's button");
            else if (wps == WIFI_DEV_WPS_FAILED) set_state(ST_WAITING, "WPS didn't work that time: press the camera's WPS button again");
        }
        if (esp_timer_get_time() / 1000 > until) break;
        static int n;
        if (++n % 20 == 0) {
            wifi_ap_record_t home;
            esp_err_t e = esp_wifi_sta_get_ap_info(&home);
            esp_netif_t *d = esp_netif_get_default_netif();
            ESP_LOGI(TAG, "hotspot open; home link %s (rssi %d, ch %d), default route %s", e == ESP_OK ? "up" : "down",
                     e == ESP_OK ? home.rssi : 0, e == ESP_OK ? home.primary : 0, d ? esp_netif_get_desc(d) : "none");
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (cancelled()) goto out;
    if (!ip) {
        fail("No camera joined. Check it was reset, then press its WPS button for about 3 seconds.");
        goto out;
    }
    lock();
    snprintf(s.mac, sizeof(s.mac), MACSTR, MAC2STR(mac));
    snprintf(s.ip, sizeof(s.ip), "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)(ip >> 16) & 255, (unsigned)(ip >> 8) & 255,
             (unsigned)ip & 255);
    unlock();
    set_state(ST_JOINED, "The camera joined the hotspot; logging in");

    /* 2. its web server: a minute to start */
    char *text = NULL;
    const char *err = "no answer from the camera";
    for (int i = 0; i < 20 && !cancelled(); i++) {
        vTaskDelay(pdMS_TO_TICKS(3000));
        err = cam_get("/util/query.cgi", &text);
        if (!*err || !strcmp(err, "wrong user name or password")) break;
    }
    if (cancelled()) goto out;
    if (*err) {
        fail(!strcmp(err, "wrong user name or password")
                 ? "The camera has a password: reset it (hold the reset button about 10 seconds) or enter its password"
                 : "The camera joined but its web page didn't answer");
        goto out;
    }
    lock();
    group_has(text, "model_number", s.model, sizeof(s.model));
    unlock();
    free(text);

    /* 3. the home network; with "hold", or when that fails, the camera stays on the hotspot
     * until "continue" (try again) or "cancel" */
    lock();
    bool hold = s.hold;
    unlock();
    for (;;) {
        if (hold) {
            int64_t give_up = esp_timer_get_time() / 1000 + 10 * 60 * 1000;
            for (;;) {
                lock();
                bool go = s.go, c = s.cancel;
                s.go = false;
                unlock();
                if (go || c) break;
                if (esp_timer_get_time() / 1000 > give_up) {
                    lock();
                    s.cancel = true;
                    unlock();
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(500));
            }
            if (cancelled()) goto out;
        }
        set_state(ST_CONFIGURING, "Giving the camera your Wi-Fi network");
        lock();
        s.error[0] = 0;
        unlock();
        err = configure();
        if (!*err) break;
        lock();
        snprintf(s.error, sizeof(s.error), "%s", err);
        unlock();
        set_state(ST_HOLD, "Couldn't set the camera's Wi-Fi: it stays on the hotspot (try again or stop)");
        hold = true;
    }

    /* 4. off the hotspot: it joins the home network */
    wifi_device_ap_stop();
    set_state(ST_MOVING, "The camera is moving to your Wi-Fi network");
    vTaskDelay(pdMS_TO_TICKS(20000));
    until = esp_timer_get_time() / 1000 + FIND_WAIT_MS;
    char home[16] = "";
    while (!cancelled() && esp_timer_get_time() / 1000 < until) {
        if (find_home(mac, home, sizeof(home))) break;
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
    if (cancelled()) goto out;
    if (!home[0]) {
        fail("The camera didn't show up on your Wi-Fi network. Unplug it for 10 seconds and look for it in Add device.");
        goto out;
    }
    char id[16] = "", replace[16], cmac[18], model[32];
    lock();
    snprintf(s.home_ip, sizeof(s.home_ip), "%s", home);
    snprintf(replace, sizeof(replace), "%s", s.replace);
    snprintf(cmac, sizeof(cmac), "%s", s.mac);
    snprintf(model, sizeof(model), "%s", s.model);
    unlock();
    err = cam_setup_place(replace, home, cmac, model, id, sizeof(id));
    if (err) {
        fail(err);
        goto out;
    }
    lock();
    snprintf(s.id, sizeof(s.id), "%s", id);
    unlock();
    set_state(ST_DONE, "The camera is on your Wi-Fi network and added");

out:
    wifi_device_ap_stop();
    lock();
    if (s.cancel && s.state != ST_DONE && s.state != ST_FAILED) {
        s.state = ST_IDLE;
        snprintf(s.step, sizeof(s.step), "Stopped");
    }
    unlock();
    vTaskDelete(NULL);
}

static bool busy(void)
{
    return s.state != ST_IDLE && s.state != ST_DONE && s.state != ST_FAILED;
}

static int reply(char **out, int code, cJSON *o)
{
    *out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return code;
}
static int reply_msg(char **out, int code, const char *k, const char *v)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, k, v);
    return reply(out, code, o);
}

static int start(const cJSON *body, char **out)
{
    lock();
    bool b = busy();
    unlock();
    if (b) return reply_msg(out, 409, "error", "a camera is being set up already");
    const cJSON *x;
    lock();
    char *dump = s.dump;
    memset(&s, 0, sizeof(s));
    s.dump = dump;
    if (s.dump) s.dump[0] = 0;
    if (cJSON_IsString(x = cJSON_GetObjectItemCaseSensitive(body, "replace"))) snprintf(s.replace, sizeof(s.replace), "%s", x->valuestring);
    if (cJSON_IsString(x = cJSON_GetObjectItemCaseSensitive(body, "pass"))) snprintf(s.pass, sizeof(s.pass), "%s", x->valuestring);
    s.hold = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(body, "hold"));
    s.no_wps = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(body, "no_wps"));
    if (cJSON_IsNumber(x = cJSON_GetObjectItemCaseSensitive(body, "join_secs")) && x->valueint >= 10) s.join_secs = x->valueint;
    s.state = ST_WAITING;
    snprintf(s.step, sizeof(s.step), "Hotspot open: press the camera's WPS button");
    unlock();
    char name[40] = "";
    esp_err_t err = wifi_device_ap_start(name, sizeof(name), false); /* WPS from the task, after this reply */
    if (err != ESP_OK) {
        fail(err == ESP_ERR_WIFI_NOT_CONNECT ? "The hub isn't on your Wi-Fi network" : "The hub couldn't open its hotspot");
        return reply_msg(out, 503, "error", s.error);
    }
    lock();
    snprintf(s.hotspot, sizeof(s.hotspot), "%s", name);
    unlock();
    /* internal stack: placing the camera saves the list to flash */
    if (xTaskCreate(setup_task, "camsetup", 5120, NULL, 3, NULL) != pdPASS) {
        wifi_device_ap_stop();
        fail("out of memory");
        return reply_msg(out, 503, "error", "out of memory");
    }
    return reply_msg(out, 200, "result", "ok");
}

static cJSON *status_json(void)
{
    cJSON *o = cJSON_CreateObject();
    lock();
    cJSON_AddStringToObject(o, "state", STATE_WORD[s.state]);
    cJSON_AddStringToObject(o, "step", s.step);
    if (s.error[0]) cJSON_AddStringToObject(o, "error", s.error);
    if (s.hotspot[0]) cJSON_AddStringToObject(o, "hotspot", s.hotspot);
    if (s.mac[0]) cJSON_AddStringToObject(o, "mac", s.mac);
    if (s.ip[0]) cJSON_AddStringToObject(o, "hotspot_ip", s.ip);
    if (s.home_ip[0]) cJSON_AddStringToObject(o, "ip", s.home_ip);
    if (s.model[0]) cJSON_AddStringToObject(o, "model", s.model);
    if (s.id[0]) cJSON_AddStringToObject(o, "id", s.id);
    if (s.dump && s.dump[0] && (s.state == ST_FAILED || s.hold)) cJSON_AddStringToObject(o, "wireless", s.dump);
    unlock();
    return o;
}

/* POST .../raw {"path"}: GET from the camera on the hotspot (for working out a new camera) */
static int raw(const cJSON *body, char **out)
{
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(body, "path");
    if (!cJSON_IsString(p) || p->valuestring[0] != '/') return reply_msg(out, 400, "error", "path must start with /");
    lock();
    bool on = s.ip[0] && (s.state == ST_JOINED || s.state == ST_HOLD || s.state == ST_CONFIGURING);
    unlock();
    if (!on) return reply_msg(out, 409, "error", "no camera on the hotspot");
    char *text = NULL;
    const char *err = cam_get(p->valuestring, &text);
    if (*err) return reply_msg(out, 502, "error", err);
    if (strlen(text) > 6000) text[6000] = 0;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "text", text);
    free(text);
    return reply(out, 200, o);
}

int camsetup_api(const char *method, const char *rest, const char *body_str, char **out)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        s.dump = heap_caps_calloc(1, DUMP_LEN, MALLOC_CAP_SPIRAM);
    }
    if (!strcmp(method, "GET")) return reply(out, 200, status_json());
    cJSON *body = body_str ? cJSON_Parse(body_str) : NULL;
    int code;
    if (!*rest) {
        code = start(body, out);
    } else if (!strcmp(rest, "/continue")) {
        lock();
        s.go = true;
        unlock();
        code = reply_msg(out, 200, "result", "ok");
    } else if (!strcmp(rest, "/cancel")) {
        lock();
        s.cancel = true;
        bool b = busy();
        unlock();
        if (!b) wifi_device_ap_stop();
        code = reply_msg(out, 200, "result", "ok");
    } else if (!strcmp(rest, "/raw")) {
        /* (the camera is on the hotspot: joined, held, or being set) */
        code = raw(body, out);
    } else {
        code = reply_msg(out, 404, "error", "unknown camera setup request");
    }
    cJSON_Delete(body);
    return code;
}
