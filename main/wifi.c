#include "wifi.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wps.h"
#include "lwip/inet.h"
#include "esp_random.h"
#include "mdns.h"
#include "storage.h"

static const char *TAG = "net";
#define NS_WIFI "wifi"
#define STA_FALLBACK_MS 30000
/* Credentials that have worked before: the network is most likely just down (power cut, router
 * rebooting), so don't open the setup AP (published password) for a long while. */
#define STA_FALLBACK_PROVEN_MS (15 * 60 * 1000)
/* With the setup AP on, each STA attempt scans away from the AP's channel and drops its
 * clients: retry this slowly instead of right away (longer while someone uses the AP). */
#define STA_RETRY_AP_MS 30000
#define STA_RETRY_AP_BUSY_MS 120000

static esp_netif_t *s_sta, *s_ap;
static char s_ssid[33];
static bool s_have_creds;
static bool s_proven; /* these credentials got an IP address before (NVS "ok") */
static bool s_connected;
static bool s_ap_on;
static char s_ip[16];
static char s_ap_ssid[32];
static esp_timer_handle_t s_fallback_timer, s_retry_timer;
static int s_retries;
static int s_ap_clients;
/* the device hotspot (wifi_device_ap_start) */
static bool s_dev_on;
static volatile int s_dev_wps; /* WIFI_DEV_WPS_* */
static volatile bool s_dev_joined;
static uint8_t s_dev_mac[6];
static volatile uint32_t s_dev_ip; /* host order, 0 = none yet */
static esp_wps_config_t s_wps_cfg = WPS_CONFIG_INIT_DEFAULT(WPS_TYPE_PBC);

static void start_ap(void)
{
    if (s_ap_on) return;
    wifi_config_t ap = {0};
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "%s", s_ap_ssid);
    ap.ap.ssid_len = (uint8_t)strlen(s_ap_ssid);
    snprintf((char *)ap.ap.password, sizeof(ap.ap.password), "%s", WIFI_AP_PASSWORD);
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.channel = 6;
    esp_wifi_set_mode(s_have_creds ? WIFI_MODE_APSTA : WIFI_MODE_AP);
    esp_wifi_set_config(WIFI_IF_AP, &ap);
    s_ap_on = true;
    ESP_LOGW(TAG, "setup access point \"%s\" (password \"%s\"): browse to http://192.168.4.1",
             s_ap_ssid, WIFI_AP_PASSWORD);
}

static void stop_ap(void)
{
    if (!s_ap_on) return;
    if (!s_dev_on) esp_wifi_set_mode(WIFI_MODE_STA);
    s_ap_on = false;
    s_ap_clients = 0;
    ESP_LOGI(TAG, "setup access point stopped");
}

/* The timers only post events: every WiFi state change happens in the event task, so a
 * fallback firing while DHCP completes can't leave the AP on next to a connected STA. */
ESP_EVENT_DEFINE_BASE(NET_EVENT);
enum { NET_EVT_FALLBACK, NET_EVT_RETRY };

static void retry_cb(void *arg) { esp_event_post(NET_EVENT, NET_EVT_RETRY, NULL, 0, 0); }

static void fallback_cb(void *arg) { esp_event_post(NET_EVENT, NET_EVT_FALLBACK, NULL, 0, 0); }

static uint64_t fallback_us(void) { return (s_proven ? STA_FALLBACK_PROVEN_MS : STA_FALLBACK_MS) * 1000ULL; }

