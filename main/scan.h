#pragma once
#include <stdbool.h>

#include "esp_err.h"

/* Start a scan of what is around the hub (ESP_ERR_INVALID_STATE while one runs). */
esp_err_t hubscan_start(bool network, bool wifi, bool bluetooth);
/* Look for new devices by itself (network only): soon after start, then every 6 hours. Each
 * scan's new devices the hub can add (Kasa plugs, cameras, Bluetooth lights) are notified once. */
esp_err_t hubscan_auto_start(void);
/* The latest results (running or done) as JSON; caller frees. */
char *hubscan_json(void);
