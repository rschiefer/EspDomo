/*
 * Tailscale (optional; off until turned on): joins the hub to a tailnet with MicroLink
 * (components/microlink), so the web page and API are reachable at the hub's 100.x address
 * from anywhere on the tailnet, without opening ports on the router.
 */
#pragma once

#include "esp_err.h"

struct cJSON;

/* At boot, once WiFi is started: connects if turned on. */
esp_err_t tailscale_start(void);

/* {enabled, name, has_key, state, ip?, peers:[{name, ip, online, direct}], login_url?, error?} */
void tailscale_status_json(struct cJSON *o);

/* POST /api/system/tailscale: {enabled?, auth_key?, name?, logout?}. Saves, then reconnects in the
 * background. Returns NULL, or what is wrong with the request. */
const char *tailscale_configure(const struct cJSON *body);
