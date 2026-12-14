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
    char pin[9];      /* the camera's WPS PIN (its label): PIN mode instead of push-button */
    char join_ssid[33]; /* instead of WPS: an open hotspot with the name a reset camera looks for */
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

/* ---- listening: who asks for WPS on our channel (finding out why a camera won't pair) ---- */

typedef struct {
    uint8_t mac[6];
    int probes, wps_probes, to_us; /* probe requests; with a WPS element; auth/assoc to the hotspot */
    int pw_id;                     /* WPS device password id: 0 PIN, 4 push-button, -1 not seen */
    int req_type, version;         /* WPS request type, version (-1 not seen) */
    int methods;                   /* config methods */
    int rssi;
    char ssid[33];                 /* last network asked for by name */
} heard_t;
#define HEARD_MAX 12
static heard_t s_heard[HEARD_MAX];
static volatile int s_nheard;
static uint8_t s_ap_mac[6];
static portMUX_TYPE s_heard_mux = portMUX_INITIALIZER_UNLOCKED;

static heard_t *heard_of(const uint8_t *mac)
{
    for (int i = 0; i < s_nheard; i++)
        if (!memcmp(s_heard[i].mac, mac, 6)) return &s_heard[i];
    if (s_nheard >= HEARD_MAX) return NULL;
    heard_t *h = &s_heard[s_nheard];
    memset(h, 0, sizeof(*h));
    memcpy(h->mac, mac, 6);
    h->pw_id = h->req_type = h->version = h->methods = -1;
    s_nheard++;
    return h;
}

static void parse_wps(heard_t *h, const uint8_t *p, int n)
{
    while (n >= 4) {
        int t = p[0] << 8 | p[1], l = p[2] << 8 | p[3];
        if (l > n - 4) break;
        int v = l == 1 ? p[4] : l == 2 ? (p[4] << 8 | p[5]) : -1;
        if (t == 0x1012) h->pw_id = v;
        else if (t == 0x103A) h->req_type = v;
        else if (t == 0x104A) h->version = v;
        else if (t == 0x1008) h->methods = v;
        p += 4 + l;
        n -= 4 + l;
    }
}

static void IRAM_ATTR on_frame(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t *pk = buf;
    const uint8_t *f = pk->payload;
    int len = (int)pk->rx_ctrl.sig_len - 4; /* without the FCS */
    if (len < 24) return;
    uint8_t st = f[0] & 0xF0;
    bool probe = st == 0x40, to_us = (st == 0xB0 || st == 0x00) && !memcmp(f + 4, s_ap_mac, 6);
    if (!probe && !to_us) return;
    taskENTER_CRITICAL_ISR(&s_heard_mux);
    heard_t *h = heard_of(f + 10);
    if (h) {
        h->rssi = pk->rx_ctrl.rssi;
        if (to_us) h->to_us++;
        if (probe) {
            h->probes++;
            for (int i = 24; i + 2 <= len;) {
                int id = f[i], l = f[i + 1];
                if (i + 2 + l > len) break;
                if (id == 0 && l > 0 && l <= 32) {
                    memcpy(h->ssid, f + i + 2, l);
                    h->ssid[l] = 0;
                }
                if (id == 221 && l >= 4 && f[i + 2] == 0x00 && f[i + 3] == 0x50 && f[i + 4] == 0xF2 && f[i + 5] == 0x04) {
                    h->wps_probes++;
                    parse_wps(h, f + i + 6, l - 4);
                }
                i += 2 + l;
            }
        }
    }
    taskEXIT_CRITICAL_ISR(&s_heard_mux);
}

