#pragma once
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* Diagnostics for the System page: the recent log lines (a ring in PSRAM, fed by every
 * ESP_LOGx call, which still go to the serial port too), the hub's health (memory, tasks with
 * their stack headroom and CPU share, storage) and the crash report the last panic left in the
 * coredump partition. */

/* Call early: from then on log lines are kept. */
void diag_init(void);
/* why the chip last restarted, in words */
const char *diag_reset_reason(void);

/* /api/diag/...: GET log?since=N | health | coredump; POST coredump/erase. Returns the HTTP
 * status; *out is malloc'd JSON. */
int diag_api(const char *method, const char *path, const char *query, char **out);

/* The coredump as stored (ELF), for download: its size (0 = none) and a piece of it. */
size_t diag_coredump_size(void);
esp_err_t diag_coredump_read(size_t offset, void *buf, size_t len);