static void schedule_retry(void)
{
    if (esp_timer_is_active(s_retry_timer)) return;
    esp_timer_start_once(s_retry_timer, (s_ap_clients > 0 ? STA_RETRY_AP_BUSY_MS : STA_RETRY_AP_MS) * 1000ULL);
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == NET_EVENT && id == NET_EVT_FALLBACK) {
        if (!s_connected && !s_ap_on && !s_dev_on) { /* (not over a device hotspot) */
            ESP_LOGW(TAG, "could not join \"%s\"; enabling setup access point too", s_ssid);
            start_ap();
        }
    } else if (base == NET_EVENT && id == NET_EVT_RETRY) {
        if (!s_connected && s_have_creds) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_have_creds) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        if (s_connected || s_retries % 10 == 0) {
            ESP_LOGW(TAG, "disconnected from \"%s\" (reason %d), retrying", s_ssid, d->reason);
        }
        s_connected = false;
        s_ip[0] = 0;
        s_retries++;
        if (s_have_creds) {
            if (s_ap_on) {
                schedule_retry();
            } else {
                esp_wifi_connect();
                if (!esp_timer_is_active(s_fallback_timer)) esp_timer_start_once(s_fallback_timer, fallback_us());
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_retries = 0;
        esp_timer_stop(s_fallback_timer);
        esp_timer_stop(s_retry_timer);
        if (!s_proven && storage_set_str(NS_WIFI, "ok", "1") == ESP_OK) s_proven = true;
        ESP_LOGI(TAG, "connected to \"%s\": http://%s  (http://%s.local)", s_ssid, s_ip, WIFI_HOSTNAME);
        stop_ap();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_WPS_RG_SUCCESS && s_dev_on) {
        wifi_event_ap_wps_rg_success_t *e = data;
        memcpy(s_dev_mac, e->peer_macaddr, 6);
        s_dev_wps = WIFI_DEV_WPS_DONE;
        ESP_LOGI(TAG, "device " MACSTR " got the hotspot's details by WPS", MAC2STR(e->peer_macaddr));
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_WPS_RG_FAILED && s_dev_on) {
        wifi_event_ap_wps_rg_fail_reason_t *e = data;
        ESP_LOGW(TAG, "WPS with " MACSTR " failed (reason %d)", MAC2STR(e->peer_macaddr), e->reason);
        s_dev_wps = WIFI_DEV_WPS_FAILED;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_WPS_RG_TIMEOUT && s_dev_on) {
        ESP_LOGW(TAG, "WPS: nobody pressed a button within 2 minutes");
        s_dev_wps = WIFI_DEV_WPS_TIMEOUT;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_WPS_RG_PBC_OVERLAP && s_dev_on) {
        ESP_LOGW(TAG, "WPS: more than one device pressed its button");
        s_dev_wps = WIFI_DEV_WPS_OVERLAP;
    } else if (base == IP_EVENT && id == IP_EVENT_AP_STAIPASSIGNED) {
        ip_event_ap_staipassigned_t *e = data;
        if (s_dev_on && !s_dev_joined) {
            memcpy(s_dev_mac, e->mac, 6);
            s_dev_ip = ntohl(e->ip.addr);
            s_dev_joined = true;
            ESP_LOGI(TAG, "device " MACSTR " joined the hotspot at " IPSTR, MAC2STR(e->mac), IP2STR(&e->ip));
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        s_ap_clients++;
        wifi_event_ap_staconnected_t *e = data;
        ESP_LOGI(TAG, "client " MACSTR " joined the %s access point", MAC2STR(e->mac), s_dev_on ? "device" : "setup");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        if (s_ap_clients > 0) s_ap_clients--;
    }
}

esp_err_t wifi_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    s_sta = esp_netif_create_default_wifi_sta();
    s_ap = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(s_sta, WIFI_HOSTNAME);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(NET_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL));

    const esp_timer_create_args_t targs = {.callback = fallback_cb, .name = "wifi_fb"};
    esp_timer_create(&targs, &s_fallback_timer);
    const esp_timer_create_args_t rargs = {.callback = retry_cb, .name = "wifi_retry"};
    esp_timer_create(&rargs, &s_retry_timer);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "EspDomo-%02X%02X", mac[4], mac[5]);

    char pass[65] = {0};
    s_have_creds = storage_get_str(NS_WIFI, "ssid", s_ssid, sizeof(s_ssid)) == ESP_OK && s_ssid[0];
    if (s_have_creds) storage_get_str(NS_WIFI, "pass", pass, sizeof(pass));
    char ok[4] = "";
    s_proven = s_have_creds && storage_get_str(NS_WIFI, "ok", ok, sizeof(ok)) == ESP_OK && ok[0] == '1';

    if (s_have_creds) {
        wifi_config_t sta = {0};
        memcpy(sta.sta.ssid, s_ssid, strnlen(s_ssid, sizeof(sta.sta.ssid)));
        memcpy(sta.sta.password, pass, strnlen(pass, sizeof(sta.sta.password)));
        sta.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
        sta.sta.pmf_cfg.capable = true;
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
        ESP_LOGI(TAG, "joining \"%s\"...", s_ssid);
        esp_timer_start_once(s_fallback_timer, fallback_us());
    } else {
        ESP_LOGW(TAG, "no WiFi configured. Use the console:  wifi <ssid> <password>");
        start_ap();
    }
    ESP_ERROR_CHECK(esp_wifi_start());

    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(WIFI_HOSTNAME);
        mdns_instance_name_set("EspDomo home hub");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
    return ESP_OK;
}

