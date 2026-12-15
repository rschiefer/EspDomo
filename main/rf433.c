/* 433.92 MHz listener on the CC1101 wired to the hub (pins in rf433.h).
 *
 * The radio runs in asynchronous OOK receive: its demodulated data comes out on GDO0 and every
 * edge is timestamped by an interrupt. A task cuts the edges into bursts (a quiet gap ends one),
 * throws out noise (too short, too weak, no regular pulse widths), works out the modulation
 * (pulse width, pulse position or Manchester-like) and the bits, the way rtl_433 does, and
 * keeps the last signals for the API. */
#include "rf433.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "rf_govee.h"
#include "hub_provider.h"
#include "storage.h"
#include "zw_driver.h"
#include "soc/gpio_reg.h"

static const char *TAG = "rf433";

/* ---- the CC1101, bit-banged SPI (a few registers now and then: no SPI driver needed) ---- */

static void pin_out(int p, int level)
{
    gpio_reset_pin(p);
    gpio_set_level(p, level);
    gpio_set_direction(p, GPIO_MODE_OUTPUT);
}

static uint8_t xfer(uint8_t out)
{
    uint8_t in = 0;
    for (int b = 7; b >= 0; b--) {
        gpio_set_level(RF433_MOSI, (out >> b) & 1);
        esp_rom_delay_us(1);
        gpio_set_level(RF433_SCK, 1);
        esp_rom_delay_us(1);
        in = (uint8_t)(in << 1 | gpio_get_level(RF433_MISO));
        gpio_set_level(RF433_SCK, 0);
    }
    return in;
}

static SemaphoreHandle_t s_spi;

static uint8_t cc_cmd(uint8_t a, uint8_t b, bool two)
{
    xSemaphoreTake(s_spi, portMAX_DELAY);
    gpio_set_level(RF433_CSN, 0);
    int64_t t = esp_timer_get_time();
    while (gpio_get_level(RF433_MISO) && esp_timer_get_time() - t < 1000) {}
    uint8_t r = xfer(a);
    if (two) r = xfer(b);
    esp_rom_delay_us(1);
    gpio_set_level(RF433_CSN, 1);
    xSemaphoreGive(s_spi);
    return r;
}
static void cc_write(uint8_t reg, uint8_t v) { cc_cmd(reg, v, true); }
static uint8_t cc_status(uint8_t reg) { return cc_cmd((uint8_t)(reg | 0xC0), 0, true); }
static void cc_strobe(uint8_t s) { cc_cmd(s, 0, false); }

/* status registers can change mid-read (errata): read until two agree */
static uint8_t cc_status2(uint8_t reg)
{
    uint8_t a = cc_status(reg), b;
    for (int i = 0; i < 4 && (b = cc_status(reg)) != a; i++) a = b;
    return a;
}

static int cc_rssi(void)
{
    int raw = cc_status2(0x34);
    return (raw >= 128 ? raw - 256 : raw) / 2 - 74;
}

static void cc_setup(void)
{
    cc_strobe(0x30); /* SRES */
    vTaskDelay(pdMS_TO_TICKS(5));
    static const uint8_t regs[][2] = {
        {0x00, 0x2E}, /* IOCFG2: off */
        {0x02, 0x0D}, /* IOCFG0: async serial data out */
        {0x03, 0x47},
        {0x08, 0x32}, /* PKTCTRL0: async serial, infinite */
        {0x0B, 0x06},
        {0x0D, 0x10}, {0x0E, 0xB0}, {0x0F, 0x71}, /* 433.92 MHz (26 MHz crystal) */
        {0x10, 0x57}, /* 325 kHz receive bandwidth */
        {0x11, 0x93},
        {0x12, 0x30}, /* ASK/OOK, no sync */
        {0x18, 0x18},
        {0x19, 0x16},
        {0x1B, 0xC7}, {0x1C, 0x40}, {0x1D, 0xB2}, /* AGC: less gain, 12 dB OOK boundary (rtl_433_ESP) */
        {0x21, 0xB6}, {0x22, 0x11}, /* FREND1 0xB6 above 101 kHz bandwidth (TI DN022) */
        {0x23, 0xE9}, {0x24, 0x2A}, {0x25, 0x00}, {0x26, 0x1F},
        {0x2C, 0x81}, {0x2D, 0x35}, {0x2E, 0x09},
    };
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) cc_write(regs[i][0], regs[i][1]);
    cc_strobe(0x36); /* SIDLE */
    cc_strobe(0x34); /* SRX */
}

