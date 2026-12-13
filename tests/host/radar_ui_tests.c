/* Host tests of the radar screen (radar_ui.c) with LVGL itself: the real map, made-up traffic,
 * taps through LVGL's input device, and what LVGL hands the display each frame.
 *   make -C tests/host ui LVGL_DIR=<an LVGL v9.6.0 checkout>
 * The console's "radar" output (radar_ui_describe) is what the knob's e2e tests read: these
 * check it the same way. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "palette.h"
#include "radar/radar_map.h"
#include "radar/radar_model.h"
#include "radar/radar_ui.h"

static int s_failed, s_checks;
#define CHECK(c) do { s_checks++; if (!(c)) { s_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define MAP_FILE "../../knob_starter/main/radar/radar_map.bin"

int64_t fake_us = 1000000;
static uint32_t tick(void) { return (uint32_t)(fake_us / 1000); }
static long s_px, s_frames, s_full, s_frame_px;
static int s_x, s_y, s_down;

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    long n = (long)lv_area_get_width(a) * lv_area_get_height(a);
    s_px += n;
    s_frame_px += n;
    if (lv_display_flush_is_last(d)) {
        s_frames++;
        if (s_frame_px >= 360 * 360) s_full++;
        s_frame_px = 0;
    }
    lv_display_flush_ready(d);
}

static void read_cb(lv_indev_t *i, lv_indev_data_t *d)
{
    d->point.x = s_x;
    d->point.y = s_y;
    d->state = s_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void run(int ms)
{
    for (int t = 0; t < ms; t += 5) {
        fake_us += 5000;
        lv_timer_handler();
    }
}

static void press(int x, int y, int ms)
{
    s_x = x;
    s_y = y;
    s_down = 1;
    run(ms);
    s_down = 0;
    run(200);
}

/* a long press at (x0, y0), the same finger slid to (x1, y1), lifted there: the main ring */
static void hold_slide(int x0, int y0, int x1, int y1)
{
    s_x = x0;
    s_y = y0;
    s_down = 1;
    run(900);
    for (int i = 1; i <= 10; i++) {
        s_x = x0 + (x1 - x0) * i / 10;
        s_y = y0 + (y1 - y0) * i / 10;
        run(20);
    }
    s_down = 0;
    run(200);
}

/* the middle of segment k of n (0 at the bottom, clockwise), as radar_ui.c lays them out */
static void seg(int k, int n, int *x, int *y)
{
    double a = (90.0 + 360.0 * k / n) * M_PI / 180;
    *x = 180 + (int)lround(133 * cos(a));
    *y = 180 + (int)lround(133 * sin(a));
}
static void tap_seg(int k, int n)
{
    int x, y;
    seg(k, n, &x, &y);
    press(x, y, 80);
}
/* the main ring: hold in the middle of the scope, slide onto segment k, lift */
enum { M_EXIT, M_LAYERS, M_POSITION, M_SETTINGS, M_N };
static void main_ring(int k)
{
    int x, y;
    seg(k, M_N, &x, &y);
    hold_slide(180, 180, x, y);
}

static char s_buf[16384];
static const char *describe(int what)
{
    radar_ui_describe(s_buf, sizeof s_buf, what);
    return s_buf;
}

#define STATE_HAS(t) CHECK(strstr(describe(RADAR_DESCRIBE_STATE), (t)) != NULL)

static rmap_t s_map;
static rm_t s_model;
static int s_centred = -1;
static void centred(int k)
{
    s_centred = k;
    rm_centre(&s_model, &s_map, s_map.centre[k].lat / 1e6, s_map.centre[k].lon / 1e6);
}
static void zoomed(float r) {}
static int s_exits;
static void exited(void) { s_exits++; }
static const radar_ui_cb_t CB = { .exit = exited, .zoomed = zoomed, .centred = centred };

/* n aircraft around the centre, out to most of the range at zoom, every way */
static void traffic(int n, int zoom)
{
    uint32_t now = tick();
    srand(7);
    double lat = s_model.home.lat, lon = s_model.home.lon;
    for (int i = 0; i < n; i++) {
        rj_ac_t a = { 0 };
        a.hex = 0x484000 + i;
        a.have = RJ_POS | RJ_ALT | RJ_GS | RJ_TRK;
        snprintf(a.flight, sizeof a.flight, "KLM%d", 100 + i % 900);
        snprintf(a.cat, sizeof a.cat, "A3");
        double r = rmap_zoom_nm(&s_map, zoom) * (0.1 + 0.85 * rand() / RAND_MAX), t = 6.283 * rand() / RAND_MAX;
        a.lat = lat + r * cos(t) / 60;
        a.lon = lon + r * sin(t) / 60 / cos(lat * M_PI / 180);
        a.alt = 2000 + rand() % 30000;
        a.gs = 180 + rand() % 300;
        a.trk = rand() % 360;
        rm_add(&s_model, &a, now);
    }
    rm_poll_done(&s_model, now);
}

