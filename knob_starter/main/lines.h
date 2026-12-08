/*
 * lines.h — one write from Home Assistant into its lines: '\n' between them, "\r" and empty
 * lines ignored, a line longer than max bytes cut without splitting a UTF-8 character.
 * Plain C, shared by link.c, the web preview and the host tests.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Calls emit for each line (NUL-terminated, at most max - 1 bytes) and returns how many there
 * were; stops early, returning -1, when emit returns false (no room left). buf is changed. */
int lines_split(char *buf, size_t max, bool (*emit)(const char *line, void *ctx), void *ctx);
