/* radar_tests.c — host tests of the radar's core: the feed parser, the aircraft model (dead
 * reckoning, easing, expiry, runway inference), the map reader and the rasteriser.
 * make -C tests/host */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "radar/radar_gfx.h"
#include "radar/radar_wxmap.h"
#include "radar/radar_json.h"
#include "radar/radar_map.h"
#include "radar/radar_model.h"
#include "radar/radar_types.h"
#include "radar/radar_airlines.h"

static int s_failed, s_checks;
#define CHECK(c) do { s_checks++; if (!(c)) { s_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define NEAR(a, b, eps) CHECK(fabs((double)(a) - (double)(b)) <= (eps))

/* ------------------------------------------------------------------- json ---- */
static rj_ac_t s_ac[8];
static int s_n;
static void keep(const rj_ac_t *a, void *ctx) { (void)ctx; if (s_n < 8) s_ac[s_n++] = *a; }

static void test_json(void)
{
    const char *j =
        "{\"ac\":[{\"hex\":\"484f6d\",\"type\":\"adsb_icao\",\"flight\":\"KLM1234 \",\"r\":\"PH-BXA\",\"t\":\"B738\","
        "\"desc\":\"BOEING 737-800\",\"ownOp\":\"KLM\",\"alt_baro\":3500,\"alt_geom\":3600,\"gs\":182.4,\"ias\":170,"
        "\"tas\":180,\"mach\":0.284,\"wd\":250,\"ws\":18,\"track\":238.5,\"track_rate\":-1.5,\"baro_rate\":-768,"
        "\"squawk\":\"1000\",\"emergency\":\"none\",\"category\":\"A3\",\"nav_altitude_mcp\":2000,\"lat\":51.95,"
        "\"lon\":4.43,\"nic\":8,\"mlat\":[],\"tisb\":[],\"nav_modes\":[\"approach\",\"lnav\"],\"seen_pos\":0.4,"
        "\"seen\":0.1,\"rssi\":-20.5,\"true_heading\":236.2},\n"
        " {\"hex\":\"~2a0001\",\"alt_baro\":\"ground\",\"gs\":12,\"lat\":51.9,\"lon\":4.4,\"flight\":\"\\u00e9\\\"x\"},"
        " {\"hex\":\"3c6444\",\"lat\":51.0,\"emergency\":\"general\",\"squawk\":\"7700\",\"alt_baro\":null}],"
        "\"msg\":\"No error\",\"now\":1765372800123,\"total\":3,\"ctime\":1765372800123,\"ptime\":5}";
    double now;
    s_n = 0;
    CHECK(rj_parse(j, strlen(j), keep, NULL, &now) == 3);
    NEAR(now, 1765372800.123, 1e-3);
    rj_ac_t *a = &s_ac[0];
    CHECK(a->hex == 0x484f6d);
    CHECK(!strcmp(a->flight, "KLM1234") && !strcmp(a->reg, "PH-BXA") && !strcmp(a->type, "B738"));
    CHECK(!strcmp(a->desc, "BOEING 737-800") && !strcmp(a->op, "KLM") && !strcmp(a->cat, "A3"));
    CHECK(a->alt == 3500 && !a->ground && !a->emergency && a->nav_alt == 2000);
    NEAR(a->gs, 182.4, 1e-3); NEAR(a->trk, 238.5, 1e-4); NEAR(a->rate, -1.5, 1e-6); NEAR(a->vs, -768, 1e-6);
    NEAR(a->mach, 0.284, 1e-6); NEAR(a->hdg, 236.2, 1e-4); NEAR(a->wd, 250, 0); NEAR(a->ws, 18, 0);
    NEAR(a->lat, 51.95, 1e-9); NEAR(a->lon, 4.43, 1e-9); NEAR(a->seen_pos, 0.4, 1e-6);
    uint32_t want = RJ_POS | RJ_ALT | RJ_GS | RJ_TRK | RJ_RATE | RJ_VS | RJ_TAS | RJ_IAS | RJ_MACH | RJ_HDG | RJ_NAV_ALT | RJ_WIND | RJ_SEEN_POS;
    CHECK(a->have == want);
    a = &s_ac[1];
    CHECK(a->hex == (0x2a0001 | RJ_HEX_OTHER) && a->ground && (a->have & RJ_ALT) && !strcmp(a->flight, "?\"x"));
    a = &s_ac[2];                                    /* lat without lon: no position */
    CHECK(!(a->have & RJ_POS) && !(a->have & RJ_ALT) && a->emergency && !strcmp(a->squawk, "7700"));

    const char *readsb = "{ \"now\" : 1765372800.5, \"messages\": 1, \"aircraft\" : [ ] }";
    s_n = 0;
    CHECK(rj_parse(readsb, strlen(readsb), keep, NULL, &now) == 0);
    NEAR(now, 1765372800.5, 1e-6);
    const char *bad[] = { "", "[]", "{\"ac\":[{\"hex\":\"1\"", "{\"ac\":[{\"hex\":}]}", "{\"msg\":\"x\"}", "<html>" };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(rj_parse(bad[i], strlen(bad[i]), keep, NULL, &now) == -1);
    /* a long string is cut, not in a UTF-8 character */
    const char *cut = "{\"ac\":[{\"hex\":\"1\",\"r\":\"ABCDEFGHIJ\xC3\xA9xyz\"}]}";
    s_n = 0;
    CHECK(rj_parse(cut, strlen(cut), keep, NULL, NULL) == 1 && !strcmp(s_ac[0].reg, "ABCDEFGHIJ"));
}

