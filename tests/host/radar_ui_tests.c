/* Host tests of the radar screen (radar_ui.c) with LVGL itself: the real map, made-up traffic,
 * taps through LVGL's input device, and what LVGL hands the display each frame.
 *   make -C tests/host ui LVGL_DIR=<an LVGL v9.6.0 checkout>
 * The console's "radar" output (radar_ui_describe) is what the knob's e2e tests read: these
 * check it the same way. */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "palette.h"
#include "radar/radar_map.h"
#include "radar/radar_model.h"
#include "radar/radar_ui.h"
#include "radar/radar_prof.h"

static int s_failed, s_checks;
#define CHECK(c) do { s_checks++; if (!(c)) { s_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define MAP_FILE "../../knob_starter/main/radar/radar_map.bin"

int64_t fake_us = 1000000;
static uint32_t tick(void) { return (uint32_t)(fake_us / 1000); }
static long s_px, s_frames, s_full, s_frame_px;
static int s_x, s_y, s_down;

static uint16_t s_fb[360 * 360];     /* what the panel shows (RGB565, big-endian) */

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    long n = (long)lv_area_get_width(a) * lv_area_get_height(a);
    for (int y = a->y1; y <= a->y2; y++)
        memcpy(&s_fb[y * 360 + a->x1], px + (size_t)(y - a->y1) * lv_area_get_width(a) * 2, lv_area_get_width(a) * 2);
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
static uint32_t s_photo_asked = 1;
static char s_photo_reg[12];
static void photo(uint32_t hex, const char *reg)
{
    s_photo_asked = hex;
    snprintf(s_photo_reg, sizeof s_photo_reg, "%s", reg);
}
static struct { int calls; bool on; double lat, lon; float range; } s_wx;
static void wx(bool on, double lat, double lon, float range)
{
    s_wx.calls++;
    s_wx.on = on;
    s_wx.lat = lat;
    s_wx.lon = lon;
    s_wx.range = range;
}
static const radar_ui_cb_t CB = { .exit = exited, .zoomed = zoomed, .centred = centred, .photo = photo, .wx = wx };

