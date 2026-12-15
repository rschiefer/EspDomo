/* EspDomo C6 radio, step 1: a survey of the 2.4 GHz 802.15.4 band (channels 11-26), the band
 * Zigbee and Thread share. On each channel it measures the energy, sends one beacon request (Zigbee
 * routers and coordinators answer with a beacon) and one Thread MLE Discovery Request (Thread
 * routers answer with their network name), then listens to everything for a few seconds.
 *
 * It reports over its own USB port (USB-Serial-JTAG) as JSON lines the hub reads:
 *   {"t":"hello",...}                          at start
 *   {"t":"ch","ch":15,"ed":-80,"frames":..}    after each channel
 *   {"t":"net","proto":"zigbee",...}           each network heard, after every sweep
 *   {"t":"sweep","n":3,"ms":...}               a sweep done
 * Commands (one per line, from the hub): "dwell <ms>", "only <ch>" (0 = all), "hello". */
#include <stdio.h>
#include <string.h>

#include "esp_ieee802154.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "frame.h"

#define VERSION "survey-3"
#define MAX_NETS 24
#define MAX_SHORT 64
#define MAX_EXT 24

typedef struct {
    uint8_t len, ch;
    int8_t rssi;
    uint8_t psdu[127];
} rx_t;

typedef struct {
    bool used;
    uint8_t ch;
    uint16_t pan;
    uint32_t votes[4];
    uint32_t frames;
    int8_t rssi_max;
    int64_t last_us;
    beacon_info_t info;   /* from a beacon or discovery response */
    bool has_info;
    uint32_t beacons;
    uint16_t shorts[MAX_SHORT];
    uint8_t nshort;
    uint8_t exts[MAX_EXT][8];
    uint8_t next;
    /* raw samples, for networks that are neither Zigbee nor Thread */
    uint8_t beacon_raw[48], beacon_len;
    uint8_t data_raw[48], data_len;
    uint8_t types[4]; /* frames per MAC frame type: beacon, data, ack, command (saturating) */
} net_t;

static QueueHandle_t s_rx;
static volatile int8_t s_ed = -128;
static volatile bool s_ed_done;
static volatile uint32_t s_tx_ok, s_tx_fail, s_tx_last_err;
static net_t s_nets[MAX_NETS];
static uint8_t s_ext[8];
static uint32_t s_dwell_ms = 4000;
static uint8_t s_only;

/* ---- radio callbacks (ISR) ---- */

void IRAM_ATTR esp_ieee802154_receive_done(uint8_t *frame, esp_ieee802154_frame_info_t *info)
{
    rx_t r;
    r.len = frame[0] > 127 ? 127 : frame[0];
    r.ch = info->channel;
    r.rssi = info->rssi;
    memcpy(r.psdu, frame + 1, r.len);
    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(s_rx, &r, &woken);
    esp_ieee802154_receive_handle_done(frame);
    if (woken) portYIELD_FROM_ISR();
}

void IRAM_ATTR esp_ieee802154_energy_detect_done(int8_t power)
{
    s_ed = power;
    s_ed_done = true;
}

void IRAM_ATTR esp_ieee802154_transmit_done(const uint8_t *frame, const uint8_t *ack, esp_ieee802154_frame_info_t *ack_info)
{
    s_tx_ok++;
    if (ack) esp_ieee802154_receive_handle_done(ack);
}

void IRAM_ATTR esp_ieee802154_transmit_failed(const uint8_t *frame, esp_ieee802154_tx_error_t error)
{
    s_tx_fail++;
    s_tx_last_err = error;
}

/* ---- the table of networks heard ---- */

static net_t *net_for(uint8_t ch, uint16_t pan)
{
    net_t *free_slot = NULL, *oldest = NULL;
    for (int i = 0; i < MAX_NETS; i++) {
        net_t *n = &s_nets[i];
        if (n->used && n->ch == ch && n->pan == pan) return n;
        if (!n->used && !free_slot) free_slot = n;
        if (n->used && (!oldest || n->last_us < oldest->last_us)) oldest = n;
    }
    net_t *n = free_slot ? free_slot : oldest;
    memset(n, 0, sizeof(*n));
    n->used = true, n->ch = ch, n->pan = pan, n->rssi_max = -128;
    return n;
}

static void add_short(net_t *n, uint16_t a)
{
    if (a >= 0xfff8) return; /* broadcast / reserved */
    for (int i = 0; i < n->nshort; i++)
        if (n->shorts[i] == a) return;
    if (n->nshort < MAX_SHORT) n->shorts[n->nshort++] = a;
}

static void add_ext(net_t *n, const uint8_t *e)
{
    static const uint8_t zero[8];
    if (!memcmp(e, zero, 8) || !memcmp(e, s_ext, 8)) return;
    for (int i = 0; i < n->next; i++)
        if (!memcmp(n->exts[i], e, 8)) return;
    if (n->next < MAX_EXT) memcpy(n->exts[n->next++], e, 8);
}

