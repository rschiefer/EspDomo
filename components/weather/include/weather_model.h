/*
 * The weather at the hub's location, from Open-Meteo (open-meteo.com: free, no account or key),
 * and the place search used to set that location. Plain C, no ESP-IDF: main/weather.c fetches,
 * this file builds the request paths, reads the answers and words the weather codes.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_provider.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define WX_DAYS 3
#define WX_HOST "api.open-meteo.com"
#define WX_GEO_HOST "geocoding-api.open-meteo.com"

typedef struct {
    bool ok;
    double temp, feels, wind;   /* in the asked units (°F / mph or °C / km/h) */
    int humidity;               /* % */
    int code;                   /* WMO weather code */
    bool day;
    int n_days;
    struct {
        char date[11];          /* YYYY-MM-DD */
        int code;
        double hi, lo;
        int rain;               /* chance of rain, %; -1 = not given */
    } days[WX_DAYS];
    char tz[48];                /* IANA zone of the place, e.g. "America/New_York" */
} wx_now_t;

/* The forecast path for a location: current conditions and three days */
void wx_forecast_path(double lat, double lon, bool fahrenheit, char *buf, size_t len);
/* Reads Open-Meteo's answer; false if it isn't one */
bool wx_parse_forecast(const char *json, wx_now_t *w);
/* {"temp","feels","humidity","wind","code","text","icon","day","days":[{date,code,text,icon,hi,lo,rain}],"tz"} */
struct cJSON *wx_json(const wx_now_t *w);

/* WMO code in words ("Light rain") and as an emoji */
const char *wx_text(int code);
const char *wx_icon(int code, bool day);

/* Place search: path for a name, and its answer trimmed to
 * [{"name","region","country","country_code","lat","lon","tz"}] (NULL if not an answer) */
bool wx_search_path(const char *name, char *buf, size_t len);
struct cJSON *wx_parse_places(const char *json);

/* The weather as a hub device ("weather_home") and its entities: sensors for automations,
 * history and Home Assistant. have = w holds a recent answer (else the states are
 * "unavailable"). */
#define WX_DEVICE_ID "weather_home"
#define WX_ENTITY_MAX 13
int wx_hub_device(const char *place, bool fahrenheit, hub_device_t *dev, hub_entity_t *entities, int max);
bool wx_hub_state(const wx_now_t *w, bool have, const char *uid, char *state, size_t len, struct cJSON *attrs);
/* rain (drizzle, rain, showers, thunderstorms) / snow, from the code */
bool wx_raining(int code);
bool wx_snowing(int code);

#ifdef __cplusplus
}
#endif
