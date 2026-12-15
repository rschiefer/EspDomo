#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"

typedef struct {
    uint8_t addr, cls, speed, parent_port;
    uint16_t vid, pid;
    char maker[32], product[32];
} usbinfo_dev_t;

/* the devices on the USB port now (the USB hub included); -1 if USB isn't running */
int usbinfo_list(usbinfo_dev_t *out, int max);
/* an ESP32 board (own USB or a dev board's USB-serial chip): not to be taken for a Z-Wave stick */
bool usbinfo_is_espressif_board(uint16_t vid, uint16_t pid);
/* [{addr,id:"vvvv:pppp",class,speed,hub_port?,maker?,product?,kind?}] */
cJSON *usbinfo_json(void);
