/* tests.c — host tests of the knob's logic: the line splitter, the device list parser and the
 * app (home, groups, menu, the link to Home Assistant) against fake screens and a fake link.
 * make -C tests/host */
#include <stdio.h>
#include <string.h>
#include "app.h"
#include "app_int.h"
#include "fake.h"
#include "lines.h"
#include "link.h"
#include "targets.h"

static int s_failed, s_checks;
#define CHECK(c) do { s_checks++; if (!(c)) { s_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR(a, b) do { const char *a_ = (a), *b_ = (b); s_checks++; \
    if (!a_ || strcmp(a_, b_)) { s_failed++; printf("  FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, a_ ? a_ : "(null)", b_); } } while (0)

/* ------------------------------------------------------------------ lines ---- */
static char s_got[8][64];
static int s_got_n, s_got_max = 8;
static bool collect(const char *line, void *ctx)
{
    (void)ctx;
    if (s_got_n >= s_got_max) return false;
    snprintf(s_got[s_got_n++], sizeof s_got[0], "%s", line);
    return true;
}

static void test_lines(void)
{
    char buf[128];
    s_got_n = 0;
    strcpy(buf, "L 3\r\n\nD 0 0 100 1 % Lamp\nS 0 50");
    CHECK(lines_split(buf, 64, collect, NULL) == 3);
    CHECK_STR(s_got[0], "L 3");
    CHECK_STR(s_got[1], "D 0 0 100 1 % Lamp");
    CHECK_STR(s_got[2], "S 0 50");

    /* cut to max - 1 bytes, not inside a UTF-8 character: "ab" + "é" (2 bytes) + "c" */
    s_got_n = 0;
    strcpy(buf, "ab\xC3\xA9" "c");
    CHECK(lines_split(buf, 4, collect, NULL) == 1);
    CHECK_STR(s_got[0], "ab");

    /* no room: -1 */
    s_got_n = 0;
    s_got_max = 1;
    strcpy(buf, "a\nb");
    CHECK(lines_split(buf, 64, collect, NULL) == -1);
    s_got_max = 8;
}

/* ---------------------------------------------------------------- targets ---- */
static void apply(const char *line)
{
    int slot;
    targets_apply(line, &slot);
}

static void test_targets(void)
{
    targets_demo();
    CHECK(!targets_from_ha());
    CHECK(targets_room_count() == 2);

    /* a long list in many areas: nothing caps it at the old 24 devices or 8 rooms */
    char l[64];
    apply("L 60");
    CHECK(targets_count() == 60);
    for (int i = 0; i < 60; i++) {
        snprintf(l, sizeof l, "R %d light Room %d", i, i / 5);
        apply(l);
    }
    CHECK(targets_room_count() == 12);
    CHECK(targets_get(59)->room == 11);
    apply("R 59 light room 0");               /* areas match without case */
    CHECK(targets_get(59)->room == 0);

    apply("L 1000");
    CHECK(targets_count() == TARGETS_LIMIT);

    apply("L 2");
    apply("D 0 7 30 0.5 \xC2\xB0 Hallway");
    apply("S 0 21.5");
    const target_t *t = targets_get(0);
    CHECK(t->min == 70 && t->max == 300 && t->step == 5);
    CHECK(target_value(t, t->actual) == 215);
    apply("V 2");
    CHECK(targets_version() == 2);
    CHECK(targets_get(2) == NULL);
}

/* -------------------------------------------------------------------- app ---- */
static void tick(uint32_t ms)
{
    fake_now += ms;
    app_tick();
}

/* the link comes up and Home Assistant answers the sync with this list */
static void connect(const char *list)
{
    fake_reset();
    app_init();
    tick(10);                                /* the link was down: the app sees it */
    fake_connected = true;
    tick(10);
    CHECK_STR(fake_sent(), "sync");          /* at once, first */
    CHECK_STR(fake_sent(), "hello v1.2.3 2 c0ffee01 power");    /* the same tick; for the integration, blueprints skip it */
    CHECK(fake_hurry);                       /* the fast interval while the sync comes in */
    fake_ha(list);
    tick(10);
    tick(500);                               /* past the pause after "sync" */
}

static const char *const LIVING =
    "V 2\nL 9\nN 0 Open\nN 1 Closed\n"
    "D 0 0 100 1 % Living Ceiling\nR 0 light Living\nS 0 50\nX 0 on\n"
    "D 1 0 100 1 % Living Floor\nR 1 light Living\nS 1 50\nX 1 on\n"
    "D 2 0 100 1 % Living Corner\nR 2 light Living\nS 2 0\nX 2 off\n"
    "D 3 0 1 1 - Living Relax\nR 3 scene Living\nS 3 0\nX 3 scene\n"
    "D 4 0 100 1 % Living Left\nR 4 cover Living\nS 4 0\nX 4 closed\nP 4 100 0\n"
    "D 5 0 100 1 % Living Right\nR 5 cover Living\nS 5 0\nX 5 closed\nP 5 100 0\n"
    "D 6 0 100 1 % Living Speaker\nR 6 media_player Living\nS 6 20\nX 6 paused\n"
    "D 7 0 100 1 % Kitchen Lamp\nR 7 light Kitchen\nS 7 0\nX 7 off\n"
    "D 8 0 100 1 % Bedroom Fan\nR 8 fan Bedroom\nS 8 0\nX 8 off\n";

static void test_sync_and_version(void)
{
    connect(LIVING);
    CHECK(targets_from_ha());
    CHECK(targets_count() == 9);
    CHECK(targets_room_count() == 3);
    CHECK(fake_status[0] == 0);              /* "V 2" came first */

    /* an older blueprint: no "V" before the list */
    fake_ha("L 1\nD 0 0 100 1 % Lamp\nR 0 light\n");
    tick(10);
    CHECK_STR(fake_status, "Update the blueprint");

    /* lines were dropped: the knob asks for everything again */
    fake_clear_sent();
    fake_lost = true;
    tick(200);
    CHECK_STR(fake_sent(), "sync");
}

static void test_requests_and_menu(void)
{
    connect(LIVING);
    /* the long press: the app task builds the menu, while the finger is still down */
    fake_finger = true;
    app_on_menu();
    tick(10);
    CHECK(fake_view == UI_VIEW_MENU);
    /* Lights, Curtains (one item each), Speaker, then Radar; scenes are no item of their own */
    CHECK(fake_menu_count == 4);
    CHECK(fake_menu[3].id == APP_MENU_RADAR && fake_menu[3].icon == UI_ICON_RADAR);
    CHECK(fake_menu[0].id == APP_MENU_LIGHTS);
    CHECK_STR(fake_menu[0].label, "Lights");
    CHECK_STR(fake_menu[0].value, "33");     /* (50 + 50 + 0) / 3 */
    CHECK(fake_menu[1].id == APP_MENU_COVERS);
    CHECK_STR(fake_menu[2].label, "Speaker");

    /* the finger let go before the app answered: no menu stays up */
    fake_view = UI_VIEW_HOME;
    fake_menu_count = -1;
    fake_finger = false;
    app_on_menu();
    tick(10);
    CHECK(fake_menu_count == -1 && fake_view == UI_VIEW_HOME);

    /* many requests at once: the queue keeps what fits and drops the rest */
    for (int i = 0; i < 20; i++) app_on_tap();
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME || fake_view == UI_VIEW_COVERS);
}

static void test_big_menu(void)
{
    /* one room with 20 fans: the menu takes UI_MENU_LIMIT - 1 of them */
    char list[4096] = "V 2\nL 20\n";
    for (int i = 0; i < 20; i++) {
        char l[160];
        snprintf(l, sizeof l, "D %d 0 100 1 %% Fan %d\nR %d fan Hall\nS %d 0\nX %d off\n", i, i, i, i, i);
        strcat(list, l);
    }
    connect(list);
    fake_finger = true;
    app_on_menu();
    tick(10);
    CHECK(fake_menu_count == UI_MENU_LIMIT - 1);
    CHECK(fake_menu[fake_menu_count - 1].id == APP_MENU_RADAR);   /* Radar keeps its place, last */
    app_on_menu_pick(APP_MENU_RADAR);
    tick(10);
    CHECK(fake_radar == 1);
}

/* the home Home Assistant sends goes to the platform, for the radar */
static void test_home(void)
{
    double lat, lon;
    int slot;
    CHECK(targets_apply("H 51.8492 4.2436", &slot) == TGT_HOME && targets_home(&lat, &lon));
    CHECK(lat > 51.849 && lat < 51.8493 && lon > 4.2435 && lon < 4.2437);
    CHECK(targets_apply("H 91 4", &slot) == TGT_NONE && targets_apply("H x", &slot) == TGT_NONE);
    CHECK(targets_apply("H 12.5", &slot) == TGT_NONE);
    connect(LIVING);
    fake_ha("H -33.9 151.2\n");
    tick(10);
    CHECK(fake_home_lat == -33.9 && fake_home_lon == 151.2);
}

/* knob acceleration (app_accel): exact when slow, smooth with speed, a fast turn crosses the range */
static int spin(int dir, uint32_t dt_ms, int detents, int steps)   /* steps moved, after a pause */
{
    int moved = app_accel(dir, 1000, steps);
    for (int i = 1; i < detents; i++) moved += app_accel(dir, dt_ms, steps);
    return moved;
}

static void test_accel(void)
{
    /* slow (5 detents a second): one step per detent, on any range */
    CHECK(spin(1, 200, 20, 100) == 20);
    CHECK(spin(1, 200, 20, 1000) == 20);
    CHECK(spin(-1, 130, 20, 1000) == 20);    /* just under ACCEL_SLOW */

    /* a coarse range (21 steps: a thermostat 20-30 in halves) never jumps */
    CHECK(spin(1, 10, 20, 21) == 20);

    /* the gain only grows with speed, on a fine range */
    int last = 0;
    bool grows = true;
    for (uint32_t dt = 150; dt >= 8; dt -= 2) {
        app_accel(1, 1000, 1000);            /* a pause: afresh */
        int g = 0;
        for (int i = 0; i < ACCEL_WINDOW + 1; i++) g = app_accel(1, dt, 1000);
        grows &= g >= last;
        last = g;
    }
    CHECK(grows);
    CHECK(last == 1000 / ACCEL_SPAN_DETENTS + 1 || last == 1000 / ACCEL_SPAN_DETENTS);   /* the top */

    /* a fast spin of about ACCEL_SPAN_DETENTS crosses the whole range, fine or coarse */
    int m100 = spin(1, 20, ACCEL_SPAN_DETENTS, 100), m1000 = spin(1, 20, ACCEL_SPAN_DETENTS, 1000);
    CHECK(m100 >= 85 && m100 <= 110);
    CHECK(m1000 >= 850 && m1000 <= 1100);

    /* a single quick flick stays exact: one gap is no speed yet */
    CHECK(spin(1, 15, 2, 1000) == 2);

    /* a reversal or a pause starts slow again: correcting an overshoot is exact */
    spin(1, 15, 10, 1000);
    CHECK(app_accel(-1, 15, 1000) == 1);     /* reversed */
    CHECK(app_accel(-1, 15, 1000) == 1);     /* one gap in the new direction */
    spin(1, 15, 10, 1000);
    CHECK(app_accel(1, ACCEL_RESET_MS, 1000) == 1);   /* paused */
}

/* Settings > Knob feel: the tunables change acceleration and the wait, at once */
static void test_feel(void)
{
    uint16_t d[FEEL_N];
    feel_defaults(d);
    CHECK(d[FEEL_SETTLE] == KNOB_SETTLE_MS && d[FEEL_ACC_SPAN] == ACCEL_SPAN_DETENTS);

    /* clamped; the span steps down to off and back */
    feel_set(FEEL_SETTLE, 5);
    CHECK(feel_get(FEEL_SETTLE) == feel_params[FEEL_SETTLE].min);
    feel_set(FEEL_SETTLE, 60000);
    CHECK(feel_get(FEEL_SETTLE) == feel_params[FEEL_SETTLE].max);
    int min = feel_params[FEEL_ACC_SPAN].min;
    CHECK(feel_step(FEEL_ACC_SPAN, min, -1) == 0);
    CHECK(feel_step(FEEL_ACC_SPAN, 0, -1) == 0);
    CHECK(feel_step(FEEL_ACC_SPAN, 0, 1) == min);
    CHECK(feel_step(FEEL_ACC_FROM, feel_params[FEEL_ACC_FROM].min, -1) == feel_params[FEEL_ACC_FROM].min);
    CHECK(feel_clamp(FEEL_ACC_PAUSE, 0) == feel_params[FEEL_ACC_PAUSE].min);

    /* acceleration off: a fast spin is one step a detent */
    feel_set_all(d);
    feel_set(FEEL_ACC_SPAN, 0);
    CHECK(spin(1, 10, 30, 1000) == 30);
    /* a shorter span: the same spin goes further */
    int m24 = spin(1, 20, 12, 100);
    feel_set(FEEL_ACC_SPAN, 12);
    int m12 = spin(1, 20, 12, 100);
    CHECK(m12 >= 75 && m12 <= 110 && m12 > m24 * 3 / 2);   /* about the range, less the first slow detents */
    /* speed-up from higher: what was fast enough is now slow */
    feel_set_all(d);
    feel_set(FEEL_ACC_FROM, 30);
    CHECK(spin(1, 40, 20, 1000) == 20);      /* 25 detents a second */
    /* full speed at <= from: no division by zero, still a gain */
    feel_set(FEEL_ACC_FULL, feel_params[FEEL_ACC_FULL].min);
    CHECK(spin(1, 10, 10, 1000) > 10);
    /* exact again after a shorter pause */
    feel_set_all(d);
    feel_set(FEEL_ACC_PAUSE, 100);
    spin(1, 15, 10, 1000);
    CHECK(app_accel(1, 120, 1000) == 1);

    /* the wait before a "set" */
    feel_set_all(d);
    feel_set(FEEL_SETTLE, 1000);
    connect(LIVING);
    app_on_menu_pick(8);                     /* the fan's dial */
    tick(10);
    fake_clear_sent();
    app_knob(1, 200);
    tick(KNOB_SETTLE_MS + 50);
    CHECK(fake_sent() == NULL);              /* the default would have sent it */
    tick(1000);
    CHECK_STR(fake_sent(), "set 8 1");
    feel_set_all(d);
}

static bool no_set_sent(void)
{
    const char *m;
    while ((m = fake_sent()))
        if (!strncmp(m, "set", 3)) return false;
    return true;
}

/* Knob feel > Try it: turns like a dial, sends nothing, shows what would go out and when */
static void test_playground(void)
{
    uint16_t d[FEEL_N];
    feel_defaults(d);
    feel_set_all(d);
    connect(LIVING);
    tick(1000);
    fake_clear_sent();
    fake_view = UI_VIEW_OTHER;
    fake_play = true;
    fake_play_mode = (ui_play_mode_t){ .gen = 1, .steps = 100, .cover = false };
    app_knob(1, 1000);
    CHECK(fake_play_shown.value == 51 && fake_play_shown.step == 1 && fake_play_shown.waiting);
    for (int i = 0; i < 9; i++) { fake_now += 200; app_knob(1, 200); }
    CHECK(fake_play_shown.value == 60 && fake_play_shown.clicks == 10 && fake_play_shown.sent == -1);
    tick(KNOB_SETTLE_MS - 50);
    CHECK(fake_play_shown.waiting);
    tick(100);
    CHECK(!fake_play_shown.waiting && fake_play_shown.sent == 60 && fake_play_shown.clicks == 10);
    CHECK(fake_play_shown.turn_ms == 1800 && fake_play_shown.wait_ms >= KNOB_SETTLE_MS);
    CHECK(no_set_sent());                    /* nothing to Home Assistant */

    /* fast: bigger steps; to the end, then the end-stop */
    for (int i = 0; i < 40; i++) { fake_now += 15; app_knob(1, 15); }
    CHECK(fake_play_shown.value == 100 && fake_play_shown.step >= 1 && fake_play_shown.rate > 40);
    fake_haptic = -1;
    fake_now += 15;
    app_knob(1, 15);
    CHECK(fake_haptic == PLAT_LIMIT || fake_haptic == PLAT_LIMIT_AGAIN);
    CHECK(fake_play_shown.value == 100);

    /* a curtain waits longer; a new kind starts from the middle */
    fake_play_mode = (ui_play_mode_t){ .gen = 2, .steps = 100, .cover = true };
    app_knob(-1, 1000);
    CHECK(fake_play_shown.value == 49 && fake_play_shown.sent == -1);
    tick(KNOB_SETTLE_MS + 10);
    CHECK(fake_play_shown.waiting);
    tick(COVER_SETTLE_MS - KNOB_SETTLE_MS);
    CHECK(!fake_play_shown.waiting && fake_play_shown.sent == 49);

    /* closed while waiting: nothing shown after */
    app_knob(1, 1000);
    int shows = fake_play_shows;
    fake_play = false;
    tick(COVER_SETTLE_MS + 10);
    CHECK(fake_play_shows == shows);
    CHECK(no_set_sent());
}

/* A sync as fast as the link goes: "sync" at once, even right after a paced "set"; a "Z" at
 * its end shows it without waiting for the quiet; the fast interval only as long as needed. */
static void test_sync_fast(void)
{
    fake_reset();
    app_init();
    tick(10);
    fake_connected = true;
    tick(10);
    CHECK_STR(fake_sent(), "sync");
    CHECK_STR(fake_sent(), "hello v1.2.3 2 c0ffee01 power");
    CHECK(fake_hurry);
    int demo = fake_cover.dots;
    fake_cover_dots_changes = 0;
    fake_ha(LIVING);
    fake_ha("Z");
    tick(10);
    CHECK(fake_cover_dots_changes == 1 && fake_cover.dots != demo);   /* shown now, not after LIST_QUIET_MS */
    CHECK(!fake_hurry);                      /* complete: the usual pace again */
    CHECK(targets_count() == 9);

    /* no "Z" (the blueprint, or an older integration): complete after the quiet, as before */
    fake_clear_sent();
    fake_lost = true;
    tick(10);
    CHECK_STR(fake_sent(), "sync");
    CHECK(fake_hurry);
    fake_ha(LIVING);
    tick(10);
    CHECK(fake_hurry);                       /* still coming, as far as the knob knows */
    tick(LIST_QUIET_MS);
    CHECK(!fake_hurry);

    /* a "set" just went out: the next "sync" doesn't wait for its pause */
    fake_ha("S 0 20\nX 0 on");
    tick(10);
    fake_clear_sent();
    app_send("set 0 30", 3);                 /* three lights: 300 ms before the next message */
    CHECK_STR(fake_sent(), "set 0 30");
    fake_lost = true;
    tick(10);
    CHECK_STR(fake_sent(), "sync");

    /* nobody answers: the fast interval ends after SYNC_HURRY_MS */
    CHECK(fake_hurry);
    tick(SYNC_HURRY_MS - 100);
    CHECK(fake_hurry);
    tick(200);
    CHECK(!fake_hurry);

    /* a "Z" with no list loading changes nothing */
    fake_cover_dots_changes = 0;
    fake_ha("Z");
    tick(10);
    CHECK(fake_cover_dots_changes == 0);
}

/* a list comes a few lines at a time: home's covers (its dots) change once, when it's complete */
static void test_list_settles(void)
{
    fake_reset();
    app_init();
    tick(10);
    fake_connected = true;
    tick(10);
    tick(200);
    int demo = fake_cover.dots;
    fake_cover_dots_changes = 0;
    /* LIVING, a write at a time, 60 ms apart */
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", LIVING);
    char *line = strtok(buf, "\n");
    int n = 0;
    while (line) {
        fake_ha(line);
        if (++n % 3 == 0) {                  /* three lines a write */
            tick(60);
            CHECK(fake_cover.dots == demo);  /* held while it comes */
        }
        line = strtok(NULL, "\n");
    }
    fake_ha("E grid 500");                   /* energy last: one more cover */
    tick(60);
    CHECK(fake_cover.dots == demo);
    tick(LIST_QUIET_MS);
    CHECK(fake_cover_dots_changes == 1);     /* once, to the whole list */
    CHECK_STR(fake_cover.title, "Living \xC2\xB7 Lights");
    int full = fake_cover.dots;

    /* the same list again (a resync): nothing moves */
    fake_cover_dots_changes = 0;
    fake_ha(LIVING);
    fake_ha("E grid 500");
    tick(10);
    tick(LIST_QUIET_MS);
    CHECK(fake_cover.dots == full && fake_cover_dots_changes == 0);

    /* lines that never stop: shown after LIST_HOLD_MAX_MS all the same */
    fake_ha("L 1");
    for (uint32_t t = 0; t <= LIST_HOLD_MAX_MS; t += 100) { fake_ha("S 0 5"); tick(100); }
    CHECK(fake_cover.dots != full);
}

/* the list is kept: a cold boot shows the same home at once, before the link is up */
static void cold_boot(void)
{
    static char kept[PLAT_LIST_MAX];
    size_t n = fake_list_n;
    memcpy(kept, fake_list, n);
    fake_reset();                            /* the RAM is gone, the flash isn't */
    memcpy(fake_list, kept, n);
    fake_list[n] = 0;
    fake_list_n = n;
    app_init();
    tick(10);
}

static void test_list_kept(void)
{
    static char sync[4096];
    snprintf(sync, sizeof sync, "%sE grid 500\nK battery 64\n", LIVING);   /* a sync ends with them */
    connect(sync);
    tick(LIST_QUIET_MS + 10);
    CHECK(fake_list_saves == 1 && fake_list_n > 0);
    ui_cover_t live = fake_cover;
    CHECK(strstr(fake_list, "D 2 0 100 1 % Living Corner") && strstr(fake_list, "R 4 cover Living"));
    CHECK(strstr(fake_list, "P 4 100 0 - - - -") && strstr(fake_list, "N 1 Closed"));
    CHECK(!strstr(fake_list, "\nS ") && !strstr(fake_list, "\nX "));   /* no states */

    /* a resync with the same list, other values: not written again */
    fake_ha(LIVING);
    fake_ha("E grid -300\nK battery 70");
    tick(10);
    tick(LIST_QUIET_MS + 10);
    CHECK(fake_list_saves == 1);

    /* a cold boot: the same home, the link still down, the states unknown */
    cold_boot();
    CHECK(!fake_connected);
    CHECK(targets_from_ha() && targets_count() == 9);
    CHECK(fake_cover.dots == live.dots);
    CHECK_STR(fake_cover.title, live.title);
    CHECK(targets_get(0)->actual == -1 && targets_get(4)->preset[1] == 0);
    CHECK(targets_has_energy() && targets_has_car());
    /* the link comes up: a sync, and the same list doesn't change home or the flash */
    fake_connected = true;
    tick(10);
    tick(200);
    const char *m;
    bool synced = false;
    while ((m = fake_sent())) synced |= !strcmp(m, "sync");
    CHECK(synced);
    fake_cover_dots_changes = 0;
    fake_ha(LIVING);
    fake_ha("E grid 500\nK battery 64");
    tick(10);
    tick(LIST_QUIET_MS + 10);
    CHECK(fake_cover_dots_changes == 0 && fake_list_saves == 0);
    CHECK(targets_get(0)->actual == 50);

    /* a room added: kept again */
    fake_ha("V 2\nL 2\nD 0 0 100 1 % Hall Lamp\nR 0 light Hall\nD 1 0 100 1 % Den Lamp\nR 1 light Den");
    tick(10);
    tick(LIST_QUIET_MS + 10);
    CHECK(fake_list_saves == 1 && strstr(fake_list, "Den Lamp") && !strstr(fake_list, "Living"));

    /* another firmware's list (another protocol), or none: the demo */
    char *v = strstr(fake_list, "V 2");
    CHECK(v != NULL);
    if (v) v[2] = '9';
    cold_boot();
    CHECK(!targets_from_ha());
    fake_reset();
    app_init();
    CHECK(!targets_from_ha());
}

/* Debug > Demo mode: the demo rooms; Home Assistant's lines ignored, no device commands out */
static void test_demo_mode(void)
{
    connect(LIVING);
    tick(LIST_QUIET_MS + 10);
    fake_clear_sent();
    app_set_demo(true);
    CHECK(app_demo());
    tick(10);
    CHECK(!targets_from_ha() && app_demo());
    CHECK_STR(fake_cover.title, "Living room \xC2\xB7 Lights");
    fake_ha(LIVING);                         /* ignored */
    tick(LIST_QUIET_MS + 10);
    CHECK(!targets_from_ha());
    app_on_menu_pick(0);                     /* a demo light */
    tick(10);
    app_knob(1, 300);
    tick(KNOB_SETTLE_MS + 50);
    tick(1000);
    CHECK(no_set_sent());
    CHECK(fake_list_saves == 1);             /* the real list stays kept */

    /* the demo mode at a cold boot */
    app_set_demo(true);
    cold_boot();
    CHECK(!targets_from_ha());

    /* off: the kept list at once, and a sync */
    fake_connected = true;
    tick(10);
    fake_clear_sent();
    app_set_demo(false);
    tick(10);
    CHECK(targets_from_ha() && targets_count() == 9);
    tick(200);
    const char *m;
    bool synced = false;
    while ((m = fake_sent())) synced |= !strcmp(m, "sync");
    CHECK(synced);
}

static void test_lights_pacing(void)
{
    connect(LIVING);
    fake_clear_sent();
    app_on_menu_pick(APP_MENU_LIGHTS);
    tick(10);
    CHECK(fake_view == UI_VIEW_COVERS);
    /* scenes first: one detent right is the first scene, sent once the knob rests */
    app_knob(1, 200);
    tick(10);
    CHECK(fake_sent() == NULL);
    tick(KNOB_SETTLE_MS);
    CHECK_STR(fake_sent(), "set 3 1");
    tick(200);                               /* the gap after any message */

    /* Off, the scene, Off again before resting: only where it rests goes out */
    app_knob(-1, 200);
    tick(100);
    app_knob(1, 200);
    tick(100);
    app_knob(-1, 200);
    tick(100);
    CHECK(fake_sent() == NULL);
    tick(KNOB_SETTLE_MS);
    CHECK_STR(fake_sent(), "set 0,1,2 0");
    tick(2 * KNOB_SETTLE_MS);
    CHECK(fake_sent() == NULL);              /* not the scene as well */

    /* brightness: nothing while turning, the last level once the knob rests */
    connect(LIVING);
    fake_clear_sent();
    app_on_menu_pick(APP_MENU_LIGHTS);
    tick(10);
    app_on_tap();                            /* a press anywhere: brightness */
    tick(10);
    for (int i = 0; i < 3; i++) {
        app_knob(1, 200);
        tick(150);
        CHECK(fake_sent() == NULL);
    }
    tick(KNOB_SETTLE_MS - 150 - 50);
    CHECK(fake_sent() == NULL);              /* rested, but not long enough yet */
    tick(100);
    CHECK_STR(fake_sent(), "set 0,1,2 36");  /* 33 + 3: the last level only, not 34 and 35 */

    /* a long turn: nothing at all until the knob rests, then one message */
    tick(500);
    int sent = 0;
    for (int i = 0; i < 25; i++) {           /* 2.5 s of turning, a detent every 100 ms */
        app_knob(1, 200);
        tick(100);
        if (fake_sent()) sent++;
    }
    CHECK(sent == 0);
    tick(KNOB_SETTLE_MS);
    CHECK_STR(fake_sent(), "set 0,1,2 61");
    CHECK(fake_sent() == NULL);
}

/* fans, speakers, heating: the dial too sends once the knob rests, not per detent */
static void test_dial_settles(void)
{
    connect(LIVING);
    app_on_menu_pick(8);                     /* the fan's dial */
    tick(10);
    fake_clear_sent();
    for (int i = 0; i < 10; i++) {
        app_knob(1, 200);
        tick(100);
    }
    CHECK(fake_sent() == NULL);
    tick(KNOB_SETTLE_MS);
    CHECK_STR(fake_sent(), "set 8 10");
    CHECK(fake_sent() == NULL);
}

static void test_curtains_settle(void)
{
    connect(LIVING);
    fake_clear_sent();
    app_on_menu_pick(APP_MENU_COVERS);
    tick(10);
    CHECK(fake_view == UI_VIEW_COVERS);
    app_knob(-1, 200);                       /* left: the more open preset, Open */
    tick(200);
    CHECK(fake_sent() == NULL);              /* the knob hasn't rested yet */
    tick(250);
    CHECK_STR(fake_sent(), "set 4,5 100");

    /* a press anywhere: the first ring alone, its own value, also after the knob rests */
    app_on_tap();
    tick(10);
    CHECK(fake_view == UI_VIEW_COVERS);
    app_knob(-1, 200);                       /* left opens */
    tick(100);
    CHECK(fake_sent() == NULL);
    tick(400);
    const char *m = fake_sent();
    CHECK(m && strncmp(m, "set 4 ", 6) == 0);

    /* the next press: the second ring alone; the one after: both again */
    app_on_tap();
    tick(10);
    app_knob(-1, 200);
    tick(500);
    m = fake_sent();
    CHECK(m && strncmp(m, "set 5 ", 6) == 0);
    app_on_tap();
    tick(10);
    app_knob(1, 200);
    tick(500);
    m = fake_sent();
    CHECK(m && strncmp(m, "set 4,5 ", 8) == 0);

    /* a long press: home */
    app_on_back();
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME);
}

