#include "diag.h"
#include "rfprobe.h"
#include "usbinfo.h"
#include "rf433.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_core_dump.h"
#include "esp_cpu.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_spiffs.h"
#include "esp_system.h"
#include "esp_timer.h"
#if CONFIG_HEAP_TRACING_STANDALONE
#include "esp_heap_trace.h"
#include "esp_memory_utils.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#define LOG_LINES 400
#define LOG_LEN   156

typedef struct {
    uint32_t seq;
    uint32_t time;  /* Unix seconds, 0 = before the clock was set */
    char text[LOG_LEN];
} log_line_t;

static log_line_t *s_ring;     /* PSRAM */

/* The end of the log in RTC memory: it survives a crash, a watchdog and a restart (not a power
 * cut), and the next boot's log starts with it. */
#define TAIL_SIZE  3072
#define TAIL_MAGIC 0x45444c47u
typedef struct {
    uint32_t magic, pos, len;
    char data[TAIL_SIZE];
} tail_t;
static RTC_NOINIT_ATTR tail_t s_tail;

static void tail_put(const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        s_tail.data[s_tail.pos] = p[i];
        s_tail.pos = (s_tail.pos + 1) % TAIL_SIZE;
    }
    s_tail.len = s_tail.len + n > TAIL_SIZE ? TAIL_SIZE : s_tail.len + (uint32_t)n;
}
static uint32_t s_seq;         /* seq of the newest line; line i is in s_ring[(seq) % LOG_LINES] */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_orig;

/* every log line: kept (without colour codes) and passed on to the serial port */
/* stack left below the current point of the running task */
static size_t stack_left(void)
{
    const uint8_t *start = (const uint8_t *)pxTaskGetStackStart(NULL);
    const uint8_t *sp = (const uint8_t *)esp_cpu_get_sp();
    return start && sp > start ? (size_t)(sp - start) : 0;
}

static int log_hook(const char *fmt, va_list ap)
{
    /* a task with little stack left (some system ones are tight) only gets the serial port */
    if (s_ring && !xPortInIsrContext() && stack_left() > 1024) {
        /* one buffer on the logging task's stack (some are small): formatted, then cleaned in place */
        char clean[LOG_LEN + 12];
        va_list cp;
        va_copy(cp, ap);
        vsnprintf(clean, sizeof(clean), fmt, cp);
        va_end(cp);
        /* drop ANSI colour sequences and the line end */
        size_t n = 0;
        for (const char *p = clean; *p && n < LOG_LEN - 1; p++) {
            if (*p == '\033') {
                while (*p && *p != 'm') p++;
                if (!*p) break;
                continue;
            }
            if (*p == '\r' || *p == '\n') continue;
            clean[n++] = *p;
        }
        clean[n] = 0;
        if (n) {
            time_t now = time(NULL);
            portENTER_CRITICAL_SAFE(&s_mux);
            uint32_t seq = ++s_seq;
            log_line_t *l = &s_ring[seq % LOG_LINES];
            l->seq = seq;
            l->time = now > 1700000000 ? (uint32_t)now : 0;
            memcpy(l->text, clean, n + 1);
            tail_put(clean, n);
            tail_put("\n", 1);
            portEXIT_CRITICAL_SAFE(&s_mux);
        }
    }
    return s_orig ? s_orig(fmt, ap) : vprintf(fmt, ap);
}

/* a line into the ring without logging it (no time: from before the clock was set) */
static void ring_add(const char *text, size_t n)
{
    if (!s_ring) return;
    if (n >= LOG_LEN) n = LOG_LEN - 1;
    uint32_t seq = ++s_seq;
    log_line_t *l = &s_ring[seq % LOG_LINES];
    l->seq = seq;
    l->time = 0;
    memcpy(l->text, text, n);
    l->text[n] = 0;
}