/* ------------------------------------------------------------------ model ---- */
static rj_ac_t fix(uint32_t hex, double lat, double lon, float trk, float gs, int alt)
{
    rj_ac_t a;
    memset(&a, 0, sizeof a);
    a.hex = hex;
    a.lat = lat;
    a.lon = lon;
    a.trk = trk;
    a.gs = gs;
    a.alt = alt;
    a.have = RJ_POS | RJ_TRK | RJ_GS | RJ_ALT | RJ_SEEN_POS;
    return a;
}

static void test_model(void)
{
    rm_t m;
    const double LAT = 51.85, LON = 4.24;
    CHECK(rm_init(&m, NULL, LAT, LON));
    float x, y, t;
    /* projection: 1 degree of latitude north is 60 NM, near enough */
    geo_xy(&m.home, LAT + 1, LON, &x, &y);
    NEAR(x, 0, 1e-3); NEAR(y, 60.04, 0.05);

    /* straight: 360 kt east is 0.1 NM a second */
    rj_ac_t a = fix(0xABC, LAT, LON, 90, 360, 20000);
    uint32_t now = 100000;
    rm_add(&m, &a, now);
    rm_poll_done(&m, now);
    CHECK(m.n == 1 && rm_find(&m, 0xABC) == 0 && rm_find(&m, 0xABD) == -1);
    rm_pos(&m.ac[0], now + 10000, &x, &y, &t);
    NEAR(x, 1.0, 1e-4); NEAR(y, 0, 1e-4); NEAR(t, 90, 1e-3);

    /* a turn: 3 deg/s for RM_TURN_S (30 s) is a quarter circle of radius v / w, then straight on */
    a = fix(0xDEF, LAT, LON, 0, 360, 20000);
    a.rate = 3;
    a.have |= RJ_RATE;
    rm_add(&m, &a, now);
    int k = rm_find(&m, 0xDEF);
    float r = 0.1f / (3 * 3.14159265f / 180);
    rm_pos(&m.ac[k], now + 15000, &x, &y, &t);     /* half way: 45 degrees round */
    NEAR(x, r * (1 - cos(45 * GEO_RAD)), 1e-3); NEAR(y, r * sin(45 * GEO_RAD), 1e-3); NEAR(t, 45, 1e-2);
    rm_pos(&m.ac[k], now + 30000, &x, &y, &t);
    NEAR(x, r, 1e-3); NEAR(y, r, 1e-3); NEAR(t, 90, 1e-2);
    rm_pos(&m.ac[k], now + 40000, &x, &y, &t);     /* then straight: 1 NM east */
    NEAR(x, r + 1.0, 1e-3); NEAR(y, r, 1e-3); NEAR(t, 90, 1e-2);

    /* a new fix a little off the dead reckoning is eased in, not jumped to */
    rm_pos(&m.ac[0], now + 5000, &x, &y, &t);       /* drawn at 0.5 NM east */
    a = fix(0xABC, LAT + 0.1 / 60, LON + 0.5 / 60 / cos(LAT * GEO_RAD), 90, 360, 20000);   /* 0.1 NM north */
    rm_add(&m, &a, now + 5000);
    float x2, y2;
    rm_pos(&m.ac[0], now + 5000, &x2, &y2, &t);
    NEAR(x2, x, 2e-3); NEAR(y2, y, 2e-3);           /* no jump */
    float x3, y3;                                   /* no surge: its speed goes on as it was */
    rm_pos(&m.ac[0], now + 5100, &x3, &y3, &t);
    NEAR((x3 - x2) * 10, 0.1, 2e-3); NEAR((y3 - y2) * 10, 0, 2e-3);
    rm_pos(&m.ac[0], now + 5000 + RM_BLEND_MS / 2, &x3, &y3, &t);
    CHECK(y3 > 0.02 && y3 < 0.08);                  /* half way over, smoothly */
    rm_pos(&m.ac[0], now + 5000 + RM_BLEND_MS, &x2, &y2, &t);
    NEAR(y2, 0.1, 2e-3);                            /* then on the fix */
    /* the same fix again, older: nothing moves */
    rm_pos(&m.ac[0], now + 5000 + RM_BLEND_MS + 3000, &x2, &y2, &t);
    a.seen_pos = (RM_BLEND_MS + 3000) / 1000.0f + 0.7f;   /* off by 0.7 s: answers aren't timed exactly */
    rm_add(&m, &a, now + 5000 + RM_BLEND_MS + 3000);
    rm_pos(&m.ac[0], now + 5000 + RM_BLEND_MS + 3000, &x3, &y3, &t);
    NEAR(x3, x2, 1e-4); NEAR(y3, y2, 1e-4);
    a.seen_pos = 0;
    /* far off: jumped to */
    a = fix(0xABC, LAT + 5.0 / 60, LON, 90, 360, 20000);
    rm_add(&m, &a, now + 6000);
    rm_pos(&m.ac[0], now + 6000, &x2, &y2, &t);
    NEAR(y2, 5.0, 0.01);

    /* answers' times: the server's clock mapped on ours by the earliest an answer could be made */
    {
        rm_t c;
        memset(&c, 0, sizeof c);
        CHECK(rm_answer_ms(&c, 0, 5000) == 5000);                     /* no "now": its first byte */
        CHECK(rm_answer_ms(&c, 1000000.0, 5000) == 5000);            /* the first: as good as known */
        NEAR(rm_answer_ms(&c, 1000010.0, 16200), 15000, 15);       /* 1.2 s slower (less 11 ms of drift) */
        CHECK(rm_answer_ms(&c, 1000020.0, 25000) == 25000);           /* quicker: the new best */
        NEAR(rm_answer_ms(&c, 1000030.0, 35000), 35000, 1);         /* as quick again */
    }

    /* the turn rate from two tracks when none is reported */
    a = fix(0x111, LAT, LON, 100, 200, 5000);
    rm_add(&m, &a, now);
    a = fix(0x111, LAT, LON + 0.001, 110, 200, 5000);
    rm_add(&m, &a, now + 4000);
    NEAR(m.ac[rm_find(&m, 0x111)].rate, 2.5, 1e-3);

    /* the path: a point every RM_TRAIL_MS */
    int before = m.ac[rm_find(&m, 0x111)].trail_n;
    a = fix(0x111, LAT, LON + 0.002, 110, 200, 5000);
    rm_add(&m, &a, now + 4000 + RM_TRAIL_MS);
    CHECK(m.ac[rm_find(&m, 0x111)].trail_n == before + 1);
    CHECK(rm_trail(&m.ac[rm_find(&m, 0x111)], 0, &x, &y) && !rm_trail(&m.ac[rm_find(&m, 0x111)], 99, &x, &y));

    /* a position RM_DROP_MS old is dropped; the table and the hash stay right */
    for (uint32_t h = 0x200; h < 0x200 + 50; h++) {
        a = fix(h, LAT, LON, 0, 100, 1000);
        rm_add(&m, &a, now);
    }
    int n = m.n;
    a = fix(0x200, LAT, LON, 0, 100, 1000);
    rm_add(&m, &a, now + RM_DROP_MS);
    rm_poll_done(&m, now + RM_DROP_MS + 7000);       /* 0xABC's last fix was at now + 6000 */
    CHECK(m.n < n && rm_find(&m, 0x200) >= 0 && rm_find(&m, 0x201) == -1 && rm_find(&m, 0xABC) == -1);
    for (int i = 0; i < m.n; i++) CHECK(rm_find(&m, m.ac[i].d.hex) == i);
    /* reported seen_pos: the fix is that much older */
    a = fix(0x999, LAT, LON, 0, 100, 1000);
    a.seen_pos = 70;
    rm_add(&m, &a, now);
    CHECK(rm_find(&m, 0x999) == -1);
    rm_free(&m);
}

