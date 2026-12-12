/* Controller backups kept on the ESP32's own flash (the "storage" partition, SPIFFS at /data).
 *
 * Every completed NVM backup (from the web UI or automatic) is saved as
 * /data/nvm-<home id>-<seq>.bin; the newest KEEP per network are kept. When an automatic
 * backup starts is decided by zw_backup.c (portable, host-tested).
 *
 * backup_tick() runs in the zw_driver task; file I/O runs in a separate writer task. */
#include "backup.h"

#include <dirent.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "zw_backup.h"

static const char *TAG = "backup";

#define BASE       "/data"
#define PART       "storage"
#define KEEP       5

typedef struct {
    uint8_t *buf;
    uint32_t size, home, sig;
    bool automatic;
} job_t;

#define TMP_PATH BASE "/nvm.tmp"

static QueueHandle_t s_q;
static SemaphoreHandle_t s_fs_lock; /* file listing vs writer pruning */
static atomic_bool s_ready;
static atomic_uint s_saved_sig;     /* signature of the newest saved backup */
static atomic_uint s_failed_sig;    /* a copy the writer could not save (0 = none) */
static atomic_bool s_user_active;   /* web UI action since the last tick */
static char s_save_err[96];         /* last save error, under s_fs_lock ("" = none) */
static atomic_uint s_cur_home;      /* the stick's home id (0 = not known yet), for the list order */

static zw_backup_policy_t s_pol;    /* driver task only */

static bool parse_name(const char *name, uint32_t *home, uint32_t *seq)
{
    unsigned long hm, sq;
    char tail[8];
    if (sscanf(name, "nvm-%8lx-%lu%7s", &hm, &sq, tail) != 3 || strcmp(tail, ".bin")) return false;
    char check[48];
    snprintf(check, sizeof(check), "nvm-%08lx-%lu.bin", hm, sq);
    if (strcmp(check, name)) return false;
    *home = (uint32_t)hm;
    *seq = (uint32_t)sq;
    return true;
}

/* List order: the stick's current network first, then other networks by home id; newest
 * (highest seq) first within each network. Sequence numbers count per network. */
static bool list_before(uint32_t cur, uint32_t ha, uint32_t sa, uint32_t hb, uint32_t sb)
{
    if (ha != hb) return ha == cur || (hb != cur && ha < hb);
    return sa > sb;
}

bool backup_valid_name(const char *name)
{
    uint32_t h, s;
    return name && parse_name(name, &h, &s);
}

/* newest seq for a home, the oldest one, and how many there are */
static int scan(uint32_t home, uint32_t *max_seq, uint32_t *min_seq)
{
    int n = 0;
    *max_seq = 0;
    *min_seq = UINT32_MAX;
    DIR *d = opendir(BASE);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        uint32_t h, s;
        if (!parse_name(e->d_name, &h, &s) || h != home) continue;
        n++;
        if (s > *max_seq) *max_seq = s;
        if (s < *min_seq) *min_seq = s;
    }
    closedir(d);
    return n;
}

