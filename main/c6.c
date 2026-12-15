/* The ESP32-C6 radio on the hub's USB hub (its own USB port, USB-Serial-JTAG 303a:1001).
 *
 * The C6 runs EspDomo's 802.15.4 firmware (c6/ in this repo). It reports JSON lines; this module
 * reads them, keeps the latest picture (channels, networks heard) and sends it commands. It can
 * also program the C6: the image (a merged bootloader + partition table + app, written at 0) is
 * uploaded to the hub and written over USB with esp-serial-flasher, through the C6's ROM loader.
 *
 * The task's stack is in PSRAM: it never writes the hub's own flash. */
#include "c6.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_loader.h"
#include "esp_loader_io.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "usb/cdc_acm_host.h"
#include "usbinfo.h"

static const char *TAG = "c6";

#define C6_VID 0x303A
#define C6_PID 0x1001
#define LOG_LINES 40
#define C6_LINE_LEN 1024
#define MAX_NETS 24

static SemaphoreHandle_t s_mu;
static StreamBufferHandle_t s_rx;
static cdc_acm_dev_hdl_t s_dev;
static TaskHandle_t s_task;
static volatile bool s_gone;
static uint32_t s_open_fails;  /* opens that failed (a restarting C6, no internal RAM) */
static char s_open_err[32];

static char *s_log[LOG_LINES]; /* PSRAM: the last lines from the C6 */
static int s_log_next;
static uint32_t s_lines, s_bad_lines;
static int64_t s_last_line_us;
static cJSON *s_hello;          /* the latest {"t":"hello"} */
static cJSON *s_ch[16];         /* the latest {"t":"ch"} per channel 11-26 */
static cJSON *s_nets;           /* the networks from the last full sweep (array) */
static cJSON *s_nets_next;      /* being filled during a sweep */
static uint32_t s_sweeps;
static char s_state[48] = "starting";

/* programming */
static uint8_t *s_img;
static size_t s_img_len;
static atomic_int s_flash_pct = -1;
static char s_flash_msg[96];

static void set_state(const char *st)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    strlcpy(s_state, st, sizeof(s_state));
    xSemaphoreGive(s_mu);
}

/* while programming, the open console connection is lent to the flasher: its data goes there */
static volatile bool s_lent;
static StreamBufferHandle_t s_port_rx;
static volatile bool s_port_gone;

static bool on_rx(const uint8_t *data, size_t len, void *arg)
{
    xStreamBufferSend(s_lent ? s_port_rx : s_rx, data, len, 0);
    return true;
}

static void on_event(const cdc_acm_host_dev_event_data_t *e, void *ctx)
{
    if (e->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) {
        s_gone = true;
        s_port_gone = true;
        if (s_task) xTaskNotifyGive(s_task);
    }
}

/* a line for the log; the same line again only counts (a blank C6 prints one line forever) */
static void log_text(const char *text)
{
    static char *last;
    static uint32_t repeats;
    size_t n = strlen(text);
    if (last && !strcmp(last, text)) {
        repeats++;
        char *entry = heap_caps_malloc(n + 24, MALLOC_CAP_SPIRAM);
        if (!entry) return;
        snprintf(entry, n + 24, "%s  [x%lu]", text, (unsigned long)repeats + 1);
        int prev = (s_log_next + LOG_LINES - 1) % LOG_LINES;
        free(s_log[prev]);
        s_log[prev] = entry;
        return;
    }
    char *copy = heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM), *keep = heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM);
    if (!copy || !keep) {
        free(copy), free(keep);
        return;
    }
    memcpy(copy, text, n + 1);
    memcpy(keep, text, n + 1);
    free(last);
    last = keep;
    repeats = 0;
    free(s_log[s_log_next]);
    s_log[s_log_next] = copy;
    s_log_next = (s_log_next + 1) % LOG_LINES;
}

/* hub-side events in the same log, with the hub's uptime */
static void log_event(const char *what)
{
    char t[96];
    snprintf(t, sizeof(t), "-- %s (hub uptime %.1f s)", what, esp_timer_get_time() / 1e6);
    xSemaphoreTake(s_mu, portMAX_DELAY);
    log_text(t);
    xSemaphoreGive(s_mu);
}

