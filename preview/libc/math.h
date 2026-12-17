#pragma once
#define M_PI 3.14159265358979323846
#define sqrt  __builtin_sqrt
#define sqrtf __builtin_sqrtf
#define fabs  __builtin_fabs
#define fabsf __builtin_fabsf
#define floorf __builtin_floorf
#define ceilf  __builtin_ceilf
#define truncf __builtin_truncf
float sinf(float x);
float cosf(float x);
long  lroundf(float x);
/* libm.c: for the radar */
double sin(double x);
double cos(double x);
double atan(double x);
double atan2(double y, double x);
double asin(double x);
double acos(double x);
double exp(double x);
double log(double x);
float atan2f(float y, float x);
float hypotf(float x, float y);
float fmodf(float x, float y);
float roundf(float x);
long  lrintf(float x);
float expf(float x);
float powf(float b, float e);
float fminf(float a, float b);
float fmaxf(float a, float b);
#define floor __builtin_floor