static void open_scope(int n, int zoom)
{
    rm_init(&s_model, &s_map, s_map.lat, s_map.lon);
    traffic(n, zoom);
    radar_ui_loading(&CB);
    CHECK(radar_ui_open(&s_map, &s_model, zoom, 0, s_map.lat, s_map.lon));
    CHECK(strstr(describe(RADAR_DESCRIBE_STATE), "radar scope") != NULL);     /* the map at once */
    radar_ui_polled(true, NULL);
    run(300);
}

static void close_scope(void)
{
    radar_ui_close();
    lv_obj_delete(lv_screen_active());
    rm_free(&s_model);
}

/* an airport's dot or name, where no aircraft is within 26 px: false if neither */
static bool airport_spot(const char *ident, int *x, int *y, bool *centre)
{
    char want[16], acs[16384];
    snprintf(want, sizeof want, "apt %s ", ident);
    const char *p = strstr(describe(RADAR_DESCRIBE_AIRPORTS), want);
    if (!p || sscanf(p + strlen(want), "%d %d", x, y) != 2) return false;
    *centre = strncmp(strchr(p, '\n') - 6, "centre", 6) == 0;
    radar_ui_describe(acs, sizeof acs, RADAR_DESCRIBE_AIRCRAFT);
    int cand[2][2] = { { *x, *y }, { *x + 23, *y + 10 } };
    for (int c = 0; c < 2; c++) {
        bool clear = true;
        int ax, ay;
        for (const char *q = acs; (q = strstr(q, "ac ")); q += 3)
            if (sscanf(q, "ac %*x %d %d", &ax, &ay) == 2 &&
                (ax - cand[c][0]) * (ax - cand[c][0]) + (ay - cand[c][1]) * (ay - cand[c][1]) < 26 * 26) clear = false;
        if (clear) {
            *x = cand[c][0];
            *y = cand[c][1];
            return true;
        }
    }
    return false;
}

/* the Radar cover's picture: coloured for the palette, home's dot in its accent, no new bake */
static uint16_t px565s(uint32_t c)
{
    uint16_t v = (uint16_t)(((c >> 19) & 0x1F) << 11 | ((c >> 10) & 0x3F) << 5 | ((c >> 3) & 0x1F));
    return (uint16_t)(v >> 8 | v << 8);
}

static void test_palette_cover(void)
{
    palette_set(0);
    const lv_image_dsc_t *d = palette_radar_cover();
    CHECK(d && d->header.w == 360 && d->header.h == 360);
    const uint16_t *px = (const uint16_t *)d->data;
    CHECK(px[180 * 360 + 180] == px565s(palette_all[0].accent));
    CHECK(px[0] == 0);                                  /* outside the round screen: black */
    palette_set(1);
    CHECK(palette_radar_cover() == d);                  /* the same picture, coloured again */
    CHECK(px[180 * 360 + 180] == px565s(palette_all[1].accent));
    palette_set(0);
    CHECK(px[180 * 360 + 180] == px565s(palette_all[0].accent));
}

/* opening: the map at once; the status rows only when something fails before the first traffic */
static void test_opening(void)
{
    rm_init(&s_model, &s_map, s_map.lat, s_map.lon);
    radar_ui_loading(&CB);
    radar_ui_row(RADAR_ROW_MAP, RADAR_BUSY, "loading");
    CHECK(strstr(describe(RADAR_DESCRIBE_STATE), "radar loading") != NULL);   /* the cover's picture */
    CHECK(radar_ui_open(&s_map, &s_model, 12, 0, s_map.lat, s_map.lon));
    radar_ui_row(RADAR_ROW_MAP, RADAR_OK, "ready");
    radar_ui_row(RADAR_ROW_WIFI, RADAR_BUSY, "joining");
    CHECK(strstr(describe(RADAR_DESCRIBE_STATE), "radar scope") != NULL);
    CHECK(strstr(describe(RADAR_DESCRIBE_STATE), "Joining Wi-Fi") != NULL);   /* the status line says so */
    radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_FAILED, "no answer");
    radar_ui_polled(false, "no answer");
    CHECK(strstr(describe(RADAR_DESCRIBE_STATE), "radar status") != NULL);
    radar_ui_polled(true, NULL);                     /* traffic after all: the scope */
    CHECK(strstr(describe(RADAR_DESCRIBE_STATE), "radar scope") != NULL);
    radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_FAILED, "no answer");               /* later: the status line */
    CHECK(strstr(describe(RADAR_DESCRIBE_STATE), "radar scope") != NULL);
    run(100);
    close_scope();
}