/* the previous boot's last lines, then a marker for this boot */
static void tail_restore(void)
{
    bool ok = s_tail.magic == TAIL_MAGIC && s_tail.len <= TAIL_SIZE && s_tail.pos < TAIL_SIZE && s_tail.len &&
              esp_reset_reason() != ESP_RST_POWERON;
    if (ok) {
        char *buf = malloc(TAIL_SIZE + 1);
        if (buf) {
            uint32_t start = s_tail.len < TAIL_SIZE ? 0 : s_tail.pos;
            for (uint32_t i = 0; i < s_tail.len; i++) {
                char ch = s_tail.data[(start + i) % TAIL_SIZE];
                buf[i] = (ch == '\n' || (ch >= 0x20 && ch < 0x7f)) ? ch : '?';
            }
            buf[s_tail.len] = 0;
            char *p = buf;
            if (s_tail.len == TAIL_SIZE) { /* the first line is cut: skip it */
                char *nl = strchr(p, '\n');
                p = nl ? nl + 1 : p + s_tail.len;
            }
            const char *hdr = "==== the end of the previous boot's log ====";
            ring_add(hdr, strlen(hdr));
            while (*p) {
                size_t n = strcspn(p, "\n");
                if (n) ring_add(p, n);
                p += n;
                if (*p) p++;
            }
            free(buf);
        }
    }
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "==== boot (reset: %s) ====", diag_reset_reason());
    ring_add(hdr, strlen(hdr));
    s_tail.magic = TAIL_MAGIC;
    s_tail.pos = s_tail.len = 0;
}

const char *diag_reset_reason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic (crash)";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_USB: return "usb";
    case ESP_RST_EXT: return "external";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    default: return "other";
    }
}

/* ---- internal RAM low points: when the low-water mark drops a step, note when (to match it
 * with the log) ---- */
#define LOWS 16
typedef struct {
    uint32_t at_ms;
    uint32_t min, free, largest;
} low_t;
static low_t s_lows[LOWS];
static int s_lows_n;
static uint32_t s_low_last;

static void low_check(void *arg)
{
    uint32_t m = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    if (s_low_last && m + 1024 > s_low_last) return;
    s_low_last = m;
    low_t l = {.at_ms = (uint32_t)(esp_timer_get_time() / 1000), .min = m,
               .free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               .largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)};
    if (s_lows_n == LOWS) memmove(s_lows, s_lows + 1, sizeof(low_t) * (LOWS - 1)), s_lows_n--;
    s_lows[s_lows_n++] = l;
    ESP_LOGI("diag", "internal RAM low point %lu KB (free now %lu, largest block %lu)", (unsigned long)(m / 1024),
             (unsigned long)(l.free / 1024), (unsigned long)(l.largest / 1024));
}

static cJSON *lows_json(void)
{
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < s_lows_n; i++) {
        cJSON *x = cJSON_CreateObject();
        cJSON_AddNumberToObject(x, "uptime_s", s_lows[i].at_ms / 1000.0);
        cJSON_AddNumberToObject(x, "min", s_lows[i].min);
        cJSON_AddNumberToObject(x, "free", s_lows[i].free);
        cJSON_AddNumberToObject(x, "largest", s_lows[i].largest);
        cJSON_AddItemToArray(a, x);
    }
    return a;
}

void diag_init(void)
{
    static esp_timer_handle_t t;
    const esp_timer_create_args_t ta = {.callback = low_check, .name = "lowmark"};
    if (!t && esp_timer_create(&ta, &t) == ESP_OK) esp_timer_start_periodic(t, 250 * 1000);
    s_ring = heap_caps_calloc(LOG_LINES, sizeof(log_line_t), MALLOC_CAP_SPIRAM);
    tail_restore();
    s_orig = esp_log_set_vprintf(log_hook);
    /* noise that would push the useful lines out: probes for URLs the hub doesn't have (other
     * devices' web pages), Bluetooth advertising chatter */
    esp_log_level_set("httpd_uri", ESP_LOG_ERROR);
    esp_log_level_set("httpd_txrx", ESP_LOG_ERROR);
    esp_log_level_set("NimBLE", ESP_LOG_WARN);
}

