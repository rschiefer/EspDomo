#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "zw_ctrl.h"

/* Controller NVM backups saved on the ESP32 flash; see backup.c. */
esp_err_t backup_start(void);
void backup_tick(zw_ctrl_t *c, uint32_t now_ms); /* zw_driver task, about once a second */
void backup_note_activity(void);                 /* a user action (web UI): hold off automatic backups */
cJSON *backup_list_json(void); /* {"available","used_kb","total_kb","last_error"?,"backups":[...]} */
bool backup_valid_name(const char *name);
uint8_t *backup_read(const char *name, size_t *len); /* caller frees */
bool backup_delete(const char *name);
/* name of the newest saved backup of a network; false if there is none */
bool backup_newest_name(uint32_t home, char *name, size_t len);
/* the newest saved backup has the network's current device list (driver task) */
bool backup_is_current(const zw_ctrl_t *c);
