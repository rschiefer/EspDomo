#include "history.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"

static const char *TAG = "history";

#define DIR_PATH        "/data"
#define HIST_FILES      8
#define HIST_FILE_BYTES (256 * 1024)

static int s_seq = -1; /* current file number */

static int file_seq(const char *name)
{
    int n;
    char tail[8];
    if (sscanf(name, "hist_%d.%7s", &n, tail) != 2 || strcmp(tail, "txt") || n < 0) return -1;
    return n;
}

static void path_of(int seq, char *out, size_t len) { snprintf(out, len, DIR_PATH "/hist_%d.txt", seq); }

/* the lowest and highest file numbers there are */
static void scan(int *lo, int *hi)
{
    *lo = -1;
    *hi = -1;
    DIR *d = opendir(DIR_PATH);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        int n = file_seq(e->d_name);
        if (n < 0) continue;
        if (*lo < 0 || n < *lo) *lo = n;
        if (n > *hi) *hi = n;
    }
    closedir(d);
}

void history_load(hub_history_t *h)
{
    int lo, hi;
    scan(&lo, &hi);
    s_seq = hi < 0 ? 0 : hi;
    if (hi < 0) return;
    char *line = malloc(256);
    if (!line) return;
    int n = 0;
    for (int s = lo; s <= hi; s++) {
        char path[48];
        path_of(s, path, sizeof(path));
        FILE *f = fopen(path, "r");
        if (!f) continue;
        while (fgets(line, 256, f)) n += hub_history_load_line(h, line);
        fclose(f);
    }
    free(line);
    ESP_LOGI(TAG, "%d records loaded (files %d..%d)", n, lo, hi);
}

void history_flush(hub_history_t *h)
{
    if (!h->unsaved || s_seq < 0) return;
    char path[48];
    path_of(s_seq, path, sizeof(path));
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size >= HIST_FILE_BYTES) {
        s_seq++;
        path_of(s_seq, path, sizeof(path));
        int lo, hi;
        scan(&lo, &hi);
        for (int s = lo; s >= 0 && s <= s_seq - HIST_FILES; s++) {
            char old[48];
            path_of(s, old, sizeof(old));
            remove(old);
        }
    }
    FILE *f = fopen(path, "a");
    if (!f) {
        ESP_LOGW(TAG, "can't write %s", path);
        return;
    }
    char *buf = malloc(4096);
    size_t n;
    while (buf && (n = hub_history_take_unsaved(h, buf, 4096)) > 0) {
        if (fwrite(buf, 1, n, f) != n) {
            ESP_LOGW(TAG, "write failed (storage full?)");
            break;
        }
    }
    free(buf);
    fclose(f);
}