/* a map with one airport, runway 06/24 at home pointing 060, 2 zoom levels, and 2 centres: home and
 * EHAM half a degree north */
static size_t make_map(uint8_t *b, double lat, double lon)
{
    size_t o = 0;
#define PUT(v, n) do { uint32_t v_ = (uint32_t)(v); for (int i_ = 0; i_ < (n); i_++) b[o++] = (uint8_t)(v_ >> (8 * i_)); } while (0)
    memcpy(b, "RMAP", 4); o = 4;
    PUT(3, 2); PUT(1, 2); PUT(1, 2); PUT(2, 2); PUT(4, 2); PUT(4, 2);
    PUT((int32_t)lrint(lat * 1e6), 4); PUT((int32_t)lrint(lon * 1e6), 4); PUT(175, 2); PUT(25, 2); PUT(2, 2); PUT(0, 2);
    PUT((int32_t)lrint(lat * 1e6), 4); PUT((int32_t)lrint(lon * 1e6), 4); PUT(-10, 2); PUT(0, 2); PUT(1, 1); PUT(0, 1);
    memcpy(b + o, "EHRD", 4); o += 4; memcpy(b + o, "RTM", 3); o += 3; b[o++] = 0;
    memset(b + o, 0, 24); memcpy(b + o, "Rotterdam", 9); o += 24; o += 2;
    double dlat = 1.0 / 60 * cos(60 * GEO_RAD), dlon = 1.0 / 60 * sin(60 * GEO_RAD) / cos(lat * GEO_RAD);  /* 1 NM at 060 */
    PUT((int32_t)lrint(lat * 1e6), 4); PUT((int32_t)lrint(lon * 1e6), 4);
    PUT((int32_t)lrint((lat + dlat) * 1e6), 4); PUT((int32_t)lrint((lon + dlon) * 1e6), 4);
    PUT(-12, 2); PUT(6076, 2); memcpy(b + o, "06\0\0", 4); o += 4; memcpy(b + o, "24\0\0", 4); o += 4; PUT(1, 1); PUT(45, 1); PUT(0, 2);
    memcpy(b + o, "HOME", 4); o += 4; PUT((int32_t)lrint(lat * 1e6), 4); PUT((int32_t)lrint(lon * 1e6), 4);
    memset(b + o, 0, 20); memcpy(b + o, "Home", 4); o += 20;
    memcpy(b + o, "EHAM", 4); o += 4; PUT((int32_t)lrint((lat + 0.5) * 1e6), 4); PUT((int32_t)lrint(lon * 1e6), 4);
    memset(b + o, 'S', 20); o += 20;             /* a full name: cut to 19 */
    size_t tab = o;
    o += 4 * 5;
    size_t z[5];
    z[0] = o; b[o++] = 1 << 4 | 15; b[o++] = 0;  /* home, zoom 0: 16 px of 1 */
    z[1] = o; b[o++] = 2 << 4 | 3; b[o++] = 3 << 4 | 11; /* zoom 1: 4 px of 2, 12 px of 3 */
    z[2] = o; b[o++] = 5 << 4 | 15; b[o++] = 0;  /* EHAM, zoom 0: 16 px of 5 */
    z[3] = o; b[o++] = 6 << 4 | 15; b[o++] = 0;  /* zoom 1: 16 px of 6 */
    z[4] = o;
    size_t e = o;
    o = tab; for (int k = 0; k < 5; k++) PUT(z[k], 4);
    return e;
#undef PUT
}

