#include "hub_sun.h"

#include <math.h>

static double rad(double d) { return d * M_PI / 180.0; }
static double deg(double r) { return r * 180.0 / M_PI; }

bool hub_sun_times(double lat, double lon, int32_t day, int64_t *rise, int64_t *set)
{
    if (!(lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180)) return false;
    double n = (double)day - 10957.0;                      /* days since 2000-01-01 */
    double js = n - lon / 360.0;                           /* mean solar noon */
    double m = fmod(357.5291 + 0.98560028 * js, 360.0);    /* solar mean anomaly */
    double c = 1.9148 * sin(rad(m)) + 0.0200 * sin(rad(2 * m)) + 0.0003 * sin(rad(3 * m));
    double l = fmod(m + c + 180.0 + 102.9372, 360.0);      /* ecliptic longitude */
    double transit = 2451545.0 + js + 0.0053 * sin(rad(m)) - 0.0069 * sin(rad(2 * l));
    double sd = sin(rad(l)) * sin(rad(23.4397));           /* declination */
    double cd = cos(asin(sd));
    double cw = (sin(rad(-0.833)) - sin(rad(lat)) * sd) / (cos(rad(lat)) * cd);
    if (cw < -1.0 || cw > 1.0) return false;
    double w = deg(acos(cw)) / 360.0;
    if (rise) *rise = (int64_t)llround((transit - w - 2440587.5) * 86400.0);
    if (set) *set = (int64_t)llround((transit + w - 2440587.5) * 86400.0);
    return true;
}
