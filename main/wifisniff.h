#pragma once
/* The hub's Wi-Fi listening windows: how strongly it hears each Wi-Fi device (wifisniff.c) */
#include "esp_err.h"

esp_err_t wifisniff_start(void);
/* {"channel","last_window","windows","window_s","every_s","devices":[...]} (wifiheard.h); caller frees */
char *wifisniff_json(void);