static void test_geo_inverse(void)
{
    geo_home_t h;
    geo_home(&h, 51.8492, 4.2436);
    static const double PTS[][2] = { { 51.8492, 4.2436 }, { 51.47, -0.4543 }, { 52.31, 4.76 }, { 50.9, 4.48 }, { 55.0, 9.0 } };
    for (unsigned k = 0; k < sizeof PTS / sizeof PTS[0]; k++) {
        float x, y;
        double lat, lon;
        geo_xy(&h, PTS[k][0], PTS[k][1], &x, &y);
        geo_ll(&h, x, y, &lat, &lon);
        NEAR(lat, PTS[k][0], 2e-5); NEAR(lon, PTS[k][1], 2e-5);
    }
}

static void test_map_and_runways(void)
{
    static uint8_t file[512];
    const double LAT = 51.95, LON = 4.44;
    size_t size = make_map(file, LAT, LON);
    rmap_t map;
    CHECK(rmap_load(&map, file, size));
    CHECK(map.n_apt == 1 && map.n_rwy == 1 && map.n_zoom == 2 && map.size_px == 4 && map.n_centre == 2);
    CHECK(!memcmp(map.centre[0].ident, "HOME", 4) && !strcmp(map.centre[0].name, "Home"));
    CHECK(!memcmp(map.centre[1].ident, "EHAM", 4) && strlen(map.centre[1].name) == 19);
    NEAR(map.centre[1].lat / 1e6, LAT + 0.5, 1e-6);
    CHECK(!memcmp(map.apt[0].ident, "EHRD", 4) && map.apt[0].elev_ft == -10 && map.rwy[0].length_ft == 6076);
    NEAR(rmap_zoom_nm(&map, 0), 2.5, 1e-6); NEAR(rmap_zoom_nm(&map, 4), 5.0, 1e-5);
    uint16_t pal[16], px[16];
    for (int i = 0; i < 16; i++) pal[i] = (uint16_t)(100 + i);
    CHECK(rmap_water(&map, 0, 0, pal, px, 0, 0));
    for (int i = 0; i < 16; i++) CHECK(px[i] == 101);
    CHECK(rmap_water(&map, 0, 1, pal, px, 0, 0));
    CHECK(px[0] == 102 && px[3] == 102 && px[4] == 103 && px[15] == 103);
    CHECK(rmap_water(&map, 0, 1, pal, px, 1, 1));      /* moved: right and down, pal[0] where it isn't */
    CHECK(px[0] == 100 && px[3] == 100 && px[4] == 100 && px[5] == 102 && px[7] == 102 && px[9] == 103 && px[15] == 103);
    CHECK(rmap_water(&map, 1, 0, pal, px, 0, 0));      /* the other centre's own water */
    CHECK(px[0] == 105 && px[15] == 105);
    CHECK(rmap_water(&map, 1, 1, pal, px, 0, 0));
    CHECK(px[0] == 106 && px[15] == 106);
    CHECK(!rmap_water(&map, 0, 2, pal, px, 0, 0));
    CHECK(!rmap_water(&map, 2, 0, pal, px, 0, 0));
    file[4] = 2;                                       /* the format before centres */
    rmap_t bad;
    CHECK(!rmap_load(&bad, file, size));
    file[4] = 3;
    CHECK(!rmap_load(&bad, file, size - 1));

    /* runway 06 from home: landing at 060, the threshold at home; 24 lands at 240 */
    rm_t m;
    CHECK(rm_init(&m, &map, LAT, LON));
    CHECK(m.n_end == 2);
    NEAR(m.end[0].hdg, 60, 0.2); NEAR(m.end[1].hdg, 240, 0.2); NEAR(m.end[0].len_nm, 1.0, 0.01);
    CHECK(!memcmp(m.end[0].id, "06", 3) && !memcmp(m.end[1].id, "24", 3));
    uint32_t now = 1000;
    /* 5 NM out on the extended centreline of 06 (at 240 from it), 1600 ft, coming down at 060 */
    double d = 5.0 / 60, b = 240 * GEO_RAD;
    rj_ac_t a = fix(0x1, LAT + d * cos(b), LON + d * sin(b) / cos(LAT * GEO_RAD), 61, 140, 1600);
    a.vs = -700;
    a.have |= RJ_VS;
    rm_add(&m, &a, now);
    /* the same but at 9000 ft: not landing */
    rj_ac_t hi = a;
    hi.hex = 0x2;
    hi.alt = 9000;
    rm_add(&m, &hi, now);
    /* climbing out past the far end of 24 ... at 240, 2 NM past 24's threshold */
    rj_ac_t dep = fix(0x3, LAT + 2.0 / 60 * cos(b), LON + 2.0 / 60 * sin(b) / cos(LAT * GEO_RAD), 240, 160, 1500);
    dep.vs = 2000;
    dep.have |= RJ_VS;
    rm_add(&m, &dep, now);
    rm_poll_done(&m, now);
    rm_ac_t *ar = &m.ac[rm_find(&m, 0x1)], *h = &m.ac[rm_find(&m, 0x2)], *dp = &m.ac[rm_find(&m, 0x3)];
    CHECK(ar->phase == RM_ARR && ar->rwy == 0);
    CHECK(h->phase == RM_NONE && h->rwy == -1);
    CHECK(dp->phase == RM_DEP && dp->rwy == 1);
    CHECK(rm_active(&m.end[0], now + 60000, true) && !rm_active(&m.end[0], now, false));
    CHECK(rm_active(&m.end[1], now, false) && !rm_active(&m.end[1], now + RM_ACTIVE_MS, false));

    /* centred on EHAM, 30 NM north: positions, paths and runways around it, runway use kept */
    float x0 = ar->x, y0 = ar->y, tx, ty;
    CHECK(rm_trail(ar, 0, &tx, &ty));
    rm_centre(&m, &map, map.centre[1].lat / 1e6, map.centre[1].lon / 1e6);
    NEAR(ar->x, x0, 0.05); NEAR(ar->y, y0 - 30, 0.1);
    float tx1, ty1;
    CHECK(rm_trail(ar, 0, &tx1, &ty1));
    NEAR(tx1, ar->x, 0.02); NEAR(ty1, ar->y, 0.02);
    NEAR(m.end[0].ty, -30, 0.1); NEAR(m.end[0].hdg, 60, 0.6); NEAR(m.end[0].len_nm, 1.0, 0.01);
    CHECK(m.n_end == 2 && rm_active(&m.end[0], now + 60000, true));
    rm_centre(&m, &map, LAT, LON);                     /* and back: as it was */
    NEAR(ar->x, x0, 0.002); NEAR(ar->y, y0, 0.002);
    CHECK(rm_trail(ar, 0, &tx1, &ty1));
    NEAR(tx1, tx, 0.04); NEAR(ty1, ty, 0.04);
    NEAR(m.end[0].hdg, 60, 0.2);
    rm_free(&m);
    rmap_free(&map);
}

