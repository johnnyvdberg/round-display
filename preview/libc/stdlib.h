#pragma once
#include <stddef.h>
void *malloc(size_t n);
void *calloc(size_t n, size_t size);
void *realloc(void *p, size_t n);
void  free(void *p);
int   abs(int v);
long  labs(long v);
int   atoi(const char *s);
double strtod(const char *s, char **end);
void  abort(void);
void  qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