static void test_dial_press(void)
{
    connect(LIVING);
    app_on_menu_pick(6);                     /* the speaker's dial */
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL);
    app_on_tap();                            /* a short press: no ring here, it stays */
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL);
    app_on_back();                           /* a long press: home */
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME);

    /* after sleep: the screen it showed, or (the setting) home */
    app_on_menu_pick(6);
    tick(10);
    app_sleep();
    app_wake();
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL);
    app_set_wake_home(true);
    app_sleep();
    app_wake();
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME);
    app_set_wake_home(false);
}

static void test_no_ui_without_lock(void)
{
    connect(LIVING);
    app_on_menu_pick(6);                     /* the speaker's dial */
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL);
    fake_unlocked = 0;
    fake_lock_ok = false;                    /* LVGL busy: the lock times out */
    fake_ha("S 6 30\nX 6 playing\n");
    tick(10);
    fake_lock_ok = true;
    tick(10);
    CHECK(fake_unlocked == 0);
}

static void test_goals_expire(void)
{
    connect(LIVING);
    app_on_menu_pick(APP_MENU_LIGHTS);
    tick(10);
    app_on_ring(0);                          /* brightness, not the scenes */
    tick(10);
    app_knob(1, 200);
    tick(KNOB_SETTLE_MS);
    CHECK(fake_sent() != NULL);
    CHECK(group_busy(false));                /* sent, waiting for the lights */
    tick(2 * ADOPT_AFTER_MS + 100);          /* no state comes: an on/off light, say */
    CHECK(!group_busy(false));
}

