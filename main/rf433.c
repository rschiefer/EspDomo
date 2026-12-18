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
#include "rf_davis.h"
#include "rf_share.h"
#include "rf_mc.h"
#include "rf_ft0203.h"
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

/* 433.92 MHz OOK, the demodulated data on GDO0 (async serial). Every register the Davis set
 * changes is here too, so switching back needs no reset. */
static const uint8_t k433[][2] = {
    {0x00, 0x2E}, /* IOCFG2: off */
    {0x02, 0x0D}, /* IOCFG0: async serial data out */
    {0x03, 0x47},
    {0x04, 0xD3}, {0x05, 0x91}, {0x06, 0xFF}, {0x07, 0x04}, /* defaults (unused in async mode) */
    {0x08, 0x32}, /* PKTCTRL0: async serial, infinite */
    {0x0A, 0x00},
    {0x0B, 0x06}, {0x0C, 0x00},
    {0x0D, 0x10}, {0x0E, 0xB0}, {0x0F, 0x71}, /* 433.92 MHz (26 MHz crystal) */
    {0x10, 0x57}, /* 325 kHz receive bandwidth */
    {0x11, 0x93},
    {0x12, 0x30}, /* ASK/OOK, no sync */
    {0x13, 0x22}, {0x14, 0xF8}, {0x15, 0x47}, {0x16, 0x07}, {0x17, 0x30},
    {0x18, 0x18},
    {0x19, 0x16}, {0x1A, 0x6C},
    {0x1B, 0xC7}, {0x1C, 0x40}, {0x1D, 0xB2}, /* AGC: less gain, 12 dB OOK boundary (rtl_433_ESP) */
    {0x21, 0xB6}, {0x22, 0x11}, /* FREND1 0xB6 above 101 kHz bandwidth (TI DN022) */
    {0x23, 0xE9}, {0x24, 0x2A}, {0x25, 0x00}, {0x26, 0x1F},
    {0x2C, 0x81}, {0x2D, 0x35}, {0x2E, 0x09},
};

static void cc_load(const uint8_t (*regs)[2], size_t n)
{
    for (size_t i = 0; i < n; i++) cc_write(regs[i][0], regs[i][1]);
}

