#pragma once
#define M_PI 3.14159265358979323846
#define sqrt  __builtin_sqrt
#define sqrtf __builtin_sqrtf
#define fabs  __builtin_fabs
#define fabsf __builtin_fabsf
float sinf(float x);
float cosf(float x);
long  lroundf(float x);
float fmodf(float x, float y);
float atan2f(float y, float x);