static void test_preset_kept(void)
{
    /* preset A moves only the left cover, so where the right one is decides the order */
    connect("V 2\nL 2\nN 0 A\nN 1 B\n"
            "D 0 0 100 1 % Hall Left\nR 0 cover Hall\nS 0 0\nX 0 closed\nP 0 60 40\n"
            "D 1 0 100 1 % Hall Right\nR 1 cover Hall\nS 1 0\nX 1 closed\nP 1 - 40\n");
    fake_clear_sent();
    app_on_menu_pick(APP_MENU_COVERS);
    tick(10);
    app_knob(-1, 200);                       /* more open from closed: A (30) before B (40) */
    tick(500);
    CHECK_STR(fake_sent(), "set 0 60");
    fake_ha("S 1 100\nX 1 open\n");          /* the right one opened by hand: A is now 80 */
    tick(10);
    app_knob(1, 200);                        /* from A, more closed: B */
    tick(500);
    CHECK_STR(fake_sent(), "set 0,1 40");
}

static void test_last_set_repeated(void)
{
    connect(LIVING);
    app_on_menu_pick(6);                     /* the speaker's dial */
    tick(10);
    fake_clear_sent();
    app_knob(1, 200);
    tick(KNOB_SETTLE_MS + 50);
    CHECK_STR(fake_sent(), "set 6 21");
    app_knob(1, 200);
    tick(KNOB_SETTLE_MS + 50);
    CHECK_STR(fake_sent(), "set 6 22");
    tick(REPEAT_AFTER_MS);                   /* resting: the last one once more */
    CHECK_STR(fake_sent(), "set 6 22");
    tick(REPEAT_AFTER_MS);
    CHECK(fake_sent() == NULL);

    app_knob(1, 200);                        /* a single set is not repeated */
    tick(KNOB_SETTLE_MS + 50);
    CHECK_STR(fake_sent(), "set 6 23");
    tick(2 * REPEAT_AFTER_MS);
    CHECK(fake_sent() == NULL);
}