static void cc_setup(void)
{
    cc_strobe(0x30); /* SRES */
    vTaskDelay(pdMS_TO_TICKS(5));
    cc_load(k433, sizeof(k433) / sizeof(k433[0]));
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
/* the last few whole bursts that held a signal, as heard (before cutting into segments): to work
 * out a sensor the hub does not know yet */
#define RAWB_KEEP 6
#define RAWB_MAX 700
typedef struct {
    int64_t unix_at;
    uint32_t up_ms;
    int8_t rssi;
    uint16_t n;
    int16_t p[RAWB_MAX];
} rawburst_t;
static rawburst_t *s_rawb;
static int s_nrawb, s_rawb_next;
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

static int s_share_id; /* the Davis station shared with: below */
static int davis_device(hub_device_t *dv, hub_entity_t *e, int max);
static bool davis_state(const char *uid, char *st, size_t len);

/* ---- The Cotech FT0203 anemometer (433.92 MHz, Manchester, every 16 s): the first one heard is
 * added; another id takes its place only once the old one has been quiet for a day (its id changes
 * when its batteries do). ---- */
typedef struct {
    int64_t at;
    uint32_t frames;
    int8_t rssi;
    ft0203_msg_t m;
} wind_state_t;
static int s_wind_id; /* saved; 0 = none yet */
static wind_state_t s_wind;
static int64_t s_wind_told;

static void wind_dev_id(int id, char *out, size_t len) { snprintf(out, len, "rf433_wind_%d", id); }

static void wind_save_fn(zw_ctrl_t *c, void *arg)
{
    char v[8];
    snprintf(v, sizeof(v), "%d", (int)(intptr_t)arg);
    storage_set_str(NS, "ft0203", v);
}

static void wind_heard(const uint8_t *bits, int n, int peak)
{
    ft0203_msg_t m;
    if (!ft0203_find(bits, n, &m)) return;
    int64_t now = esp_timer_get_time();
    int64_t unix_now = time(NULL) > 1700000000 ? (int64_t)time(NULL) : 0;
    bool is_new = false, tell = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (m.id != s_wind_id && (!s_wind_id || !s_wind.at || (unix_now && unix_now - s_wind.at > 86400))) {
        s_wind_id = m.id;
        memset(&s_wind, 0, sizeof(s_wind));
        is_new = true;
    }
    if (m.id == s_wind_id) {
        s_wind.m = m;
        s_wind.at = unix_now;
        s_wind.frames++;
        s_wind.rssi = (int8_t)peak;
        if (is_new || !s_wind_told || now - s_wind_told > 15000000) {
            tell = true;
            s_wind_told = now;
        }
    }
    xSemaphoreGive(s_lock);
    if (is_new) {
        zw_driver_post(wind_save_fn, (void *)(intptr_t)m.id);
        ESP_LOGI(TAG, "anemometer (Cotech FT0203) %d heard (%d dBm): added", m.id, peak);
    }
    if (tell) {
        char dev[24];
        wind_dev_id(m.id, dev, sizeof(dev));
        zw_driver_provider_changed(dev, is_new ? ZW_PROVIDER_DEVICE : ZW_PROVIDER_STATES);
    }
}

static const struct {
    const char *key, *name, *domain, *dclass, *sclass, *unit;
    bool diag;
} k_wind[] = {
    {"wind", "Wind speed", "sensor", "wind_speed", "measurement", "mph", false},
    {"gust", "Wind gust", "sensor", "wind_speed", "measurement", "mph", false},
    {"direction", "Wind direction", "sensor", NULL, "measurement", "°", false},
    {"battery", "Battery", "binary_sensor", "battery", NULL, NULL, true},
    {"rssi", "Signal strength", "sensor", "signal_strength", "measurement", "dBm", true},
};
#define N_WIND (int)(sizeof(k_wind) / sizeof(k_wind[0]))

static int wind_device(hub_device_t *dv, hub_entity_t *e, int max)
{
    int id = s_wind_id;
    if (!id || max < N_WIND) return -1;
    memset(dv, 0, sizeof(*dv));
    wind_dev_id(id, dv->id, sizeof(dv->id));
    snprintf(dv->name, sizeof(dv->name), "Anemometer");
    snprintf(dv->manufacturer, sizeof(dv->manufacturer), "Cotech");
    snprintf(dv->model, sizeof(dv->model), "FT0203 / 18-3676 anemometer, id %d (433 MHz)", id);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    dv->tracked = true;
    dv->last_seen = s_wind.at;
    dv->responding = s_wind.at && (int64_t)time(NULL) - s_wind.at < 600;
    xSemaphoreGive(s_lock);
    for (int i = 0; i < N_WIND; i++) {
        hub_entity_t *x = &e[i];
        memset(x, 0, sizeof(*x));
        snprintf(x->unique_id, sizeof(x->unique_id), "rf433_wind_%d_%s", id, k_wind[i].key);
        snprintf(x->device_id, sizeof(x->device_id), "%s", dv->id);
        snprintf(x->name, sizeof(x->name), "%s", k_wind[i].name);
        x->domain = k_wind[i].domain;
        x->device_class = k_wind[i].dclass;
        x->state_class = k_wind[i].sclass;
        x->unit = k_wind[i].unit;
        if (k_wind[i].diag) x->entity_category = "diagnostic";
    }
    return N_WIND;
}

static bool wind_state(const char *uid, char *st, size_t len)
{
    int id;
    char what[16];
    if (sscanf(uid, "rf433_wind_%d_%15s", &id, what) != 2) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = true, have = id == s_wind_id && s_wind.frames > 0;
    const ft0203_msg_t *m = &s_wind.m;
    if (!strcmp(what, "wind")) {
        if (have) snprintf(st, len, "%.1f", m->avg_ms * 2.23694f);
    } else if (!strcmp(what, "gust")) {
        if (have) snprintf(st, len, "%.1f", m->gust_ms * 2.23694f);
    } else if (!strcmp(what, "direction")) {
        if (have) snprintf(st, len, "%d", m->dir);
    } else if (!strcmp(what, "battery")) {
        if (have) snprintf(st, len, "%s", m->battery_ok ? "off" : "on");
    } else if (!strcmp(what, "rssi")) {
        if (have) snprintf(st, len, "%d", s_wind.rssi);
    } else {
        ok = false;
    }
    xSemaphoreGive(s_lock);
    if (ok && !have) snprintf(st, len, "unknown");
    return ok;
}

static int p_count(void *ctx) { return s_ngovee + (s_share_id ? 1 : 0) + (s_wind_id ? 1 : 0); }

static int p_device(void *ctx, int i, hub_device_t *dv, hub_entity_t *e, int max)
{
    if (i >= s_ngovee) {
        int k = i - s_ngovee;
        if (s_share_id) {
            if (k == 0) return davis_device(dv, e, max);
            k--;
        }
        return k == 0 && s_wind_id ? wind_device(dv, e, max) : -1;
    }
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
    if (!strncmp(uid, "rf433_davis_", 12)) return davis_state(uid, st, len);
    if (!strncmp(uid, "rf433_wind_", 11)) return wind_state(uid, st, len);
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
    char v[4];
    if (storage_get_str(NS, "davis", v, sizeof(v)) == ESP_OK && atoi(v) >= 1 && atoi(v) <= 8) s_share_id = atoi(v);
    char w[8];
    if (storage_get_str(NS, "ft0203", w, sizeof(w)) == ESP_OK && atoi(w) > 0 && atoi(w) < 2048) s_wind_id = atoi(w);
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
        int nb = 0, s_us = hs, l_us = hl, g_us = ls, unit = 0;
        if (rf_mc_looks(hs, hl, ls, ll, &unit)) {
            /* both ways one and two half-bits: Manchester (Oregon, Ambient, Cotech/Sainlogic...) */
            mod = "Manchester";
            nb = rf_mc_decode(p, np, unit, row_gap, s_bits, 511);
            wind_heard(s_bits, nb, peak);
            s_us = unit;
            l_us = 2 * unit;
            g_us = unit;
        } else if (hl && hl > hs * 3 / 2) {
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
    if (!found) {
        s_noise++;
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    rawburst_t *rb = &s_rawb[s_rawb_next];
    rb->unix_at = time(NULL) > 1700000000 ? (int64_t)time(NULL) : 0;
    rb->up_ms = (uint32_t)(esp_timer_get_time() / 1000);
    rb->rssi = (int8_t)peak;
    rb->n = (uint16_t)(np < RAWB_MAX ? np : RAWB_MAX);
    memcpy(rb->p, s_p, rb->n * sizeof(int16_t));
    s_rawb_next = (s_rawb_next + 1) % RAWB_KEEP;
    if (s_nrawb < RAWB_KEEP) s_nrawb++;
    xSemaphoreGive(s_lock);
}

#define BURST_MAX 2048

/* ---- The Davis weather station: the radio shares its time between 433.92 MHz and the station's
 * 915 MHz packets (GFSK 19.2 kbit/s, sync 0xCB89, 10 bytes + RSSI/LQI appended). rf_share.c
 * decides when: a short window around each expected packet once it is following the station, bursts
 * while searching. A search can also be asked for by hand (915 MHz only, for a while). ---- */

#define DAVIS_LOG 40
typedef struct {
    int64_t unix_at;
    uint32_t up_ms;
    uint8_t ch;
    int8_t rssi;
    bool ok;
    uint8_t raw[DAVIS_PACKET];
} davis_pkt_t;
typedef struct {
    bool seen;
    int64_t at;
    uint32_t packets;
    int8_t rssi;
    bool low_battery;
    int wind_mph, wind_dir, gust_mph, rain_tips, last_tips;
    uint32_t rain_total; /* tips since the hub started (the station's count wraps at 128) */
    float temp_f, humidity, rain_rate, supercap_v;
    bool has_temp, has_hum, has_rain, has_gust, has_rate, has_cap;
} davis_station_t;

static davis_pkt_t *s_dpk;
static int s_ndpk, s_dpk_next;
static davis_station_t s_dst[8];
static rfs_t s_rfs;                        /* the listen task's */
static rfs_band_t s_band = RFS_433;
static int s_share_id;                     /* the station shared with (saved), 0 = none */
static volatile int s_req_share = -1;      /* asked: 0 stop sharing, 1-8 share with that station */
static volatile uint32_t s_req_force_s;    /* asked: a search by hand, seconds */
static volatile int s_req_ch = -1;
static volatile bool s_req_loose, s_req_stop;
static bool s_davis_loose;
static int s_davis_ch = -1;
static uint32_t s_davis_syncs, s_davis_good;
static int s_davis_best = -128; /* strongest packet start heard, good or not */
static int64_t s_davis_told;    /* when the hub was last told the readings changed */

static void cc_read_fifo(uint8_t *out, int n)
{
    xSemaphoreTake(s_spi, portMAX_DELAY);
    gpio_set_level(RF433_CSN, 0);
    int64_t t = esp_timer_get_time();
    while (gpio_get_level(RF433_MISO) && esp_timer_get_time() - t < 1000) {}
    xfer(0xFF); /* RX FIFO, burst read */
    for (int i = 0; i < n; i++) out[i] = xfer(0);
    esp_rom_delay_us(1);
    gpio_set_level(RF433_CSN, 1);
    xSemaphoreGive(s_spi);
}

static void davis_tune(int ch)
{
    cc_strobe(0x36); /* SIDLE */
    cc_write(0x0D, davis_freq_us[ch][0]);
    cc_write(0x0E, davis_freq_us[ch][1]);
    cc_write(0x0F, davis_freq_us[ch][2]);
    cc_strobe(0x3A); /* SFRX */
    cc_strobe(0x34); /* SRX (calibrates first) */
    s_davis_ch = ch;
}

/* as CC1101-Weather-Receiver (SmartRF Studio values, 26 MHz crystal); no reset: a switch is quick */
static void band_davis(int ch)
{
    gpio_intr_disable(RF433_GDO0);
    cc_strobe(0x36);
    const uint8_t regs[][2] = {
        {0x00, 0x2E}, {0x02, 0x2E},            /* GDO pins unused: polled */
        {0x03, 0x47},
        {0x04, 0xCB}, {0x05, 0x89},            /* sync word */
        {0x06, DAVIS_PACKET},                  /* fixed length */
        {0x07, 0x04},                          /* append RSSI and LQI, no address check */
        {0x08, 0x00},                          /* fixed length, no CRC (Davis has its own), no whitening */
        {0x0A, 0x00},
        {0x0B, 0x06}, {0x0C, 0x00},
        {0x10, 0xC9}, {0x11, 0x83},            /* 101.6 kHz bandwidth, 19.19 kbit/s */
        {0x12, (uint8_t)(s_davis_loose ? 0x11 : 0x12)}, /* GFSK, sync 16/16 (loose: 15/16) */
        {0x13, 0x22}, {0x14, 0xF8},
        {0x15, 0x24},                          /* 9.5 kHz deviation */
        {0x16, 0x07}, {0x17, 0x3C},            /* after a packet: stay in receive */
        {0x18, 0x18},                          /* calibrate from idle to receive */
        {0x19, 0x36}, {0x1A, 0x6C},
        {0x1B, 0x43}, {0x1C, 0x40}, {0x1D, 0x91},
        {0x21, 0x56}, {0x22, 0x10},
        {0x23, 0xE9}, {0x24, 0x2A}, {0x25, 0x00}, {0x26, 0x1F},
        {0x2C, 0x81}, {0x2D, 0x35}, {0x2E, 0x09},
    };
    cc_load(regs, sizeof(regs) / sizeof(regs[0]));
    davis_tune(ch);
}

static void band_433(void)
{
    cc_strobe(0x36);
    cc_load(k433, sizeof(k433) / sizeof(k433[0]));
    cc_strobe(0x3A);
    cc_strobe(0x34);
    s_davis_ch = -1;
    s_tail = s_head;
    gpio_intr_enable(RF433_GDO0);
}

static void davis_dev_id(int id, char *out, size_t len) { snprintf(out, len, "rf433_davis_%d", id); }

static void davis_save_fn(zw_ctrl_t *c, void *arg)
{
    char v[4];
    snprintf(v, sizeof(v), "%d", (int)(intptr_t)arg);
    storage_set_str(NS, "davis", v);
}

static void davis_packet(const uint8_t *p, int64_t now)
{
    int rssi = (int8_t)p[DAVIS_PACKET] / 2 - 74;
    davis_msg_t m;
    bool ok = davis_parse(p, &m);
    bool tell = false, is_new = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_davis_syncs++;
    if (rssi > s_davis_best) s_davis_best = rssi;
    davis_pkt_t *k = &s_dpk[s_dpk_next];
    s_dpk_next = (s_dpk_next + 1) % DAVIS_LOG;
    if (s_ndpk < DAVIS_LOG) s_ndpk++;
    k->unix_at = time(NULL) > 1700000000 ? (int64_t)time(NULL) : 0;
    k->up_ms = (uint32_t)(now / 1000);
    k->ch = (uint8_t)s_davis_ch;
    k->rssi = (int8_t)rssi;
    k->ok = ok;
    memcpy(k->raw, p, DAVIS_PACKET);
    if (ok) {
        s_davis_good++;
        davis_station_t *d = &s_dst[m.id - 1];
        if (!d->seen) d->last_tips = -1;
        d->seen = true;
        d->at = k->unix_at;
        d->packets++;
        d->rssi = (int8_t)rssi;
        d->low_battery = m.low_battery;
        d->wind_mph = m.wind_mph;
        if (m.wind_dir) d->wind_dir = m.wind_dir;
        if (m.has_temp) { d->has_temp = true; d->temp_f = m.temp_f; }
        if (m.has_hum) { d->has_hum = true; d->humidity = m.humidity; }
        if (m.has_rain) {
            if (d->last_tips >= 0) d->rain_total += (uint32_t)((m.rain_tips - d->last_tips) & 0x7F);
            d->last_tips = m.rain_tips;
            d->has_rain = true;
            d->rain_tips = m.rain_tips;
        }
        if (m.has_gust) { d->has_gust = true; d->gust_mph = m.gust_mph; }
        if (m.has_rate) { d->has_rate = true; d->rain_rate = m.rain_rate_inh; }
        if (m.has_cap) { d->has_cap = true; d->supercap_v = m.supercap_v; }
        if (m.id == s_share_id && (!s_davis_told || now - s_davis_told > 15000000)) {
            tell = true;
            s_davis_told = now;
        }
    }
    xSemaphoreGive(s_lock);
    if (!ok) return;
    if (!s_rfs.locked) ESP_LOGI(TAG, "Davis station %d heard on channel %d (%d dBm): following it", m.id, s_davis_ch, rssi);
    rfs_heard(&s_rfs, now, m.id, s_davis_ch);
    if (!s_share_id) { /* the first station found: share the radio with it from now on */
        s_share_id = m.id;
        s_rfs.on = true;
        s_rfs.id = m.id;
        zw_driver_post(davis_save_fn, (void *)(intptr_t)m.id);
        is_new = tell = true;
        ESP_LOGI(TAG, "sharing the radio with Davis station %d from now on", m.id);
    }
    if (tell) {
        char dev[24];
        davis_dev_id(s_share_id, dev, sizeof(dev));
        zw_driver_provider_changed(dev, is_new ? ZW_PROVIDER_DEVICE : ZW_PROVIDER_STATES);
    }
}

static void davis_poll(int64_t now)
{
    uint8_t rxb = cc_status2(0x3B);
    if (rxb & 0x80) { /* overflow */
        cc_strobe(0x36);
        cc_strobe(0x3A);
        cc_strobe(0x34);
        return;
    }
    int n = rxb & 0x7F;
    while (n >= DAVIS_PACKET + 2) {
        uint8_t p[DAVIS_PACKET + 2];
        cc_read_fifo(p, sizeof(p));
        davis_packet(p, now);
        n -= DAVIS_PACKET + 2;
    }
}

static esp_err_t davis_log(void)
{
    if (!s_dpk) s_dpk = heap_caps_calloc(DAVIS_LOG, sizeof(davis_pkt_t), MALLOC_CAP_SPIRAM);
    return s_dpk ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t rf433_davis_hunt(int minutes, int channel, bool loose)
{
    if (!s_running) return ESP_ERR_INVALID_STATE;
    if (minutes < 1 || minutes > 240 || channel >= DAVIS_CHANNELS) return ESP_ERR_INVALID_ARG;
    if (davis_log() != ESP_OK) return ESP_ERR_NO_MEM;
    s_req_ch = channel;
    s_req_loose = loose;
    s_req_force_s = (uint32_t)minutes * 60u;
    return ESP_OK;
}

void rf433_davis_stop(void) { s_req_stop = true; }

esp_err_t rf433_davis_share(bool on)
{
    if (!s_running) return ESP_ERR_INVALID_STATE;
    s_req_share = on ? (s_share_id ? s_share_id : 1) : 0;
    return ESP_OK;
}

static void add_hex(cJSON *o, const char *name, const uint8_t *b, int n)
{
    char h[2 * DAVIS_PACKET + 1];
    for (int i = 0; i < n; i++) snprintf(h + 2 * i, 3, "%02x", b[i]);
    cJSON_AddStringToObject(o, name, h);
}

cJSON *rf433_davis_json(void)
{
    cJSON *o = cJSON_CreateObject();
    int64_t now = esp_timer_get_time();
    rfs_t r = s_rfs; /* a copy: the listen task changes it (a torn read only misreports a number) */
    cJSON_AddBoolToObject(o, "sharing", r.on);
    if (s_share_id) cJSON_AddNumberToObject(o, "station", s_share_id);
    bool forced = now < r.force_until;
    cJSON_AddStringToObject(o, "mode", forced ? "searching by hand (915 MHz only)"
                                       : !r.on ? "off (433 MHz only)"
                                       : r.locked ? "following the station" : "searching");
    if (forced) cJSON_AddNumberToObject(o, "seconds_left", (double)((r.force_until - now) / 1000000));
    cJSON_AddStringToObject(o, "band_now", s_band == RFS_DAVIS ? "915 MHz" : "433.92 MHz");
    if (s_band == RFS_DAVIS) cJSON_AddNumberToObject(o, "channel", s_davis_ch);
    cJSON_AddNumberToObject(o, "percent_on_915", rfs_davis_pct(&r, now));
    cJSON_AddNumberToObject(o, "windows", r.windows);
    cJSON_AddNumberToObject(o, "caught", r.caught);
    cJSON_AddNumberToObject(o, "missed", r.missed);
    cJSON_AddNumberToObject(o, "given_to_433", r.yielded);
    cJSON_AddNumberToObject(o, "searches", r.searches);
    if (!r.locked && r.on) cJSON_AddNumberToObject(o, "searching_s", (double)((now - r.search_from) / 1000000));
    cJSON_AddBoolToObject(o, "loose", s_davis_loose);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON_AddNumberToObject(o, "packets", s_davis_syncs);
    cJSON_AddNumberToObject(o, "good", s_davis_good);
    if (s_davis_syncs) cJSON_AddNumberToObject(o, "strongest_dbm", s_davis_best);
    cJSON *st = cJSON_AddArrayToObject(o, "stations");
    for (int i = 0; i < 8; i++) {
        const davis_station_t *d = &s_dst[i];
        if (!d->seen) continue;
        cJSON *x = cJSON_CreateObject();
        cJSON_AddNumberToObject(x, "id", i + 1);
        if (d->at) cJSON_AddNumberToObject(x, "at", (double)d->at);
        cJSON_AddNumberToObject(x, "packets", d->packets);
        cJSON_AddNumberToObject(x, "rssi_dbm", d->rssi);
        cJSON_AddBoolToObject(x, "low_battery", d->low_battery);
        cJSON_AddNumberToObject(x, "wind_mph", d->wind_mph);
        cJSON_AddNumberToObject(x, "wind_dir", d->wind_dir);
        if (d->has_gust) cJSON_AddNumberToObject(x, "gust_mph", d->gust_mph);
        if (d->has_temp) cJSON_AddNumberToObject(x, "temp_f", (int)(d->temp_f * 10 + (d->temp_f < 0 ? -0.5f : 0.5f)) / 10.0);
        if (d->has_hum) cJSON_AddNumberToObject(x, "humidity", (int)(d->humidity * 10 + 0.5f) / 10.0);
        if (d->has_rain) {
            cJSON_AddNumberToObject(x, "rain_tips", d->rain_tips);
            cJSON_AddNumberToObject(x, "rain_in_since_start", d->rain_total / 100.0);
        }
        if (d->has_rate) cJSON_AddNumberToObject(x, "rain_rate_inh", (int)(d->rain_rate * 100 + 0.5f) / 100.0);
        if (d->has_cap) cJSON_AddNumberToObject(x, "supercap_raw_v", d->supercap_v); /* formula unverified */
        cJSON_AddItemToArray(st, x);
    }
    cJSON *a = cJSON_AddArrayToObject(o, "recent");
    for (int i = 0; i < s_ndpk && s_dpk; i++) {
        const davis_pkt_t *k = &s_dpk[(s_dpk_next + DAVIS_LOG - 1 - i) % DAVIS_LOG];
        cJSON *x = cJSON_CreateObject();
        if (k->unix_at) cJSON_AddNumberToObject(x, "at", (double)k->unix_at);
        cJSON_AddNumberToObject(x, "uptime_s", k->up_ms / 1000);
        cJSON_AddNumberToObject(x, "channel", k->ch);
        cJSON_AddNumberToObject(x, "rssi_dbm", k->rssi);
        cJSON_AddBoolToObject(x, "crc_ok", k->ok);
        uint8_t b[DAVIS_PACKET];
        for (int j = 0; j < DAVIS_PACKET; j++) b[j] = davis_reverse(k->raw[j]);
        add_hex(x, "bytes", b, DAVIS_PACKET);
        cJSON_AddItemToArray(a, x);
    }
    xSemaphoreGive(s_lock);
    return o;
}

/* ---- the station as a hub device ---- */

static const struct {
    const char *key, *name, *domain, *dclass, *sclass, *unit;
    bool diag;
} k_dv[] = {
    {"temperature", "Temperature", "sensor", "temperature", "measurement", "°F", false},
    {"humidity", "Humidity", "sensor", "humidity", "measurement", "%", false},
    {"wind", "Wind speed", "sensor", "wind_speed", "measurement", "mph", false},
    {"gust", "Wind gust", "sensor", "wind_speed", "measurement", "mph", false},
    {"direction", "Wind direction", "sensor", NULL, "measurement", "°", false},
    {"rain", "Rain", "sensor", "precipitation", "total_increasing", "in", false},
    {"rainrate", "Rain rate", "sensor", "precipitation_intensity", "measurement", "in/h", false},
    {"battery", "Battery", "binary_sensor", "battery", NULL, NULL, true},
    {"rssi", "Signal strength", "sensor", "signal_strength", "measurement", "dBm", true},
};
#define N_DV (int)(sizeof(k_dv) / sizeof(k_dv[0]))

static int davis_device(hub_device_t *dv, hub_entity_t *e, int max)
{
    int id = s_share_id;
    if (!id || max < N_DV) return -1;
    memset(dv, 0, sizeof(*dv));
    davis_dev_id(id, dv->id, sizeof(dv->id));
    snprintf(dv->name, sizeof(dv->name), "Weather station");
    snprintf(dv->manufacturer, sizeof(dv->manufacturer), "Davis Instruments");
    snprintf(dv->model, sizeof(dv->model), "Vantage Vue / Pro2 outdoor unit, id %d (915 MHz)", id);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    dv->tracked = true;
    dv->last_seen = s_dst[id - 1].at;
    dv->responding = s_dst[id - 1].at && (int64_t)time(NULL) - s_dst[id - 1].at < 600;
    xSemaphoreGive(s_lock);
    for (int i = 0; i < N_DV; i++) {
        hub_entity_t *x = &e[i];
        memset(x, 0, sizeof(*x));
        snprintf(x->unique_id, sizeof(x->unique_id), "rf433_davis_%d_%s", id, k_dv[i].key);
        snprintf(x->device_id, sizeof(x->device_id), "%s", dv->id);
        snprintf(x->name, sizeof(x->name), "%s", k_dv[i].name);
        x->domain = k_dv[i].domain;
        x->device_class = k_dv[i].dclass;
        x->state_class = k_dv[i].sclass;
        x->unit = k_dv[i].unit;
        if (k_dv[i].diag) x->entity_category = "diagnostic";
    }
    return N_DV;
}

static bool davis_state(const char *uid, char *st, size_t len)
{
    int id;
    char what[16];
    if (sscanf(uid, "rf433_davis_%d_%15s", &id, what) != 2 || id < 1 || id > 8) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const davis_station_t *d = &s_dst[id - 1];
    bool ok = true, have = d->seen;
    if (!strcmp(what, "temperature")) {
        if (have && d->has_temp) snprintf(st, len, "%.1f", d->temp_f); else have = false;
    } else if (!strcmp(what, "humidity")) {
        if (have && d->has_hum) snprintf(st, len, "%.1f", d->humidity); else have = false;
    } else if (!strcmp(what, "wind")) {
        if (have) snprintf(st, len, "%d", d->wind_mph);
    } else if (!strcmp(what, "gust")) {
        if (have && d->has_gust) snprintf(st, len, "%d", d->gust_mph); else have = false;
    } else if (!strcmp(what, "direction")) {
        if (have && d->wind_dir) snprintf(st, len, "%d", d->wind_dir); else have = false;
    } else if (!strcmp(what, "rain")) {
        if (have && d->has_rain) snprintf(st, len, "%.2f", d->rain_total / 100.0); else have = false;
    } else if (!strcmp(what, "rainrate")) {
        if (have && d->has_rate) snprintf(st, len, "%.2f", d->rain_rate); else have = false;
    } else if (!strcmp(what, "battery")) {
        if (have) snprintf(st, len, "%s", d->low_battery ? "on" : "off");
    } else if (!strcmp(what, "rssi")) {
        if (have) snprintf(st, len, "%d", d->rssi);
    } else {
        ok = false;
    }
    xSemaphoreGive(s_lock);
    if (ok && !have) snprintf(st, len, "unknown");
    return ok;
}

static uint32_t *s_burst;

static void listen_task(void *arg)
{
    int nb = 0, peak = -128, level0 = 0;
    uint32_t last_edge_us = 0, polls = 0;
    for (;;) {
        bool soon = s_band == RFS_DAVIS || (s_rfs.locked && s_rfs.expect - RFS_PRE_US - esp_timer_get_time() < 4000);
        vTaskDelay(pdMS_TO_TICKS(soon ? 1 : 2));
        int64_t now = esp_timer_get_time();
        /* what was asked for */
        if (s_req_share >= 0) {
            int id = s_req_share;
            s_req_share = -1;
            s_share_id = id;
            int64_t f = s_rfs.force_until;
            rfs_start(&s_rfs, id > 0, id, now);
            s_rfs.force_until = f;
            zw_driver_post(davis_save_fn, (void *)(intptr_t)id);
            if (id) ESP_LOGI(TAG, "sharing the radio with Davis station %d", id);
            else ESP_LOGI(TAG, "not sharing the radio any more: 433 MHz only");
        }
        if (s_req_force_s) {
            s_davis_loose = s_req_loose;
            if (s_req_ch >= 0) s_rfs.park_ch = s_req_ch;
            s_rfs.force_until = now + (int64_t)s_req_force_s * 1000000;
            s_req_force_s = 0;
            if (s_band == RFS_DAVIS) band_davis(s_rfs.park_ch); /* loose may have changed */
            ESP_LOGI(TAG, "looking for a Davis station on 915 MHz (433 MHz paused)");
        }
        if (s_req_stop) {
            s_req_stop = false;
            s_rfs.force_until = 0;
        }
        /* which band now */
        int ch = -1;
        rfs_band_t want = rfs_want(&s_rfs, now, s_band == RFS_433 && nb > 0, &ch);
        if (want != s_band) {
            if (want == RFS_DAVIS) {
                if (nb) { /* given no way (a search by hand, or too many give-ways): what came so far */
                    analyze(s_burst, nb, level0, peak);
                    nb = 0;
                }
                band_davis(ch);
            } else {
                band_433();
            }
            s_band = want;
        } else if (want == RFS_DAVIS && ch != s_davis_ch) {
            davis_tune(ch);
        }
        if (s_band == RFS_DAVIS) {
            s_last_rssi = cc_rssi();
            davis_poll(now);
            if (++polls % 2500 == 0 && cc_status2(0x35) != 0x0D) { /* not receiving: start again */
                cc_strobe(0x36);
                cc_strobe(0x3A);
                cc_strobe(0x34);
            }
            continue;
        }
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
            uint32_t tnow = (uint32_t)esp_timer_get_time();
            if (tnow - last_edge_us > 12000 || nb >= BURST_MAX) {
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
    s_rawb = heap_caps_calloc(RAWB_KEEP, sizeof(rawburst_t), MALLOC_CAP_SPIRAM);
    if (!s_govee) s_govee = heap_caps_calloc(MAX_GOVEE, sizeof(govee_dev_t), MALLOC_CAP_SPIRAM);
    if (!s_ring || !s_burst || !s_sig || !s_raw || !s_rawb || !s_govee) return ESP_ERR_NO_MEM;
    if (davis_log() != ESP_OK) return ESP_ERR_NO_MEM;
    rfs_start(&s_rfs, s_share_id > 0, s_share_id, esp_timer_get_time());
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
    int64_t now = esp_timer_get_time();
    bool forced = now < s_rfs.force_until;
    cJSON_AddStringToObject(o, "state", forced ? "paused: looking for a Davis station on 915 MHz"
                                      : s_band == RFS_DAVIS ? "receiving (on 915 MHz this moment)"
                                      : cc_status2(0x35) == 0x0D ? "receiving" : "not receiving");
    if (s_rfs.on) cJSON_AddNumberToObject(o, "percent_given_to_915", rfs_davis_pct(&s_rfs, now));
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
    if (s_wind_id) {
        cJSON *w = cJSON_AddObjectToObject(o, "anemometer");
        cJSON_AddStringToObject(w, "model", "Cotech FT0203 / 18-3676");
        cJSON_AddNumberToObject(w, "id", s_wind_id);
        cJSON_AddNumberToObject(w, "frames", s_wind.frames);
        if (s_wind.frames) {
            char hex[20];
            for (int i = 0; i < 9; i++) snprintf(hex + 2 * i, 3, "%02x", s_wind.m.b[i]);
            if (s_wind.at) cJSON_AddNumberToObject(w, "at", (double)s_wind.at);
            cJSON_AddNumberToObject(w, "wind_m_s", s_wind.m.avg_ms);
            cJSON_AddNumberToObject(w, "gust_m_s", s_wind.m.gust_ms);
            cJSON_AddNumberToObject(w, "direction", s_wind.m.dir);
            cJSON_AddBoolToObject(w, "battery_ok", s_wind.m.battery_ok);
            cJSON_AddNumberToObject(w, "rssi_dbm", s_wind.rssi);
            cJSON_AddStringToObject(w, "frame", hex);
        }
    }
    if (raw && s_nraw) {
        cJSON *r = cJSON_AddArrayToObject(o, "latest_pulses_us");
        for (int i = 0; i < s_nraw; i++) cJSON_AddItemToArray(r, cJSON_CreateNumber(s_raw[i]));
        cJSON *bs = cJSON_AddArrayToObject(o, "recent_bursts");
        for (int i = 0; i < s_nrawb; i++) {
            const rawburst_t *rb = &s_rawb[(s_rawb_next + RAWB_KEEP - 1 - i) % RAWB_KEEP]; /* newest first */
            cJSON *x = cJSON_CreateObject();
            if (rb->unix_at) cJSON_AddNumberToObject(x, "at", (double)rb->unix_at);
            cJSON_AddNumberToObject(x, "uptime_s", rb->up_ms / 1000);
            cJSON_AddNumberToObject(x, "rssi_dbm", rb->rssi);
            cJSON *pp = cJSON_AddArrayToObject(x, "pulses_us");
            for (int j = 0; j < rb->n; j++) cJSON_AddItemToArray(pp, cJSON_CreateNumber(rb->p[j]));
            cJSON_AddItemToArray(bs, x);
        }
    }
    xSemaphoreGive(s_lock);
    return o;
}