/* ---- edges ---- */

#define RING 8192u
static uint32_t *s_ring;
static volatile uint32_t s_head; /* written by the interrupt */
static uint32_t s_tail;

static void IRAM_ATTR edge_isr(void *arg)
{
    uint32_t h = s_head;
    /* bit 0: the pin level just after the edge (an edge count goes wrong after one missed edge) */
    uint32_t lvl = (REG_READ(GPIO_IN_REG) >> RF433_GDO0) & 1u;
    s_ring[h & (RING - 1)] = ((uint32_t)esp_timer_get_time() & ~1u) | lvl;
    s_head = h + 1;
}

/* ---- signals ---- */

#define MAX_SIG 40
#define MAX_RAW 400
typedef struct {
    int64_t unix_at;
    uint32_t up_ms;
    int8_t rssi, floor;
    uint16_t pulses, repeats;
    char mod[12];
    uint16_t short_us, long_us, gap_us;
    char hex[120];
    uint16_t bits;
} rfsig_t;

static rfsig_t *s_sig;
static int s_nsig, s_sig_next;
static uint32_t s_total, s_noise;
static int16_t *s_raw;  /* the latest signal's pulses: + carrier on, - off */
static int s_nraw;
static SemaphoreHandle_t s_lock;
static bool s_running;
static int s_floor10 = -900; /* noise floor, tenths of dBm */
static int s_last_rssi = -120;

typedef struct {
    int c[8];
    int n[8];
    int k;
} clusters_t;

static int cluster_add(clusters_t *cl, int w)
{
    for (int i = 0; i < cl->k; i++) {
        if (abs(w - cl->c[i]) * 10 <= cl->c[i] * 3) {
            cl->c[i] = (cl->c[i] * cl->n[i] + w) / (cl->n[i] + 1);
            cl->n[i]++;
            return i;
        }
    }
    if (cl->k >= 8) return -1;
    cl->c[cl->k] = w;
    cl->n[cl->k] = 1;
    return cl->k++;
}

/* the two most common widths, shortest first */
static void two_main(const clusters_t *cl, int *a, int *b, int *na, int *nb)
{
    int i1 = -1, i2 = -1;
    for (int i = 0; i < cl->k; i++) {
        if (i1 < 0 || cl->n[i] > cl->n[i1]) { i2 = i1; i1 = i; }
        else if (i2 < 0 || cl->n[i] > cl->n[i2]) i2 = i;
    }
    *a = i1 >= 0 ? cl->c[i1] : 0;
    *na = i1 >= 0 ? cl->n[i1] : 0;
    *b = i2 >= 0 ? cl->c[i2] : 0;
    *nb = i2 >= 0 ? cl->n[i2] : 0;
    if (*b && *b < *a) {
        int t = *a; *a = *b; *b = t;
        t = *na; *na = *nb; *nb = t;
    }
}

static void bits_to_hex(const uint8_t *bits, int n, char *out, size_t size)
{
    size_t k = 0;
    for (int i = 0; i < n && k + 2 < size; i += 4) {
        int v = 0;
        for (int j = 0; j < 4; j++) v = v << 1 | (i + j < n ? bits[i + j] : 0);
        out[k++] = "0123456789abcdef"[v];
    }
    out[k] = 0;
}

/* ---- Govee sensors heard ---- */

#define MAX_GOVEE 16
typedef struct {
    uint16_t id;
    uint8_t ver;
    bool contact;
    int8_t wet;     /* 1 wet, 0 dry, -1 not known yet */
    int8_t battery; /* percent, -1 not known */
    int8_t rssi;
    char event[16];
    int64_t at;     /* unix time of the last message */
    uint32_t count;
} govee_dev_t;

static govee_dev_t *s_govee;
static int s_ngovee;

static void govee_changed(uint16_t id, bool is_new);