static void test_airport_card(void)
{
    puts("airport card, Centre here");
    open_scope(8, 12);                                 /* light traffic: none over the airport */
    STATE_HAS("radar scope  zoom 12");
    STATE_HAS("centre HOME");
    STATE_HAS("open -");
    int x, y;
    bool centre;
    CHECK(airport_spot("EHRD", &x, &y, &centre));
    CHECK(centre);                                     /* the map is baked around it too */
    press(x, y, 80);
    STATE_HAS("airport EHRD");
    STATE_HAS("open airport");
    const char *here = strstr(describe(RADAR_DESCRIBE_STATE), "centre_here ");
    CHECK(here != NULL);
    int bx = 0, by = 0;
    if (here) sscanf(here, "centre_here %d %d", &bx, &by);
    CHECK(bx > 100 && bx < 260 && by > 0 && by < 360);
    press(bx, by, 80);
    run(300);
    CHECK(s_centred > 0 && !strncmp(s_map.centre[s_centred].ident, "EHRD", 4));
    STATE_HAS("centre EHRD");
    STATE_HAS("open -");                               /* the card goes with the move */
    const char *p = strstr(describe(RADAR_DESCRIBE_AIRPORTS), "apt EHRD ");
    CHECK(p && sscanf(p, "apt EHRD %d %d", &x, &y) == 2 && abs(x - 180) <= 2 && abs(y - 180) <= 2);
    /* its card again (if no aircraft is over it): no Centre here, the scope is on it; a tap on
     * the card (at the bottom: the airport is in the middle) closes it */
    if (airport_spot("EHRD", &x, &y, &centre)) {
        press(x, y, 80);
        STATE_HAS("open airport");
        CHECK(!strstr(s_buf, "centre_here"));
        press(180, 320, 80);
        STATE_HAS("open -");
    }
    close_scope();
}

static void test_aircraft_menu_list(void)
{
    puts("aircraft card, details, the ring menu: layers, position");
    s_centred = -1;
    open_scope(30, 12);
    unsigned hex;
    int x, y;
    CHECK(sscanf(describe(RADAR_DESCRIBE_AIRCRAFT), "ac %x %d %d", &hex, &x, &y) == 3);
    press(x, y, 80);
    char want[32];
    snprintf(want, sizeof want, "sel %06X", hex);
    STATE_HAS(want);
    STATE_HAS("open card");
    press(180, y > 180 ? 100 : 280, 80);               /* the card: its details */
    STATE_HAS("open details");
    press(180, 180, 80);
    STATE_HAS("open card");
    close_scope();
    open_scope(30, 12);                                /* no card: "open -" is the scope itself */
    hold_slide(180, 180, 180, 180);                    /* a long press, lifted in the middle: nothing */
    STATE_HAS("open -");
    s_x = 180; s_y = 180; s_down = 1;                  /* held: the main ring, nothing lit in the middle */
    run(900);
    STATE_HAS("open menu");
    STATE_HAS("hover -1");
    s_down = 0;
    run(200);
    STATE_HAS("open -");
    main_ring(M_LAYERS);                               /* slid onto Layers: its ring */
    STATE_HAS("open layers");
    CHECK(!radar_ui_knob(1));                          /* no zoom under a ring */
    tap_seg(2, 5);                                     /* Paths on */
    STATE_HAS("layers 11101");
    tap_seg(2, 5);
    STATE_HAS("layers 11001");
    press(180, 180, 80);                               /* the middle: closed */
    STATE_HAS("open -");
    main_ring(M_POSITION);
    STATE_HAS("open position");
    tap_seg(3, s_map.n_centre);                        /* the third airport */
    run(300);
    CHECK(s_centred == 3);
    STATE_HAS("open -");
    char c3[24];
    snprintf(c3, sizeof c3, "centre %.4s", s_map.centre[3].ident);
    STATE_HAS(c3);
    main_ring(M_POSITION);
    tap_seg(0, s_map.n_centre);                        /* home again */
    run(300);
    CHECK(s_centred == 0);
    close_scope();
}