/* -------------------------------------------------------------------- gfx ---- */
static void test_gfx(void)
{
    static uint16_t px[32 * 32];
    gfx_t g = { px, 32, 32 };
    CHECK(gfx_565s(0xFF0000) == 0x00F8 && gfx_565s(0x0000FF) == 0x1F00);
    CHECK(gfx_mix(0x000000, 0xFFFFFF, 255) == 0xFFFFFF && gfx_mix(0x204060, 0x204060, 77) == 0x204060);
    memset(px, 0, sizeof px);
    gfx_blend(&g, 3, 3, 0xFFFFFF, 255);
    CHECK(px[3 * 32 + 3] == 0xFFFF);
    gfx_blend(&g, -1, 3, 0xFFFFFF, 255);                 /* clipped, no write */
    gfx_blend(&g, 32, 3, 0xFFFFFF, 255);
    gfx_blend(&g, 4, 4, 0xFFFFFF, 128);                  /* half: about half green */
    uint16_t v = (uint16_t)(px[4 * 32 + 4] >> 8 | px[4 * 32 + 4] << 8);
    CHECK(((v >> 5) & 63) >= 30 && ((v >> 5) & 63) <= 33);
    /* a horizontal line on a pixel row: full on that row, nothing around it */
    memset(px, 0, sizeof px);
    gfx_line(&g, 2, 10.0f, 20, 10.0f, 0xFFFFFF, 255);
    CHECK(px[10 * 32 + 10] == 0xFFFF && px[9 * 32 + 10] == 0 && px[11 * 32 + 10] == 0 && px[10 * 32 + 25] == 0);
    gfx_line(&g, -50, -50, 100, 100, 0xFFFFFF, 255);     /* far off both ends: clipped, no write outside */
    gfx_thick(&g, 5, 20, 25, 20, 3, 0x00FF00, 255);
    CHECK(px[20 * 32 + 15] == gfx_565s(0x00FF00) && px[24 * 32 + 15] == 0);
    memset(px, 0, sizeof px);
    gfx_ring(&g, 16, 16, 10, 0xFFFFFF, 255);
    CHECK(px[16 * 32 + 16] == 0 && px[16 * 32 + 26] != 0 && px[6 * 32 + 16] != 0 && px[16 * 32 + 5] != 0);
    gfx_ring(&g, 16, 16, 100, 0xFFFFFF, 255);            /* bigger than the buffer */
    gfx_dot(&g, 16, 16, 2, 0xFF0000, 255);
    CHECK(px[16 * 32 + 16] == gfx_565s(0xFF0000));
    static uint8_t a8[GFX_KINDS][GFX_SPRITE * GFX_SPRITE], b8[GFX_SPRITE * GFX_SPRITE];
    int area[GFX_KINDS];
    for (int k = 0; k < GFX_KINDS; k++) {
        gfx_plane(a8[k], k, 0);
        area[k] = 0;
        for (int i = 0; i < GFX_SPRITE * GFX_SPRITE; i++) area[k] += a8[k][i];
        CHECK(a8[k][0] == 0 && a8[k][15] == 0 && a8[k][15 * 16] == 0);   /* fits the box */
    }
    CHECK(area[GFX_LIGHT] < area[GFX_JET] && area[GFX_JET] < area[GFX_HEAVY]);
    CHECK(area[GFX_BIZJET] < area[GFX_REAR] && area[GFX_TWIN] < area[GFX_TPROP] && area[GFX_TPROP] < area[GFX_HEAVY]);
    for (int k = 0; k < GFX_KINDS; k++)                                       /* each its own picture */
        for (int j = 0; j < k; j++) {
            int diff = 0;
            for (int i = 0; i < GFX_SPRITE * GFX_SPRITE; i++) diff += abs(a8[k][i] - a8[j][i]);
            CHECK(diff > 255 * 6);
        }
    CHECK(a8[GFX_QUAD][7 * 16 + 1] > 0 && a8[GFX_HEAVY][7 * 16 + 1] == 0);   /* the outer engines */
    CHECK(a8[GFX_GLIDER][6 * 16 + 0] > 0 && a8[GFX_LIGHT][6 * 16 + 0] == 0); /* the long wing */
    CHECK(a8[GFX_JET][2 * 16 + 8] > 0 && a8[GFX_JET][2 * 16 + 2] == 0);      /* nose up, wings behind it */
    CHECK(a8[GFX_JET][9 * 16 + 2] > 0 && a8[GFX_JET][9 * 16 + 13] > 0);
    CHECK(a8[GFX_HELI][2 * 16 + 4] > 0 && a8[GFX_HELI][2 * 16 + 8] == 0);    /* the rotor's ring */
    gfx_plane(b8, GFX_JET, 90);                                              /* nose right */
    CHECK(b8[8 * 16 + 13] > 0 && b8[2 * 16 + 8] == 0);
    for (int i = 0; i < GFX_SPRITE; i++)                                      /* = the jet turned */
        for (int j = 0; j < GFX_SPRITE; j++) CHECK(abs(b8[i * 16 + j] - a8[GFX_JET][(15 - j) * 16 + i]) < 40);

    /* the kind: by type, else by category, else by speed */
    rj_ac_t d;
    memset(&d, 0, sizeof d);
    static const struct { const char *cat; int kind; } CAT[] = {
        { "A7", GFX_HELI }, { "A5", GFX_HEAVY }, { "A3", GFX_JET }, { "A4", GFX_JET }, { "A2", GFX_TPROP },
        { "A1", GFX_LIGHT }, { "A6", GFX_FIGHTER }, { "B1", GFX_GLIDER }, { "B2", GFX_BALLOON },
        { "B4", GFX_LIGHT }, { "B6", GFX_DRONE }, { "C1", GFX_GROUND }, { "C2", GFX_GROUND },
    };
    for (size_t i = 0; i < sizeof CAT / sizeof CAT[0]; i++) {
        strcpy(d.cat, CAT[i].cat);
        CHECK(rm_kind(&d) == CAT[i].kind);
    }
    strcpy(d.cat, "A2"); d.gs = 430; d.have = RJ_GS; CHECK(rm_kind(&d) == GFX_BIZJET);   /* fast: not an ATR */
    static const struct { const char *type; int kind; } TYPE[] = {
        { "EC35", GFX_HELI }, { "B77W", GFX_HEAVY }, { "A359", GFX_HEAVY }, { "A319", GFX_JET }, { "A20N", GFX_JET },
        { "B38M", GFX_JET }, { "E190", GFX_JET }, { "BCS3", GFX_JET }, { "B744", GFX_QUAD }, { "A388", GFX_QUAD },
        { "A346", GFX_QUAD }, { "C130", GFX_QUAD }, { "RJ85", GFX_QUAD }, { "A225", GFX_QUAD }, { "CRJ9", GFX_REAR },
        { "E145", GFX_REAR }, { "MD82", GFX_REAR }, { "F100", GFX_REAR }, { "B712", GFX_REAR }, { "H25B", GFX_BIZJET },
        { "C56X", GFX_BIZJET }, { "GLF6", GFX_BIZJET }, { "FA7X", GFX_BIZJET }, { "PC24", GFX_BIZJET },
        { "AT76", GFX_TPROP }, { "DH8D", GFX_TPROP }, { "SF34", GFX_TPROP }, { "BE20", GFX_TWIN },
        { "PA34", GFX_TWIN }, { "DA42", GFX_TWIN }, { "F16", GFX_FIGHTER }, { "EUFI", GFX_FIGHTER },
        { "F35", GFX_FIGHTER }, { "GLID", GFX_GLIDER }, { "BALL", GFX_BALLOON },
        { "P32R", GFX_LIGHT }, { "E300", GFX_LIGHT }, { "C72R", GFX_LIGHT }, { "AT3T", GFX_LIGHT },   /* not P-3, E-3, C750, ATR */
    };
    strcpy(d.cat, "A1");                                       /* a type we know wins over the category */
    d.gs = 105; d.alt = 2500; d.have = RJ_GS | RJ_ALT;
    for (size_t i = 0; i < sizeof TYPE / sizeof TYPE[0]; i++) {
        strcpy(d.type, TYPE[i].type);
        if (rm_kind(&d) != TYPE[i].kind) printf("  %s: %d, not %d\n", TYPE[i].type, rm_kind(&d), TYPE[i].kind);
        CHECK(rm_kind(&d) == TYPE[i].kind);
    }
    d.cat[0] = 0;
    strcpy(d.type, "A319"); d.gs = 140; d.alt = 1500; CHECK(rm_kind(&d) == GFX_JET);   /* slow and low: still a jet */
    strcpy(d.type, "C172"); CHECK(rm_kind(&d) == GFX_LIGHT);
    strcpy(d.type, "ZZZZ"); d.gs = 420; d.alt = 36000; CHECK(rm_kind(&d) == GFX_JET);
    d.type[0] = 0; strcpy(d.desc, "AIRBUS HELICOPTERS H-145"); CHECK(rm_kind(&d) == GFX_HELI);
}

