/* ota_ver.h — the parts of an update that need no hardware, tested on the PC (tests/host):
 * versions, what to offer, and checking the release's version.json before anything is
 * downloaded or written. */
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int major, minor, patch;
    char pre[24];           /* "rc.1" for v1.2.3-rc.1; "" for a plain release */
    bool release;           /* v1.2.3 or v1.2.3-pre: what CI builds from a tag */
} ota_ver_t;

/* "v1.2.3", "1.2.3", "v1.2.3-rc.1". Anything else, as `git describe` makes for local builds
 * ("v1.2.3-4-gabc1234", "-dirty", a bare hash), is a dev build: release false. */
bool ota_ver_parse(const char *s, ota_ver_t *v);

/* semantic-version order: <0, 0, >0. A pre-release comes before its release. */
int ota_ver_cmp(const ota_ver_t *a, const ota_ver_t *b);

typedef enum {
    OTA_OFFER_NONE,         /* running the latest release */
    OTA_OFFER_NEWER,        /* the latest release is newer: install it */
    OTA_OFFER_DEV,          /* running a dev build: the release can replace it, not by itself */
    OTA_OFFER_OLDER,        /* running something newer than the latest release */
    OTA_OFFER_BAD,          /* the release's version makes no sense: offer nothing */
} ota_offer_t;

ota_offer_t ota_offer(const char *running, const char *latest);

/* version.json, the release asset that describes the app image */
typedef struct {
    char version[32];       /* the release tag, "v1.2.3" */
    char project[32];       /* "knob_starter" */
    char chip[16];          /* "esp32s3" */
    char app[48];           /* the asset to download, "knob_starter_app.bin" */
    long size;              /* bytes */
    char sha256[65];        /* of the whole file, lowercase hex */
} ota_manifest_t;

/* NULL if the manifest can be used for a slot of slot_size bytes, else why not (for the screen) */
const char *ota_manifest_check(const ota_manifest_t *m, size_t slot_size);

/* https://github.com/<repo>/releases/... : the manifest of the latest release, and an asset of
 * one tag. false: it didn't fit in n. */
bool ota_manifest_url(char *out, size_t n, const char *repo);
bool ota_asset_url(char *out, size_t n, const char *repo, const char *tag, const char *file);

/* sha256 (32 bytes) as lowercase hex == want */
bool ota_sha_matches(const unsigned char sha[32], const char *want);
