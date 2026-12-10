/* libm.c — the maths the radar screen needs (radar_ui.c, radar_model.c, radar_map.c and
 * radar_geo.h), for the freestanding wasm build: double sin, cos, atan2, asin, acos for the map
 * projection, and the float helpers for drawing. Accurate to a few ulp, which is far below what
 * a 360 px screen can show. floor, ceil, trunc, sqrt, min and max are single wasm instructions
 * (math.h maps them to builtins). */
#include <math.h>

static const double PI = 3.14159265358979323846, PI_2 = 1.57079632679489661923;

/* x in [-pi/4, pi/4] */
static double sin_k(double x)
{
    double x2 = x * x;
    return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72 * (1 - x2 / 110 * (1 - x2 / 156 * (1 - x2 / 210)))))));
}
static double cos_k(double x)
{
    double x2 = x * x;
    return 1 - x2 / 2 * (1 - x2 / 12 * (1 - x2 / 30 * (1 - x2 / 56 * (1 - x2 / 90 * (1 - x2 / 132 * (1 - x2 / 182))))));
}

/* quadrant q (x = q * pi/2 + r, r in [-pi/4, pi/4]) */
static double reduce(double x, long *q)
{
    double k = __builtin_nearbyint(x / PI_2);
    *q = (long)k;
    return (x - k * 1.57079632673412561417) - k * 6.07710050650619224932e-11;   /* pi/2 in two parts */
}

double sin(double x)
{
    long q;
    double r = reduce(x, &q);
    switch (q & 3) {
    case 0: return sin_k(r);
    case 1: return cos_k(r);
    case 2: return -sin_k(r);
    default: return -cos_k(r);
    }
}

double cos(double x)
{
    long q;
    double r = reduce(x, &q);
    switch (q & 3) {
    case 0: return cos_k(r);
    case 1: return -sin_k(r);
    case 2: return -cos_k(r);
    default: return sin_k(r);
    }
}

/* atan for x in [0, 1]: halve the angle twice (atan x = 2 atan(x / (1 + sqrt(1 + x^2)))),
 * then the series converges fast */
static double atan_k(double x)
{
    x = x / (1 + __builtin_sqrt(1 + x * x));
    x = x / (1 + __builtin_sqrt(1 + x * x));
    double x2 = x * x, s = 0;
    for (int n = 23; n >= 1; n -= 2) s = 1.0 / n - x2 * s;
    return 4 * x * s;
}

double atan(double x)
{
    double a = __builtin_fabs(x), r = a <= 1 ? atan_k(a) : PI_2 - atan_k(1 / a);
    return x < 0 ? -r : r;
}

double atan2(double y, double x)
{
    if (x == 0 && y == 0) return 0;
    if (x == 0) return y > 0 ? PI_2 : -PI_2;
    double r = atan(y / x);
    if (x > 0) return r;
    return y >= 0 ? r + PI : r - PI;
}

double asin(double x) { return atan2(x, __builtin_sqrt((1 - x) * (1 + x))); }
double acos(double x) { return atan2(__builtin_sqrt((1 - x) * (1 + x)), x); }

float atan2f(float y, float x) { return (float)atan2(y, x); }
float hypotf(float x, float y) { return (float)__builtin_sqrt((double)x * x + (double)y * y); }
float fmodf(float x, float y) { return y == 0 ? 0 : x - __builtin_truncf(x / y) * y; }
float roundf(float x) { return x < 0 ? -__builtin_floorf(-x + 0.5f) : __builtin_floorf(x + 0.5f); }
long lrintf(float x) { return (long)__builtin_rintf(x); }

/* e^x: x = k ln 2 + r, |r| <= ln 2 / 2, then 2^k by the exponent bits */
double exp(double x)
{
    if (x > 709) return 1.0 / 0.0;
    if (x < -745) return 0;
    double k = __builtin_nearbyint(x / 0.69314718055994530942);
    double r = x - k * 0.69314718055994530942, s = 1, t = 1;
    for (int n = 1; n < 18; n++) { t *= r / n; s += t; }
    long e = (long)k;
    union { double d; unsigned long long u; } p;
    while (e > 1000) { s *= 0x1p1000; e -= 1000; }
    while (e < -1000) { s *= 0x1p-1000; e += 1000; }
    p.u = (unsigned long long)(e + 1023) << 52;
    return s * p.d;
}

/* ln x = e ln 2 + 2 atanh((m - 1) / (m + 1)), m in [sqrt(1/2), sqrt(2)) */
double log(double x)
{
    if (!(x > 0)) return x == 0 ? -1.0 / 0.0 : 0.0 / 0.0;
    union { double d; unsigned long long u; } p = { x };
    long e = (long)((p.u >> 52) & 0x7ff) - 1023;
    p.u = (p.u & 0x000fffffffffffffULL) | 0x3ff0000000000000ULL;
    double m = p.d;
    if (m > 1.41421356237309504880) { m /= 2; e++; }
    double z = (m - 1) / (m + 1), z2 = z * z, s = 0;
    for (int n = 21; n >= 1; n -= 2) s = 1.0 / n + z2 * s;
    return e * 0.69314718055994530942 + 2 * z * s;
}

float expf(float x) { return (float)exp(x); }
float powf(float b, float e)
{
    if (e == 0) return 1;
    if (b == 0) return 0;
    if (b < 0) {                                  /* only whole exponents have an answer */
        float r = (float)exp(e * log(-b));
        return ((long)e & 1) ? -r : r;
    }
    return (float)exp(e * log(b));
}

float fminf(float a, float b) { return a != a ? b : b != b ? a : a < b ? a : b; }   /* NaN: the other */
float fmaxf(float a, float b) { return a != a ? b : b != b ? a : a > b ? a : b; }