/* the card's type names: the table sorted for its search, and found */
static void test_types(void)
{
    CHECK(rt_check() == -1);
    CHECK(rt_name("B738") && !strcmp(rt_name("B738"), "Boeing 737-800"));
    CHECK(rt_name("A20N") && !strcmp(rt_name("A20N"), "Airbus A320neo"));
    CHECK(rt_name("E75L") && !strcmp(rt_name("E75L"), "Embraer 175"));
    /* the operator, from an airline callsign only */
    CHECK(ra_check() == -1);
    CHECK(ra_operator("KLM43Y") && !strcmp(ra_operator("KLM43Y"), "KLM Royal Dutch Airlines"));
    CHECK(ra_operator("EZY12AB") && !strcmp(ra_operator("EZY12AB"), "easyJet"));
    CHECK(ra_operator("AAL1") && ra_operator("RCH123") && ra_operator("WZZ7"));      /* the first, the last */
    CHECK(!ra_operator("PHBXA") && !ra_operator("GABCD") && !ra_operator("OH18"));   /* registrations, short */
    CHECK(!ra_operator("KLM") && !ra_operator("klm43") && !ra_operator("ZZZ123") && !ra_operator("") && !ra_operator(NULL));
    CHECK(rt_name("A19N") && rt_name("V22") && rt_name("ZZZZ") == NULL && rt_name("") == NULL && rt_name(NULL) == NULL);
}

