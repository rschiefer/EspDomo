#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "testing.h"
#include "weather_model.h"

/* a trimmed Open-Meteo answer */
static const char *FORECAST =
    "{\"latitude\":40.71,\"longitude\":-73.99,\"timezone\":\"America/New_York\","
    "\"current\":{\"time\":\"2026-12-14T14:00\",\"temperature_2m\":59.6,\"relative_humidity_2m\":87,"
    "\"apparent_temperature\":55.2,\"weather_code\":3,\"wind_speed_10m\":14.5,\"is_day\":1},"
    "\"daily\":{\"time\":[\"2026-12-14\",\"2026-12-15\",\"2026-12-16\"],\"weather_code\":[63,65,0],"
    "\"temperature_2m_max\":[63.0,62.7,53.4],\"temperature_2m_min\":[46.9,53.4,37.3],"
    "\"precipitation_probability_max\":[90,null,10]}}";

TEST(weather_forecast)
{
    char path[512];
    wx_forecast_path(40.71, -74.01, true, path, sizeof(path));
    CHECK(strstr(path, "latitude=40.7100&longitude=-74.0100") && strstr(path, "temperature_unit=fahrenheit"));
    wx_forecast_path(52.52, 13.4, false, path, sizeof(path));
    CHECK(!strstr(path, "fahrenheit"));

    wx_now_t w;
    CHECK(wx_parse_forecast(FORECAST, &w));
    CHECK(w.ok && w.code == 3 && w.humidity == 87 && w.day && w.n_days == 3);
    CHECK(w.temp > 59.5 && w.temp < 59.7);
    CHECK_STR(w.tz, "America/New_York");
    cJSON *j = wx_json(&w);
    CHECK_STR(cJSON_GetObjectItem(j, "text")->valuestring, "Overcast");
    cJSON *d = cJSON_GetObjectItem(j, "days");
    CHECK_EQ(cJSON_GetArraySize(d), 3);
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(d, 0), "text")->valuestring, "Rain");
    CHECK_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(d, 0), "rain")->valueint, 90);
    CHECK(!cJSON_GetObjectItem(cJSON_GetArrayItem(d, 1), "rain")); /* not given */
    cJSON_Delete(j);

    CHECK(!wx_parse_forecast("{\"error\":true,\"reason\":\"bad\"}", &w));
    CHECK(!wx_parse_forecast("not json", &w));
    CHECK_STR(wx_icon(0, false), "🌙");
    CHECK_STR(wx_text(95), "Thunderstorm");
    CHECK_STR(wx_text(1234), "Unknown");
}

TEST(weather_place_search)
{
    char path[256];
    CHECK(wx_search_path("St. Louis, MO", path, sizeof(path)));
    CHECK(strstr(path, "name=St.%20Louis%2C%20MO") != NULL);
    CHECK(!wx_search_path("x", path, sizeof(path)));
    cJSON *a = wx_parse_places("{\"results\":[{\"name\":\"Springfield\",\"latitude\":39.80172,\"longitude\":-89.64371,"
                               "\"admin1\":\"Illinois\",\"country\":\"United States\",\"country_code\":\"US\","
                               "\"timezone\":\"America/Chicago\"},{\"name\":\"bad\"}]}");
    CHECK(a && cJSON_GetArraySize(a) == 1);
    cJSON *p = cJSON_GetArrayItem(a, 0);
    CHECK_STR(cJSON_GetObjectItem(p, "region")->valuestring, "Illinois");
    CHECK_STR(cJSON_GetObjectItem(p, "tz")->valuestring, "America/Chicago");
    CHECK(cJSON_GetObjectItem(p, "lat")->valuedouble == 39.8017);
    cJSON_Delete(a);
    a = wx_parse_places("{\"generationtime_ms\":0.1}"); /* nothing found */
    CHECK(a && cJSON_GetArraySize(a) == 0);
    cJSON_Delete(a);
}

TEST(weather_hub_sensors)
{
    hub_device_t d;
    hub_entity_t e[WX_ENTITY_MAX];
    int n = wx_hub_device("Home", true, &d, e, WX_ENTITY_MAX);
    CHECK(n == WX_ENTITY_MAX);
    CHECK_STR(d.id, "weather_home");
    CHECK_STR(d.name, "Weather Home");
    CHECK_STR(e[0].unique_id, "weather_temperature");
    CHECK_STR(e[0].unit, "°F");
    CHECK_STR(e[0].state_class, "measurement");
    CHECK_STR(e[3].unit, "mph");
    CHECK_STR(e[5].domain, "binary_sensor");
    CHECK(e[4].unit == NULL && e[4].state_class == NULL); /* the condition is words */
    for (int i = 0; i < n; i++) CHECK(!strncmp(e[i].unique_id, "weather_", 8) && !strncmp(e[i].device_id, "weather_", 8));
    wx_hub_device(NULL, false, &d, e, WX_ENTITY_MAX);
    CHECK_STR(d.name, "Weather");
    CHECK_STR(e[0].unit, "°C");
    CHECK_STR(e[3].unit, "km/h");

    wx_now_t w;
    CHECK(wx_parse_forecast(FORECAST, &w));
    char st[48];
    cJSON *a = cJSON_CreateObject();
    CHECK(wx_hub_state(&w, true, "weather_temperature", st, sizeof(st), NULL));
    CHECK_STR(st, "59.6");
    CHECK(wx_hub_state(&w, true, "weather_condition", st, sizeof(st), a));
    CHECK_STR(st, "Overcast");
    CHECK(cJSON_GetObjectItem(a, "code")->valueint == 3);
    CHECK(wx_hub_state(&w, true, "weather_raining", st, sizeof(st), NULL));
    CHECK_STR(st, "off");
    CHECK(wx_hub_state(&w, true, "weather_rain_today", st, sizeof(st), NULL));
    CHECK_STR(st, "90");
    CHECK(wx_hub_state(&w, true, "weather_rain_tomorrow", st, sizeof(st), NULL));
    CHECK_STR(st, "unknown"); /* null in the answer */
    cJSON_Delete(a);
    a = cJSON_CreateObject();
    CHECK(wx_hub_state(&w, true, "weather_tomorrow_low", st, sizeof(st), a));
    CHECK_STR(st, "53.4");
    CHECK_STR(cJSON_GetObjectItem(a, "date")->valuestring, "2026-12-15");
    cJSON_Delete(a);
    CHECK(wx_hub_state(&w, true, "weather_today_high", st, sizeof(st), NULL));
    CHECK_STR(st, "63");
    CHECK(wx_hub_state(&w, false, "weather_temperature", st, sizeof(st), NULL));
    CHECK_STR(st, "unavailable");
    CHECK(!wx_hub_state(&w, true, "weather_nope", st, sizeof(st), NULL));
    CHECK(!wx_hub_state(&w, true, "kasa_1", st, sizeof(st), NULL));
    w.code = 63;
    wx_hub_state(&w, true, "weather_raining", st, sizeof(st), NULL);
    CHECK_STR(st, "on");
    CHECK(wx_raining(95) && !wx_raining(73) && wx_snowing(73) && wx_snowing(85) && !wx_snowing(3));
}