esp_err_t wifi_set_credentials(const char *ssid, const char *password)
{
    if (!ssid || !*ssid || strlen(ssid) > 32 || (password && strlen(password) > 64)) {
        return ESP_ERR_INVALID_ARG;
    }
    /* WPA2 passphrases are 8-63 characters (64 = hex key); empty = open network */
    if (password && *password && strlen(password) < 8) return ESP_ERR_INVALID_SIZE;
    storage_erase_key(NS_WIFI, "ok"); /* new credentials: unproven until they get an address */
    esp_err_t err = storage_set_str(NS_WIFI, "ssid", ssid);
    if (err == ESP_OK) err = storage_set_str(NS_WIFI, "pass", password ? password : "");
    return err;
}

esp_err_t wifi_forget(void)
{
    storage_erase_key(NS_WIFI, "ok");
    storage_erase_key(NS_WIFI, "pass");
    return storage_erase_key(NS_WIFI, "ssid");
}

void wifi_status_json(cJSON *o)
{
    cJSON_AddBoolToObject(o, "configured", s_have_creds);
    cJSON_AddStringToObject(o, "ssid", s_ssid);
    cJSON_AddBoolToObject(o, "connected", s_connected);
    cJSON_AddStringToObject(o, "ip", s_ip);
    cJSON_AddBoolToObject(o, "setup_ap", s_ap_on);
    if (s_ap_on) cJSON_AddStringToObject(o, "setup_ap_ssid", s_ap_ssid);
    wifi_ap_record_t ap;
    if (s_connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddNumberToObject(o, "rssi", ap.rssi);
    }
}

void wifi_status_line(char *buf, size_t len)
{
    if (s_connected) {
        snprintf(buf, len, "connected to \"%s\", http://%s (http://%s.local)", s_ssid, s_ip, WIFI_HOSTNAME);
    } else if (s_have_creds) {
        snprintf(buf, len, "connecting to \"%s\"...%s", s_ssid, s_ap_on ? " (setup AP also on)" : "");
    } else {
        snprintf(buf, len, "not configured; setup AP \"%s\" password \"%s\" -> http://192.168.4.1", s_ap_ssid,
                 WIFI_AP_PASSWORD);
    }
}

bool wifi_connected(void)
{
    return s_connected;
}

bool wifi_setup_ap_on(void) { return s_ap_on; }

esp_err_t wifi_home_credentials(char *ssid, size_t ssid_len, char *pass, size_t pass_len)
{
    if (!s_have_creds) return ESP_ERR_NOT_FOUND;
    snprintf(ssid, ssid_len, "%s", s_ssid);
    pass[0] = 0;
    storage_get_str(NS_WIFI, "pass", pass, pass_len);
    return ESP_OK;
}