/* the rain radar's grid: which tiles, their colours, copies, and the picture on the scope */
static void test_wx(void)
{
    puts("rain radar grid");
    double lat = 51.82, lon = 4.30;                    /* Abbenbroek */
    CHECK(wx_zoom(2.5f, lat) == WX_ZMAX);              /* close in: the finest there is */
    CHECK(wx_zoom(160, lat) == 6);                     /* 0.81 NM a pixel, the screen's 0.89 */
    CHECK(wx_zoom(40, lat) == WX_ZMAX);
    int tx0, ty0, nx, ny;
    for (int z = 0; z <= WX_ZMAX; z++)
        for (float r = 2.5f; r <= 160; r *= 2) {
            wx_span(lat, lon, r, z, &tx0, &ty0, &nx, &ny);
            CHECK(nx >= 1 && ny >= 1 && nx <= WX_SIDE && ny <= WX_SIDE);
            CHECK(tx0 >= 0 && ty0 >= 0 && tx0 + nx <= 1 << z && ty0 + ny <= 1 << z);
        }
    /* at the zoom it would pick, every range fits: the scope's edge inside the tiles */
    for (float r = 2.5f; r <= 160; r *= 1.19f) {
        int z = wx_zoom(r, lat);
        wx_span(lat, lon, r, z, &tx0, &ty0, &nx, &ny);
        double world = (double)(WX_TILE << z), k = cos(lat * GEO_RAD);
        double x0 = (lon - r / 60 / k + 180) / 360 * world, x1 = (lon + r / 60 / k + 180) / 360 * world;
        CHECK(x0 >= tx0 * WX_TILE && x1 <= (tx0 + nx) * WX_TILE);
    }
    wx_span(lat, lon, 20, 7, &tx0, &ty0, &nx, &ny);
    CHECK(tx0 == 65 && ty0 == 42);                      /* the tile around 51.8 N 4.3 E at zoom 7 */
    static wx_grid_t g, h;
    static uint8_t rgba[WX_TILE * WX_TILE * 4];
    wx_begin(&g, 100, 7, 64, 41, 3, 3);
    CHECK(!wx_covers(&g, 100, 7, 65, 42, 1, 1));
    for (int i = 0; i < WX_TILE * WX_TILE; i++) {      /* 300 colours, and nothing: the palette fills */
        uint32_t c = i % 7 == 0 ? 0 : 0xFF000000u | (uint32_t)(i % 300) * 0x010203u;
        memcpy(&rgba[i * 4], &c, 4);
    }
    CHECK(!wx_put(&g, 70, 42, rgba, WX_TILE, WX_TILE));   /* not one of its tiles */
    CHECK(wx_put(&g, 65, 42, rgba, WX_TILE, WX_TILE));
    CHECK(g.n_pal == WX_COLORS);
    CHECK(wx_has(&g, 100, 7, 65, 42) && !wx_has(&g, 101, 7, 65, 42) && !wx_has(&g, 100, 6, 65, 42));
    CHECK(wx_covers(&g, 100, 7, 65, 42, 1, 1) && !wx_covers(&g, 100, 7, 64, 41, 3, 3));
    CHECK(g.px[(41 - 41 + 1) * WX_TILE * WX_W + 1 * WX_TILE] == 0);   /* tile 65, 42's first pixel: none */
    uint8_t k1 = g.px[WX_TILE * WX_W + WX_TILE + 1];
    CHECK(k1 && g.rgba[k1] == (0xFF000000u | 0x010203u));
    /* a copy into a grid of other tiles: the same colours, its own palette */
    wx_begin(&h, 100, 7, 65, 42, 2, 2);
    CHECK(!wx_copy(&h, &g, 66, 43));                   /* g hasn't that one */
    CHECK(wx_copy(&h, &g, 65, 42));
    CHECK(wx_covers(&h, 100, 7, 65, 42, 1, 1));
    int same = 0;
    for (int y = 0; y < WX_TILE; y++)
        for (int x = 0; x < WX_TILE; x++)
            same += h.rgba[h.px[y * WX_W + x]] == g.rgba[g.px[(WX_TILE + y) * WX_W + WX_TILE + x]];
    CHECK(same == WX_TILE * WX_TILE);
    /* drawn: rain where the tile is, none past the grid, the round screen's corners untouched */
    static uint16_t px[360 * 360];
    for (int i = 0; i < 360 * 360; i++) px[i] = 0x1234;
    gfx_t dst = { px, 360, 360 };
    geo_home_t c;
    geo_home(&c, lat, lon);
    wx_begin(&g, 100, 7, 65, 42, 1, 1);
    for (int i = 0; i < WX_TILE * WX_TILE; i++) {
        uint32_t v = 0xFF0000FFu;
        memcpy(&rgba[i * 4], &v, 4);
    }
    CHECK(wx_put(&g, 65, 42, rgba, WX_TILE, WX_TILE));
    wx_draw(&dst, &g, &c, 180 / 80.0f, 255);            /* 80 NM to the edge */
    CHECK(px[180 * 360 + 180] != 0x1234);              /* the centre is in tile 65, 42 */
    CHECK(px[0] == 0x1234 && px[359] == 0x1234);       /* outside the round screen */
    /* the tile ends where it should: its west edge at 2.8125 E, ~55 NM west */
    float ex, ey;
    geo_xy(&c, lat, 2.8125, &ex, &ey);
    int edge = 180 + (int)lroundf(ex * 180 / 80.0f);
    CHECK(px[180 * 360 + edge - 3] == 0x1234 && px[180 * 360 + edge + 3] != 0x1234);
    wx_draw(&dst, NULL, &c, 9, 255);                   /* nothing, no harm */
}

