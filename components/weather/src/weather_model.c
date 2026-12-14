#include "weather_model.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

void wx_forecast_path(double lat, double lon, bool f, char *buf, size_t len)
{
    snprintf(buf, len,
             "/v1/forecast?latitude=%.4f&longitude=%.4f"
             "&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m,is_day"
             "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
             "&timezone=auto&forecast_days=%d%s",
             lat, lon, WX_DAYS, f ? "&temperature_unit=fahrenheit&wind_speed_unit=mph" : "");
}

static bool num(const cJSON *o, const char *k, double *v)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    if (!cJSON_IsNumber(x)) return false;
    *v = x->valuedouble;
    return true;
}

static const cJSON *arr_at(const cJSON *o, const char *k, int i)
{
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsArray(a) ? cJSON_GetArrayItem(a, i) : NULL;
}

bool wx_parse_forecast(const char *json, wx_now_t *w)
{
    memset(w, 0, sizeof(*w));
    cJSON *o = cJSON_Parse(json);
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(o, "current");
    double t, code, v;
    if (!cur || !num(cur, "temperature_2m", &t) || !num(cur, "weather_code", &code)) {
        cJSON_Delete(o);
        return false;
    }
    w->temp = t;
    w->code = (int)code;
    w->feels = num(cur, "apparent_temperature", &v) ? v : t;
    w->humidity = num(cur, "relative_humidity_2m", &v) ? (int)lround(v) : -1;
    w->wind = num(cur, "wind_speed_10m", &v) ? v : -1;
    w->day = !num(cur, "is_day", &v) || v != 0;
    const cJSON *tz = cJSON_GetObjectItemCaseSensitive(o, "timezone");
    if (cJSON_IsString(tz)) snprintf(w->tz, sizeof(w->tz), "%s", tz->valuestring);
    const cJSON *d = cJSON_GetObjectItemCaseSensitive(o, "daily");
    for (int i = 0; d && i < WX_DAYS; i++) {
        const cJSON *date = arr_at(d, "time", i), *c = arr_at(d, "weather_code", i);
        const cJSON *hi = arr_at(d, "temperature_2m_max", i), *lo = arr_at(d, "temperature_2m_min", i);
        const cJSON *rain = arr_at(d, "precipitation_probability_max", i);
        if (!cJSON_IsString(date) || !cJSON_IsNumber(c) || !cJSON_IsNumber(hi) || !cJSON_IsNumber(lo)) break;
        snprintf(w->days[i].date, sizeof(w->days[i].date), "%s", date->valuestring);
        w->days[i].code = c->valueint;
        w->days[i].hi = hi->valuedouble;
        w->days[i].lo = lo->valuedouble;
        w->days[i].rain = cJSON_IsNumber(rain) ? rain->valueint : -1;
        w->n_days = i + 1;
    }
    cJSON_Delete(o);
    w->ok = true;
    return true;
}

static double r1(double v) { return round(v * 10) / 10; }

cJSON *wx_json(const wx_now_t *w)
{
    cJSON *o = cJSON_CreateObject();
    if (!w->ok) return o;
    cJSON_AddNumberToObject(o, "temp", r1(w->temp));
    cJSON_AddNumberToObject(o, "feels", r1(w->feels));
    if (w->humidity >= 0) cJSON_AddNumberToObject(o, "humidity", w->humidity);
    if (w->wind >= 0) cJSON_AddNumberToObject(o, "wind", r1(w->wind));
    cJSON_AddNumberToObject(o, "code", w->code);
    cJSON_AddStringToObject(o, "text", wx_text(w->code));
    cJSON_AddStringToObject(o, "icon", wx_icon(w->code, w->day));
    cJSON_AddBoolToObject(o, "day", w->day);
    cJSON *days = cJSON_AddArrayToObject(o, "days");
    for (int i = 0; i < w->n_days; i++) {
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "date", w->days[i].date);
        cJSON_AddNumberToObject(x, "code", w->days[i].code);
        cJSON_AddStringToObject(x, "text", wx_text(w->days[i].code));
        cJSON_AddStringToObject(x, "icon", wx_icon(w->days[i].code, true));
        cJSON_AddNumberToObject(x, "hi", r1(w->days[i].hi));
        cJSON_AddNumberToObject(x, "lo", r1(w->days[i].lo));
        if (w->days[i].rain >= 0) cJSON_AddNumberToObject(x, "rain", w->days[i].rain);
        cJSON_AddItemToArray(days, x);
    }
    if (w->tz[0]) cJSON_AddStringToObject(o, "tz", w->tz);
    return o;
}