/* RADAR_SHOTS=dir make ui: the screen as a picture (PPM, round mask), for looking at */
static void shot(const char *name)
{
    const char *dir = getenv("RADAR_SHOTS");
    if (!dir) return;
    lv_obj_invalidate(lv_screen_active());
    run(50);
    char path[256];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n360 360\n255\n");
    for (int i = 0; i < 360 * 360; i++) {
        uint16_t v = (uint16_t)(s_fb[i] >> 8 | s_fb[i] << 8);
        int x = i % 360 - 180, y = i / 360 - 180;
        bool in = x * x + y * y <= 180 * 180;
        unsigned char rgb[3] = { in ? (v >> 11) << 3 : 40, in ? ((v >> 5) & 63) << 2 : 40, in ? (v & 31) << 3 : 40 };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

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
        static const char *const TYPE[3] = { "B738", "E75L", "XQ7" };     /* the last one: no name */
        snprintf(a.type, sizeof a.type, "%s", TYPE[i % 3]);
        snprintf(a.reg, sizeof a.reg, "PH-%c%c%c", 'A' + i % 26, 'B' + i % 25, 'C' + i % 24);
        if (i % 2) snprintf(a.op, sizeof a.op, "KLM Royal Dutch Airlines");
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
    tap_seg(2, 6);                                     /* Paths on */
    STATE_HAS("layers 111011");
    tap_seg(2, 6);
    STATE_HAS("layers 110011");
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

/* the card: the type spelt out, a photo beside the names once it comes, never over its aircraft */
static void card_of(int k, unsigned *hex, int *y)
{
    const char *p = describe(RADAR_DESCRIBE_AIRCRAFT);
    int x = 0;
    for (int i = 0; i <= k && p; i++, p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL)
        if (sscanf(p, "ac %x %d %d", hex, &x, y) != 3) p = NULL;
    press(x, *y, 80);
}

static void test_card_photo(void)
{
    puts("aircraft card: type names, the photo");
    static uint16_t px[100 * 67];
    for (int i = 0; i < 100 * 67; i++) px[i] = (uint16_t)(i % 100 < 50 ? 0x1F00 : 0xE007);   /* blue | green */
    int tops = 0, bottoms = 0;
    for (int k = 0; k < 12; k++) {
        open_scope(30, 12);
        unsigned hex;
        int y;
        card_of(k, &hex, &y);
        char want[32];
        snprintf(want, sizeof want, "sel %06X", hex);
        STATE_HAS(want);
        CHECK(s_photo_asked == hex && s_photo_reg[0] == 'P');            /* asked for, with its reg */
        const char *c = strstr(describe(RADAR_DESCRIBE_STATE), "\ncard ");
        int y0 = -1, y1 = -1, ph = -1;
        char type[40] = "";
        CHECK(c && sscanf(c, "\ncard %d %d photo %d type %39[^\n]", &y0, &y1, &ph, type) == 4);
        CHECK(ph == 0);
        int i = (int)(hex - 0x484000);
        CHECK(!strcmp(type, i % 3 == 0 ? "Boeing 737-800" : i % 3 == 1 ? "Embraer 175" : "XQ7"));
        STATE_HAS("\ncard_op KLM Royal Dutch Airlines\n");   /* the feed's (odd), or from the callsign (even) */
        radar_ui_photo(hex + 1, px, 100, 67, "x");                         /* another's: not shown */
        STATE_HAS("photo 0");
        radar_ui_photo(hex, px, 100, 67, "\xC2\xA9 G\xC3\xBCnther Feniuk");
        run(100);
        STATE_HAS("photo 1");
        c = strstr(describe(RADAR_DESCRIBE_STATE), "\ncard ");
        CHECK(c && sscanf(c, "\ncard %d %d", &y0, &y1) == 2);
        if (y0 == 0) tops++;
        else bottoms++;
        /* on the half the aircraft isn't: at most a little past the middle */
        printf("  card %d..%d, aircraft at %d\n", y0, y1, y);
        CHECK(y0 == 0 ? y1 <= 186 && y > 180 : y0 >= 174 && y1 == 360 && y <= 180);
        if (k == 0 || (y0 == 0 && tops == 1)) shot(y0 == 0 ? "card_top" : "card_bottom");
        radar_ui_photo(hex, NULL, 0, 0, "");                               /* none after all */
        STATE_HAS("photo 0");
        if (y0 == 0 && tops == 1) shot("card_top_nophoto");
        press(180, y0 == 0 ? 60 : 320, 80);                                /* the card: details */
        STATE_HAS("open details");
        if (k == 0) shot("details");
        close_scope();
    }
    printf("  %d cards on top, %d at the bottom\n", tops, bottoms);
    CHECK(tops > 0 && bottoms > 0);
}

/* the background drawn off the lock (as on the knob: radar_ui_bg_work in a task of its own, then
 * radar_ui_bg_swap under the display lock): a poll or a tap hands it over, a zoom draws at once,
 * and an older one finished late never replaces a newer one */
static int s_kicks;
static void bg_kick(void) { s_kicks++; }
static const radar_ui_cb_t CB_BG = { .exit = exited, .zoomed = zoomed, .centred = centred, .photo = photo, .bg = bg_kick,
                                     .wx = wx };

static void bg_gens(unsigned *shown, unsigned *newest)
{
    const char *p = strstr(describe(RADAR_DESCRIBE_STATE), "\nbg ");
    *shown = *newest = 0;
    CHECK(p && sscanf(p, "\nbg %u %u", shown, newest) == 2);
}

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;   /* the display lock */
static _Atomic int s_stop;                         /* the worker's, set by the test */
static long s_drawn;
static void *bg_worker(void *arg)
{
    while (!s_stop) {
        if (radar_ui_bg_work()) {
            s_drawn++;
            pthread_mutex_lock(&s_lock);
            radar_ui_bg_swap();
            pthread_mutex_unlock(&s_lock);
        }
    }
    return NULL;
}

static void test_background_task(void)
{
    puts("background drawn off the lock");
    rm_init(&s_model, &s_map, s_map.lat, s_map.lon);
    traffic(60, 8);
    radar_ui_loading(&CB_BG);
    CHECK(radar_ui_open(&s_map, &s_model, 8, 0, s_map.lat, s_map.lon));
    unsigned shown, newest;
    bg_gens(&shown, &newest);
    CHECK(shown == newest && shown > 0 && s_kicks == 0);     /* opening: drawn at once */
    s_kicks = 0;
    radar_ui_polled(true, NULL);                           /* a poll: handed over, not drawn here */
    bg_gens(&shown, &newest);
    CHECK(s_kicks == 1 && newest == shown + 1);
    CHECK(radar_ui_bg_work());                             /* the task draws it ... */
    CHECK(!radar_ui_bg_work());                            /* ... once */
    bg_gens(&shown, &newest);
    CHECK(shown + 1 == newest);                            /* not on screen until swapped */
    radar_ui_bg_swap();
    bg_gens(&shown, &newest);
    CHECK(shown == newest);
    run(100);

    radar_ui_polled(true, NULL);                           /* two polls before the task gets there: */
    radar_ui_polled(true, NULL);                           /* only the newer is drawn */
    CHECK(radar_ui_bg_work() && !radar_ui_bg_work());
    radar_ui_bg_swap();
    bg_gens(&shown, &newest);
    CHECK(shown == newest);

    radar_ui_polled(true, NULL);                           /* drawn by the task ... */
    CHECK(radar_ui_bg_work());
    int kicks = s_kicks;
    CHECK(radar_ui_knob(1));                               /* ... but a zoom came first, drawn at once */
    CHECK(s_kicks == kicks);
    bg_gens(&shown, &newest);
    CHECK(shown == newest);
    radar_ui_bg_swap();                                    /* the older one stays off screen */
    bg_gens(&shown, &newest);
    CHECK(shown == newest);

    /* the task in a thread of its own, the UI under the lock: polls, taps, zooms, layers */
    s_stop = 0;
    s_drawn = 0;
    pthread_t th;
    pthread_create(&th, NULL, bg_worker, NULL);
    srand(3);
    for (int i = 0; i < 300; i++) {
        pthread_mutex_lock(&s_lock);
        int what = rand() % 6;
        if (what <= 2) {
            traffic(60, 8);
            radar_ui_polled(true, NULL);
        } else if (what == 3) {
            radar_ui_knob(rand() % 2 ? 1 : -1);
        } else {
            unsigned hex;
            int x, y;
            const char *p = describe(RADAR_DESCRIBE_AIRCRAFT);
            if (sscanf(p, "ac %x %d %d", &hex, &x, &y) == 3) press(x, y, 20);
        }
        run(10);
        pthread_mutex_unlock(&s_lock);
        struct timespec t = { 0, (rand() % 4) * 1000000L };   /* 0-3 ms: the task draws meanwhile, or not */
        nanosleep(&t, NULL);
    }
    for (int i = 0; i < 200; i++) {                        /* settled: the newest is on screen */
        pthread_mutex_lock(&s_lock);
        bg_gens(&shown, &newest);
        pthread_mutex_unlock(&s_lock);
        if (shown == newest) break;
        struct timespec t = { 0, 1000000 };
        nanosleep(&t, NULL);
    }
    s_stop = 1;
    pthread_join(th, NULL);
    printf("  300 changes, %ld backgrounds drawn by the task\n", s_drawn);
    CHECK(shown == newest && s_drawn > 0);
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
    tap_seg(3, 6);                                     /* the limit: 50 */
    STATE_HAS("limit 50");
    STATE_HAS("shown 50");
    int drawn = 0;
    for (const char *p = describe(RADAR_DESCRIBE_AIRCRAFT); (p = strstr(p, "ac ")); p++) drawn++;
    CHECK(drawn <= 50);
    tap_seg(3, 6); tap_seg(3, 6);                      /* 100, 200 */
    STATE_HAS("limit 200");
    tap_seg(3, 6);                                     /* all */
    STATE_HAS("limit 0");
    STATE_HAS("shown 150");
    tap_seg(0, 6);                                     /* the status line off */
    STATE_HAS("status 0");
    tap_seg(1, 6);                                     /* fps on */
    STATE_HAS("fps 1");
    CHECK(radar_ui_fps_wanted());
    radar_ui_fps("58 fps  14.2 ms  max 31\nload 83%  41% scr/s  TE\nbg 4/s  38 ms  max 52 (core 0)");
    tap_seg(2, 6);                                     /* the zoom label off */
    STATE_HAS("zoomlabel 0");
    tap_seg(4, 6);                                     /* motion: 60 a second, then 20, 30, 60 */
    STATE_HAS("motion 20");
    tap_seg(4, 6);
    STATE_HAS("motion 30");
    tap_seg(4, 6);
    STATE_HAS("motion 62");                            /* 16 ms: 1000 / 16 */
    STATE_HAS("fine 1");
    tap_seg(5, 6);                                     /* quarter pixels off, and on */
    STATE_HAS("fine 0");
    tap_seg(5, 6);
    STATE_HAS("fine 1");
    press(180, 180, 80);
    STATE_HAS("open -");
    shot("fps");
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
/* a picture with a rain cell east of the centre: grid pixels of colour c within r NM of the
 * point dx NM east of the scope's centre */
static void rain_cell(wx_grid_t *g, float range, float dx, float r, uint32_t c)
{
    double lat = s_model.home.lat, lon = s_model.home.lon;
    int z = wx_zoom(range, lat), tx0, ty0, nx, ny;
    wx_span(lat, lon, range, z, &tx0, &ty0, &nx, &ny);
    wx_begin(g, 1797524400, z, tx0, ty0, nx, ny);
    static uint8_t rgba[WX_TILE * WX_TILE * 4];
    double world = (double)(WX_TILE << z), clat = lat, clon = lon + dx / 60.0 / cos(lat * M_PI / 180);
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) {
            for (int y = 0; y < WX_TILE; y++)
                for (int x = 0; x < WX_TILE; x++) {
                    double mx = (tx0 + i) * WX_TILE + x + 0.5, my = (ty0 + j) * WX_TILE + y + 0.5;
                    double plon = mx / world * 360 - 180;
                    double plat = atan(sinh(M_PI * (1 - 2 * my / world))) * 180 / M_PI;
                    double ex = (plon - clon) * 60 * cos(clat * M_PI / 180), ny_ = (plat - clat) * 60;
                    uint32_t v = ex * ex + ny_ * ny_ < r * r ? c : 0;
                    memcpy(&rgba[(y * WX_TILE + x) * 4], &v, 4);
                }
            CHECK(wx_put(g, tx0 + i, ty0 + j, rgba, WX_TILE, WX_TILE));
        }
}

static int red_at(int x, int y)
{
    uint16_t v = (uint16_t)(s_fb[y * 360 + x] >> 8 | s_fb[y * 360 + x] << 8);
    return (v >> 11) << 3;
}

static void test_weather(void)
{
    puts("weather: the rain radar under the traffic, its credit, the layer");
    s_wx.calls = 0;
    const radar_prefs_t prefs = { .layers = 0x33, .status = true, .zoom = true, .limit = RADAR_LIMITS - 1,
                                  .motion = RADAR_MOTIONS - 1, .fine = true };
    radar_ui_prefs(&prefs);
    open_scope(0, 12);
    float range = rmap_zoom_nm(&s_map, 12);
    CHECK(s_wx.calls > 0 && s_wx.on && fabsf(s_wx.range - range) < 0.01f);   /* asked for what it shows */
    CHECK(fabs(s_wx.lat - s_model.home.lat) < 1e-9);
    STATE_HAS("layers 110011");
    radar_ui_wx(NULL, "Rain: HTTP 429");             /* none yet: why */
    STATE_HAS("line Rain: HTTP 429 | ");
    static wx_grid_t g1, g2;
    rain_cell(&g1, range, range / 2, range / 6, 0xFF0000FF);   /* red, opaque, halfway out east */
    CHECK(g1.n_pal == 2);
    run(50);
    const int E = red_at(258, 180), W = red_at(102, 180), P = red_at(270 + 45, 180);   /* clear of the coast */
    radar_ui_wx(&g1, NULL);
    run(100);
    STATE_HAS("line RainViewer");
    STATE_HAS("wx 1797524400");
    int east = red_at(258, 180) - E, west = red_at(102, 180) - W, edge = red_at(270 + 45, 180) - P;
    printf("  redder: east %d, west %d, past the cell %d\n", east, west, edge);
    CHECK(east > 100 && west == 0 && edge == 0);
    shot("weather");
    CHECK(atomic_load(&g1.refs) > 0);
    /* a new picture: the old one let go, in time */
    rain_cell(&g2, range, -range / 2, range / 6, 0xFF0000FF);
    radar_ui_wx(&g2, NULL);
    radar_ui_polled(true, NULL);                       /* backgrounds drawn again */
    radar_ui_polled(true, NULL);
    run(100);
    CHECK(atomic_load(&g1.refs) == 0);
    CHECK(red_at(102, 180) - W > 100 && red_at(258, 180) == E);
    main_ring(M_LAYERS);
    tap_seg(5, 6);                                     /* weather off: none drawn, none asked for */
    STATE_HAS("layers 110010");
    CHECK(!s_wx.on);
    press(180, 180, 80);
    run(100);
    CHECK(red_at(102, 180) == W);
    STATE_HAS("line 0 aircraft");                      /* no credit without the rain */
    main_ring(M_LAYERS);
    tap_seg(5, 6);
    CHECK(s_wx.on);
    press(180, 180, 80);
    close_scope();
    CHECK(atomic_load(&g2.refs) == 0);                 /* closing lets go of it all */
}


/* a zoom waits for the background drawn at once: the rain (most of its work) comes from the
 * task straight after */
static void test_zoom_rain(void)
{
    puts("zoom with the rain: drawn at once without it, by the task with it");
    const radar_prefs_t prefs = { .layers = 0x33, .status = true, .zoom = false, .limit = RADAR_LIMITS - 1,
                                  .motion = RADAR_MOTIONS - 1, .fine = true };
    radar_ui_prefs(&prefs);
    rm_init(&s_model, &s_map, s_map.lat, s_map.lon);
    radar_ui_loading(&CB_BG);
    CHECK(radar_ui_open(&s_map, &s_model, 8, 0, s_map.lat, s_map.lon));
    float range = rmap_zoom_nm(&s_map, 8);
    static wx_grid_t g;
    rain_cell(&g, range, 0, range * 1.5f, 0xFF0000FF);   /* red all over */
    run(50);
    const int dry = red_at(240, 150);
    radar_ui_wx(&g, NULL);
    CHECK(radar_ui_bg_work());
    radar_ui_bg_swap();
    run(50);
    CHECK(red_at(240, 150) - dry > 100);                   /* the rain, from the task */
    rp_reset();
    int kicks = s_kicks;
    CHECK(radar_ui_knob(1));
    CHECK(rp_count(RP_KNOB) == 1 && rp_count(RP_BG_NOW) == 1 && rp_count(RP_WX) == 0);   /* none now ... */
    CHECK(s_kicks == kicks + 1);                           /* ... the task is asked for it */
    run(50);
    int now_red = red_at(240, 150);
    CHECK(radar_ui_bg_work());
    CHECK(rp_count(RP_BG_TASK) == 1 && rp_count(RP_WX) == 1);
    radar_ui_bg_swap();
    run(50);
    printf("  red at a point: dry %d, the zoom at once %d, after the task %d\n", dry, now_red, red_at(240, 150));
    CHECK(now_red - dry < 30 && red_at(240, 150) - dry > 100);
    /* a poll with the same rain: the task copies its water and rain, it doesn't draw them */
    rp_reset();
    radar_ui_polled(true, NULL);
    CHECK(radar_ui_bg_work());
    radar_ui_bg_swap();
    run(50);
    CHECK(rp_count(RP_BG_TASK) == 1 && rp_count(RP_WX) == 0 && rp_count(RP_BASE) == 1);
    CHECK(red_at(240, 150) - dry > 100);
    /* a new picture: drawn again (the rain gone from here) */
    static wx_grid_t g2;
    rain_cell(&g2, rmap_zoom_nm(&s_map, 7), 0, 0.01f, 0xFF0000FF);
    rp_reset();
    radar_ui_wx(&g2, NULL);
    CHECK(radar_ui_bg_work());
    radar_ui_bg_swap();
    run(50);
    CHECK(rp_count(RP_WX) == 1 && red_at(240, 150) - dry < 30);
    rp_reset();
    radar_ui_polled(true, NULL);                       /* and kept again */
    CHECK(radar_ui_bg_work());
    CHECK(rp_count(RP_WX) == 0 && rp_count(RP_BASE) == 1);
    radar_ui_bg_swap();
    /* the layer off: nothing for the task after a zoom */
    radar_ui_set("weather", "off");
    while (radar_ui_bg_work()) {}
    radar_ui_bg_swap();
    kicks = s_kicks;
    CHECK(radar_ui_knob(1));
    CHECK(s_kicks == kicks);
    close_scope();
    CHECK(atomic_load(&g.refs) == 0 && atomic_load(&g2.refs) == 0);
}

/* the console's "radar set": as the rings set them */
static void test_console_set(void)
{
    puts("console: radar set, the profiler");
    open_scope(40, 8);
    char buf[256];
    CHECK(radar_ui_set("weather", "on") == NULL);
    CHECK(radar_ui_set("fine", "off") == NULL);
    CHECK(radar_ui_set("motion", "20") == NULL);
    CHECK(radar_ui_set("limit", "100") == NULL);
    CHECK(radar_ui_set("paths", "on") == NULL);
    radar_ui_settings_text(buf, sizeof buf);
    printf("  %s", buf);
    CHECK(strstr(buf, "weather on") && strstr(buf, "fine off") && strstr(buf, "motion 20") && strstr(buf, "limit 100") &&
          strstr(buf, "paths on"));
    STATE_HAS("motion 20  fine 0");
    CHECK(radar_ui_set("limit", "0") == NULL);
    radar_ui_settings_text(buf, sizeof buf);
    CHECK(strstr(buf, "limit 0") != NULL);
    CHECK(radar_ui_set("motion", "45") != NULL);           /* wrong: said, nothing changed */
    CHECK(radar_ui_set("fine", "maybe") != NULL);
    CHECK(radar_ui_set("nonsense", "on") != NULL);
    CHECK(radar_ui_set(NULL, NULL) != NULL);
    STATE_HAS("motion 20  fine 0");
    CHECK(radar_ui_set("motion", "60") == NULL && radar_ui_set("fine", "on") == NULL);
    /* the profiler: what ran, and its table */
    rp_reset();
    radar_ui_knob(1);
    radar_ui_knob(-1);
    run(200);
    CHECK(rp_count(RP_KNOB) == 2 && rp_count(RP_DECLUTTER) >= 2 && rp_count(RP_WATER) >= 2);
    CHECK(rp_count(RP_TICK) > 0 && rp_count(RP_FG) > 0);
    static char t[1400];
    rp_text(t, sizeof t, true);
    fputs(t, stdout);
    CHECK(strstr(t, "zoom ") && strstr(t, "bg now") && strstr(t, " water") && strstr(t, "fg draw"));
    CHECK(rp_count(RP_KNOB) == 0);                          /* reset */
    rp_on = false;
    radar_ui_knob(1);
    CHECK(rp_count(RP_KNOB) == 0);
    rp_on = true;
    rp_line(t, sizeof t, false);
    CHECK(!strcmp(t, "(nothing ran)"));
    close_scope();
}

/* the symbols written straight into the frame (fg_target) look as LVGL's own drawing of them,
 * pixel for pixel: Fine and whole pixels, with vectors and labels drawn between them */
static void test_blit(void)
{
    puts("symbols: blitted as LVGL draws them");
    static uint16_t lvgl[360 * 360];
    for (int fine = 0; fine < 2; fine++) {
        open_scope(150, 4);
        CHECK(radar_ui_set("fine", fine ? "on" : "off") == NULL);
        CHECK(radar_ui_set("vectors", "on") == NULL && radar_ui_set("labels", "on") == NULL);
        run(300);
        CHECK(radar_ui_set("blit", "off") == NULL);
        lv_obj_invalidate(lv_screen_active());
        rp_reset();
        lv_refr_now(NULL);
        CHECK(rp_count(RP_BLIT) == 0);
        memcpy(lvgl, s_fb, sizeof lvgl);
        CHECK(radar_ui_set("blit", "on") == NULL);
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(NULL);
        long blits = rp_count(RP_BLIT), differ = 0;
        for (int k = 0; k < 360 * 360; k++) differ += lvgl[k] != s_fb[k];
        printf("  %s: %ld symbols blitted, %ld pixels differ\n", fine ? "fine" : "whole pixels", blits, differ);
        CHECK(blits > 100);
        CHECK(differ == 0);
        char buf[256];
        radar_ui_settings_text(buf, sizeof buf);
        CHECK(strstr(buf, "blit on") != NULL);
        close_scope();
    }
}

static void test_redraw_cost(void)
{
    puts("redraw cost: what moving traffic hands the display");
    static const struct { int zoom, n; double max_pct; } CASE[] = {
        { 12, 40, 6 }, { 4, 80, 15 }, { 0, 80, 25 }, { 0, 150, 40 }, { 2, 150, 30 },
    };
    /* the knob's first way (20 moves a second, whole pixels), then the smooth one (60, quarter
     * pixels): smaller steps, so a frame hands over about as much, but three times as many frames */
    for (int smooth = 0; smooth < 2; smooth++) {
        const radar_prefs_t prefs = { .layers = 0x13, .status = true, .zoom = true, .limit = RADAR_LIMITS - 1,
                                      .motion = smooth ? 2 : 0, .fine = smooth };
        radar_ui_prefs(&prefs);
        printf("  %s\n", smooth ? "60 a second, quarter pixels" : "20 a second, whole pixels");
        for (unsigned k = 0; k < sizeof CASE / sizeof CASE[0]; k++) {
            open_scope(CASE[k].n, CASE[k].zoom);
            s_px = s_frames = s_full = s_frame_px = 0;
            run(3000);
            double pct = s_frames ? 100.0 * s_px / s_frames / (360 * 360) : 100;
            printf("  zoom %2d, %3d aircraft: %3ld frames, %4.1f%% of the screen a frame, %ld whole\n", CASE[k].zoom,
                   CASE[k].n, s_frames, pct, s_full);
            CHECK(s_frames > (smooth ? 120 : 30));
            CHECK(s_full == 0);
            CHECK(pct < CASE[k].max_pct);
            close_scope();
        }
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
    test_card_photo();
    test_background_task();
    test_settings();
    test_zoom();
    test_weather();
    test_zoom_rain();
    test_console_set();
    test_blit();
    test_redraw_cost();
    printf("radar ui: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