static void test_repeat_per_device(void)
{
    connect(LIVING);
    app_on_menu_pick(6);                     /* speaker: two quick sets */
    tick(10);
    fake_clear_sent();
    app_knob(1, 200);
    tick(KNOB_SETTLE_MS + 50);
    app_knob(1, 200);
    tick(KNOB_SETTLE_MS + 50);
    CHECK_STR(fake_sent(), "set 6 21");
    CHECK_STR(fake_sent(), "set 6 22");
    app_on_menu_pick(8);                     /* then at once another device: the fan */
    tick(10);
    app_knob(1, 200);
    tick(KNOB_SETTLE_MS + 50);
    CHECK_STR(fake_sent(), "set 8 1");
    tick(REPEAT_AFTER_MS);
    CHECK_STR(fake_sent(), "set 6 22");      /* the speaker's pair is what needs it */
    tick(REPEAT_AFTER_MS);
    CHECK(fake_sent() == NULL);

    /* no repeat once a sync went out: the slots may mean other devices */
    app_on_menu_pick(6);
    tick(10);
    app_knob(1, 200);
    tick(KNOB_SETTLE_MS + 50);
    app_knob(1, 200);
    tick(KNOB_SETTLE_MS + 50);
    fake_clear_sent();
    fake_lost = true;
    tick(SEND_EVERY_MS);
    CHECK_STR(fake_sent(), "sync");
    tick(2 * REPEAT_AFTER_MS);
    CHECK(fake_sent() == NULL);
}