typedef struct {
    uint32_t frames, votes[4];
    int8_t rssi_max;
} ch_stat_t;

static void handle(const rx_t *r, ch_stat_t *cs)
{
    mac_frame_t f;
    cs->frames++;
    if (r->rssi > cs->rssi_max) cs->rssi_max = r->rssi;
    if (!mac_parse(r->psdu, r->len, &f)) return;
    nwk_info_t nwk;
    uint8_t proto = frame_proto(&f, &nwk);
    cs->votes[proto]++;
    if (f.type == F_ACK) return;
    uint16_t pan = f.src_mode ? f.src_pan : f.dst_pan;
    if (pan == 0xffff) return; /* requests to everyone: no network yet */
    net_t *n = net_for(r->ch, pan);
    n->frames++;
    n->votes[proto]++;
    n->last_us = esp_timer_get_time();
    if (r->rssi > n->rssi_max) n->rssi_max = r->rssi;
    if (n->types[f.type & 3] < 255) n->types[f.type & 3]++;
    if (f.type == F_BEACON && !n->beacon_len) {
        n->beacon_len = r->len - 2 > sizeof(n->beacon_raw) ? sizeof(n->beacon_raw) : r->len - 2;
        memcpy(n->beacon_raw, r->psdu, n->beacon_len);
    } else if (f.type == F_DATA && !n->data_len) {
        n->data_len = r->len - 2 > sizeof(n->data_raw) ? sizeof(n->data_raw) : r->len - 2;
        memcpy(n->data_raw, r->psdu, n->data_len);
    }
    if (f.src_mode == 2) add_short(n, f.src_short);
    if (f.src_mode == 3) add_ext(n, f.src_ext);
    if (nwk.ok) {
        add_short(n, nwk.src);
        if (nwk.has_src_ieee) add_ext(n, nwk.src_ieee);
    }
    beacon_info_t b;
    if (beacon_parse(&f, &b) || mle_discovery_response(&f, &b)) {
        if (f.type == F_BEACON) n->beacons++;
        /* a Thread discovery response says more than a beacon: keep the richer one */
        if (!n->has_info || b.name[0] || !n->info.name[0]) n->info = b, n->has_info = true;
    }
}

static void hex8(char *out, const uint8_t *e)
{
    sprintf(out, "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x", e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]);
}

static const char *PROTO[] = {"unknown", "zigbee", "thread", "other"};

static void print_nets(void)
{
    for (int i = 0; i < MAX_NETS; i++) {
        net_t *n = &s_nets[i];
        if (!n->used) continue;
        int best = 0;
        for (int p = 1; p < 4; p++)
            if (n->votes[p] > n->votes[best]) best = p;
        if (n->has_info && n->info.proto) best = n->info.proto;
        printf("{\"t\":\"net\",\"proto\":\"%s\",\"ch\":%d,\"pan\":\"%04x\",\"frames\":%lu,\"rssi_max\":%d,\"age_s\":%lld,"
               "\"votes\":[%lu,%lu,%lu,%lu]",
               PROTO[best], n->ch, n->pan, (unsigned long)n->frames, n->rssi_max,
               (esp_timer_get_time() - n->last_us) / 1000000, (unsigned long)n->votes[0], (unsigned long)n->votes[1],
               (unsigned long)n->votes[2], (unsigned long)n->votes[3]);
        if (n->has_info) {
            char e[24];
            printf(",\"beacons\":%lu,\"permit_join\":%s", (unsigned long)n->beacons, n->info.permit_join ? "true" : "false");
            if (n->info.has_epid) hex8(e, n->info.epid), printf(",\"epid\":\"%s\"", e);
            if (n->info.name[0]) {
                printf(",\"name\":\"");
                for (const char *c = n->info.name; *c; c++) putchar(*c >= 0x20 && *c < 0x7f && *c != '"' && *c != '\\' ? *c : '?');
                printf("\"");
            }
            if (n->info.proto == P_ZIGBEE)
                printf(",\"stack_profile\":%d,\"router_cap\":%s,\"end_device_cap\":%s,\"depth\":%d", n->info.stack_profile,
                       n->info.router_cap ? "true" : "false", n->info.end_device_cap ? "true" : "false", n->info.depth);
        }
        printf(",\"types\":[%d,%d,%d,%d]", n->types[0], n->types[1], n->types[2], n->types[3]);
        if (n->beacon_len) {
            printf(",\"beacon_hex\":\"");
            for (int k = 0; k < n->beacon_len; k++) printf("%02x", n->beacon_raw[k]);
            printf("\"");
        }
        if (n->data_len) {
            printf(",\"data_hex\":\"");
            for (int k = 0; k < n->data_len; k++) printf("%02x", n->data_raw[k]);
            printf("\"");
        }
        printf(",\"shorts\":[");
        for (int k = 0; k < n->nshort; k++) printf("%s\"%04x\"", k ? "," : "", n->shorts[k]);
        printf("],\"ieee\":[");
        for (int k = 0; k < n->next; k++) {
            char e[24];
            hex8(e, n->exts[k]);
            printf("%s\"%s\"", k ? "," : "", e);
        }
        printf("]}\n");
    }
    fflush(stdout);
}