static void save(const job_t *j)
{
    xSemaphoreTake(s_fs_lock, portMAX_DELAY);
    uint32_t max_seq, min_seq;
    scan(j->home, &max_seq, &min_seq);
    char path[64];
    snprintf(path, sizeof(path), BASE "/nvm-%08lx-%lu.bin", (unsigned long)j->home, (unsigned long)max_seq + 1);
    /* Written under a temporary name (never listed) and renamed once complete: a reboot or power
     * cut mid-write must not leave a truncated file that looks like a backup. */
    FILE *f = fopen(TMP_PATH, "wb");
    bool ok = f && fwrite(j->buf, 1, j->size, f) == j->size;
    if (f && fclose(f) != 0) ok = false;
    if (ok && rename(TMP_PATH, path) != 0) ok = false;
    if (!ok) {
        unlink(TMP_PATH);
        ESP_LOGE(TAG, "saving %s failed (flash full?)", path);
        snprintf(s_save_err, sizeof(s_save_err), "saving the %s backup failed (flash full?)",
                 j->automatic ? "automatic" : "controller");
        atomic_store(&s_failed_sig, j->sig); /* backup_tick lets the policy try again later */
    } else {
        s_save_err[0] = 0;
        ESP_LOGI(TAG, "%s backup saved: %s (%lu bytes)", j->automatic ? "automatic" : "controller", path,
                 (unsigned long)j->size);
        atomic_store(&s_saved_sig, j->sig);
        nvs_handle_t h;
        if (nvs_open("sys", NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_u32(h, "bk_sig", j->sig);
            nvs_commit(h);
            nvs_close(h);
        }
        while (scan(j->home, &max_seq, &min_seq) > KEEP) {
            snprintf(path, sizeof(path), BASE "/nvm-%08lx-%lu.bin", (unsigned long)j->home, (unsigned long)min_seq);
            if (unlink(path) != 0) break;
        }
    }
    xSemaphoreGive(s_fs_lock);
}

static void writer_task(void *arg)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = BASE, .partition_label = PART, .max_files = 6, .format_if_mount_failed = true};
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "backup storage unavailable: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    unlink(TMP_PATH); /* a write cut short by a reboot or power loss */
    size_t total = 0, used = 0;
    esp_spiffs_info(PART, &total, &used);
    nvs_handle_t h;
    uint32_t sig = 0;
    if (nvs_open("sys", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, "bk_sig", &sig);
        nvs_close(h);
    }
    atomic_store(&s_saved_sig, sig);
    atomic_store(&s_ready, true);
    ESP_LOGI(TAG, "backup storage: %u KB used of %u KB", (unsigned)(used / 1024), (unsigned)(total / 1024));
    for (;;) {
        job_t j;
        if (xQueueReceive(s_q, &j, portMAX_DELAY) != pdTRUE) continue;
        save(&j);
        free(j.buf);
    }
}