static void test_repeat_overlap(void)
{
    connect(LIVING);
    app_on_menu_pick(APP_MENU_COVERS);
    tick(10);
    fake_clear_sent();
    app_knob(-1, 200);                       /* both covers open, and back closed */
    tick(400);
    app_knob(1, 200);
    tick(400);
    CHECK_STR(fake_sent(), "set 4,5 100");
    CHECK_STR(fake_sent(), "set 4,5 0");
    app_on_ring(0);                          /* then at once the left one alone */
    tick(10);
    app_knob(-1, 200);
    tick(10);
    app_knob(-1, 200);
    tick(400);
    CHECK_STR(fake_sent(), "set 4 2");
    /* each cover gets its own last value once more: the pair's must not undo the left one */
    tick(400);
    CHECK_STR(fake_sent(), "set 5 0");
    tick(400);
    CHECK_STR(fake_sent(), "set 4 2");
    tick(4 * REPEAT_AFTER_MS);
    CHECK(fake_sent() == NULL);
}

static void test_repeat_waits_for_turn(void)
{
    connect(LIVING);
    app_on_menu_pick(APP_MENU_COVERS);
    tick(10);
    app_on_ring(0);                          /* the left cover alone */
    tick(10);
    fake_clear_sent();
    app_knob(-1, 200);
    tick(500);
    app_knob(-1, 200);
    tick(500);
    CHECK_STR(fake_sent(), "set 4 1");
    CHECK_STR(fake_sent(), "set 4 2");
    /* turning on and on: the newer value waits to settle; the old one must not go out */
    for (int i = 0; i < 6; i++) { app_knob(-1, 200); tick(200); }
    CHECK(fake_sent() == NULL);
    tick(500);
    CHECK_STR(fake_sent(), "set 4 8");
}

static void test_version_across_own_sync(void)
{
    connect(LIVING);
    fake_status[0] = 0;
    fake_ha("V 2\n");                         /* Home Assistant starts a sync by itself */
    tick(10);
    fake_lost = true;                        /* and the knob asks for one meanwhile */
    tick(10);
    fake_ha("L 1\nD 0 0 100 1 % Lamp\nR 0 light\n");
    tick(10);
    CHECK(fake_status[0] == 0);
}

static void back(void) { app_on_back(); }

static void test_menu_closed_on_new_list(void)
{
    connect(LIVING);
    fake_finger = true;
    app_on_menu();
    tick(10);
    CHECK(fake_view == UI_VIEW_MENU);
    fake_ha(LIVING);                         /* a new list while it is up */
    tick(10);
    CHECK(fake_view != UI_VIEW_MENU);

    /* a long press made while the new list comes in still means back: it is kept */
    app_on_menu_pick(6);
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL);
    fake_on_recv = back;
    fake_ha(LIVING);
    tick(10);
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME);
}

static void test_resync_on_wake(void)
{
    connect(LIVING);
    fake_clear_sent();
    fake_now += 31u * 60u * 1000u;            /* half an hour later the screen wakes */
    app_wake();
    tick(10);
    CHECK_STR(fake_sent(), "sync");
}

/* waking comes back to the screen it showed, with the menu closed */
static void test_wake_keeps_screen(void)
{
    connect(LIVING);
    app_on_menu_pick(6);                     /* the speaker's dial */
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL);
    app_wake();
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL);
    fake_finger = true;                      /* asleep with the menu open over the curtains */
    app_on_menu_pick(APP_MENU_COVERS);
    tick(10);
    app_on_menu();
    tick(10);
    CHECK(fake_view == UI_VIEW_MENU);
    app_wake();
    tick(10);
    CHECK(fake_view == UI_VIEW_COVERS);
    fake_finger = false;
}

/* ---------------------------------------------------------------- haptics ---- */
static int felt(void) { int h = fake_haptic; fake_haptic = -1; return h; }

