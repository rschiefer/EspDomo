#pragma once
#include <stdbool.h>

#include "esp_err.h"

/* Start a scan of what is around the hub (ESP_ERR_INVALID_STATE while one runs). */
esp_err_t hubscan_start(bool network, bool wifi, bool bluetooth);
/* The latest results (running or done) as JSON; caller frees. */
char *hubscan_json(void);