static void listen_task(void *arg)
{
    int secs = (int)(intptr_t)arg;
    vTaskDelay(pdMS_TO_TICKS(secs * 1000));
    esp_wifi_set_promiscuous(false);
    wifi_device_ap_stop();
    ESP_LOGI("camsetup", "stopped listening");
    vTaskDelete(NULL);
}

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
    /* Sercomm: wlan_type 1 infrastructure; wlan_security 0 none, 2 WPA/WPA2-PSK (either);
     * wlan_channel 0 any; wpa_ascii the passphrase (8-63 characters) */
    bool sercomm = group_has(text, "wlan_essid", NULL, 0) && group_has(text, "wlan_security", NULL, 0) &&
                   group_has(text, "wpa_ascii", NULL, 0);
    free(text);
    if (!sercomm) return "the camera's Wi-Fi settings aren't ones EspDomo knows";
    size_t pl = strlen(pass);
    if (pl && (pl < 8 || pl > 63)) return "the camera needs a Wi-Fi password of 8 to 63 characters";
    const char *sk = "wlan_essid";
    char es[100], ep[200], path[400];
    url_enc(ssid, es, sizeof(es));
    url_enc(pass, ep, sizeof(ep));
    snprintf(path, sizeof(path), "/adm/set_group.cgi?group=WIRELESS&wlan_type=1&wlan_channel=0&wlan_essid=%s&wlan_security=%d&wpa_ascii=%s",
             es, pl ? 2 : 0, ep);
    /* The camera may switch networks at once and not answer this or anything after it: whether
     * it worked is found out by looking for it on the home network. A clear refusal while it
     * still answers is a failure. */
    err = cam_get(path, &text);
    if (!*err) free(text);
    if (!strcmp(err, "wrong user name or password")) return err;
    char *back = NULL;
    if (!*cam_get("/adm/get_group.cgi?group=WIRELESS", &back)) {
        char now[40] = "";
        group_has(back, sk, now, sizeof(now));
        free(back);
        if (strcmp(now, ssid)) return *err ? err : "the camera didn't keep the home network's name";
        /* still here with the new settings: they take effect when it starts again */
        if (!*cam_get("/adm/reboot.cgi", &text)) free(text);
    }
    return "";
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
    char pin[9];
    snprintf(pin, sizeof(pin), "%s", s.pin);
    unlock();
    vTaskDelay(pdMS_TO_TICKS(1500)); /* the reply to "start" gets out first: WPS stops the hub's traffic */
    if (use_wps && wifi_device_wps_on(pin) != ESP_OK) {
        fail("The hub couldn't start WPS");
        goto out;
    }
    /* 1. the camera joins the hotspot */
    while (!cancelled()) {
        int wps = wifi_device_ap_state(mac, &ip);
        if (ip) break;
        if (wps != last_wps) {
            last_wps = wps;
            if (wps != WIFI_DEV_WPS_WAITING) wifi_device_wps_off(); /* the hub back online */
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
            lock();
            if (s.state != ST_HOLD) {
                s.state = ST_HOLD;
                if (!s.error[0]) snprintf(s.step, sizeof(s.step), "The camera is on the hotspot: waiting to go on");
            }
            unlock();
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

bool camsetup_busy(void)
{
    return busy();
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
    if (cJSON_IsString(x = cJSON_GetObjectItemCaseSensitive(body, "pin"))) {
        const char *p = x->valuestring;
        size_t n = strlen(p);
        bool digits = n == 8;
        for (size_t i = 0; digits && i < n; i++) digits = p[i] >= '0' && p[i] <= '9';
        if (n && !digits) {
            unlock();
            return reply_msg(out, 400, "error", "the WPS PIN is the 8 digits on the camera's label");
        }
        snprintf(s.pin, sizeof(s.pin), "%s", p);
    }
    s.hold = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(body, "hold"));
    s.no_wps = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(body, "no_wps"));
    if (cJSON_IsString(x = cJSON_GetObjectItemCaseSensitive(body, "open_ssid")) && strlen(x->valuestring) <= 32) {
        snprintf(s.join_ssid, sizeof(s.join_ssid), "%s", x->valuestring);
        s.no_wps = true;
    }
    if (cJSON_IsNumber(x = cJSON_GetObjectItemCaseSensitive(body, "join_secs")) && x->valueint >= 10) s.join_secs = x->valueint;
    s.state = ST_WAITING;
    snprintf(s.step, sizeof(s.step), "%s", s.join_ssid[0] ? "Open hotspot the reset camera looks for: it joins by itself within a couple of minutes"
                                          : s.pin[0] ? "Hotspot open with the camera's PIN: it joins by itself within a couple of minutes"
                                                    : "Hotspot open: press the camera's WPS button");
    unlock();
    char name[40] = "";
    esp_err_t err = wifi_device_ap_start(name, sizeof(name), false, s.join_ssid); /* WPS from the task, after this reply */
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
    if (s_nheard) {
        cJSON *a = cJSON_AddArrayToObject(o, "heard");
        heard_t copy[HEARD_MAX];
        taskENTER_CRITICAL(&s_heard_mux);
        int n = s_nheard;
        memcpy(copy, s_heard, sizeof(heard_t) * n);
        taskEXIT_CRITICAL(&s_heard_mux);
        for (int i = 0; i < n; i++) {
            heard_t *h = &copy[i];
            if (!h->wps_probes && !h->to_us) continue; /* every phone probes: only the interesting ones */
            cJSON *e = cJSON_CreateObject();
            char m[18];
            snprintf(m, sizeof(m), MACSTR, MAC2STR(h->mac));
            cJSON_AddStringToObject(e, "mac", m);
            cJSON_AddNumberToObject(e, "probes", h->probes);
            cJSON_AddNumberToObject(e, "wps_probes", h->wps_probes);
            cJSON_AddNumberToObject(e, "to_hotspot", h->to_us);
            cJSON_AddNumberToObject(e, "password_id", h->pw_id);
            cJSON_AddNumberToObject(e, "request_type", h->req_type);
            cJSON_AddNumberToObject(e, "version", h->version);
            cJSON_AddNumberToObject(e, "methods", h->methods);
            cJSON_AddNumberToObject(e, "rssi", h->rssi);
            cJSON_AddStringToObject(e, "ssid", h->ssid);
            cJSON_AddItemToArray(a, e);
        }
    }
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
    } else if (!strcmp(rest, "/listen")) {
        /* the hotspot without WPS, recording who asks for WPS or tries to join (the hub stays online) */
        const cJSON *x = body ? cJSON_GetObjectItemCaseSensitive(body, "secs") : NULL;
        int secs = cJSON_IsNumber(x) && x->valueint >= 10 && x->valueint <= 600 ? x->valueint : 150;
        lock();
        bool b = busy();
        unlock();
        char name[40];
        if (b) code = reply_msg(out, 409, "error", "a camera is being set up");
        else if (wifi_device_ap_start(name, sizeof(name), false, NULL) != ESP_OK) code = reply_msg(out, 503, "error", "couldn't open the hotspot");
        else {
            taskENTER_CRITICAL(&s_heard_mux);
            s_nheard = 0;
            taskEXIT_CRITICAL(&s_heard_mux);
            esp_wifi_get_mac(WIFI_IF_AP, s_ap_mac);
            wifi_promiscuous_filter_t flt = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
            esp_wifi_set_promiscuous_filter(&flt);
            esp_wifi_set_promiscuous_rx_cb(on_frame);
            esp_wifi_set_promiscuous(true);
            xTaskCreate(listen_task, "cslisten", 2560, (void *)(intptr_t)secs, 2, NULL);
            ESP_LOGI(TAG, "listening for WPS on the hotspot's channel for %d s", secs);
            code = reply_msg(out, 200, "result", "ok");
        }
    } else if (!strcmp(rest, "/raw")) {
        /* (the camera is on the hotspot: joined, held, or being set) */
        code = raw(body, out);
    } else {
        code = reply_msg(out, 404, "error", "unknown camera setup request");
    }
    cJSON_Delete(body);
    return code;
}