/* the symbols between whole pixels: the same symbol, moved */
static void test_fine_sprites(void)
{
    puts("symbols at quarter pixels");
    static uint64_t m[GFX_MASK];
    gfx_plane_mask(m, GFX_JET, 30);
    uint8_t a[GFX_SPRITE * GFX_SPRITE], b[(GFX_SPRITE + 1) * (GFX_SPRITE + 1)];
    gfx_plane(a, GFX_JET, 30);
    gfx_plane_from(b, GFX_SPRITE + 1, m, 0, 0);
    int same = 1;
    for (int y = 0; y < GFX_SPRITE; y++)
        for (int x = 0; x < GFX_SPRITE; x++) same &= a[y * GFX_SPRITE + x] == b[y * (GFX_SPRITE + 1) + x];
    CHECK(same);
    for (int q = 0; q < 4; q++) {                      /* the centre of mass moves a quarter pixel a step */
        gfx_plane_from(b, GFX_SPRITE + 1, m, q, 3 - q);
        double sx = 0, sy = 0, sum = 0;
        for (int y = 0; y <= GFX_SPRITE; y++)
            for (int x = 0; x <= GFX_SPRITE; x++) {
                int v = b[y * (GFX_SPRITE + 1) + x];
                sx += v * x;
                sy += v * y;
                sum += v;
            }
        static double x0, y0, s0;
        if (!q) { x0 = sx / sum; y0 = sy / sum; s0 = sum; }
        NEAR(sx / sum - x0, q * 0.25, 0.02);
        NEAR(sy / sum - y0, -q * 0.25, 0.02);
        NEAR(sum, s0, s0 * 0.01);                      /* nothing lost at the sprite's edges */
        gfx_box_t box = gfx_plane_from(b, GFX_SPRITE + 1, m, q, 3 - q), t = gfx_trim(b, GFX_SPRITE + 1, GFX_SPRITE + 1);
        CHECK(!memcmp(&box, &t, sizeof box) && box.x1 <= box.x2 && box.y1 <= box.y2);   /* where it has anything */
    }
    /* the blit: clipped, swapped or not, opaque where the sprite is */
    static uint16_t fb[2][40 * 30];
    gfx_box_t box = gfx_plane_from(b, GFX_SPRITE + 1, m, 1, 2);
    const gfx_area_t clip = { 12, 8, 30, 20 };
    for (int sw = 0; sw < 2; sw++) {
        for (int k = 0; k < 40 * 30; k++) fb[sw][k] = sw ? 0x2301 : 0x0123;         /* the same colour */
        gfx_blit_a8(fb[sw], 40 * 2, 0, 0, sw, &clip, b, GFX_SPRITE + 1, box, 10, 6, 0xF800, 255);
    }
    int outside = 0, inside = 0, agree = 1, full = 0;
    for (int y = 0; y < 30; y++)
        for (int x = 0; x < 40; x++) {
            uint16_t v = fb[0][y * 40 + x];
            agree &= fb[1][y * 40 + x] == (uint16_t)(v << 8 | v >> 8);
            bool in = x >= clip.x1 && x <= clip.x2 && y >= clip.y1 && y <= clip.y2;
            if (v != 0x0123) *(in ? &inside : &outside) += 1;
            int sx = x - 10, sy = y - 6;
            if (in && sx >= 0 && sy >= 0 && sx <= GFX_SPRITE && sy <= GFX_SPRITE && b[sy * (GFX_SPRITE + 1) + sx] == 255)
                full += v == 0xF800;
        }
    CHECK(outside == 0 && inside > 20 && agree && full > 0);
    gfx_box_t none = { 255, 255, 0, 0 };                                         /* nothing to draw */
    gfx_blit_a8(fb[0], 40 * 2, 0, 0, 0, &clip, b, GFX_SPRITE + 1, none, 10, 6, 0x001F, 255);
    gfx_blit_a8(fb[0], 40 * 2, 0, 0, 0, &clip, b, GFX_SPRITE + 1, box, 10, 6, 0x001F, 0);
    int blue = 0;
    for (int k = 0; k < 40 * 30; k++) blue += fb[0][k] == 0x001F;
    CHECK(blue == 0);
}

int main(void)
{
    test_json();
    test_types();
    test_model();
    test_geo_inverse();
    test_map_and_runways();
    test_gfx();
    test_wx();
    test_fine_sprites();
    printf("radar: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
