/* libc.c — the few libc functions LVGL 9.6 + ui.c need, for a freestanding wasm32 build.
 * LVGL is configured to use its own allocator (LV_MEM_CUSTOM 0) and printf (LV_SPRINTF_CUSTOM 0),
 * so malloc/printf here only satisfy references from code paths the preview never runs. */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>

/* Plain loops: __builtin_memcpy & co. compile back into calls to these very functions. */
void *memcpy(void *d, const void *s, size_t n)
{
    unsigned char *o = d; const unsigned char *i = s;
    while (n--) *o++ = *i++;
    return d;
}
void *memmove(void *d, const void *s, size_t n)
{
    unsigned char *o = d; const unsigned char *i = s;
    if (o < i) while (n--) *o++ = *i++;
    else { o += n; i += n; while (n--) *--o = *--i; }
    return d;
}
void *memset(void *d, int c, size_t n)
{
    unsigned char *o = d;
    while (n--) *o++ = (unsigned char)c;
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return *x - *y;
    return 0;
}
size_t strlen(const char *s) { const char *p = s; while (*p) p++; return (size_t)(p - s); }
int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        if (!*a) return 0;
    }
    return 0;
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) {} return r; }
char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }
char *strchr(const char *s, int c)
{
    for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return NULL; }
}
char *strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; }
}
char *strstr(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, l)) return (char *)h;
    return l ? NULL : (char *)h;
}
int abs(int v) { return v < 0 ? -v : v; }
long labs(long v) { return v < 0 ? -v : v; }
int atoi(const char *s)
{
    int v = 0, neg = *s == '-';
    if (neg || *s == '+') s++;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}
/* Decimal only (no exponent, inf or nan): enough for the targets' 'H lat lon' line. */
double strtod(const char *s, char **end)
{
    const char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    int neg = *p == '-';
    if (neg || *p == '+') p++;
    double v = 0, scale = 1;
    int digits = 0;
    for (; *p >= '0' && *p <= '9'; p++, digits++) v = v * 10 + (*p - '0');
    if (*p == '.')
        for (p++; *p >= '0' && *p <= '9'; p++, digits++) v += (*p - '0') * (scale /= 10);
    if (end) *end = (char *)(digits ? p : s);
    return neg ? -v : v;
}
void abort(void) { __builtin_trap(); }

/* Bump allocator: only reached if something bypasses lv_mem. */
extern unsigned char __heap_base;
static uintptr_t s_brk;
void *malloc(size_t n)
{
    if (!s_brk) s_brk = (uintptr_t)&__heap_base;
    uintptr_t p = (s_brk + 15) & ~(uintptr_t)15;
    size_t need = p + n;
    size_t have = __builtin_wasm_memory_size(0) * 65536;
    if (need > have && __builtin_wasm_memory_grow(0, (need - have + 65535) / 65536) == (size_t)-1) return NULL;
    s_brk = need;
    return (void *)p;
}
void *realloc(void *p, size_t n) { void *q = malloc(n); if (q && p) memcpy(q, p, n); return q; }
void free(void *p) { (void)p; }
int printf(const char *fmt, ...) { (void)fmt; return 0; }

/* sinf/cosf for ui.c's dial geometry (computed once at start): range-reduce to [-pi/2, pi/2],
 * then a degree-11 Taylor polynomial, error < 1e-6. */
#include <math.h>
float sinf(float x)
{
    const float pi = (float)M_PI, two_pi = 2.0f * (float)M_PI;
    x -= two_pi * (float)(long)(x / two_pi);
    if (x > pi) x -= two_pi;
    if (x < -pi) x += two_pi;
    if (x > pi / 2) x = pi - x;
    if (x < -pi / 2) x = -pi - x;
    float x2 = x * x;
    return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72 * (1 - x2 / 110)))));
}
float cosf(float x) { return sinf(x + (float)M_PI / 2); }
long lroundf(float x) { return (long)(x < 0 ? x - 0.5f : x + 0.5f); }
int strncasecmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        int x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y || !x) return x - y;
    }
    return 0;
}
int strcasecmp(const char *a, const char *b) { return strncasecmp(a, b, (size_t)-1); }

char *strncat(char *d, const char *s, size_t n)
{
    char *p = d + strlen(d);
    while (n-- && *s) *p++ = *s++;
    *p = 0;
    return d;
}

/* app.c formats its messages with snprintf; LVGL's formatter does the work */
int lv_vsnprintf(char *buffer, size_t count, const char *format, va_list va);
int snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list va;
    va_start(va, fmt);
    int r = lv_vsnprintf(buf, n, fmt, va);
    va_end(va);
    return r;
}