esp_err_t backup_start(void)
{
    s_q = xQueueCreate(2, sizeof(job_t));
    s_fs_lock = xSemaphoreCreateMutex();
    if (!s_q || !s_fs_lock) return ESP_ERR_NO_MEM;
    /* first mount formats the partition, which takes a while: keep it off the startup path */
    if (xTaskCreate(writer_task, "backup", 4096, NULL, 2, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void backup_note_activity(void) { atomic_store(&s_user_active, true); }

void backup_tick(zw_ctrl_t *c, uint32_t now)
{
    atomic_store(&s_cur_home, c->info.home_id);
    if (!atomic_load(&s_ready)) return;
    s_pol.saved_sig = atomic_load(&s_saved_sig);
    uint32_t failed = atomic_exchange(&s_failed_sig, 0);
    if (failed) zw_backup_save_result(&s_pol, failed, false);
    if (atomic_exchange(&s_user_active, false)) zw_backup_hold(&s_pol, now);

    bool automatic;
    switch (zw_backup_tick(&s_pol, c, now, &automatic)) {
    case ZW_BACKUP_SAVE: {
        job_t j = {.size = c->nvm.size, .home = c->nvm.home_id, .sig = zw_backup_signature(c), .automatic = automatic};
        j.buf = heap_caps_malloc_prefer(j.size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
        bool queued = false;
        if (j.buf) {
            memcpy(j.buf, c->nvm.buf, j.size);
            queued = xQueueSend(s_q, &j, 0) == pdTRUE;
            if (!queued) free(j.buf);
        }
        zw_backup_queued(&s_pol, c, j.sig, automatic, queued);
        break;
    }
    case ZW_BACKUP_STARTED:
        ESP_LOGI(TAG, "device list changed: starting an automatic controller backup");
        break;
    case ZW_BACKUP_FAILED:
        ESP_LOGW(TAG, "automatic backup failed: %s", c->nvm.error);
        break;
    default:
        break;
    }
}

cJSON *backup_list_json(void)
{
    cJSON *o = cJSON_CreateObject();
    bool ready = atomic_load(&s_ready);
    cJSON_AddBoolToObject(o, "available", ready);
    if (ready) {
        size_t total = 0, used = 0;
        esp_spiffs_info(PART, &total, &used);
        cJSON_AddNumberToObject(o, "used_kb", (double)(used / 1024));
        cJSON_AddNumberToObject(o, "total_kb", (double)(total / 1024));
    }
    cJSON *arr = cJSON_AddArrayToObject(o, "backups");
    if (!ready) return o;
    xSemaphoreTake(s_fs_lock, portMAX_DELAY);
    if (s_save_err[0]) cJSON_AddStringToObject(o, "last_error", s_save_err);
    DIR *d = opendir(BASE);
    if (d) {
        uint32_t cur = atomic_load(&s_cur_home);
        struct dirent *e;
        while ((e = readdir(d))) {
            uint32_t home, seq;
            if (!parse_name(e->d_name, &home, &seq)) continue;
            char path[300];
            snprintf(path, sizeof(path), BASE "/%s", e->d_name);
            struct stat st;
            if (stat(path, &st) != 0) continue;
            char hs[12];
            snprintf(hs, sizeof(hs), "%08lx", (unsigned long)home);
            cJSON *b = cJSON_CreateObject();
            cJSON_AddStringToObject(b, "name", e->d_name);
            cJSON_AddStringToObject(b, "home_id", hs);
            cJSON_AddNumberToObject(b, "seq", seq);
            cJSON_AddNumberToObject(b, "size", (double)st.st_size);
            cJSON_AddNumberToObject(b, "time", st.st_mtime > 1700000000 ? (double)st.st_mtime : 0);
            /* insert before the first entry that sorts after it (list_before), else append */
            int idx = 0, n = cJSON_GetArraySize(arr);
            for (; idx < n; idx++) {
                cJSON *x = cJSON_GetArrayItem(arr, idx);
                uint32_t xh = (uint32_t)strtoul(cJSON_GetObjectItem(x, "home_id")->valuestring, NULL, 16);
                uint32_t xs = (uint32_t)cJSON_GetObjectItem(x, "seq")->valuedouble;
                if (list_before(cur, home, seq, xh, xs)) break;
            }
            if (idx < n) cJSON_InsertItemInArray(arr, idx, b);
            else cJSON_AddItemToArray(arr, b);
        }
        closedir(d);
    }
    xSemaphoreGive(s_fs_lock);
    return o;
}

uint8_t *backup_read(const char *name, size_t *len)
{
    *len = 0;
    if (!atomic_load(&s_ready) || !backup_valid_name(name)) return NULL;
    char path[64];
    snprintf(path, sizeof(path), BASE "/%s", name);
    xSemaphoreTake(s_fs_lock, portMAX_DELAY);
    uint8_t *buf = NULL;
    FILE *f = fopen(path, "rb");
    if (f) {
        struct stat st;
        if (fstat(fileno(f), &st) == 0 && st.st_size > 0 && st.st_size <= 1024 * 1024) {
            buf = heap_caps_malloc_prefer(st.st_size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
            if (buf && fread(buf, 1, st.st_size, f) == (size_t)st.st_size) {
                *len = st.st_size;
            } else {
                free(buf);
                buf = NULL;
            }
        }
        fclose(f);
    }
    xSemaphoreGive(s_fs_lock);
    return buf;
}

bool backup_delete(const char *name)
{
    if (!atomic_load(&s_ready) || !backup_valid_name(name)) return false;
    char path[64];
    snprintf(path, sizeof(path), BASE "/%s", name);
    xSemaphoreTake(s_fs_lock, portMAX_DELAY);
    bool ok = unlink(path) == 0;
    xSemaphoreGive(s_fs_lock);
    return ok;
}

bool backup_newest_name(uint32_t home, char *name, size_t len)
{
    if (!atomic_load(&s_ready) || !home) return false;
    xSemaphoreTake(s_fs_lock, portMAX_DELAY);
    uint32_t max_seq, min_seq;
    int n = scan(home, &max_seq, &min_seq);
    xSemaphoreGive(s_fs_lock);
    if (!n) return false;
    snprintf(name, len, "nvm-%08lx-%lu.bin", (unsigned long)home, (unsigned long)max_seq);
    return true;
}

bool backup_is_current(const zw_ctrl_t *c)
{
    return atomic_load(&s_saved_sig) == zw_backup_signature(c);
}