static void keep_line(const char *line)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    log_text(line);
    s_lines++;
    s_last_line_us = esp_timer_get_time();
    cJSON *j = line[0] == '{' ? cJSON_Parse(line) : NULL;
    const char *t = j ? cJSON_GetStringValue(cJSON_GetObjectItem(j, "t")) : NULL;
    if (!t) {
        if (line[0] == '{') s_bad_lines++;
        cJSON_Delete(j);
    } else if (!strcmp(t, "hello")) {
        cJSON_Delete(s_hello);
        s_hello = j;
    } else if (!strcmp(t, "ch")) {
        int ch = cJSON_GetObjectItem(j, "ch") ? cJSON_GetObjectItem(j, "ch")->valueint : 0;
        if (ch >= 11 && ch <= 26) {
            cJSON_AddNumberToObject(j, "at_s", (double)(esp_timer_get_time() / 1000000));
            cJSON_Delete(s_ch[ch - 11]);
            s_ch[ch - 11] = j;
        } else cJSON_Delete(j);
    } else if (!strcmp(t, "net")) {
        if (!s_nets_next) s_nets_next = cJSON_CreateArray();
        if (cJSON_GetArraySize(s_nets_next) < MAX_NETS) cJSON_AddItemToArray(s_nets_next, j);
        else cJSON_Delete(j);
    } else if (!strcmp(t, "sweep")) {
        cJSON_Delete(s_nets);
        s_nets = s_nets_next ? s_nets_next : cJSON_CreateArray();
        s_nets_next = NULL;
        s_sweeps++;
        cJSON_Delete(j);
    } else {
        cJSON_Delete(j);
    }
    xSemaphoreGive(s_mu);
}

static void read_lines(void)
{
    static char *line;
    static size_t n;
    if (!line) line = heap_caps_malloc(C6_LINE_LEN, MALLOC_CAP_SPIRAM);
    uint8_t buf[128];
    size_t got;
    while ((got = xStreamBufferReceive(s_rx, buf, sizeof(buf), 0)) > 0) {
        for (size_t i = 0; i < got; i++) {
            char c = (char)buf[i];
            if (c == '\n' || c == '\r') {
                if (n) {
                    line[n] = 0;
                    keep_line(line);
                }
                n = 0;
            } else if (n + 1 < C6_LINE_LEN) {
                line[n++] = c >= 0x20 && c < 0x7f ? c : '?';
            }
        }
    }
}

static bool c6_present(void)
{
    usbinfo_dev_t d[8];
    int n = usbinfo_list(d, 8);
    for (int i = 0; i < n; i++)
        if (d[i].vid == C6_VID && d[i].pid == C6_PID) return true;
    return false;
}

static esp_err_t open_console(void)
{
    const cdc_acm_host_device_config_t cfg = {
        .connection_timeout_ms = 1000,
        /* USB buffers must be internal DMA RAM (only a few KB free, in pieces): keep them small.
         * One full-speed packet each way; longer writes go in chunks, reads come packet by packet */
        .out_buffer_size = 64,
        .in_buffer_size = 64,
        .event_cb = on_event,
        .data_cb = on_rx,
    };
    s_gone = false;
    xStreamBufferReset(s_rx);
    /* no DTR/RTS changes: on the C6's USB-Serial-JTAG they reset the chip */
    return cdc_acm_host_open(C6_VID, C6_PID, 0, &cfg, &s_dev);
}

static void close_console(void)
{
    if (s_dev) cdc_acm_host_close(s_dev);
    s_dev = NULL;
}

/* ---- programming ---- */

static void flash_say(int pct, const char *msg)
{
    atomic_store(&s_flash_pct, pct);
    xSemaphoreTake(s_mu, portMAX_DELAY);
    strlcpy(s_flash_msg, msg, sizeof(s_flash_msg));
    xSemaphoreGive(s_mu);
    ESP_LOGI(TAG, "program: %d%% %s", pct, msg);
}

/* Our own esp-serial-flasher port for the C6's USB-Serial-JTAG. The library's USB port frees its
 * buffers from the disconnect callback while a read may still be using them, and asserts (crashing
 * the hub) once the device is gone; a restarting C6 disconnects all the time. Here the buffers live
 * for the whole programming run and a vanished device is just an error. */
typedef struct {
    esp_loader_port_t port;
    cdc_acm_dev_hdl_t dev;
    bool borrowed; /* the console's connection, not ours to close */
    int64_t until;
} c6_port_t;

static c6_port_t s_port;

