/*
 * WiFi: station mode with stored credentials; falls back to a setup access point
 * ("EspDomo-XXXX", password "zwavesetup") when unconfigured or the network is
 * unreachable (after 30 s for new credentials, 15 min for ones that have worked before).
 * mDNS advertises http://espdomo.local.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

struct cJSON;

#define WIFI_AP_PASSWORD "zwavesetup"
#define WIFI_HOSTNAME "espdomo"

esp_err_t wifi_start(void);
esp_err_t wifi_set_credentials(const char *ssid, const char *password);
esp_err_t wifi_forget(void);
void wifi_status_json(struct cJSON *obj);
/* The setup access point is up (no working WiFi yet). */
bool wifi_setup_ap_on(void);
/* Short status line for the console. */
void wifi_status_line(char *buf, size_t len);
