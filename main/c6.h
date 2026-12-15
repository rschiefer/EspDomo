#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"

/* the ESP32-C6 802.15.4 radio on the USB hub: reads its reports, sends commands, programs it */
void c6_start(void);
/* one command line to the C6 ("dwell 8000", "only 15", "hello") */
esp_err_t c6_send(const char *line);
/* program the C6 with img (merged image written at 0; PSRAM, taken over and freed) */
esp_err_t c6_program(uint8_t *img, size_t len);
/* {state, firmware?, lines, sweeps, channels:[...], networks:[...], programming?, log?} */
cJSON *c6_json(bool with_log);