static void test_settings(void)
{
    puts("radar settings: status line, fps, zoom label, aircraft limit; Exit");
    open_scope(150, 4);
    STATE_HAS("shown 150");
    STATE_HAS("limit 0");
    main_ring(M_SETTINGS);
    STATE_HAS("open settings");
    tap_seg(3, 4);                                     /* the limit: 50 */
    STATE_HAS("limit 50");
    STATE_HAS("shown 50");
    int drawn = 0;
    for (const char *p = describe(RADAR_DESCRIBE_AIRCRAFT); (p = strstr(p, "ac ")); p++) drawn++;
    CHECK(drawn <= 50);
    tap_seg(3, 4); tap_seg(3, 4);                      /* 100, 200 */
    STATE_HAS("limit 200");
    tap_seg(3, 4);                                     /* all */
    STATE_HAS("limit 0");
    STATE_HAS("shown 150");
    tap_seg(0, 4);                                     /* the status line off */
    STATE_HAS("status 0");
    tap_seg(1, 4);                                     /* fps on */
    STATE_HAS("fps 1");
    CHECK(radar_ui_fps_wanted());
    tap_seg(2, 4);                                     /* the zoom label off */
    STATE_HAS("zoomlabel 0");
    press(180, 180, 80);
    STATE_HAS("open -");
    main_ring(M_EXIT);
    CHECK(s_exits == 1);
    close_scope();
}

static void test_zoom(void)
{
    puts("zoom");
    open_scope(5, 12);
    CHECK(radar_ui_knob(2));
    STATE_HAS("zoom 10");
    CHECK(radar_ui_knob(-2));
    for (int i = 0; i < 30; i++) radar_ui_knob(1);
    STATE_HAS("zoom 0 ");
    CHECK(!radar_ui_knob(1));
    for (int i = 0; i < 40; i++) radar_ui_knob(-1);
    char last[16];
    snprintf(last, sizeof last, "zoom %d ", s_map.n_zoom - 1);
    STATE_HAS(last);
    CHECK(!radar_ui_knob(-1));
    close_scope();
}

/* LVGL keeps 32 dirty areas a frame and redraws the whole screen past that: busy close-in
 * traffic must not get there */
static void test_redraw_cost(void)
{
    puts("redraw cost: what moving traffic hands the display");
    static const struct { int zoom, n; double max_pct; } CASE[] = {
        { 12, 40, 6 }, { 4, 80, 15 }, { 0, 80, 25 }, { 0, 150, 40 }, { 2, 150, 30 },
    };
    for (unsigned k = 0; k < sizeof CASE / sizeof CASE[0]; k++) {
        open_scope(CASE[k].n, CASE[k].zoom);
        s_px = s_frames = s_full = s_frame_px = 0;
        run(3000);
        double pct = s_frames ? 100.0 * s_px / s_frames / (360 * 360) : 100;
        printf("  zoom %2d, %3d aircraft: %ld frames, %4.1f%% of the screen a frame, %ld whole\n", CASE[k].zoom,
               CASE[k].n, s_frames, pct, s_full);
        CHECK(s_frames > 30);
        CHECK(s_full == 0);
        CHECK(pct < CASE[k].max_pct);
        close_scope();
    }
    /* nothing moves under a ring: nothing is drawn */
    open_scope(80, 0);
    main_ring(M_LAYERS);
    run(200);
    s_px = s_frames = 0;
    run(2000);
    printf("  under the layers ring: %ld frames\n", s_frames);
    CHECK(s_frames <= 2);                              /* the status line's age, once a second */
    close_scope();
}

int main(void)
{
    FILE *f = fopen(MAP_FILE, "rb");
    if (!f) {
        printf("no %s\n", MAP_FILE);
        return 1;
    }
    static uint8_t file[4 << 20];
    size_t n = fread(file, 1, sizeof file, f);
    fclose(f);
    CHECK(rmap_load(&s_map, file, n));
    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *d = lv_display_create(360, 360);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565_SWAPPED);       /* as the knob's panel */
    static uint8_t b1[360 * 36 * 2], b2[360 * 36 * 2];                    /* BOARD_LCD_BUF_LINES */
    lv_display_set_buffers(d, b1, b2, sizeof b1, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush_cb);
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, read_cb);

    test_palette_cover();
    test_opening();
    test_airport_card();
    test_aircraft_menu_list();
    test_settings();
    test_zoom();
    test_redraw_cost();
    printf("radar ui: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