static cJSON *log_json(uint32_t since)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(o, "lines");
    if (!s_ring) return o;
    portENTER_CRITICAL_SAFE(&s_mux);
    uint32_t last = s_seq;
    portEXIT_CRITICAL_SAFE(&s_mux);
    uint32_t first = last > LOG_LINES - 1 ? last - (LOG_LINES - 1) : 1;
    if (since + 1 > first) first = since + 1;
    log_line_t *tmp = malloc(sizeof(log_line_t));
    for (uint32_t s = first; tmp && s <= last; s++) {
        portENTER_CRITICAL_SAFE(&s_mux);
        *tmp = s_ring[s % LOG_LINES];
        portEXIT_CRITICAL_SAFE(&s_mux);
        if (tmp->seq != s) continue; /* overwritten meanwhile */
        cJSON *l = cJSON_CreateArray();
        cJSON_AddItemToArray(l, cJSON_CreateNumber(tmp->seq));
        cJSON_AddItemToArray(l, cJSON_CreateNumber(tmp->time));
        cJSON_AddItemToArray(l, cJSON_CreateString(tmp->text));
        cJSON_AddItemToArray(arr, l);
    }
    free(tmp);
    cJSON_AddNumberToObject(o, "seq", last);
    return o;
}

/* ---- health ---- */

static void heap_json(cJSON *o, const char *name, uint32_t caps)
{
    cJSON *h = cJSON_AddObjectToObject(o, name);
    cJSON_AddNumberToObject(h, "total", heap_caps_get_total_size(caps));
    cJSON_AddNumberToObject(h, "free", heap_caps_get_free_size(caps));
    cJSON_AddNumberToObject(h, "min_free", heap_caps_get_minimum_free_size(caps));
    cJSON_AddNumberToObject(h, "largest", heap_caps_get_largest_free_block(caps));
}

static void nvs_json(cJSON *o, const char *part)
{
    nvs_stats_t st;
    if (nvs_get_stats(part, &st) != ESP_OK) return;
    cJSON *n = cJSON_CreateObject();
    cJSON_AddNumberToObject(n, "used", st.used_entries);
    cJSON_AddNumberToObject(n, "total", st.total_entries);
    cJSON_AddItemToObject(o, part ? part : "nvs", n);
}

/* each task's run time at the last call, to give the CPU share since then */
typedef struct {
    UBaseType_t num;
    uint32_t run;
} prev_t;
EXT_RAM_BSS_ATTR static prev_t s_prev[48];
static int s_prev_n;
static uint32_t s_prev_total;

static cJSON *tasks_json(void)
{
    cJSON *arr = cJSON_CreateArray();
    UBaseType_t n = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *ts = heap_caps_malloc(n * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM);
    if (!ts) return arr;
    configRUN_TIME_COUNTER_TYPE total = 0;
    n = uxTaskGetSystemState(ts, n, &total);
    uint32_t dt = (uint32_t)total - s_prev_total;
    for (UBaseType_t i = 0; i < n; i++) {
        cJSON *t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "name", ts[i].pcTaskName);
        cJSON_AddNumberToObject(t, "prio", ts[i].uxCurrentPriority);
        cJSON_AddNumberToObject(t, "stack_free", ts[i].usStackHighWaterMark); /* bytes on ESP-IDF */
#if CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID
        cJSON_AddNumberToObject(t, "core", ts[i].xCoreID > 1 ? -1 : ts[i].xCoreID);
#endif
        if (s_prev_total && dt) {
            uint32_t before = 0;
            for (int k = 0; k < s_prev_n; k++)
                if (s_prev[k].num == ts[i].xTaskNumber) before = s_prev[k].run;
            /* two cores: the total counts one core's time */
            double pct = 100.0 * (double)((uint32_t)ts[i].ulRunTimeCounter - before) / ((double)dt * portNUM_PROCESSORS);
            cJSON_AddNumberToObject(t, "cpu", (int)(pct * 10) / 10.0);
        }
        cJSON_AddItemToArray(arr, t);
    }
    s_prev_n = 0;
    for (UBaseType_t i = 0; i < n && s_prev_n < (int)(sizeof(s_prev) / sizeof(s_prev[0])); i++)
        s_prev[s_prev_n++] = (prev_t){ts[i].xTaskNumber, (uint32_t)ts[i].ulRunTimeCounter};
    s_prev_total = (uint32_t)total;
    free(ts);
    return arr;
}