esp_err_t wifi_device_ap_start(char *name, size_t name_len, bool wps, const char *open_ssid)
{
    if (s_dev_on) return ESP_ERR_INVALID_STATE;
    if (s_ap_on || !s_connected) return ESP_ERR_WIFI_NOT_CONNECT; /* the hub isn't on the home network */
    wifi_ap_record_t home;
    if (esp_wifi_sta_get_ap_info(&home) != ESP_OK) return ESP_ERR_WIFI_NOT_CONNECT;
    wifi_config_t ap = {0};
    char n[48];
    if (open_ssid && *open_ssid) snprintf(n, sizeof(n), "%.32s", open_ssid);
    else snprintf(n, sizeof(n), "%.20s-cam", s_ap_ssid);
    memcpy(ap.ap.ssid, n, strlen(n));
    ap.ap.ssid_len = (uint8_t)strlen((char *)ap.ap.ssid);
    ap.ap.max_connection = 2;
    if (open_ssid && *open_ssid) {
        /* the network a device looks for when reset (e.g. Sercomm cameras: open, named "ANY") */
        ap.ap.authmode = WIFI_AUTH_OPEN;
        wps = false;
    } else {
        /* nobody types this: WPS hands it over */
        static const char ALNUM[] = "abcdefghijkmnpqrstuvwxyz23456789";
        for (int i = 0; i < 16; i++) ap.ap.password[i] = (uint8_t)ALNUM[esp_random() % (sizeof(ALNUM) - 1)];
        ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    }
    ap.ap.channel = home.primary; /* one radio: the hotspot must sit on the home network's channel */
    s_dev_joined = false;
    s_dev_ip = 0;
    s_dev_wps = WIFI_DEV_WPS_WAITING;
    memset(s_dev_mac, 0, sizeof(s_dev_mac));
    s_dev_on = true;
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err == ESP_OK && wps) err = wifi_device_wps_on(NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "device hotspot: %s", esp_err_to_name(err));
        wifi_device_ap_stop();
        return err;
    }
    if (name) snprintf(name, name_len, "%s", (char *)ap.ap.ssid);
    ESP_LOGI(TAG, "device hotspot \"%s\" (%s) on channel %d", (char *)ap.ap.ssid, ap.ap.authmode == WIFI_AUTH_OPEN ? "open" : "WPA2",
             home.primary);
    return ESP_OK;
}

esp_err_t wifi_device_wps_on(const char *pin)
{
    s_dev_wps = WIFI_DEV_WPS_WAITING;
    esp_wifi_ap_wps_disable(); /* a clean start, whatever an earlier window left behind */
    /* PIN: the device's own PIN (on its label). Older devices (WPS 1.0) ask with it on their own,
     * and don't answer a push-button registrar. */
    static esp_wps_config_t pin_cfg = WPS_CONFIG_INIT_DEFAULT(WPS_TYPE_PIN);
    static unsigned char p[9];
    if (pin && *pin) {
        snprintf((char *)p, sizeof(p), "%s", pin);
        memcpy(pin_cfg.pin, p, 8);
    }
    esp_err_t err = esp_wifi_ap_wps_enable(pin && *pin ? &pin_cfg : &s_wps_cfg);
    esp_err_t err2 = err == ESP_OK ? esp_wifi_ap_wps_start(pin && *pin ? p : NULL) : err;
    ESP_LOGI(TAG, "WPS %s window: enable %s, start %s", pin && *pin ? "PIN" : "push-button", esp_err_to_name(err),
             esp_err_to_name(err2));
    return err2;
}

void wifi_device_wps_off(void)
{
    esp_wifi_ap_wps_disable();
}

void wifi_device_ap_stop(void)
{
    if (!s_dev_on) return;
    esp_wifi_ap_wps_disable();
    s_dev_on = false;
    s_dev_joined = false;
    if (!s_ap_on) esp_wifi_set_mode(WIFI_MODE_STA);
    ESP_LOGI(TAG, "device hotspot closed");
}

int wifi_device_ap_state(uint8_t mac[6], uint32_t *ip)
{
    if (mac) memcpy(mac, s_dev_mac, 6);
    if (ip) *ip = s_dev_joined ? s_dev_ip : 0;
    return s_dev_wps;
}
