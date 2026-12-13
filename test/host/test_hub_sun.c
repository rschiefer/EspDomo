/* hub_sun: sunrise and sunset against published times. */
#include <stdlib.h>

#include "hub_sun.h"
#include "testing.h"

/* days since 1970-01-01 */
static int32_t day_of(int y, int m, int d)
{
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

#define NEAR(got, want) CHECK(llabs((got) - (want)) <= 180) /* 3 minutes */

TEST(hub_sun_known_places)
{
    int64_t r, s;
    /* New York, 2024-06-21: 05:25 and 20:31 EDT (09:25 and 00:31 UTC) */
    CHECK(hub_sun_times(40.7128, -74.0060, day_of(2024, 6, 21), &r, &s));
    NEAR(r, 1718961900);  /* 2024-06-21 09:25 UTC */
    NEAR(s, 1719016260);   /* 2024-06-22 00:31 UTC */
    /* London, 2024-12-21: 08:04 and 15:54 GMT */
    CHECK(hub_sun_times(51.5074, -0.1278, day_of(2024, 12, 21), &r, &s));
    NEAR(r, 1734768240);
    NEAR(s, 1734796440);
    /* Sydney, 2024-12-21: 05:41 and 20:05 AEDT (18:41 and 09:05 UTC) */
    CHECK(hub_sun_times(-33.8688, 151.2093, day_of(2024, 12, 21), &r, &s));
    NEAR(r, 1734720060); /* 2024-12-20 18:41 UTC */
    NEAR(s, 1734771900);  /* 2024-12-21 09:05 UTC */
    /* polar night and bad places */
    CHECK(!hub_sun_times(78.2, 15.6, day_of(2024, 12, 21), &r, &s));
    CHECK(!hub_sun_times(91, 0, day_of(2024, 6, 21), &r, &s));
}