static cJSON *health_json(void)
{
    cJSON *o = cJSON_CreateObject();
    heap_json(o, "internal", MALLOC_CAP_INTERNAL);
    heap_json(o, "psram", MALLOC_CAP_SPIRAM);
    cJSON *nv = cJSON_AddObjectToObject(o, "nvs");
    nvs_json(nv, NULL);
    nvs_json(nv, "zwreg");
    size_t total = 0, used = 0;
    if (esp_spiffs_info("storage", &total, &used) == ESP_OK) {
        cJSON *s = cJSON_AddObjectToObject(o, "storage");
        cJSON_AddNumberToObject(s, "used", used);
        cJSON_AddNumberToObject(s, "total", total);
    }
    cJSON_AddItemToObject(o, "tasks", tasks_json());
    cJSON_AddItemToObject(o, "internal_lows", lows_json());
    cJSON_AddBoolToObject(o, "crash_report", diag_coredump_size() > 0);
    return o;
}

/* ---- coredump ---- */

size_t diag_coredump_size(void)
{
    size_t addr = 0, size = 0;
    if (esp_core_dump_image_check() != ESP_OK) return 0;
    if (esp_core_dump_image_get(&addr, &size) != ESP_OK) return 0;
    return size;
}

esp_err_t diag_coredump_read(size_t offset, void *buf, size_t len)
{
    size_t addr = 0, size = 0;
    esp_err_t err = esp_core_dump_image_get(&addr, &size);
    if (err != ESP_OK) return err;
    if (offset + len > size) return ESP_ERR_INVALID_SIZE;
    return esp_flash_read(NULL, buf, addr + offset, len);
}

static cJSON *coredump_json(void)
{
    cJSON *o = cJSON_CreateObject();
    size_t size = diag_coredump_size();
    cJSON_AddBoolToObject(o, "present", size > 0);
    if (!size) return o;
    cJSON_AddNumberToObject(o, "size", size);
    esp_core_dump_summary_t *s = malloc(sizeof(*s));
    if (s && esp_core_dump_get_summary(s) == ESP_OK) {
        char hex[16];
        cJSON_AddStringToObject(o, "task", s->exc_task);
        snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)s->exc_pc);
        cJSON_AddStringToObject(o, "pc", hex);
        cJSON *bt = cJSON_AddArrayToObject(o, "backtrace");
        for (uint32_t i = 0; i < s->exc_bt_info.depth && i < 16; i++) {
            snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)s->exc_bt_info.bt[i]);
            cJSON_AddItemToArray(bt, cJSON_CreateString(hex));
        }
        cJSON_AddBoolToObject(o, "backtrace_corrupted", s->exc_bt_info.corrupted);
#if CONFIG_IDF_TARGET_ARCH_XTENSA
        cJSON_AddNumberToObject(o, "exc_cause", s->ex_info.exc_cause);
        snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)s->ex_info.exc_vaddr);
        cJSON_AddStringToObject(o, "exc_vaddr", hex);
#endif
        char sha[17];
        snprintf(sha, sizeof(sha), "%.16s", (const char *)s->app_elf_sha256);
        cJSON_AddStringToObject(o, "app_sha", sha);
    }
    free(s);
    return o;
}

/* ---- API ---- */

static int reply(char **out, int code, cJSON *o)
{
    *out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return code;
}

