/*
 * Long-term statistics on flash: hub_stats.h lines appended to text files in the storage
 * partition, hours and days apart (hours are kept for weeks, days for over a year):
 *   /data/stat_h_<n>.txt  STAT_H_FILES of up to STAT_FILE_BYTES
 *   /data/stat_d_<n>.txt  STAT_D_FILES of them
 * The oldest file of a set is deleted when a new one starts. Driver task only.
 */
#include "stats.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "stats";

#define DIR_PATH        "/data"
#define STAT_FILE_BYTES (256 * 1024)
#define STAT_H_FILES    8 /* ~2 MB: 31 days of hours for ~50 sensors */
#define STAT_D_FILES    4 /* ~1 MB: 400 days for ~50 sensors */

typedef struct {
    char set; /* 'h' / 'd' */
    int files;
    int seq;  /* the file written to now, -1 = not loaded */
} fileset_t;

static fileset_t s_sets[2] = {{'h', STAT_H_FILES, -1}, {'d', STAT_D_FILES, -1}};

static int file_seq(char set, const char *name)
{
    int n;
    char c, tail[8];
    if (sscanf(name, "stat_%c_%d.%7s", &c, &n, tail) != 3 || c != set || strcmp(tail, "txt") || n < 0) return -1;
    return n;
}

static void path_of(char set, int seq, char *out, size_t len) { snprintf(out, len, DIR_PATH "/stat_%c_%d.txt", set, seq); }

static void scan(char set, int *lo, int *hi)
{
    *lo = *hi = -1;
    DIR *d = opendir(DIR_PATH);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        int n = file_seq(set, e->d_name);
        if (n < 0) continue;
        if (*lo < 0 || n < *lo) *lo = n;
        if (n > *hi) *hi = n;
    }
    closedir(d);
}

void stats_load(hub_stats_t *s)
{
    char *line = heap_caps_malloc(256, MALLOC_CAP_SPIRAM);
    if (!line) return;
    for (int k = 0; k < 2; k++) {
        fileset_t *fs = &s_sets[k];
        int lo, hi, n = 0;
        scan(fs->set, &lo, &hi);
        fs->seq = hi < 0 ? 0 : hi;
        for (int q = lo; hi >= 0 && q <= hi; q++) {
            char path[48];
            path_of(fs->set, q, path, sizeof(path));
            FILE *f = fopen(path, "r");
            if (!f) continue;
            while (fgets(line, 256, f)) n += hub_stats_load_line(s, line);
            fclose(f);
        }
        if (n) ESP_LOGI(TAG, "%d %s loaded (files %d..%d)", n, fs->set == 'h' ? "hours" : "days", lo, hi);
    }
    heap_caps_free(line);
}

static FILE *open_for(fileset_t *fs)
{
    char path[48];
    path_of(fs->set, fs->seq, path, sizeof(path));
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size >= STAT_FILE_BYTES) {
        fs->seq++;
        path_of(fs->set, fs->seq, path, sizeof(path));
        int lo, hi;
        scan(fs->set, &lo, &hi);
        for (int q = lo; q >= 0 && q <= fs->seq - fs->files; q++) {
            char old[48];
            path_of(fs->set, q, old, sizeof(old));
            remove(old);
        }
    }
    return fopen(path, "a");
}

void stats_flush(hub_stats_t *s)
{
    if (!s->unsaved_len || s_sets[0].seq < 0) return;
    char *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    if (!buf) return;
    FILE *fh = NULL, *fd = NULL;
    size_t n;
    while ((n = hub_stats_take_unsaved(s, buf, 4096)) > 0) {
        /* each line to its set */
        for (size_t i = 0; i < n;) {
            char *nl = memchr(buf + i, '\n', n - i);
            size_t len = (size_t)(nl - (buf + i)) + 1;
            bool day = buf[i] == 'd';
            FILE **f = day ? &fd : &fh;
            if (!*f) *f = open_for(&s_sets[day ? 1 : 0]);
            if (*f && fwrite(buf + i, 1, len, *f) != len) ESP_LOGW(TAG, "write failed (storage full?)");
            i += len;
        }
    }
    if (fh) fclose(fh);
    if (fd) fclose(fd);
    heap_caps_free(buf);
}
