/* HTTP server: web UI at "/", JSON API under "/api/", firmware upload at "/api/system/ota". */
#pragma once

#include "esp_err.h"

esp_err_t web_start(void);
/* Basic-auth password for the web UI/API (user "admin"); empty/NULL disables auth. */
esp_err_t web_set_password(const char *password);
/* A new firmware image still on probation (rollback pending): keep it. Called before a reboot the
 * user asked for (web UI, console) or a new upload: the image works well enough for that, and a
 * reset while it is pending would silently boot the previous firmware. */
void ota_confirm_if_pending(void);