static bool port_rx(const uint8_t *data, size_t len, void *arg)
{
    xStreamBufferSend(s_port_rx, data, len, 0);
    return true;
}

static void port_event(const cdc_acm_host_dev_event_data_t *e, void *ctx)
{
    if (e->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) s_port_gone = true;
}

static esp_loader_error_t port_init(esp_loader_port_t *port)
{
    if (!s_port_rx) s_port_rx = xStreamBufferCreateWithCaps(2048, 1, MALLOC_CAP_SPIRAM);
    if (!s_port_rx) return ESP_LOADER_ERROR_FAIL;
    xStreamBufferReset(s_port_rx);
    s_port_gone = false;
    if (s_dev && !s_gone) { /* the console is open: lend it (closing a busy device is what goes wrong) */
        s_port.dev = s_dev;
        s_port.borrowed = true;
        s_lent = true;
        return ESP_LOADER_SUCCESS;
    }
    s_port.borrowed = false;
    const cdc_acm_host_device_config_t cfg = {
        .connection_timeout_ms = 2000,
        /* was 4 KB: when internal RAM was in pieces, opening failed (ESP_ERR_NO_MEM) */
        .out_buffer_size = 512,
        .in_buffer_size = 64,
        .event_cb = port_event,
        .data_cb = port_rx,
    };
    return cdc_acm_host_open(C6_VID, C6_PID, 0, &cfg, &s_port.dev) == ESP_OK ? ESP_LOADER_SUCCESS : ESP_LOADER_ERROR_FAIL;
}

static void port_deinit(esp_loader_port_t *port)
{
    s_lent = false;
    if (s_port.dev && !s_port.borrowed) cdc_acm_host_close(s_port.dev);
    s_port.dev = NULL;
}

static void lines(bool dtr, bool rts)
{
    if (s_port.dev && !s_port_gone) cdc_acm_host_set_control_line_state(s_port.dev, dtr, rts);
}

/* USB-Serial-JTAG: RTS resets the chip, DTR held through the reset selects the ROM loader */
static void port_enter_bootloader(esp_loader_port_t *port)
{
    lines(true, false);
    vTaskDelay(pdMS_TO_TICKS(50));
    lines(true, true);
    xStreamBufferReset(s_port_rx);
    lines(false, true);
    vTaskDelay(pdMS_TO_TICKS(100));
    lines(false, false);
}

static void port_reset_target(esp_loader_port_t *port)
{
    xStreamBufferReset(s_port_rx);
    lines(false, true);
    vTaskDelay(pdMS_TO_TICKS(100));
    lines(false, false);
}

static void port_start_timer(esp_loader_port_t *port, uint32_t ms) { s_port.until = esp_timer_get_time() + (int64_t)ms * 1000; }

static uint32_t port_remaining(esp_loader_port_t *port)
{
    int64_t r = (s_port.until - esp_timer_get_time()) / 1000;
    return r > 0 ? (uint32_t)r : 0;
}

static void port_delay(esp_loader_port_t *port, uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1)); }

static esp_loader_error_t port_write(esp_loader_port_t *port, const uint8_t *data, uint16_t size, uint32_t timeout)
{
    if (!s_port.dev || s_port_gone) return ESP_LOADER_ERROR_FAIL;
    esp_err_t e = cdc_acm_host_data_tx_blocking(s_port.dev, data, size, timeout);
    return e == ESP_OK ? ESP_LOADER_SUCCESS : e == ESP_ERR_TIMEOUT ? ESP_LOADER_ERROR_TIMEOUT : ESP_LOADER_ERROR_FAIL;
}

static esp_loader_error_t port_read(esp_loader_port_t *port, uint8_t *data, uint16_t size, uint32_t timeout)
{
    size_t got = 0;
    int64_t end = esp_timer_get_time() + (int64_t)timeout * 1000;
    while (got < size) {
        if (s_port_gone) return ESP_LOADER_ERROR_FAIL;
        int64_t left = (end - esp_timer_get_time()) / 1000;
        if (left <= 0) return ESP_LOADER_ERROR_TIMEOUT;
        got += xStreamBufferReceive(s_port_rx, data + got, size - got, pdMS_TO_TICKS(left < 20 ? left : 20) + 1);
    }
    return ESP_LOADER_SUCCESS;
}

