#pragma once
/* The weather at the hub's location (weather.c, weather_model.h) */
#include "esp_err.h"

struct hub_provider;
/* the weather as a hub device: before zw_driver_set_providers */
const struct hub_provider *weather_init(void);
esp_err_t weather_start(void);
/* {"configured","place"?,"unit":"F"|"C","at"?,"error"?, temp, feels, humidity, wind, code, text,
 * icon, day, days:[...], tz} ; caller frees */
char *weather_json(void);
/* Save the place's name and/or the unit ("F" / "C"); NULL keeps it. Returns NULL or what's wrong. */
const char *weather_set(const char *place, const char *unit);
/* Places matching a name (blocking: a few seconds at most) as a JSON array; caller frees. NULL
 * with *err set. */
char *weather_places(const char *q, const char **err);