static void test_haptics(void)
{
    fake_haptic = -1;
    connect(LIVING);
    CHECK(felt() == -1);                     /* starting, and the list coming: nothing felt */
    connect(LIVING);
    CHECK(felt() == -1);
    /* through the rooms: a light browsing tick */
    app_knob(1, 200);
    tick(10);
    CHECK(felt() == PLAT_NAV);
    app_knob(-1, 200);
    tick(10);

    /* the long press is felt at once, before the app task builds the menu */
    fake_finger = true;
    app_on_menu();
    CHECK(felt() == PLAT_MENU);
    tick(10);
    CHECK(felt() == -1);                     /* not twice */
    app_on_menu_hover(0);
    CHECK(felt() == PLAT_NAV);
    fake_finger = false;

    /* a long press where no menu opens: nothing felt */
    fake_view = UI_VIEW_MENU;
    app_on_menu();
    CHECK(felt() == -1);
    tick(10);

    /* the speaker (20 %): ticks get lighter with speed, 50 % is a landmark */
    fake_view = UI_VIEW_HOME;
    app_on_menu_pick(6);
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL);
    app_knob(1, 200);                        /* 21 */
    CHECK(felt() == PLAT_TICK);
    app_knob(1, 45);                         /* 22 */
    CHECK(felt() == PLAT_TICK_MED);
    app_knob(1, 20);                         /* faster: more than one step (app_accel) */
    CHECK(felt() == PLAT_TICK_FAST);
    CHECK(app_cmd > 23);
    while (app_cmd < 49) app_knob(1, 200);   /* 49, slowly */
    felt();
    app_knob(1, 200);                        /* 50 */
    CHECK(felt() == PLAT_MARK);
    app_knob(1, 200);                        /* 51 */
    CHECK(felt() == PLAT_TICK);
    app_knob(-1, 10);                        /* 50: a reversal is one exact step, onto 50 */
    CHECK(felt() == PLAT_MARK);
    app_knob(-1, 200);                       /* 49: leaving isn't crossing */
    CHECK(felt() == PLAT_TICK);

    /* the end: the end-stop once, then a soft bump for every turn further */
    for (int i = 0; i < 60; i++) app_knob(-1, 200);
    felt();
    app_knob(-1, 200);
    CHECK(felt() == PLAT_LIMIT_AGAIN);
    app_knob(1, 200);
    app_knob(-1, 200);
    CHECK(felt() == PLAT_TICK);
    app_knob(-1, 200);
    CHECK(felt() == PLAT_LIMIT);
    app_knob(-1, 200);
    CHECK(felt() == PLAT_LIMIT_AGAIN);
    app_flush_send();

    /* curtains: choosing a preset is an action */
    app_on_menu_pick(APP_MENU_COVERS);
    tick(10);
    CHECK(fake_view == UI_VIEW_COVERS);
    felt();
    app_knob(-1, 200);
    CHECK(felt() == PLAT_ACTION);

    /* a thermostat with half degrees: every whole degree is a landmark */
    connect("V 2\nL 1\nD 0 15 30 0.5 \xC2\xB0" "C Thermostat\nR 0 climate Hall\nS 0 17\nX 0 idle\n");
    app_on_menu_pick(0);
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL);
    app_knob(1, 200);                        /* 17.0 -> 17.5 */
    CHECK(felt() == PLAT_TICK);
    app_knob(1, 200);                        /* 18.0 */
    CHECK(felt() == PLAT_MARK);
    app_knob(-1, 200);                       /* 17.5 */
    CHECK(felt() == PLAT_TICK);
    app_knob(-1, 200);                       /* 17.0 */
    CHECK(felt() == PLAT_MARK);
    for (int i = 0; i < 25; i++) app_knob(1, 200);   /* 29.5 */
    felt();
    app_knob(1, 200);                        /* 30.0, the top: the end-stop's, not a landmark */
    CHECK(felt() == PLAT_TICK);

    /* home: the covers, round and round, no end-stop */
    fake_view = UI_VIEW_HOME;
    app_knob(1, 200);
    CHECK(felt() == PLAT_NAV);
}

/* -------------------------------------------------------------------- car ---- */
static const char *const CAR =
    "V 2\nL 1\nD 0 0 100 1 % Hall Lamp\nR 0 light Hall\nS 0 0\nX 0 off\n"
    "K battery 64\nK limit 80\nK range 312.4\nK power 11\nK charging 1\nK plugged 1\nK wish 0\nT charging\n"
    "J 0 3 2 Abtstraat\nJ 1 0 2 Jan v. Abbenbroek\n";

static void test_car_lines(void)
{
    int v;
    apply("L 1");
    CHECK(!targets_has_car());
    apply("K battery 64");
    CHECK(targets_has_car() && targets_car(CAR_BATTERY, &v) && v == 640);
    apply("K battery -");                    /* unknown */
    CHECK(!targets_car(CAR_BATTERY, &v));
    apply("T asleep");
    CHECK_STR(targets_car_state(), "asleep");
    apply("J 0 3 2 Abtstraat");               /* the feed can say more than there are */
    const charger_t *c = targets_charger(0);
    CHECK(c && c->free == 2 && c->total == 2);
    CHECK_STR(c->name, "Abtstraat");
    apply("J 1 - 2 Other");
    CHECK(targets_charger(1)->free == -1);
    CHECK(targets_charger(2) == NULL);
    apply("L 1");                            /* a new list: the car comes again with it */
    CHECK(!targets_has_car() && !targets_charger(0));
}

static void test_car_screens(void)
{
    connect(CAR);
    fake_finger = true;
    app_on_menu();
    tick(10);
    /* Lamp, Car, Radar */
    CHECK(fake_menu_count == 3);
    CHECK(fake_menu[1].id == APP_MENU_CAR && fake_menu[1].icon == UI_ICON_CAR);
    CHECK_STR(fake_menu[1].value, "64");
    CHECK_STR(fake_menu[1].state, "charging");
    fake_finger = false;
    fake_clear_sent();
    app_on_menu_pick(APP_MENU_CAR);
    tick(10);
    CHECK(fake_view == UI_VIEW_CAR && fake_car_page == UI_CAR_CAR);
    CHECK_STR(fake_sent(), "car");           /* fresh values for the screen */
    CHECK(fake_car.battery == 64 && fake_car.limit == 80 && fake_car.range == 312);
    CHECK_STR(fake_car.line, "Charging \xC2\xB7 11 kW");
    CHECK(fake_car.chargers == 2 && fake_car.charger[0].free == 2 && fake_car.charger[1].free == 0);
    CHECK_STR(fake_car.name, "Abtstraat");

    /* turning: the chargers, and round again */
    app_knob(1, 200);
    tick(10);
    CHECK(fake_car_page == UI_CAR_CHARGERS && felt() == PLAT_NAV);
    app_knob(1, 200);
    tick(10);
    CHECK(fake_car_page == UI_CAR_CAR);
    app_knob(1, 200);
    tick(10);

    /* the bell: shown at once, sent, and Home Assistant's answer is followed */
    fake_clear_sent();
    app_on_wish();
    tick(10);
    CHECK(fake_car.has_wish && fake_car.wish);
    tick(200);                               /* paced behind the "car" before it */
    CHECK_STR(fake_sent(), "wish 1");
    fake_ha("K wish 0\n");                   /* an automation turned it off again */
    tick(10);
    CHECK(!fake_car.wish);

    /* while the page is up the knob asks every 10 s; elsewhere it doesn't */
    fake_clear_sent();
    tick(10000);
    tick(200);
    CHECK_STR(fake_sent(), "car");
    app_on_back();                            /* back on the Car cover: it keeps asking */
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME);
    CHECK_STR(fake_cover.title, "Car \xC2\xB7 Charging");   /* as the car page: the state on top */
    CHECK_STR(fake_cover.value, "312");      /* the range leads */
    CHECK_STR(fake_cover.unit, "km");
    CHECK(fake_cover.car);                   /* the page's charge line and chips, from the car: */
    CHECK(fake_car.charging && fake_car.battery == 64 && fake_car.limit == 80);
    CHECK_STR(fake_car.power, "11 kW");
    CHECK(fake_cover.on == 640 && fake_cover.dim == 800);
    CHECK(fake_cover.pulse && fake_cover.mark == 800);   /* charging: the stretch pulses, the limit white */
    fake_clear_sent();
    tick(10000);
    tick(200);
    CHECK_STR(fake_sent(), "car");
    app_knob(1, 200);                        /* the Radar cover: no more */
    tick(10);
    CHECK(fake_cover.look == UI_COVER_RADAR);
    fake_clear_sent();
    tick(10000);
    tick(10000);
    CHECK(fake_sent() == NULL);

    /* chargers only, no car: one page, and the menu item says so */
    connect("V 2\nL 1\nD 0 0 100 1 % Hall Lamp\nR 0 light Hall\nS 0 0\nX 0 off\nJ 0 1 2 Abtstraat\n");
    fake_finger = true;
    app_on_menu();
    tick(10);
    CHECK_STR(fake_menu[1].label, "Chargers");
    CHECK_STR(fake_menu[1].value, "1");
    fake_finger = false;
    app_on_menu_pick(APP_MENU_CAR);
    tick(10);
    CHECK(fake_car_page == UI_CAR_CHARGERS && !fake_car.has_wish);
    app_on_wish();                           /* no wish configured: the tap does nothing */
    tick(10);
    CHECK(!fake_car.has_wish);
}