static const esp_loader_port_ops_t s_port_ops = {
    .init = port_init,
    .deinit = port_deinit,
    .enter_bootloader = port_enter_bootloader,
    .reset_target = port_reset_target,
    .start_timer = port_start_timer,
    .remaining_time = port_remaining,
    .delay_ms = port_delay,
    .write = port_write,
    .read = port_read,
};

static const char *program(const uint8_t *img, size_t len)
{
    static esp_loader_t loader;
    esp_loader_error_t e = ESP_LOADER_ERROR_FAIL;
    for (int attempt = 0; attempt < 12 && e != ESP_LOADER_SUCCESS; attempt++) {
        /* a C6 that keeps restarting (a blank one does) is caught just after it reappears */
        int64_t t0 = esp_timer_get_time();
        if (!s_dev || s_gone || attempt) {
            while (c6_present() && esp_timer_get_time() - t0 < 4000000) vTaskDelay(pdMS_TO_TICKS(50));
            while (!c6_present() && esp_timer_get_time() - t0 < 15000000) vTaskDelay(pdMS_TO_TICKS(20));
        }
        char ev[48];
        snprintf(ev, sizeof(ev), "programming: attempt %d", attempt + 1);
        log_event(ev);
        s_port.port.ops = &s_port_ops;
        if (esp_loader_init_serial(&loader, &s_port.port) != ESP_LOADER_SUCCESS) continue;
        esp_loader_connect_args_t ca = ESP_LOADER_CONNECT_DEFAULT();
        e = esp_loader_connect(&loader, &ca);
        if (e != ESP_LOADER_SUCCESS) esp_loader_deinit(&loader);
    }
    if (e != ESP_LOADER_SUCCESS) return "the C6's boot loader didn't answer";
    log_event("programming: boot loader answered");
    if (esp_loader_get_target(&loader) != ESP32C6_CHIP) {
        esp_loader_deinit(&loader);
        return "the board on the USB hub isn't an ESP32-C6";
    }
    flash_say(2, "erasing");
    static uint8_t block[1024];
    size_t padded = (len + 3) & ~(size_t)3;
    esp_loader_flash_cfg_t fc = {.offset = 0, .image_size = padded, .block_size = sizeof(block)};
    if (esp_loader_flash_start(&loader, &fc) != ESP_LOADER_SUCCESS) {
        esp_loader_deinit(&loader);
        return "erasing the C6's flash failed";
    }
    for (size_t done = 0; done < padded;) {
        size_t n = padded - done < sizeof(block) ? padded - done : sizeof(block);
        memset(block, 0xff, sizeof(block));
        memcpy(block, img + done, done + n <= len ? n : len - done);
        if (esp_loader_flash_write(&loader, &fc, block, n) != ESP_LOADER_SUCCESS) {
            esp_loader_deinit(&loader);
            return "writing the C6's flash failed";
        }
        done += n;
        int pct = 2 + (int)(done * 95 / padded);
        if (pct != atomic_load(&s_flash_pct)) flash_say(pct, "writing");
    }
    if (esp_loader_flash_finish(&loader, &fc) != ESP_LOADER_SUCCESS) {
        esp_loader_deinit(&loader);
        return "the written image didn't check out (MD5)";
    }
    flash_say(98, "starting the new firmware");
    esp_loader_reset_target(&loader);
    esp_loader_deinit(&loader);
    return NULL;
}

/* ---- the task ---- */

static void c6_task(void *arg)
{
    bool said_missing = false;
    for (;;) {
        if (s_img) {
            set_state("programming");
            const char *bad = program(s_img, s_img_len);
            heap_caps_free(s_img);
            s_img = NULL;
            if (bad) flash_say(-2, bad);
            else flash_say(100, "done");
            if (s_gone) close_console(); /* it restarted off USB: reopen below */
            vTaskDelay(pdMS_TO_TICKS(1500));
        }
        if (!s_dev) {
            if (!c6_present()) {
                if (!said_missing) ESP_LOGW(TAG, "no ESP32-C6 on the USB hub");
                said_missing = true;
                set_state("not connected");
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(3000));
                continue;
            }
            esp_err_t err = open_console();
            if (err != ESP_OK) {
                char st[48];
                snprintf(st, sizeof(st), "can't open it (%s)", esp_err_to_name(err));
                set_state(st);
                s_open_fails++;
                strlcpy(s_open_err, esp_err_to_name(err), sizeof(s_open_err));
                if (s_open_fails % 20 == 1) ESP_LOGW(TAG, "%s (%lu so far)", st, (unsigned long)s_open_fails);
                /* short of internal RAM is usually a moment (a web upload, a TLS handshake): soon again */
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(err == ESP_ERR_NO_MEM ? 1500 : 5000));
                continue;
            }
            said_missing = false;
            ESP_LOGI(TAG, "ESP32-C6 connected");
            log_event("connected");
            set_state("connected");
            c6_send("hello");
        }
        read_lines();
        if (s_gone) {
            ESP_LOGW(TAG, "ESP32-C6 disconnected");
            log_event("disconnected");
            close_console();
            set_state("disconnected");
            continue;
        }
        if (s_last_line_us && esp_timer_get_time() - s_last_line_us < 30000000) set_state("running");
        else set_state(s_lines ? "quiet" : "connected, no reports (another firmware?)");
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
    }
}

