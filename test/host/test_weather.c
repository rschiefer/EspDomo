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
