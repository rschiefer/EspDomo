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
    esp_wifi_set_mode(WIFI_MODE_STA);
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
        if (!s_connected && !s_ap_on) {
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
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        s_ap_clients++;
        ESP_LOGI(TAG, "client joined setup access point");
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

bool wifi_setup_ap_on(void) { return s_ap_on; }