static void govee_seen(const govee_msg_t *m, int peak)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    govee_dev_t *d = NULL;
    for (int i = 0; i < s_ngovee; i++)
        if (s_govee[i].id == m->id) d = &s_govee[i];
    if (!d && s_ngovee < MAX_GOVEE) {
        d = &s_govee[s_ngovee++];
        memset(d, 0, sizeof(*d));
        d->id = m->id;
        d->wet = -1;
        d->battery = -1;
    }
    if (d) {
        d->ver = (uint8_t)m->ver;
        d->contact = !strcmp(m->model, "Govee-Contact");
        if (m->wet >= 0) d->wet = (int8_t)m->wet;
        if (m->battery_pct >= 0) d->battery = (int8_t)(m->battery_pct > 100 ? 100 : m->battery_pct);
        d->rssi = (int8_t)peak;
        snprintf(d->event, sizeof(d->event), "%s", m->event);
        d->at = time(NULL) > 1700000000 ? (int64_t)time(NULL) : 0;
        d->count++;
    }
    bool is_new = d && d->count == 1;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "Govee %s %04x: %s (%d dBm, %d repeats)", m->model, m->id, m->event, peak, m->repeats);
    if (d) govee_changed(m->id, is_new);
}

/* ---- the Govee sensors as hub devices ---- */

#define NS "rf433"

static void govee_dev_id(uint16_t id, char *out, size_t len) { snprintf(out, len, "rf433_govee_%04x", id); }

/* the known sensors in NVS as text: "id,contact,wet,battery;..." (they may stay quiet for
 * months, so they must outlive a restart) */
static void govee_save_fn(zw_ctrl_t *c, void *arg)
{
    char buf[MAX_GOVEE * 20 + 1];
    size_t k = 0;
    buf[0] = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_ngovee && k + 20 < sizeof(buf); i++)
        k += (size_t)snprintf(buf + k, sizeof(buf) - k, "%04x,%d,%d,%d;", s_govee[i].id, s_govee[i].contact,
                              s_govee[i].wet, s_govee[i].battery);
    xSemaphoreGive(s_lock);
    storage_set_str(NS, "govee", buf);
}

/* "id,contact,wet,battery;..." into list: the count, or -1 if it isn't that */
static int govee_parse(const char *p, govee_dev_t *list)
{
    int n = 0;
    while (*p && n < MAX_GOVEE) {
        unsigned id;
        int contact, wet, batt, used = 0;
        if (sscanf(p, "%x,%d,%d,%d;%n", &id, &contact, &wet, &batt, &used) != 4 || !used || id > 0xffff) return -1;
        govee_dev_t *d = &list[n++];
        memset(d, 0, sizeof(*d));
        d->id = (uint16_t)id;
        d->contact = contact;
        d->wet = (int8_t)wet;
        d->battery = (int8_t)batt;
        d->rssi = -127;
        p += used;
    }
    return *p ? -1 : n;
}

static void govee_load(void)
{
    char buf[MAX_GOVEE * 20 + 1];
    if (storage_get_str(NS, "govee", buf, sizeof(buf)) != ESP_OK) return;
    int n = govee_parse(buf, s_govee);
    s_ngovee = n < 0 ? 0 : n;
}

char *rf433_backup_text(void)
{
    char buf[MAX_GOVEE * 20 + 1];
    return storage_get_str(NS, "govee", buf, sizeof(buf)) == ESP_OK && buf[0] ? strdup(buf) : NULL;
}

bool rf433_restore_text(const char *text)
{
    if (!s_govee || !s_lock || !text || strlen(text) > MAX_GOVEE * 20) return false;
    govee_dev_t *tmp = heap_caps_calloc(MAX_GOVEE, sizeof(govee_dev_t), MALLOC_CAP_SPIRAM);
    if (!tmp) return false;
    int n = govee_parse(text, tmp);
    if (n >= 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        memcpy(s_govee, tmp, sizeof(govee_dev_t) * MAX_GOVEE);
        s_ngovee = n;
        xSemaphoreGive(s_lock);
        storage_set_str(NS, "govee", text);
        char dev[32];
        for (int i = 0; i < n; i++) {
            govee_dev_id(tmp[i].id, dev, sizeof(dev));
            zw_driver_provider_changed(dev, ZW_PROVIDER_DEVICE);
        }
    }
    free(tmp);
    return n >= 0;
}

