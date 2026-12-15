#pragma once
#include <stdbool.h>
#include "cJSON.h"
#include "esp_err.h"

/* the CC1101 on the hub */
#define RF433_CSN  10
#define RF433_MOSI 11
#define RF433_SCK  12
#define RF433_MISO 13
#define RF433_GDO0 4
#define RF433_GDO2 5

#include "hub_provider.h"

const hub_provider_t *rf433_init(void); /* the Govee sensors heard, as hub devices */
esp_err_t rf433_start(void);  /* ESP_ERR_NOT_FOUND: no radio wired */
bool rf433_running(void);
cJSON *rf433_json(bool raw);  /* status and the last signals heard (raw: latest pulse train) */