/* WMO 4677 codes as Open-Meteo uses them */
const char *wx_text(int c)
{
    switch (c) {
    case 0: return "Clear";
    case 1: return "Mostly clear";
    case 2: return "Partly cloudy";
    case 3: return "Overcast";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: return "Drizzle";
    case 56: case 57: return "Freezing drizzle";
    case 61: return "Light rain";
    case 63: return "Rain";
    case 65: return "Heavy rain";
    case 66: case 67: return "Freezing rain";
    case 71: return "Light snow";
    case 73: return "Snow";
    case 75: return "Heavy snow";
    case 77: return "Snow grains";
    case 80: case 81: return "Showers";
    case 82: return "Heavy showers";
    case 85: case 86: return "Snow showers";
    case 95: return "Thunderstorm";
    case 96: case 99: return "Thunderstorm with hail";
    default: return "Unknown";
    }
}

const char *wx_icon(int c, bool day)
{
    if (c == 0) return day ? "☀️" : "🌙";
    if (c == 1 || c == 2) return day ? "⛅" : "☁️";
    if (c == 3) return "☁️";
    if (c == 45 || c == 48) return "🌫️";
    if ((c >= 51 && c <= 67) || (c >= 80 && c <= 82)) return "🌧️";
    if ((c >= 71 && c <= 77) || c == 85 || c == 86) return "🌨️";
    if (c >= 95) return "⛈️";
    return "🌡️";
}

bool wx_search_path(const char *name, char *buf, size_t len)
{
    size_t k = (size_t)snprintf(buf, len, "/v1/search?count=5&language=en&format=json&name=");
    size_t n = 0;
    for (const char *p = name; *p && k + 4 < len; p++) {
        unsigned char ch = (unsigned char)*p;
        if (isalnum(ch) || ch == '-' || ch == '.' || ch == '_') buf[k++] = (char)ch;
        else k += (size_t)snprintf(buf + k, len - k, "%%%02X", ch);
        n++;
    }
    buf[k < len ? k : len - 1] = 0;
    return n >= 2 && n <= 60;
}

cJSON *wx_parse_places(const char *json)
{
    cJSON *o = cJSON_Parse(json);
    if (!o) return NULL;
    cJSON *out = cJSON_CreateArray();
    const cJSON *r, *res = cJSON_GetObjectItemCaseSensitive(o, "results");
    cJSON_ArrayForEach(r, res)
    {
        double lat, lon;
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(r, "name");
        if (!cJSON_IsString(name) || !num(r, "latitude", &lat) || !num(r, "longitude", &lon)) continue;
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "name", name->valuestring);
        static const char *const keys[][2] = {{"admin1", "region"}, {"country", "country"},
                                              {"country_code", "country_code"}, {"timezone", "tz"}};
        for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
            const cJSON *v = cJSON_GetObjectItemCaseSensitive(r, keys[i][0]);
            if (cJSON_IsString(v)) cJSON_AddStringToObject(x, keys[i][1], v->valuestring);
        }
        cJSON_AddNumberToObject(x, "lat", round(lat * 1e4) / 1e4);
        cJSON_AddNumberToObject(x, "lon", round(lon * 1e4) / 1e4);
        cJSON_AddItemToArray(out, x);
    }
    cJSON_Delete(o);
    return out;
}

/* ---- the weather as hub sensors ---- */

bool wx_raining(int c) { return (c >= 51 && c <= 67) || (c >= 80 && c <= 82) || c >= 95; }
bool wx_snowing(int c) { return (c >= 71 && c <= 77) || c == 85 || c == 86; }

typedef struct {
    const char *key, *name, *domain, *dev_class, *unit; /* unit: "T" temperature, "W" wind */
} wx_ent_t;
static const wx_ent_t WX_ENT[WX_ENTITY_MAX] = {
    {"temperature", "Temperature", "sensor", "temperature", "T"},
    {"feels_like", "Feels like", "sensor", "temperature", "T"},
    {"humidity", "Humidity", "sensor", "humidity", "%"},
    {"wind", "Wind", "sensor", "wind_speed", "W"},
    {"condition", "Condition", "sensor", NULL, NULL},
    {"raining", "Raining", "binary_sensor", "moisture", NULL},
    {"snowing", "Snowing", "binary_sensor", NULL, NULL},
    {"today_high", "Today's high", "sensor", "temperature", "T"},
    {"today_low", "Today's low", "sensor", "temperature", "T"},
    {"rain_today", "Chance of rain today", "sensor", NULL, "%"},
    {"tomorrow_high", "Tomorrow's high", "sensor", "temperature", "T"},
    {"tomorrow_low", "Tomorrow's low", "sensor", "temperature", "T"},
    {"rain_tomorrow", "Chance of rain tomorrow", "sensor", NULL, "%"},
};