static void govee_changed(uint16_t id, bool is_new)
{
    char dev[32];
    govee_dev_id(id, dev, sizeof(dev));
    /* both run on the Z-Wave driver task (internal stack: may write flash); this one has none to spare */
    zw_driver_post(govee_save_fn, NULL);
    zw_driver_provider_changed(dev, is_new ? ZW_PROVIDER_DEVICE : ZW_PROVIDER_STATES);
}

static int p_count(void *ctx) { return s_ngovee; }

static int p_device(void *ctx, int i, hub_device_t *dv, hub_entity_t *e, int max)
{
    if (i < 0 || i >= s_ngovee || max < 3) return -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    govee_dev_t d = s_govee[i];
    xSemaphoreGive(s_lock);
    memset(dv, 0, sizeof(*dv));
    govee_dev_id(d.id, dv->id, sizeof(dv->id));
    snprintf(dv->name, sizeof(dv->name), "Govee %s %04x", d.contact ? "door" : "leak sensor", d.id);
    snprintf(dv->manufacturer, sizeof(dv->manufacturer), "Govee");
    snprintf(dv->model, sizeof(dv->model), "%s (433 MHz)", d.contact ? "B5023 door contact" : "H5054 water leak detector");
    dv->tracked = false;
    int n = 0;
    hub_entity_t *x = &e[n++];
    memset(x, 0, sizeof(*x));
    snprintf(x->unique_id, sizeof(x->unique_id), "rf433_govee_%04x_%s", d.id, d.contact ? "open" : "wet");
    snprintf(x->device_id, sizeof(x->device_id), "%s", dv->id);
    snprintf(x->name, sizeof(x->name), "%s", d.contact ? "Door" : "Leak");
    x->domain = "binary_sensor";
    x->device_class = d.contact ? "door" : "moisture";
    if (!d.contact) {
        x = &e[n++];
        memset(x, 0, sizeof(*x));
        snprintf(x->unique_id, sizeof(x->unique_id), "rf433_govee_%04x_battery", d.id);
        snprintf(x->device_id, sizeof(x->device_id), "%s", dv->id);
        snprintf(x->name, sizeof(x->name), "Battery");
        x->domain = "sensor";
        x->device_class = "battery";
        x->state_class = "measurement";
        x->unit = "%";
        x->entity_category = "diagnostic";
    }
    x = &e[n++];
    memset(x, 0, sizeof(*x));
    snprintf(x->unique_id, sizeof(x->unique_id), "rf433_govee_%04x_rssi", d.id);
    snprintf(x->device_id, sizeof(x->device_id), "%s", dv->id);
    snprintf(x->name, sizeof(x->name), "Signal strength");
    x->domain = "sensor";
    x->device_class = "signal_strength";
    x->state_class = "measurement";
    x->unit = "dBm";
    x->entity_category = "diagnostic";
    return n;
}

static bool p_state(void *ctx, const char *uid, char *st, size_t len, cJSON *attrs)
{
    unsigned id;
    char what[12];
    if (sscanf(uid, "rf433_govee_%4x_%11s", &id, what) != 2) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const govee_dev_t *d = NULL;
    for (int i = 0; i < s_ngovee; i++)
        if (s_govee[i].id == id) d = &s_govee[i];
    bool ok = d != NULL;
    if (d && !strcmp(what, "wet")) {
        snprintf(st, len, "%s", d->wet < 0 ? "unknown" : d->wet ? "on" : "off");
        if (attrs && d->event[0]) cJSON_AddStringToObject(attrs, "last_event", d->event);
    } else if (d && !strcmp(what, "open")) {
        /* it says only "opened": shown open for a minute */
        bool open = d->at && (int64_t)time(NULL) - d->at < 60;
        snprintf(st, len, "%s", open ? "on" : "off");
    } else if (d && !strcmp(what, "battery")) {
        if (d->battery < 0) snprintf(st, len, "unknown");
        else snprintf(st, len, "%d", d->battery);
    } else if (d && !strcmp(what, "rssi")) {
        if (d->rssi <= -127) snprintf(st, len, "unknown");
        else snprintf(st, len, "%d", d->rssi);
    } else {
        ok = false;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

static hub_result_t p_service(void *ctx, const char *uid, const char *svc, const cJSON *data)
{
    return HUB_ERR_NOT_SUPPORTED; /* nothing to send them: they only talk */
}

static const hub_provider_t s_provider = {.prefix = "rf433_", .device_count = p_count, .device = p_device,
                                          .state = p_state, .service = p_service};

const hub_provider_t *rf433_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_govee) s_govee = heap_caps_calloc(MAX_GOVEE, sizeof(govee_dev_t), MALLOC_CAP_SPIRAM);
    if (s_govee && s_lock) govee_load();
    return &s_provider;
}

