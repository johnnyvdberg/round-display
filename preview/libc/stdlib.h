#pragma once
#include <stddef.h>
void *malloc(size_t n);
void *realloc(void *p, size_t n);
void  free(void *p);
int   abs(int v);
long  labs(long v);
int   atoi(const char *s);
void  abort(void);
