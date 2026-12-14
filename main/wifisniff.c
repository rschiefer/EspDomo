/*
 * The hub listens to its Wi-Fi channel for a few seconds every few minutes (promiscuous mode)
 * and notes how strongly it hears each device sending to the same router (wifiheard.h).
 * Nothing is sent and the hub stays connected throughout; frames still reach it as usual.
 *
 * Skipped while the hub isn't connected, while a hotspot of its own is up (setup or camera
 * setup) and while a scan runs (that one changes channels).
 */
#include "wifisniff.h"

#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lan.h"
#include "scan.h"
#include "wifi.h"
#include "wifiheard.h"

static const char *TAG = "wifisniff";

#define FIRST_S  180 /* after start */
#define EVERY_S  300
#define WINDOW_MS 6000 /* Tuya plugs broadcast every 5 s, so each one is heard at least once */

static EXT_RAM_BSS_ATTR wh_table_t s_t;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_listening;

/* on the Wi-Fi task, for every frame: quick, no logging */
static void rx_cb(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (type != WIFI_PKT_DATA || !s_listening) return;
    const wifi_promiscuous_pkt_t *p = buf;
    size_t len = p->rx_ctrl.sig_len;
    portENTER_CRITICAL(&s_mux);
    wh_frame(&s_t, p->payload, len, p->rx_ctrl.rssi);
    portEXIT_CRITICAL(&s_mux);
}

static void set_ip(const uint8_t mac[6], uint32_t ip, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&s_mux);
    wh_set_ip(&s_t, mac, ip);
    portEXIT_CRITICAL(&s_mux);
}

static bool can_listen(void)
{
    wifi_mode_t mode;
    return wifi_connected() && esp_wifi_get_mode(&mode) == ESP_OK && mode == WIFI_MODE_STA && !hubscan_running();
}

static void window(void)
{
    wifi_ap_record_t ap;
    uint8_t own[6];
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || esp_wifi_get_mac(WIFI_IF_STA, own) != ESP_OK) return;
    portENTER_CRITICAL(&s_mux);
    wh_window_start(&s_t, ap.bssid, own, ap.primary);
    portEXIT_CRITICAL(&s_mux);
    const wifi_promiscuous_filter_t filt = {.filter_mask = WIFI_PROMIS_FILTER_MASK_DATA};
    esp_wifi_set_promiscuous_filter(&filt);
    esp_wifi_set_promiscuous_rx_cb(rx_cb);
    s_listening = true;
    esp_err_t e = esp_wifi_set_promiscuous(true);
    if (e != ESP_OK) {
        s_listening = false;
        ESP_LOGW(TAG, "can't listen: %s", esp_err_to_name(e));
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(WINDOW_MS));
    esp_wifi_set_promiscuous(false);
    s_listening = false;
    portENTER_CRITICAL(&s_mux);
    wh_window_end(&s_t, (int64_t)time(NULL));
    portEXIT_CRITICAL(&s_mux);

    /* addresses: the latest scan's, and whoever is in the hub's ARP table now */
    hubscan_addresses(set_ip, NULL);
    lan_info_t li;
    if (lan_info(&li)) {
        lan_entry_t ents[12];
        int n = lan_arp_read(li.netif, ents, 12);
        for (int i = 0; i < n; i++) set_ip(ents[i].mac, ents[i].ip, NULL);
    }
}

/* its stack is in PSRAM: it never writes flash */
static void sniff_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(FIRST_S * 1000));
    for (;;) {
        if (can_listen()) window();
        vTaskDelay(pdMS_TO_TICKS(EVERY_S * 1000));
    }
}

esp_err_t wifisniff_start(void)
{
    wh_init(&s_t);
    return xTaskCreatePinnedToCoreWithCaps(sniff_task, "wifisniff", 3072, NULL, 2, NULL, tskNO_AFFINITY,
                                           MALLOC_CAP_SPIRAM) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

char *wifisniff_json(void)
{
    /* copy out under the lock (the Wi-Fi task writes it), build the JSON outside */
    wh_table_t *t = heap_caps_malloc(sizeof(*t), MALLOC_CAP_SPIRAM);
    if (!t) return NULL;
    portENTER_CRITICAL(&s_mux);
    memcpy(t, &s_t, sizeof(*t));
    portEXIT_CRITICAL(&s_mux);
    cJSON *o = wh_json(t);
    heap_caps_free(t);
    cJSON_AddNumberToObject(o, "window_s", WINDOW_MS / 1000);
    cJSON_AddNumberToObject(o, "every_s", EVERY_S);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}