#define RF_GLITCH_US 100   /* shorter: a glitch, merged into the pulses around it */
#define RF_MIN_PULSE 150   /* carrier pulses shorter than this are chatter: segment ends */
#define RF_RESET_US 10000  /* a gap longer than this ends a segment */
#define RF_LONG_LOW 6000   /* no carrier pulse is this long: a pulse this long is a gap */

EXT_RAM_BSS_ATTR static int16_t s_p[1024]; /* only the listen task uses these */
EXT_RAM_BSS_ATTR static uint8_t s_bits[512];

static bool near_w(int w, int c) { return c > 0 && abs(w - c) * 10 <= c * 3; }

static void store_signal(const char *mod, const char *hex, int bits_total, int peak, const int16_t *p,
                         int np, int s_us, int l_us, int g_us)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_total++;
    /* the same thing again within 3 s (a repeat of one transmission) */
    int last = (s_sig_next + MAX_SIG - 1) % MAX_SIG;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (s_nsig && !strcmp(s_sig[last].hex, hex) && now - s_sig[last].up_ms < 3000) {
        s_sig[last].repeats++;
        if (peak > s_sig[last].rssi) s_sig[last].rssi = (int8_t)peak;
        xSemaphoreGive(s_lock);
        return;
    }
    rfsig_t *g = &s_sig[s_sig_next];
    memset(g, 0, sizeof(*g));
    g->unix_at = time(NULL) > 1700000000 ? (int64_t)time(NULL) : 0;
    g->up_ms = now;
    g->rssi = (int8_t)peak;
    g->floor = (int8_t)(s_floor10 / 10);
    g->pulses = (uint16_t)np;
    snprintf(g->mod, sizeof(g->mod), "%s", mod);
    g->short_us = (uint16_t)s_us;
    g->long_us = (uint16_t)l_us;
    g->gap_us = (uint16_t)g_us;
    snprintf(g->hex, sizeof(g->hex), "%s", hex);
    g->bits = (uint16_t)bits_total;
    s_sig_next = (s_sig_next + 1) % MAX_SIG;
    if (s_nsig < MAX_SIG) s_nsig++;
    s_nraw = np < MAX_RAW ? np : MAX_RAW;
    memcpy(s_raw, p, (size_t)s_nraw * sizeof(int16_t));
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "433 MHz: %s, %d bits, %d dBm: %s", mod, bits_total, peak, hex);
}

