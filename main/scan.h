#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/* Start a scan of what is around the hub (ESP_ERR_INVALID_STATE while one runs). */
esp_err_t hubscan_start(bool network, bool wifi, bool bluetooth);
/* Look for new devices by itself (network only): soon after start, then every 6 hours. Each
 * scan's new devices the hub can add (Kasa plugs, cameras, Bluetooth lights) are notified once. */
esp_err_t hubscan_auto_start(void);
/* The latest results (running or done) as JSON; caller frees. */
char *hubscan_json(void);
/* true while a scan runs (its Wi-Fi part changes channels: the Wi-Fi listening waits) */
bool hubscan_running(void);
/* Each network device the latest scan found with its hardware address: ip in host order */
void hubscan_addresses(void (*cb)(const uint8_t mac[6], uint32_t ip, void *ctx), void *ctx);