int diag_api(const char *method, const char *path, const char *query, char **out)
{
    bool get = !strcmp(method, "GET");
    if (get && !strcmp(path, "/api/diag/log")) {
        const char *q = query ? strstr(query, "since=") : NULL;
        return reply(out, 200, log_json(q ? (uint32_t)strtoul(q + 6, NULL, 10) : 0));
    }
    if (get && !strcmp(path, "/api/diag/health")) return reply(out, 200, health_json());
    /* look for a CC1101 radio on the free pins (drives them for a moment: on request only) */
    if (!get && !strcmp(path, "/api/diag/rfprobe")) {
        if (rf433_running()) return reply(out, 409, cJSON_CreateString("the 433 MHz listener has the radio"));
        return reply(out, 200, rfprobe_run());
    }
    if (get && !strcmp(path, "/api/diag/usb")) return reply(out, 200, usbinfo_json());
    if (get && !strcmp(path, "/api/diag/rf433")) return reply(out, 200, rf433_json(query && strstr(query, "raw")));
    /* the Davis weather station: GET what was heard; POST ?minutes=N[&channel=C][&loose=1] to look */
    if (get && !strcmp(path, "/api/diag/davis")) return reply(out, 200, rf433_davis_json());
    if (!get && !strcmp(path, "/api/diag/davis/stop")) {
        rf433_davis_stop();
        return reply(out, 200, cJSON_CreateString("stopping"));
    }
    /* ?on=1: share the radio with the station (433 MHz most of the time, 915 MHz around its packets) */
    if (!get && !strcmp(path, "/api/diag/davis/share")) {
        esp_err_t e = rf433_davis_share(!(query && strstr(query, "on=0")));
        if (e != ESP_OK) return reply(out, 409, cJSON_CreateString("no CC1101 radio running"));
        return reply(out, 200, cJSON_CreateString(query && strstr(query, "on=0") ? "433 MHz only" : "sharing"));
    }
    if (!get && !strcmp(path, "/api/diag/davis")) {
        const char *q = query ? strstr(query, "minutes=") : NULL, *c = query ? strstr(query, "channel=") : NULL;
        esp_err_t e = rf433_davis_hunt(q ? atoi(q + 8) : 10, c ? atoi(c + 8) : -1, query && strstr(query, "loose=1"));
        if (e == ESP_ERR_INVALID_STATE) return reply(out, 409, cJSON_CreateString("no CC1101 radio running"));
        if (e != ESP_OK) return reply(out, 400, cJSON_CreateString("minutes 1-240, channel 0-50"));
        return reply(out, 202, cJSON_CreateString("looking"));
    }
#if CONFIG_HEAP_TRACING_STANDALONE
    /* which code allocates internal RAM (a debugging build only): ?start, then ?stop */
    if (get && !strcmp(path, "/api/diag/trace")) {
        enum { N = 4000 };
        static heap_trace_record_t *buf;
        if (!buf && (buf = heap_caps_calloc(N, sizeof(*buf), MALLOC_CAP_SPIRAM))) heap_trace_init_standalone(buf, N);
        cJSON *o = cJSON_CreateObject();
        if (!buf) return reply(out, 500, o);
        if (query && strstr(query, "start")) {
            heap_trace_start(HEAP_TRACE_ALL);
            return reply(out, 200, o);
        }
        heap_trace_stop();
        heap_trace_summary_t sum;
        heap_trace_summary(&sum);
        cJSON_AddNumberToObject(o, "allocations", sum.total_allocations);
        cJSON_AddNumberToObject(o, "records", sum.count);
        cJSON_AddBoolToObject(o, "overflowed", sum.has_overflowed);
        cJSON *a = cJSON_AddArrayToObject(o, "internal");
        heap_trace_record_t r;
        for (size_t i = 0; i < sum.count; i++) {
            if (heap_trace_get(i, &r) != ESP_OK || !r.address || !esp_ptr_internal(r.address)) continue;
            cJSON *x = cJSON_CreateArray();
            cJSON_AddItemToArray(x, cJSON_CreateNumber(r.size));
            cJSON_AddItemToArray(x, cJSON_CreateBool(r.freed));
            for (int k = 0; k < CONFIG_HEAP_TRACING_STACK_DEPTH; k++) {
                char pc[12];
                snprintf(pc, sizeof(pc), "%08lx", (unsigned long)(uintptr_t)r.alloced_by[k]);
                cJSON_AddItemToArray(x, cJSON_CreateString(pc));
            }
            cJSON_AddItemToArray(a, x);
        }
        return reply(out, 200, o);
    }
#endif
    /* the internal RAM low point since ?reset (to find what a request costs) */
    if (get && !strcmp(path, "/api/diag/lowmark")) {
        static bool on;
        if (query && strstr(query, "reset")) {
            if (on) heap_caps_monitor_local_minimum_free_size_stop();
            on = heap_caps_monitor_local_minimum_free_size_start() == ESP_OK;
        }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(o, "free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddBoolToObject(o, "local", on);
        return reply(out, 200, o);
    }
    if (get && !strcmp(path, "/api/diag/coredump")) return reply(out, 200, coredump_json());
    if (!get && !strcmp(path, "/api/diag/coredump/erase")) {
        esp_err_t err = esp_core_dump_image_erase();
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, err == ESP_OK ? "result" : "error", err == ESP_OK ? "ok" : esp_err_to_name(err));
        return reply(out, err == ESP_OK ? 200 : 500, o);
    }
    *out = strdup("{\"error\":\"unknown diagnostics request\"}");
    return 404;
}