/* one segment of pulses (starts with a carrier pulse): true if it decoded */
static bool analyze_seg(const int16_t *p, int np, int peak)
{
    for (int pass = 0; pass < 2; pass++) {
        if (np < 24) return false;
        clusters_t hi = {0}, lo = {0};
        for (int i = 0; i < np; i++) {
            int w = abs(p[i]);
            if (p[i] > 0) cluster_add(&hi, w);
            else if (w < RF_RESET_US) cluster_add(&lo, w);
        }
        int hs, hl, nhs, nhl, ls, ll, nls, nll;
        two_main(&hi, &hs, &hl, &nhs, &nhl);
        two_main(&lo, &ls, &ll, &nls, &nll);
        /* a second width only counts if it is common (not a handful of row gaps or strays) */
        int nhmax = nhs > nhl ? nhs : nhl, nlmax = nls > nll ? nls : nll;
        if (nhl * 8 < nhmax || nhs * 8 < nhmax) { if (nhs < nhl) { hs = hl; nhs = nhl; } hl = 0; nhl = 0; }
        if (nll * 8 < nlmax || nls * 8 < nlmax) { if (nls < nll) { ls = ll; nls = nll; } ll = 0; nll = 0; }
        int gmax = ll > ls ? ll : ls; /* longest data gap */
        int row_gap = gmax * 16 / 10;
        if (row_gap < 1000) row_gap = 1000;
        /* trim pulses at both ends that fit no main width (chatter stuck to the frame) */
        int a = 0, b = np;
        while (a < b && !(p[a] > 0 && (near_w(p[a], hs) || near_w(p[a], hl)))) a++;
        while (b > a && !(p[b - 1] > 0 ? (near_w(p[b - 1], hs) || near_w(p[b - 1], hl))
                                         : (near_w(-p[b - 1], ls) || near_w(-p[b - 1], ll)))) b--;
        if (pass == 0 && (a > 0 || b < np)) { p += a; np = b - a; continue; } /* re-cluster once */
        p += a;
        np = b - a;
        if (np < 24) return false;
        /* regular: 90% of pulses on a main width (gaps past the row limit allowed) */
        int good = 0;
        for (int i = 0; i < np; i++) {
            int w = abs(p[i]);
            if (p[i] > 0 ? (near_w(w, hs) || near_w(w, hl)) : (near_w(w, ls) || near_w(w, ll) || w > row_gap)) good++;
        }
        if (good * 10 < np * 9) return false;
        const char *mod;
        int nb = 0, s_us = hs, l_us = hl, g_us = ls;
        if (hl && hl > hs * 3 / 2) {
            /* pulse width: short pulse = 1, long = 0 (rtl_433's OOK_PWM) */
            mod = "PWM";
            int thr = (hs + hl) / 2;
            for (int i = 0; i < np && nb < 511; i++) {
                if (p[i] > 0) s_bits[nb++] = p[i] < thr ? 1 : 0;
                else if (-p[i] > row_gap && nb && s_bits[nb - 1] != 2) s_bits[nb++] = 2; /* row break */
            }
        } else if (ll && ll > ls * 3 / 2 && !hl) {
            /* pulse position: short gap = 0, long gap = 1 (rtl_433's OOK_PPM) */
            mod = "PPM";
            int thr = (ls + ll) / 2;
            l_us = ll;
            for (int i = 0; i < np && nb < 511; i++) {
                if (p[i] > 0) continue;
                int w = -p[i];
                if (w > row_gap) { if (nb && s_bits[nb - 1] != 2) s_bits[nb++] = 2; continue; }
                s_bits[nb++] = w < thr ? 0 : 1;
            }
        } else {
            /* one width each way (Manchester / NRZ): the levels, one bit per short width */
            mod = "NRZ";
            int unit = hs < ls || !ls ? hs : ls;
            if (unit < 50) unit = 50;
            for (int i = 0; i < np && nb < 500; i++) {
                int w = abs(p[i]);
                if (p[i] < 0 && w > row_gap && w > unit * 8) { if (nb && s_bits[nb - 1] != 2) s_bits[nb++] = 2; continue; }
                int k = (w + unit / 2) / unit;
                for (int j = 0; j < k && nb < 500; j++) s_bits[nb++] = p[i] > 0;
            }
            l_us = 0;
        }
        /* rows -> hex, "/" between rows; drop rows under 8 bits */
        char hex[120];
        size_t k = 0;
        int bits_total = 0, start = 0, maxrow = 0;
        for (int i = 0; i <= nb; i++) {
            if (i < nb && s_bits[i] != 2) continue;
            int len = i - start;
            if (len >= 8 && k + 4 < sizeof(hex)) {
                if (k) hex[k++] = '/';
                bits_to_hex(s_bits + start, len, hex + k, sizeof(hex) - k);
                k = strlen(hex);
                bits_total += len;
                if (len > maxrow) maxrow = len;
            }
            start = i + 1;
        }
        hex[k] = 0;
        if (maxrow < 16) return false; /* no real frame here is under 16 bits a row */
        store_signal(mod, hex, bits_total, peak, p, np, s_us, l_us, g_us);
        return true;
    }
    return false;
}