static void hello(void)
{
    char e[24];
    hex8(e, s_ext);
    printf("{\"t\":\"hello\",\"fw\":\"%s\",\"ieee\":\"%s\",\"dwell_ms\":%lu,\"only\":%d}\n", VERSION, e,
           (unsigned long)s_dwell_ms, s_only);
    fflush(stdout);
}

/* commands from the hub, a line at a time */
static void commands(void)
{
    static char line[48];
    static size_t n;
    uint8_t c;
    while (usb_serial_jtag_read_bytes(&c, 1, 0) == 1) {
        if (c != '\n' && c != '\r') {
            if (n + 1 < sizeof(line)) line[n++] = c;
            continue;
        }
        line[n] = 0;
        n = 0;
        unsigned v;
        if (sscanf(line, "dwell %u", &v) == 1 && v >= 200 && v <= 600000) s_dwell_ms = v;
        else if (sscanf(line, "only %u", &v) == 1 && (v == 0 || (v >= 11 && v <= 26))) s_only = v;
        else if (!strcmp(line, "hello")) hello();
        else if (!line[0]) continue;
        else printf("{\"t\":\"error\",\"what\":\"unknown command\"}\n");
        hello();
    }
}

static int8_t energy(void)
{
    int8_t best = -128;
    for (int i = 0; i < 4; i++) {
        s_ed_done = false;
        if (esp_ieee802154_energy_detect(8 * 62) != ESP_OK) break; /* ~8 ms (62.5 symbols per ms) */
        for (int t = 0; t < 50 && !s_ed_done; t++) vTaskDelay(1);
        if (s_ed_done && s_ed > best) best = s_ed;
    }
    esp_ieee802154_receive();
    return best;
}

void app_main(void)
{
    usb_serial_jtag_driver_config_t uc = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_serial_jtag_driver_install(&uc);
    usb_serial_jtag_vfs_use_driver(); /* printf through the driver too: reads and writes share it */
    s_rx = xQueueCreate(48, sizeof(rx_t));
    esp_read_mac(s_ext, ESP_MAC_IEEE802154);
    esp_ieee802154_enable();
    esp_ieee802154_set_promiscuous(true);
    esp_ieee802154_set_rx_when_idle(true);
    esp_ieee802154_set_txpower(10);
    esp_ieee802154_set_extended_address((uint8_t[8]){s_ext[7], s_ext[6], s_ext[5], s_ext[4], s_ext[3], s_ext[2], s_ext[1], s_ext[0]});
    hello();
    uint8_t seq = 0;
    for (uint32_t sweep = 1;; sweep++) {
        int64_t t0 = esp_timer_get_time();
        for (uint8_t ch = 11; ch <= 26; ch++) {
            if (s_only && ch != s_only) continue;
            commands();
            esp_ieee802154_set_channel(ch);
            esp_ieee802154_receive();
            vTaskDelay(pdMS_TO_TICKS(5));
            int8_t ed = energy();
            static uint8_t tx[128];
            tx[0] = (uint8_t)build_beacon_request(tx + 1, seq++);
            esp_ieee802154_transmit(tx, true);
            vTaskDelay(pdMS_TO_TICKS(20));
            tx[0] = (uint8_t)build_discovery_request(tx + 1, seq++, s_ext);
            esp_ieee802154_transmit(tx, true);
            ch_stat_t cs = {.rssi_max = -128};
            int64_t until = esp_timer_get_time() + (int64_t)s_dwell_ms * 1000;
            rx_t r;
            while (esp_timer_get_time() < until) {
                if (xQueueReceive(s_rx, &r, pdMS_TO_TICKS(50)) == pdTRUE) handle(&r, &cs);
            }
            printf("{\"t\":\"ch\",\"ch\":%d,\"ed\":%d,\"frames\":%lu,\"rssi_max\":%d,\"zigbee\":%lu,\"thread\":%lu,\"other\":%lu,"
                   "\"tx_ok\":%lu,\"tx_fail\":%lu,\"tx_err\":%lu}\n",
                   ch, ed, (unsigned long)cs.frames, cs.rssi_max, (unsigned long)cs.votes[P_ZIGBEE],
                   (unsigned long)cs.votes[P_THREAD], (unsigned long)(cs.votes[P_OTHER] + cs.votes[P_UNKNOWN]),
                   (unsigned long)s_tx_ok, (unsigned long)s_tx_fail, (unsigned long)s_tx_last_err);
            fflush(stdout);
        }
        print_nets();
        printf("{\"t\":\"sweep\",\"n\":%lu,\"ms\":%lld}\n", (unsigned long)sweep, (esp_timer_get_time() - t0) / 1000);
        fflush(stdout);
    }
}