/* climate, security and tyres: their own pages, each only once its values are known */
static void test_car_more(void)
{
    int v;
    apply("L 1");
    apply("K inside -3.2");
    CHECK(targets_has_car() && targets_car(CAR_INSIDE, &v) && v == -32);
    apply("K tyre_rr 2.9");
    CHECK(targets_car(CAR_TYRE_RR, &v) && v == 29);

    connect("V 2\nL 1\nD 0 0 100 1 % Hall Lamp\nR 0 light Hall\nS 0 0\nX 0 off\n"
            "K battery 64\nK inside 21.5\nK outside 7.8\nK climate 1\n"
            "K locked 0\nK doors 1\nK trunk 1\nK windows 0\nK frunk 0\nK sentry 1\n"
            "K tyre_fl 2.9\nK tyre_fr 2.9\nK tyre_rl 2.5\nK tyre_rr 2.2\n");
    app_on_menu_pick(APP_MENU_CAR);
    tick(10);
    CHECK(fake_car_page == UI_CAR_CAR);
    CHECK(fake_car.has_inside && fake_car.inside == 215 && fake_car.outside == 78 && fake_car.climate);
    CHECK(fake_car.has_locked && !fake_car.locked && fake_car.sentry);
    CHECK(fake_car.open == (UI_OPEN_DOORS | UI_OPEN_TRUNK));
    CHECK(fake_car.tyre[0] == 29 && fake_car.tyre[3] == 22);
    /* 2.5 is 0.4 below the fullest; 2.2 is under 2.4 as well */
    CHECK(!fake_car.tyre_low[0] && !fake_car.tyre_low[1] && fake_car.tyre_low[2] && fake_car.tyre_low[3]);
    /* no door of its own: each shows the doors' one; frunk and trunk their own */
    CHECK(fake_car.door[0] == 1 && fake_car.door[3] == 1 && fake_car.door[4] == 0 && fake_car.door[5] == 1);
    fake_ha("K door_fl 0\nK door_fr 0\nK door_rl 1\nK door_rr 0\n");   /* each door: those win */
    tick(10);
    CHECK(fake_car.door[0] == 0 && fake_car.door[2] == 1 && fake_car.door[3] == 0);
    CHECK(!fake_car.charging && !strcmp(fake_car.state, ""));
    static const int order[] = { UI_CAR_CLIMATE, UI_CAR_SECURITY, UI_CAR_TYRES, UI_CAR_CAR };
    for (int i = 0; i < 4; i++) {
        app_knob(1, 200);
        tick(10);
        CHECK(fake_car_page == order[i]);
    }

    /* only the tyres known: the car page and the tyres, nothing between */
    connect("V 2\nL 1\nD 0 0 100 1 % Hall Lamp\nR 0 light Hall\nS 0 0\nX 0 off\n"
            "K battery 64\nK tyre_fl 2.9\n");
    app_on_menu_pick(APP_MENU_CAR);
    tick(10);
    CHECK(fake_car.tyre[0] == 29 && fake_car.tyre[1] == -1 && !fake_car.tyre_low[0]);
    app_knob(1, 200);
    tick(10);
    CHECK(fake_car_page == UI_CAR_TYRES);
    app_knob(1, 200);
    tick(10);
    CHECK(fake_car_page == UI_CAR_CAR);
    app_on_back();
    tick(10);

    /* the home cover, parked: the state, the range, and the car for its line and chips */
    connect("V 2\nL 1\nD 0 0 100 1 % Hall Lamp\nR 0 light Hall\nS 0 0\nX 0 off\n"
            "K battery 78\nK limit 80\nK range 312\nK charging 0\nK inside 18.4\nK locked 1\nK trunk 1\n"
            "K tyre_fl 2.9\nK tyre_fr 2.9\nK tyre_rl 2.9\nK tyre_rr 2.9\nT online\n");
    app_on_menu_pick(APP_MENU_CAR);
    tick(10);
    CHECK_STR(fake_car.state, "Parked");
    app_on_back();
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME);
    CHECK_STR(fake_cover.value, "312");
    CHECK_STR(fake_cover.title, "Car \xC2\xB7 Parked");
    CHECK(fake_cover.car && !fake_cover.flag[0]);   /* what needs a look: a chip, not a flag */
    CHECK(fake_car.locked && fake_car.has_inside && (fake_car.open & UI_OPEN_TRUNK));
    CHECK(!fake_cover.pulse && fake_cover.mark == -1);

    /* the car changes while its cover is up: the cover's car is updated with it */
    fake_ha("K locked 0\nK door_fl 1\nK door_rr 1\nK tyre_rl 2.0\n");
    tick(10);
    CHECK(!fake_car.locked && fake_car.door[0] == 1 && fake_car.tyre_low[2]);
}

/* ---------------------------------------------------------------- covers ---- */
static void turn(int d)
{
    app_knob(d, 200);
    tick(10);
}