static void analyze(const uint32_t *t, int n, int level0, int peak)
{
    (void)level0;
    int np = 0;
    for (int i = 0; i + 1 < n && np < 1024; i++) {
        int w = (int)(t[i + 1] - t[i]);
        if (w > 32000) w = 32000;
        int high = (int)(t[i] & 1u);
        /* no carrier pulse lasts 6 ms: a level misread in a glitch; it is a gap */
        if (high && w > RF_LONG_LOW) high = 0;
        if (w < RF_GLITCH_US) {
            /* a glitch: the pulse before carries on through it and the next one */
            int nxt = (i + 2 < n) ? (int)(t[i + 2] - t[i + 1]) : 0;
            if (np > 0) {
                int s = abs(s_p[np - 1]) + w + nxt;
                s_p[np - 1] = (int16_t)((s_p[np - 1] > 0 ? 1 : -1) * (s > 32000 ? 32000 : s));
            }
            i++;
            continue;
        }
        s_p[np++] = (int16_t)(high ? w : -w);
    }
    bool weak = peak * 10 < s_floor10 + 90; /* rtl_433_ESP: 9 dB over the average */
    if (np < 24 || weak) {
        s_noise++;
        return;
    }
    govee_msg_t gm;
    if (govee_decode_pulses(s_p, np, 2, &gm)) govee_seen(&gm, peak);
    /* segments: runs of plausible pulses between chatter and long gaps; each starts on a carrier pulse */
    bool found = false;
    int start = -1;
    for (int i = 0; i <= np; i++) {
        bool ok = i < np && (s_p[i] > 0 ? s_p[i] >= RF_MIN_PULSE : -s_p[i] < RF_RESET_US);
        if (ok && start < 0 && s_p[i] > 0) start = i;
        if (!ok && start >= 0) {
            if (i - start >= 24 && analyze_seg(s_p + start, i - start, peak)) found = true;
            start = -1;
        }
    }
    if (!found) s_noise++;
}

#define BURST_MAX 2048
static uint32_t *s_burst;

static void listen_task(void *arg)
{
    int nb = 0, peak = -128, level0 = 0;
    uint32_t last_edge_us = 0, polls = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2));
        int r = cc_rssi();
        s_last_rssi = r;
        if (++polls % 5000 == 0) { /* every ~10 s: still receiving? (and recalibrate every ~30 min) */
            if (cc_status2(0x35) != 0x0D || polls % 900000 == 0) {
                cc_strobe(0x36);
                cc_strobe(0x34);
            }
        }
        uint32_t head = s_head;
        if (head - s_tail > RING) s_tail = head - RING; /* overrun: drop the oldest */
        while (s_tail != head) {
            uint32_t t = s_ring[s_tail & (RING - 1)];
            s_tail++;
            if (nb == 0) {
                level0 = (int)(t & 1u);
                peak = r;
            }
            if (nb < BURST_MAX) s_burst[nb++] = t;
            last_edge_us = t;
        }
        if (nb) {
            if (r > peak) peak = r;
            uint32_t now = (uint32_t)esp_timer_get_time();
            if (now - last_edge_us > 12000 || nb >= BURST_MAX) {
                analyze(s_burst, nb, level0, peak);
                nb = 0;
            }
        } else {
            s_floor10 = (s_floor10 * 31 + r * 10) / 32; /* quiet: the noise floor */
        }
    }
}

bool rf433_running(void) { return s_running; }

