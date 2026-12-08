#include "lines.h"
#include <string.h>

int lines_split(char *buf, size_t max, bool (*emit)(const char *line, void *ctx), void *ctx)
{
    int count = 0;
    for (char *p = buf, *end; *p; p = end) {
        end = strchr(p, '\n');
        end = end ? end + 1 : p + strlen(p);
        size_t n = (size_t)(end - p);
        while (n && (p[n - 1] == '\n' || p[n - 1] == '\r')) n--;
        if (!n) continue;
        p[n] = 0;                              /* end was found already: safe to cut here */
        /* a longer line is cut, not refused: with write-without-response nobody would hear
         * about a refusal, and targets_apply() copes with a shortened name */
        if (n >= max) {
            n = max - 1;
            while (n && ((unsigned char)p[n] & 0xC0) == 0x80) n--;   /* p[n] starts a character */
            p[n] = 0;
        }
        if (!emit(p, ctx)) return -1;
        count++;
    }
    return count;
}
