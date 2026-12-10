/* ota_tests.c — host tests of the update's logic (main/ota_ver.c): versions, what is offered,
 * and the checks on a release's version.json before anything is downloaded. make -C tests/host */
#include <stdio.h>
#include <string.h>
#include "ota_ver.h"

static int s_failed, s_checks;
#define CHECK(c) do { s_checks++; if (!(c)) { s_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int cmp(const char *a, const char *b)
{
    ota_ver_t x, y;
    CHECK(ota_ver_parse(a, &x) && ota_ver_parse(b, &y));
    return ota_ver_cmp(&x, &y);
}

static void test_parse(void)
{
    ota_ver_t v;
    CHECK(ota_ver_parse("v1.2.3", &v) && v.major == 1 && v.minor == 2 && v.patch == 3 && !v.pre[0]);
    CHECK(ota_ver_parse("10.20.300", &v) && v.major == 10 && v.patch == 300);
    CHECK(ota_ver_parse("v2.0.0-rc.1", &v) && !strcmp(v.pre, "rc.1"));
    /* what `git describe` and ESP-IDF make for local builds: dev builds */
    const char *dev[] = { "v1.2.3-4-gabc1234", "v1.2.3-4-gabc1234-dirty", "v1.2.3-dirty", "9752d7b", "1", "",
                          "v1.2", "v1.2.3.4", "v01.2.3", "v1.2.3-", "v1.2.3-rc..1", "v1.2.3-rc_1", "v1.2.3 ",
                          "v1234567.0.0", "v1.2.3-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" };
    for (size_t i = 0; i < sizeof dev / sizeof dev[0]; i++) {
        bool ok = ota_ver_parse(dev[i], &v);
        if (ok) printf("  parsed as a release: \"%s\"\n", dev[i]);
        CHECK(!ok && !v.release);
    }
    CHECK(!ota_ver_parse(NULL, &v));
}

static void test_order(void)
{
    CHECK(cmp("v1.2.3", "v1.2.3") == 0);
    CHECK(cmp("1.2.3", "v1.2.3") == 0);
    CHECK(cmp("v1.2.4", "v1.2.3") > 0);
    CHECK(cmp("v1.10.0", "v1.9.9") > 0);              /* numbers, not text */
    CHECK(cmp("v2.0.0", "v1.99.99") > 0);
    /* semver 11.4's own example, in order */
    const char *chain[] = { "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta", "1.0.0-beta.2",
                            "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0" };
    for (size_t i = 0; i + 1 < sizeof chain / sizeof chain[0]; i++) {
        CHECK(cmp(chain[i], chain[i + 1]) < 0);
        CHECK(cmp(chain[i + 1], chain[i]) > 0);
    }
}

static void test_offer(void)
{
    CHECK(ota_offer("v1.2.3", "v1.2.4") == OTA_OFFER_NEWER);
    CHECK(ota_offer("v1.2.3", "v1.2.3") == OTA_OFFER_NONE);
    CHECK(ota_offer("v1.3.0", "v1.2.9") == OTA_OFFER_OLDER);
    CHECK(ota_offer("v1.3.0-rc.1", "v1.3.0") == OTA_OFFER_NEWER);
    CHECK(ota_offer("v1.2.3-4-gabc1234", "v1.2.3") == OTA_OFFER_DEV);
    CHECK(ota_offer("9752d7b-dirty", "v1.0.0") == OTA_OFFER_DEV);
    CHECK(ota_offer("v1.2.3", "latest") == OTA_OFFER_BAD);
    CHECK(ota_offer("v1.2.3", "") == OTA_OFFER_BAD);
    CHECK(ota_offer("v1.2.3", NULL) == OTA_OFFER_BAD);
}

static ota_manifest_t good(void)
{
    ota_manifest_t m = { .version = "v1.3.0", .project = "knob_starter", .chip = "esp32s3",
                         .app = "knob_starter_app.bin", .size = 3611968 };
    strcpy(m.sha256, "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08");
    return m;
}

static void test_manifest(void)
{
    const size_t slot = 0x7E0000;
    ota_manifest_t m = good();
    CHECK(ota_manifest_check(&m, slot) == NULL);
    m = good(); strcpy(m.version, "v1.3.0-4-gabc"); CHECK(ota_manifest_check(&m, slot));
    m = good(); strcpy(m.version, "../v1.3.0"); CHECK(ota_manifest_check(&m, slot));
    m = good(); strcpy(m.project, "rev_probe"); CHECK(ota_manifest_check(&m, slot));
    m = good(); strcpy(m.chip, "esp32"); CHECK(ota_manifest_check(&m, slot));
    m = good(); strcpy(m.app, "knob_starter.bin?x=1"); CHECK(ota_manifest_check(&m, slot));
    m = good(); strcpy(m.app, "../../evil.bin"); CHECK(ota_manifest_check(&m, slot));
    m = good(); strcpy(m.app, "knob_starter_app.elf"); CHECK(ota_manifest_check(&m, slot));
    m = good(); strcpy(m.app, ".bin"); CHECK(ota_manifest_check(&m, slot));
    m = good(); m.size = 0; CHECK(ota_manifest_check(&m, slot));
    m = good(); m.size = (long)slot + 1; CHECK(ota_manifest_check(&m, slot));
    m = good(); m.size = (long)slot; CHECK(ota_manifest_check(&m, slot) == NULL);
    m = good(); m.sha256[63] = 0; CHECK(ota_manifest_check(&m, slot));
    m = good(); m.sha256[0] = 'F'; CHECK(ota_manifest_check(&m, slot));     /* lowercase only */
    m = good(); m.sha256[5] = 'g'; CHECK(ota_manifest_check(&m, slot));
}

static void test_urls(void)
{
    char u[160];
    CHECK(ota_manifest_url(u, sizeof u, "owner/repo"));
    CHECK(!strcmp(u, "https://github.com/owner/repo/releases/latest/download/version.json"));
    CHECK(ota_asset_url(u, sizeof u, "owner/repo.x", "v1.3.0", "knob_starter_app.bin"));
    CHECK(!strcmp(u, "https://github.com/owner/repo.x/releases/download/v1.3.0/knob_starter_app.bin"));
    CHECK(!ota_manifest_url(u, sizeof u, "owner"));
    CHECK(!ota_manifest_url(u, sizeof u, "owner/repo/x"));
    CHECK(!ota_manifest_url(u, sizeof u, "/repo"));
    CHECK(!ota_manifest_url(u, sizeof u, "owner/"));
    CHECK(!ota_manifest_url(u, sizeof u, "own er/repo"));
    CHECK(!ota_asset_url(u, sizeof u, "owner/repo", "v1/../x", "a.bin"));
    CHECK(!ota_asset_url(u, 20, "owner/repo", "v1.3.0", "a.bin"));      /* too long: refused, not cut */
}

static void test_sha(void)
{
    unsigned char s[32];
    for (int i = 0; i < 32; i++) s[i] = (unsigned char)(i * 7 + 1);
    char hex[65];
    for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", s[i]);
    CHECK(ota_sha_matches(s, hex));
    hex[10] = hex[10] == 'a' ? 'b' : 'a';
    CHECK(!ota_sha_matches(s, hex));
    CHECK(!ota_sha_matches(s, ""));
}

int main(void)
{
    test_parse();
    test_order();
    test_offer();
    test_manifest();
    test_urls();
    test_sha();
    printf("ota: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