esp_err_t rf433_start(void)
{
    s_spi = xSemaphoreCreateMutex();
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    pin_out(RF433_CSN, 1);
    pin_out(RF433_SCK, 0);
    pin_out(RF433_MOSI, 0);
    gpio_reset_pin(RF433_MISO);
    gpio_set_direction(RF433_MISO, GPIO_MODE_INPUT);
    gpio_set_pull_mode(RF433_MISO, GPIO_PULLUP_ONLY);
    uint8_t ver = cc_status(0x31), part = cc_status(0x30);
    if (ver != 0x14 && ver != 0x04 && ver != 0x17 && ver != 0x18) {
        ESP_LOGI(TAG, "no CC1101 (version 0x%02x)", ver);
        gpio_reset_pin(RF433_CSN);
        gpio_reset_pin(RF433_SCK);
        gpio_reset_pin(RF433_MOSI);
        return ESP_ERR_NOT_FOUND;
    }
    s_ring = heap_caps_malloc(RING * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    s_burst = heap_caps_malloc(BURST_MAX * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    s_sig = heap_caps_calloc(MAX_SIG, sizeof(rfsig_t), MALLOC_CAP_SPIRAM);
    s_raw = heap_caps_malloc(MAX_RAW * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!s_govee) s_govee = heap_caps_calloc(MAX_GOVEE, sizeof(govee_dev_t), MALLOC_CAP_SPIRAM);
    if (!s_ring || !s_burst || !s_sig || !s_raw || !s_govee) return ESP_ERR_NO_MEM;
    cc_setup();
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_reset_pin(RF433_GDO0);
    gpio_set_direction(RF433_GDO0, GPIO_MODE_INPUT);
    gpio_set_pull_mode(RF433_GDO0, GPIO_FLOATING);
    esp_err_t e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return e;
    int level = gpio_get_level(RF433_GDO0);
    gpio_set_intr_type(RF433_GDO0, GPIO_INTR_ANYEDGE);
    gpio_isr_handler_add(RF433_GDO0, edge_isr, NULL);
    gpio_intr_enable(RF433_GDO0);
    /* internal stack: small, never writes flash */
    if (xTaskCreate(listen_task, "rf433", 4096, (void *)(intptr_t)level, 3, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    s_running = true;
    ESP_LOGI(TAG, "CC1101 (version 0x%02x, part 0x%02x) listening on 433.92 MHz", ver, part);
    return ESP_OK;
}

cJSON *rf433_json(bool raw)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "running", s_running);
    if (!s_running) return o;
    cJSON_AddNumberToObject(o, "rssi_dbm", s_last_rssi);
    cJSON_AddNumberToObject(o, "noise_floor_dbm", s_floor10 / 10);
    cJSON_AddStringToObject(o, "state", cc_status2(0x35) == 0x0D ? "receiving" : "not receiving");
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON_AddNumberToObject(o, "signals_total", s_total);
    cJSON_AddNumberToObject(o, "noise_bursts", s_noise);
    cJSON *a = cJSON_AddArrayToObject(o, "signals");
    for (int i = 0; i < s_nsig; i++) {
        const rfsig_t *g = &s_sig[(s_sig_next + MAX_SIG - 1 - i) % MAX_SIG]; /* newest first */
        cJSON *x = cJSON_CreateObject();
        if (g->unix_at) cJSON_AddNumberToObject(x, "at", (double)g->unix_at);
        cJSON_AddNumberToObject(x, "uptime_s", g->up_ms / 1000);
        cJSON_AddStringToObject(x, "modulation", g->mod);
        cJSON_AddNumberToObject(x, "bits", g->bits);
        cJSON_AddStringToObject(x, "hex", g->hex);
        cJSON_AddNumberToObject(x, "rssi_dbm", g->rssi);
        cJSON_AddNumberToObject(x, "floor_dbm", g->floor);
        cJSON_AddNumberToObject(x, "pulses", g->pulses);
        cJSON_AddNumberToObject(x, "repeats", g->repeats);
        cJSON_AddNumberToObject(x, "short_us", g->short_us);
        cJSON_AddNumberToObject(x, "long_us", g->long_us);
        cJSON_AddNumberToObject(x, "gap_us", g->gap_us);
        cJSON_AddItemToArray(a, x);
    }
    cJSON *gv = cJSON_AddArrayToObject(o, "govee");
    for (int i = 0; i < s_ngovee; i++) {
        const govee_dev_t *d = &s_govee[i];
        cJSON *x = cJSON_CreateObject();
        char id[8];
        snprintf(id, sizeof(id), "%04x", d->id);
        cJSON_AddStringToObject(x, "id", id);
        cJSON_AddStringToObject(x, "kind", d->contact ? "door contact" : "water leak");
        cJSON_AddNumberToObject(x, "format", d->ver);
        if (d->wet >= 0) cJSON_AddBoolToObject(x, "wet", d->wet);
        if (d->battery >= 0) cJSON_AddNumberToObject(x, "battery", d->battery);
        cJSON_AddStringToObject(x, "last_event", d->event);
        cJSON_AddNumberToObject(x, "rssi_dbm", d->rssi);
        if (d->at) cJSON_AddNumberToObject(x, "at", (double)d->at);
        cJSON_AddNumberToObject(x, "messages", d->count);
        cJSON_AddItemToArray(gv, x);
    }
    if (raw && s_nraw) {
        cJSON *r = cJSON_AddArrayToObject(o, "latest_pulses_us");
        for (int i = 0; i < s_nraw; i++) cJSON_AddItemToArray(r, cJSON_CreateNumber(s_raw[i]));
    }
    xSemaphoreGive(s_lock);
    return o;
}