void c6_start(void)
{
    s_mu = xSemaphoreCreateMutex();
    s_rx = xStreamBufferCreateWithCaps(4096, 1, MALLOC_CAP_SPIRAM);
    xTaskCreatePinnedToCoreWithCaps(c6_task, "c6", 6144, NULL, 4, &s_task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
}

esp_err_t c6_send(const char *line)
{
    cdc_acm_dev_hdl_t d = s_dev;
    if (!d) return ESP_ERR_INVALID_STATE;
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "%s\n", line);
    if (n <= 0 || n >= (int)sizeof(buf)) return ESP_ERR_INVALID_SIZE;
    return cdc_acm_host_data_tx_blocking(d, (const uint8_t *)buf, n, 500);
}

esp_err_t c6_program(uint8_t *img, size_t len)
{
    if (s_img || (atomic_load(&s_flash_pct) >= 0 && atomic_load(&s_flash_pct) < 100)) {
        heap_caps_free(img);
        return ESP_ERR_INVALID_STATE;
    }
    s_img_len = len;
    flash_say(0, "connecting to the C6's boot loader");
    s_img = img;
    xTaskNotifyGive(s_task);
    return ESP_OK;
}

cJSON *c6_json(bool with_log)
{
    cJSON *o = cJSON_CreateObject();
    xSemaphoreTake(s_mu, portMAX_DELAY);
    cJSON_AddStringToObject(o, "state", s_state);
    if (s_hello) cJSON_AddItemToObject(o, "firmware", cJSON_Duplicate(s_hello, true));
    cJSON_AddNumberToObject(o, "lines", s_lines);
    if (s_bad_lines) cJSON_AddNumberToObject(o, "bad_lines", s_bad_lines);
    if (s_last_line_us) cJSON_AddNumberToObject(o, "last_line_s_ago", (double)((esp_timer_get_time() - s_last_line_us) / 1000000));
    cJSON_AddNumberToObject(o, "sweeps", s_sweeps);
    if (s_open_fails) {
        cJSON_AddNumberToObject(o, "open_failures", s_open_fails);
        cJSON_AddStringToObject(o, "last_open_error", s_open_err);
    }
    cJSON *chs = cJSON_AddArrayToObject(o, "channels");
    for (int i = 0; i < 16; i++)
        if (s_ch[i]) cJSON_AddItemToArray(chs, cJSON_Duplicate(s_ch[i], true));
    cJSON_AddItemToObject(o, "networks", s_nets ? cJSON_Duplicate(s_nets, true) : cJSON_CreateArray());
    int pct = atomic_load(&s_flash_pct);
    if (pct != -1) {
        cJSON *p = cJSON_AddObjectToObject(o, "programming");
        cJSON_AddNumberToObject(p, "percent", pct < 0 ? 0 : pct);
        cJSON_AddBoolToObject(p, "done", pct == 100);
        cJSON_AddBoolToObject(p, "failed", pct == -2);
        cJSON_AddStringToObject(p, "message", s_flash_msg);
    }
    if (with_log) {
        cJSON *l = cJSON_AddArrayToObject(o, "log");
        for (int i = 0; i < LOG_LINES; i++) {
            const char *s = s_log[(s_log_next + i) % LOG_LINES];
            if (s) cJSON_AddItemToArray(l, cJSON_CreateString(s));
        }
    }
    xSemaphoreGive(s_mu);
    return o;
}
