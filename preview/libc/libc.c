/* libc.c — the few libc functions LVGL 9.6, ui.c, app.c and the radar need, for a freestanding
 * wasm32 build. LVGL uses its own allocator (LV_MEM_CUSTOM 0) and printf (LV_SPRINTF_CUSTOM 0);
 * malloc here is for the radar's buffers, snprintf for app.c and the radar. The radar's maths
 * is in libm.c. */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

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

/* Bump allocator: what bypasses lv_mem (the radar's buffers, freed only by a restart: the page
 * starts a new instance to leave the radar, as the knob restarts). */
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
void *calloc(size_t n, size_t size)
{
    if (size && n > (size_t)-1 / size) return NULL;
    void *p = malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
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

/* snprintf: LVGL's formatter (lv_vsnprintf) does the work, one conversion at a time, except %f:
 * LVGL formats floats only when built with LV_USE_FLOAT, which the device isn't (and a %f it
 * skips without taking its argument shifts every one after it). The radar prints "%.1f NM". */
int lv_snprintf(char *buffer, size_t count, const char *format, ...);

static int fmt_double(char *out, size_t n, double v, int width, int prec, bool left, bool zero, bool plus)
{
    char digits[48];
    int k = 0;
    bool neg = v < 0;
    if (neg) v = -v;
    if (prec < 0) prec = 6;
    if (prec > 9) prec = 9;
    unsigned long long scale = 1;
    for (int i = 0; i < prec; i++) scale *= 10;
    if (v > 1e15) v = 1e15;
    unsigned long long q = (unsigned long long)(v * (double)scale + 0.5);
    unsigned long long ip = q / scale, fp = q % scale;
    char rev[24];
    int r = 0;
    do { rev[r++] = (char)('0' + ip % 10); ip /= 10; } while (ip);
    if (neg) digits[k++] = '-';
    else if (plus) digits[k++] = '+';
    while (r) digits[k++] = rev[--r];
    if (prec) {
        digits[k++] = '.';
        for (int i = prec - 1; i >= 0; i--) { digits[k + i] = (char)('0' + fp % 10); fp /= 10; }
        k += prec;
    }
    digits[k] = 0;
    int pad = width > k ? width - k : 0, w = 0;
    char tmp[96];
    if (!left && !zero) while (pad-- > 0) tmp[w++] = ' ';
    int d = 0;
    if (!left && zero && (digits[0] == '-' || digits[0] == '+')) tmp[w++] = digits[d++];
    if (!left && zero) while (pad-- > 0) tmp[w++] = '0';
    while (digits[d]) tmp[w++] = digits[d++];
    if (left) while (pad-- > 0) tmp[w++] = ' ';
    tmp[w] = 0;
    return lv_snprintf(out, n, "%s", tmp);
}

int vsnprintf(char *buf, size_t n, const char *fmt, va_list va)
{
    size_t k = 0;                              /* what the whole would be: like C, count past n */
    char spec[32], piece[256];
    while (*fmt) {
        if (*fmt != '%') {
            if (k + 1 < n) buf[k] = *fmt;
            k++;
            fmt++;
            continue;
        }
        /* one conversion: flags, width, precision, length, type */
        const char *p = fmt + 1;
        int s = 0, width = 0, prec = -1;
        bool left = false, zero = false, plus = false;
        spec[s++] = '%';
        while (*p && strchr("-+ #0", *p)) {
            if (*p == '-') left = true;
            if (*p == '0') zero = true;
            if (*p == '+') plus = true;
            if (s < 20) spec[s++] = *p;
            p++;
        }
        if (*p == '*') { width = va_arg(va, int); p++; s += lv_snprintf(spec + s, sizeof spec - (size_t)s, "%d", width); }
        else while (*p >= '0' && *p <= '9') { width = width * 10 + (*p - '0'); if (s < 24) spec[s++] = *p; p++; }
        if (*p == '.') {
            p++;
            prec = 0;
            spec[s++] = '.';
            if (*p == '*') { prec = va_arg(va, int); p++; s += lv_snprintf(spec + s, sizeof spec - (size_t)s, "%d", prec); }
            else while (*p >= '0' && *p <= '9') { prec = prec * 10 + (*p - '0'); if (s < 28) spec[s++] = *p; p++; }
        }
        int longs = 0;
        bool size_t_ = false;
        while (*p == 'l' || *p == 'h' || *p == 'z' || *p == 'j' || *p == 't') {
            if (*p == 'l') longs++;
            if (*p == 'z' || *p == 't') size_t_ = true;
            if (*p == 'j') longs = 2;
            if (s < 30) spec[s++] = *p;
            p++;
        }
        char c = *p ? *p++ : 0;
        spec[s++] = c;
        spec[s] = 0;
        int len;
        switch (c) {
        case 'f': case 'F': case 'e': case 'g': case 'G': case 'E':
            len = fmt_double(piece, sizeof piece, va_arg(va, double), width, prec, left, zero, plus);
            break;
        case 's': len = lv_snprintf(piece, sizeof piece, spec, va_arg(va, const char *)); break;
        case 'p': len = lv_snprintf(piece, sizeof piece, spec, va_arg(va, void *)); break;
        case 'c': len = lv_snprintf(piece, sizeof piece, spec, va_arg(va, int)); break;
        case '%': len = lv_snprintf(piece, sizeof piece, "%%"); break;
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o':
            if (longs >= 2) len = lv_snprintf(piece, sizeof piece, spec, va_arg(va, long long));
            else if (longs == 1) len = lv_snprintf(piece, sizeof piece, spec, va_arg(va, long));
            else if (size_t_) len = lv_snprintf(piece, sizeof piece, spec, va_arg(va, size_t));
            else len = lv_snprintf(piece, sizeof piece, spec, va_arg(va, int));
            break;
        default: len = lv_snprintf(piece, sizeof piece, "%s", spec); break;   /* not a conversion: as written */
        }
        if (len > (int)sizeof piece - 1) len = (int)sizeof piece - 1;
        for (int i = 0; i < len; i++) {
            if (k + 1 < n) buf[k] = piece[i];
            k++;
        }
        fmt = p;
    }
    if (n) buf[k < n ? k : n - 1] = 0;
    return (int)k;
}

int snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list va;
    va_start(va, fmt);
    int r = vsnprintf(buf, n, fmt, va);
    va_end(va);
    return r;
}

/* the radar sorts its aircraft by height (a few hundred): Shell sort, no recursion, no memory */
void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    unsigned char *b = base, tmp[256];
    if (size > sizeof tmp) return;
    static const size_t gaps[] = { 701, 301, 132, 57, 23, 10, 4, 1 };
    for (size_t g = 0; g < sizeof gaps / sizeof gaps[0]; g++) {
        size_t gap = gaps[g];
        for (size_t i = gap; i < n; i++) {
            memcpy(tmp, b + i * size, size);
            size_t j = i;
            for (; j >= gap && cmp(b + (j - gap) * size, tmp) > 0; j -= gap) memcpy(b + j * size, b + (j - gap) * size, size);
            memcpy(b + j * size, tmp, size);
        }
    }
}
