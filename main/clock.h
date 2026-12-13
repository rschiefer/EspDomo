#pragma once
#include <stdbool.h>

#include "cJSON.h"
#include "esp_err.h"

/* Wall clock: SNTP (pool.ntp.org) once WiFi is up, POSIX TZ string kept in NVS. */
void clock_start(void);
bool clock_valid(void);
/* POSIX TZ, e.g. "EST5EDT,M3.2.0,M11.1.0"; call from the driver task (it reads local time). */
esp_err_t clock_set_tz(const char *tz);
/* Set the time from a client (the web UI does when SNTP hasn't: networks without internet). */
esp_err_t clock_set_epoch(double epoch_s);
/* The hub's location, for sunrise and sunset: degrees, north and east positive. Kept in NVS.
 * clock_set_location(NAN, NAN) forgets it. */
esp_err_t clock_set_location(double lat, double lon);
bool clock_location(double *lat, double *lon);
/* bumped whenever the location or the time zone changes: today's sun times need redoing */
unsigned clock_seq(void);
void clock_status_json(cJSON *o);
