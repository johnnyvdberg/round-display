/* radar_geo.h — the scope's projection: azimuthal equidistant around home, so every point is at
 * its true range and bearing from the centre (as tools/make_radar_map.py bakes the water).
 * x east, y north, in nautical miles. */
#pragma once
#include <math.h>

#define GEO_R_NM (6371008.8 / 1852.0)
#define GEO_RAD  (3.14159265358979323846 / 180.0)

typedef struct { double lat, lon, sin_lat, cos_lat; } geo_home_t;

static inline void geo_home(geo_home_t *h, double lat, double lon)
{
    h->lat = lat;
    h->lon = lon;
    h->sin_lat = sin(lat * GEO_RAD);
    h->cos_lat = cos(lat * GEO_RAD);
}

static inline void geo_xy(const geo_home_t *h, double lat, double lon, float *x, float *y)
{
    double p = lat * GEO_RAD, dl = (lon - h->lon) * GEO_RAD;
    double sp = sin(p), cp = cos(p), cdl = cos(dl);
    double cc = h->sin_lat * sp + h->cos_lat * cp * cdl;
    if (cc > 1) cc = 1;
    if (cc < -1) cc = -1;
    double c = acos(cc), k = c < 1e-9 ? 1.0 : c / sin(c);
    *x = (float)(k * cp * sin(dl) * GEO_R_NM);
    *y = (float)(k * (h->cos_lat * sp - h->sin_lat * cp * cdl) * GEO_R_NM);
}

/* -180 < a <= 180 */
static inline float geo_wrap(float a)
{
    while (a > 180) a -= 360;
    while (a <= -180) a += 360;
    return a;
}
