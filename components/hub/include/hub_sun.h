/* Sunrise and sunset (the "sunrise equation", as NOAA's calculator: within a minute or two). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sunrise and sunset in unix time for the date `day` (days since 1970-01-01) at lat/lon
 * (degrees, north and east positive). false when the sun doesn't rise or set that day
 * (polar day or night) or the place is invalid. */
bool hub_sun_times(double lat, double lon, int32_t day, int64_t *rise, int64_t *set);

#ifdef __cplusplus
}
#endif