static void test_covers(void)
{
    connect(LIVING);
    /* Living: Lights, Curtains, the speaker, then Radar and Settings */
    CHECK(fake_view == UI_VIEW_HOME);
    CHECK(fake_cover.look == UI_COVER_RING && fake_cover.dots == 5 && fake_cover.dot == 0);
    CHECK_STR(fake_cover.title, "Living \xC2\xB7 Lights");
    CHECK_STR(fake_cover.value, "33");
    CHECK_STR(fake_cover.unit, "%");
    CHECK_STR(fake_cover.line, "2 of 3 on");
    CHECK(fake_cover.on == 330 && fake_cover.line_color == UI_LINE_ACCENT);
    felt();
    turn(1);
    CHECK(felt() == PLAT_NAV && fake_cover.dot == 1);
    CHECK_STR(fake_cover.title, "Living \xC2\xB7 Curtains");
    CHECK_STR(fake_cover.value, "Closed");
    CHECK_STR(fake_cover.line, "all closed");
    CHECK(fake_cover.on == 0);
    turn(1);
    CHECK_STR(fake_cover.title, "Living \xC2\xB7 Speaker");
    CHECK_STR(fake_cover.value, "20");
    CHECK_STR(fake_cover.line, "paused");
    CHECK(fake_cover.on == 200);
    targets_show_rooms(false);               /* the setting: no room names */
    turn(-1);
    turn(1);
    CHECK_STR(fake_cover.title, "Speaker");
    targets_show_rooms(true);
    turn(1);
    CHECK(fake_cover.look == UI_COVER_RADAR);
    CHECK_STR(fake_cover.title, "Radar");
    turn(1);
    CHECK(fake_cover.look == UI_COVER_KNOB && fake_cover.dot == 4);
    CHECK_STR(fake_cover.title, "Settings");
    CHECK_STR(fake_cover.line, "Firmware v1.2.3");
    turn(1);                                 /* round to the start */
    CHECK(fake_cover.dot == 0);

    /* a tap opens the cover's category; tapping back lands on its cover */
    int radar0 = fake_radar;
    turn(-1);
    app_on_tap();
    tick(10);
    CHECK(fake_settings == 1);
    turn(-1);
    app_on_tap();
    tick(10);
    CHECK(fake_radar == radar0 + 1);
    turn(-1);
    app_on_tap();
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL && app_sel == 6);
    felt();
    app_on_back();
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME && felt() == PLAT_SELECT);   /* a long press home is felt */
    CHECK_STR(fake_cover.title, "Living \xC2\xB7 Speaker");
    turn(-1);
    turn(-1);
    app_on_tap();
    tick(10);
    CHECK(fake_view == UI_VIEW_COVERS);
    app_on_back();                           /* a long press: back */
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME);
    CHECK_STR(fake_cover.title, "Living \xC2\xB7 Lights");

    /* the menu's Curtains: coming back lands on the Curtains cover */
    app_on_menu_pick(APP_MENU_COVERS);
    tick(10);
    CHECK(fake_view == UI_VIEW_COVERS);
    app_on_back();
    tick(10);
    CHECK(fake_view == UI_VIEW_HOME);
    CHECK_STR(fake_cover.title, "Living \xC2\xB7 Curtains");

    /* a swipe: the next room, on the same kind of cover if it has one, else its first */
    turn(-1);
    felt();
    app_on_swipe(1);
    tick(10);
    CHECK(felt() == PLAT_NAV && app_room == 1 && fake_cover.dots == 3);
    CHECK_STR(fake_cover.title, "Kitchen \xC2\xB7 Lamp");
    CHECK_STR(fake_cover.value, "Off");
    app_on_swipe(1);
    tick(10);
    CHECK_STR(fake_cover.title, "Bedroom \xC2\xB7 Fan");
    app_on_swipe(1);                         /* round to Living, on its device */
    tick(10);
    CHECK(app_room == 0);
    CHECK_STR(fake_cover.title, "Living \xC2\xB7 Speaker");
    app_on_swipe(-1);
    tick(10);
    CHECK(app_room == 2);
    app_on_menu_pick(8);                     /* not on home: a swipe changes nothing */
    tick(10);
    app_on_swipe(1);
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL && app_room == 2);

    /* back from the radar: its cover */
    app_on_back();
    tick(10);
    app_home_radar();
    CHECK(fake_cover.look == UI_COVER_RADAR);
    app_on_swipe(1);                         /* off a cover of no room: the room's first */
    tick(10);
    CHECK(app_room == 0);
    CHECK_STR(fake_cover.title, "Living \xC2\xB7 Lights");

    /* a thermostat: the room temperature, coral while heating, the target a white stripe */
    connect("V 2\nL 1\nD 0 15 30 0.5 \xC2\xB0" "C Hall Thermostat\nR 0 climate Hall\nS 0 21\nC 0 20.5\nX 0 heating\n");
    CHECK_STR(fake_cover.title, "Hall \xC2\xB7 Climate");
    CHECK_STR(fake_cover.value, "20.5");
    CHECK_STR(fake_cover.line, "heating to 21\xC2\xB0" "C");
    CHECK(fake_cover.limit && fake_cover.line_color == UI_LINE_LIMIT);
    CHECK(fake_cover.mark == 400 && fake_cover.on == 366);
    app_on_tap();
    tick(10);
    CHECK(fake_view == UI_VIEW_DIAL && app_sel == 0);
}

/* ---------------------------------------------------------- integration ---- */
/* the screen going off and on, the knob's battery, and Home Assistant's own requests */
static void test_integration(void)
{
    connect(LIVING);
    fake_clear_sent();
    app_sleep();
    tick(200);
    CHECK_STR(fake_sent(), "sleep");
    app_wake();
    tick(200);
    CHECK_STR(fake_sent(), "wake");
    tick(500);
    while (fake_sent()) {}                   /* the wake's own sync */
    fake_soc = 80; fake_ext = false; fake_charging = false;
    tick(200);
    CHECK_STR(fake_sent(), "bat 80 0 0");
    fake_soc = 80;
    tick(200);
    CHECK(fake_sent() == NULL);              /* unchanged: nothing */
    fake_soc = 79;
    tick(200);
    CHECK_STR(fake_sent(), "bat 79 0 0");
    app_sleep();
    tick(200);
    CHECK_STR(fake_sent(), "sleep");
    fake_soc = 77;                           /* asleep: only steps of five */
    tick(200);
    CHECK(fake_sent() == NULL);
    fake_charging = true; fake_ext = true;   /* but plugging in always */
    tick(200);
    CHECK_STR(fake_sent(), "bat 77 1 1");

    int woken = fake_screen_woken;
    fake_haptic = -1;
    fake_ha("M Washing machine done");
    tick(10);
    CHECK(fake_screen_woken == woken + 1);
    CHECK(fake_haptic == PLAT_ALERT);
    CHECK_STR(fake_status, "Washing machine done");
    fake_ha("F");
    tick(10);
    CHECK(fake_screen_woken == woken + 2);
    CHECK_STR(fake_status, "Here I am");
    int updates = fake_updates;
    fake_ha("U");
    tick(10);
    CHECK(fake_updates == updates + 1);
    fake_ha("Mx 1");                         /* not one of ours: left to the lines */
    tick(10);
    CHECK(fake_screen_woken == woken + 2);
    fake_soc = -1;

    /* asleep, the app task waits long unless something waits to be sent */
    fake_soc = -1;
    app_wake();                              /* it was asleep since the battery checks */
    tick(500);
    while (fake_sent()) {}
    CHECK(!app_sending());
    app_sleep();
    CHECK(app_sending());                    /* the "sleep" notice */
    tick(200);
    CHECK_STR(fake_sent(), "sleep");
    CHECK(!app_sending());
    fake_soc = 70;
    CHECK(app_sending());                    /* the battery moved */
    tick(200);
    CHECK_STR(fake_sent(), "bat 70 1 1");
    CHECK(!app_sending());
    fake_connected = false;
    fake_soc = 50;
    CHECK(!app_sending());                   /* nothing goes without a link */
    fake_connected = true;
    tick(10);
    while (fake_sent()) {}
    app_wake();
    tick(500);
    while (fake_sent()) {}
    fake_soc = -1;

    /* a turn that wakes the screen goes before the "wake" notice */
    app_on_menu_pick(6);                     /* the speaker's dial */
    tick(10);
    app_sleep();
    tick(200);
    while (fake_sent()) {}
    app_wake();
    app_knob(1, 200);
    tick(500);
    const char *first = fake_sent();
    CHECK(first && !strncmp(first, "set ", 4));
    tick(200);
    CHECK_STR(fake_sent(), "wake");
}

int main(void)
{
    struct { const char *name; void (*fn)(void); } tests[] = {
        { "lines", test_lines },
        { "targets", test_targets },
        { "sync and version", test_sync_and_version },
        { "requests and menu", test_requests_and_menu },
        { "big menu", test_big_menu },
        { "home for the radar", test_home },
        { "acceleration", test_accel },
        { "knob feel", test_feel },
        { "playground", test_playground },
        { "sync fast", test_sync_fast },
        { "list settles", test_list_settles },
        { "list kept", test_list_kept },
        { "demo mode", test_demo_mode },
        { "lights pacing", test_lights_pacing },
        { "dial settles", test_dial_settles },
        { "curtains settle", test_curtains_settle },
        { "dial press", test_dial_press },
        { "resync on wake", test_resync_on_wake },
        { "wake keeps the screen", test_wake_keeps_screen },
        { "no ui without the lock", test_no_ui_without_lock },
        { "goals expire", test_goals_expire },
        { "preset kept as covers move", test_preset_kept },
        { "last set repeated", test_last_set_repeated },
        { "version across own sync", test_version_across_own_sync },
        { "repeat per device", test_repeat_per_device },
        { "repeat waits for a turn", test_repeat_waits_for_turn },
        { "repeat per slot", test_repeat_overlap },
        { "menu closed on a new list", test_menu_closed_on_new_list },
        { "haptics", test_haptics },
        { "car lines", test_car_lines },
        { "car screens", test_car_screens },
        { "car climate, security, tyres", test_car_more },
        { "home covers", test_covers },
        { "integration", test_integration },
    };
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        int before = s_failed;
        tests[i].fn();
        printf("%s %s\n", s_failed == before ? "ok  " : "FAIL", tests[i].name);
    }
    printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