int wx_hub_device(const char *place, bool f, hub_device_t *d, hub_entity_t *ents, int max)
{
    memset(d, 0, sizeof(*d));
    snprintf(d->id, sizeof(d->id), WX_DEVICE_ID);
    snprintf(d->name, sizeof(d->name), "%s%s", place && *place ? "Weather " : "Weather", place && *place ? place : "");
    snprintf(d->manufacturer, sizeof(d->manufacturer), "Open-Meteo");
    snprintf(d->model, sizeof(d->model), "Forecast");
    int n = 0;
    for (; n < WX_ENTITY_MAX && n < max; n++) {
        const wx_ent_t *x = &WX_ENT[n];
        hub_entity_t *e = &ents[n];
        memset(e, 0, sizeof(*e));
        snprintf(e->unique_id, sizeof(e->unique_id), "weather_%s", x->key);
        snprintf(e->device_id, sizeof(e->device_id), WX_DEVICE_ID);
        snprintf(e->name, sizeof(e->name), "%s", x->name);
        e->domain = x->domain;
        e->device_class = x->dev_class;
        e->unit = !x->unit ? NULL : !strcmp(x->unit, "T") ? (f ? "°F" : "°C") : !strcmp(x->unit, "W") ? (f ? "mph" : "km/h") : x->unit;
        if (!strcmp(x->domain, "sensor") && x->unit) e->state_class = "measurement";
    }
    return n;
}

static void put_num(char *st, size_t len, double v) { snprintf(st, len, "%g", round(v * 10) / 10); }

bool wx_hub_state(const wx_now_t *w, bool have, const char *uid, char *st, size_t len, cJSON *attrs)
{
    if (strncmp(uid, "weather_", 8)) return false;
    const char *k = uid + 8;
    int i = 0;
    while (i < WX_ENTITY_MAX && strcmp(WX_ENT[i].key, k)) i++;
    if (i == WX_ENTITY_MAX) return false;
    if (!have || !w || !w->ok) {
        snprintf(st, len, "unavailable");
        return true;
    }
    const int day = !strncmp(k, "tomorrow", 8) || !strcmp(k, "rain_tomorrow") ? 1 : 0;
    bool has_day = w->n_days > day;
    if (!strcmp(k, "temperature")) put_num(st, len, w->temp);
    else if (!strcmp(k, "feels_like")) put_num(st, len, w->feels);
    else if (!strcmp(k, "humidity")) w->humidity >= 0 ? snprintf(st, len, "%d", w->humidity) : snprintf(st, len, "unknown");
    else if (!strcmp(k, "wind")) w->wind >= 0 ? put_num(st, len, w->wind) : (void)snprintf(st, len, "unknown");
    else if (!strcmp(k, "condition")) {
        snprintf(st, len, "%s", wx_text(w->code));
        if (attrs) {
            cJSON_AddNumberToObject(attrs, "code", w->code);
            cJSON_AddStringToObject(attrs, "icon", wx_icon(w->code, w->day));
        }
    } else if (!strcmp(k, "raining")) snprintf(st, len, "%s", wx_raining(w->code) ? "on" : "off");
    else if (!strcmp(k, "snowing")) snprintf(st, len, "%s", wx_snowing(w->code) ? "on" : "off");
    else if (!has_day) snprintf(st, len, "unknown");
    else if (strstr(k, "_high")) put_num(st, len, w->days[day].hi);
    else if (strstr(k, "_low")) put_num(st, len, w->days[day].lo);
    else if (w->days[day].rain >= 0) snprintf(st, len, "%d", w->days[day].rain);
    else snprintf(st, len, "unknown");
    if (attrs && has_day && (day || !strncmp(k, "today", 5) || !strcmp(k, "rain_today"))) {
        cJSON_AddStringToObject(attrs, "date", w->days[day].date);
        cJSON_AddStringToObject(attrs, "forecast", wx_text(w->days[day].code));
    }
    return true;
}
