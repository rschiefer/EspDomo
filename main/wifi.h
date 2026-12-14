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
/* Connected to the home network (with an address). */
bool wifi_connected(void);
/* The setup access point is up (no working WiFi yet). */
bool wifi_setup_ap_on(void);
/* The home network's name and password (for handing to a device). ESP_ERR_NOT_FOUND = none. */
esp_err_t wifi_home_credentials(char *ssid, size_t ssid_len, char *pass, size_t pass_len);

/* A short-lived hotspot for setting up a device: "EspDomo-XXXX-cam", WPA2 with a random
 * password, on the home network's channel next to the normal connection, with a 2-minute WPS
 * push-button window. name gets its name. */
/* open_ssid: instead, an open hotspot with this name (no WPS) */
esp_err_t wifi_device_ap_start(char *name, size_t name_len, bool wps, const char *open_ssid);
void wifi_device_ap_stop(void);
enum { WIFI_DEV_WPS_WAITING, WIFI_DEV_WPS_DONE, WIFI_DEV_WPS_FAILED, WIFI_DEV_WPS_OVERLAP, WIFI_DEV_WPS_TIMEOUT };
/* Ends the WPS window (the hotspot stays). While WPS is open the hub's own traffic on the home
 * network stops (the radio waits for the device), so it is closed as soon as it is done. */
void wifi_device_wps_off(void);
/* pin: the device's 8-digit WPS PIN, or NULL/"" for push-button */
esp_err_t wifi_device_wps_on(const char *pin);
/* WIFI_DEV_WPS_*; the device's MAC, and its address (host order) once it has one, else 0 */
int wifi_device_ap_state(uint8_t mac[6], uint32_t *ip);

/* Short status line for the console. */
void wifi_status_line(char *buf, size_t len);
