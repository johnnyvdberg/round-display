#include "ota_ver.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* a decimal number without a leading zero (semver), at most 6 digits */
static const char *number(const char *s, int *out)
{
    if (!isdigit((unsigned char)*s)) return NULL;
    if (s[0] == '0' && isdigit((unsigned char)s[1])) return NULL;
    int v = 0, n = 0;
    while (isdigit((unsigned char)*s)) {
        if (++n > 6) return NULL;
        v = v * 10 + (*s++ - '0');
    }
    *out = v;
    return s;
}

bool ota_ver_parse(const char *s, ota_ver_t *v)
{
    memset(v, 0, sizeof *v);
    if (!s) return false;
    if (*s == 'v' || *s == 'V') s++;
    if (!(s = number(s, &v->major)) || *s++ != '.') return false;
    if (!(s = number(s, &v->minor)) || *s++ != '.') return false;
    if (!(s = number(s, &v->patch))) return false;
    if (*s == 0) return v->release = true;
    if (*s++ != '-' || !*s) return false;
    /* pre-release: dot-separated [0-9A-Za-z]+, no hyphens, so `git describe`'s "-4-gabc1234"
     * and "-dirty" never pass for one */
    size_t len = strlen(s);
    if (len >= sizeof v->pre || strstr(s, "dirty")) return false;
    bool empty = true;
    for (const char *p = s; *p; p++) {
        if (*p == '.') {
            if (empty) return false;
            empty = true;
        } else if (isalnum((unsigned char)*p)) {
            empty = false;
        } else {
            return false;
        }
    }
    if (empty) return false;
    memcpy(v->pre, s, len + 1);
    return v->release = true;
}

static bool all_digits(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) if (!isdigit((unsigned char)s[i])) return false;
    return n > 0;
}

/* semver 11.4: identifier by identifier; numbers by value, below words; fewer below more */
static int pre_cmp(const char *a, const char *b)
{
    if (!*a || !*b) return !*a && !*b ? 0 : !*a ? 1 : -1;   /* no pre-release ranks higher */
    for (;;) {
        size_t la = strcspn(a, "."), lb = strcspn(b, ".");
        bool na = all_digits(a, la), nb = all_digits(b, lb);
        int c;
        if (na && nb) c = la != lb ? (la < lb ? -1 : 1) : strncmp(a, b, la);   /* no leading 0s */
        else if (na != nb) c = na ? -1 : 1;
        else {
            c = strncmp(a, b, la < lb ? la : lb);
            if (!c && la != lb) c = la < lb ? -1 : 1;
        }
        if (c) return c < 0 ? -1 : 1;
        a += la;
        b += lb;
        if (!*a || !*b) return !*a && !*b ? 0 : !*a ? -1 : 1;
        a++;
        b++;
    }
}

int ota_ver_cmp(const ota_ver_t *a, const ota_ver_t *b)
{
    if (a->major != b->major) return a->major < b->major ? -1 : 1;
    if (a->minor != b->minor) return a->minor < b->minor ? -1 : 1;
    if (a->patch != b->patch) return a->patch < b->patch ? -1 : 1;
    return pre_cmp(a->pre, b->pre);
}

ota_offer_t ota_offer(const char *running, const char *latest)
{
    ota_ver_t r, l;
    if (!ota_ver_parse(latest, &l)) return OTA_OFFER_BAD;
    if (!ota_ver_parse(running, &r)) return OTA_OFFER_DEV;
    int c = ota_ver_cmp(&l, &r);
    return c > 0 ? OTA_OFFER_NEWER : c == 0 ? OTA_OFFER_NONE : OTA_OFFER_OLDER;
}

/* a file name for a URL path: letters, digits, . _ -, not starting with a dot */
static bool safe_name(const char *s)
{
    if (!*s || *s == '.') return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '.' && *s != '_' && *s != '-') return false;
    return true;
}

static bool hex64(const char *s)
{
    if (strlen(s) != 64) return false;
    for (; *s; s++) if (!isdigit((unsigned char)*s) && !(*s >= 'a' && *s <= 'f')) return false;
    return true;
}

const char *ota_manifest_check(const ota_manifest_t *m, size_t slot_size)
{
    ota_ver_t v;
    if (!ota_ver_parse(m->version, &v) || !safe_name(m->version)) return "The release has no usable version";
    if (strcmp(m->project, "knob_starter")) return "The release is not knob_starter firmware";
    if (strcmp(m->chip, "esp32s3")) return "The release is for another chip";
    size_t an = strlen(m->app);
    if (!safe_name(m->app) || an < 5 || strcmp(m->app + an - 4, ".bin")) return "The release names no app image";
    if (m->size < 1024) return "The release's app image is empty";
    if ((size_t)m->size > slot_size) return "The release's app image doesn't fit this knob's layout";
    if (!hex64(m->sha256)) return "The release has no checksum";
    return NULL;
}

/* owner/name: letters, digits, . _ -, one slash */
static bool safe_repo(const char *repo)
{
    const char *slash = strchr(repo, '/');
    if (!slash || strchr(slash + 1, '/') || slash == repo || !slash[1]) return false;
    for (const char *p = repo; *p; p++)
        if (p != slash && !isalnum((unsigned char)*p) && *p != '.' && *p != '_' && *p != '-') return false;
    return true;
}

bool ota_manifest_url(char *out, size_t n, const char *repo)
{
    if (!safe_repo(repo)) return false;
    int w = snprintf(out, n, "https://github.com/%s/releases/latest/download/version.json", repo);
    return w > 0 && (size_t)w < n;
}

/* the tag's own asset, not "latest": a release published while this one downloads can't mix in */
bool ota_asset_url(char *out, size_t n, const char *repo, const char *tag, const char *file)
{
    if (!safe_repo(repo) || !safe_name(tag) || !safe_name(file)) return false;
    int w = snprintf(out, n, "https://github.com/%s/releases/download/%s/%s", repo, tag, file);
    return w > 0 && (size_t)w < n;
}

bool ota_sha_matches(const unsigned char sha[32], const char *want)
{
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", sha[i]);
    return strlen(want) == 64 && !strcmp(hex, want);
}
