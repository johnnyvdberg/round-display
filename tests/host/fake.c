#include "fake.h"
#include <stdio.h>
#include <string.h>
#include "app.h"
#include "link.h"
#include "lines.h"

uint32_t fake_now = 1000;
ui_view_t fake_view;
static ui_view_t s_under_menu;          /* what the menu covers */
bool fake_connected, fake_lost, fake_finger;
bool fake_lock_ok = true;
int fake_unlocked;
char fake_status[64];
int fake_menu_count = -1;
char fake_list[PLAT_LIST_MAX + 1];
size_t fake_list_n;
int fake_list_saves;
ui_menu_item_t fake_menu[UI_MENU_LIMIT];

static char s_in[512][LINK_LINE_MAX];
static int s_in_r, s_in_w;
static char s_out[64][LINK_LINE_MAX];
static int s_out_r, s_out_w;

void fake_reset(void)
{
    fake_now += 10000;                    /* time only goes forward, test after test */
    fake_view = UI_VIEW_HOME;
    s_under_menu = UI_VIEW_HOME;
    fake_connected = fake_lost = fake_finger = false;
    fake_status[0] = 0;
    fake_menu_count = -1;
    fake_haptic = -1;
    fake_play = false;
    fake_list_n = 0;                      /* a fresh knob; a test keeps it for a cold boot */
    fake_list_saves = 0;
    fake_play_shows = 0;
    s_in_r = s_in_w = s_out_r = s_out_w = 0;
}

static bool queue_in(const char *line, void *ctx)
{
    (void)ctx;
    if (s_in_w - s_in_r >= 512) return false;
    snprintf(s_in[s_in_w++ % 512], LINK_LINE_MAX, "%s", line);
    return true;
}

void fake_ha(const char *lines)
{
    char buf[8192];
    snprintf(buf, sizeof buf, "%s", lines);
    if (lines_split(buf, LINK_LINE_MAX, queue_in, NULL) < 0) fake_lost = true;
}

const char *fake_sent(void) { return s_out_r == s_out_w ? NULL : s_out[s_out_r++ % 64]; }
void fake_clear_sent(void) { s_out_r = s_out_w; }

/* ------------------------------------------------------------- platform ---- */
uint32_t plat_ms(void) { return fake_now; }
bool plat_list_save(const char *buf, size_t n) { memcpy(fake_list, buf, n); fake_list[n] = 0; fake_list_n = n; fake_list_saves++; return true; }
size_t plat_list_load(char *buf, size_t cap) { if (fake_list_n > cap) return 0; memcpy(buf, fake_list, fake_list_n); return fake_list_n; }
static int s_depth;                        /* the display lock, recursive like the device's */
bool plat_lock(void) { if (!fake_lock_ok) return false; s_depth++; return true; }
void plat_unlock(void) { s_depth--; }
#define LOCKED() do { if (s_depth <= 0) fake_unlocked++; } while (0)
int fake_haptic = -1;
void plat_haptic(plat_haptic_t h) { fake_haptic = (int)h; }
void plat_poke(void) {}
double fake_home_lat, fake_home_lon;
int fake_radar;
void plat_home(double lat, double lon) { fake_home_lat = lat; fake_home_lon = lon; }
void plat_radar(void) { fake_radar++; }
int fake_screen_woken, fake_updates, fake_soc = -1;
bool fake_ext, fake_charging;
void plat_wake_screen(void) { fake_screen_woken++; }
void plat_update(void) { fake_updates++; }
int plat_battery(bool *ext, bool *charging) { *ext = fake_ext; *charging = fake_charging; return fake_soc; }
const char *plat_version(void) { return "v1.2.3"; }
const char *plat_boot(void) { return "c0ffee01 power"; }

/* ----------------------------------------------------------------- link ---- */
bool link_connected(void) { return fake_connected; }
bool link_paired(void) { return true; }
bool link_send(const char *text)
{
    if (!fake_connected) return false;
    snprintf(s_out[s_out_w++ % 64], LINK_LINE_MAX, "%s", text);
    return true;
}
void (*fake_on_recv)(void);
bool link_recv(char *line, size_t n)
{
    if (s_in_r == s_in_w) return false;
    if (fake_on_recv) { void (*f)(void) = fake_on_recv; fake_on_recv = NULL; f(); }
    snprintf(line, n, "%s", s_in[s_in_r++ % 512]);
    return true;
}
bool link_lost(void) { bool l = fake_lost; fake_lost = false; return l; }
bool fake_hurry;
void link_hurry(bool on) { fake_hurry = on; }

/* ------------------------------------------------------------------- ui ---- */
ui_view_t ui_view(void) { LOCKED(); return fake_view; }
void ui_wake(void) { LOCKED(); if (fake_view == UI_VIEW_MENU) fake_view = s_under_menu; }
ui_knob_t ui_knob(int delta) { LOCKED(); (void)delta; return UI_KNOB_NONE; }
bool fake_play;
ui_play_mode_t fake_play_mode;
ui_play_t fake_play_shown;
int fake_play_shows;
bool ui_play_active(ui_play_mode_t *m) { LOCKED(); if (fake_play) *m = fake_play_mode; return fake_play; }
void ui_play_show(const ui_play_t *p) { LOCKED(); fake_play_shown = *p; fake_play_shows++; }
void ui_show_home(void) { LOCKED(); fake_view = UI_VIEW_HOME; }
ui_cover_t fake_cover;
int fake_settings;
int fake_cover_dots_changes;
void ui_set_cover(const ui_cover_t *c)
{
    LOCKED();
    if (c->dots != fake_cover.dots) fake_cover_dots_changes++;
    fake_cover = *c;
}
void ui_open_settings(void) { LOCKED(); fake_settings++; }
void ui_show_dial(void) { LOCKED(); fake_view = UI_VIEW_DIAL; }
void ui_set_target(const char *name, const char *unit, int steps) { LOCKED(); (void)name; (void)unit; (void)steps; }
void ui_set_value(int index, const char *text) { LOCKED(); (void)index; (void)text; }
void ui_set_actual(int index, const char *text) { LOCKED(); (void)index; (void)text; }
void ui_set_state(const char *text) { LOCKED(); (void)text; }
void ui_flash_limit(void) { LOCKED();}
void ui_show_covers(void) { LOCKED(); fake_view = UI_VIEW_COVERS; }
void ui_covers_set(const char *const *names, int rings, int sel) { LOCKED(); (void)names; (void)rings; (void)sel; }
void ui_covers_ring(int k, int actual, int goal) { LOCKED(); (void)k; (void)actual; (void)goal; }
void ui_covers_text(const char *name, const char *big, const char *value, const char *state)
{ LOCKED();
    (void)name; (void)big; (void)value; (void)state;
}
void ui_covers_presets(const char *const *names, int count, int current) { LOCKED(); (void)names; (void)count; (void)current; }
void ui_covers_fill(bool from_left) { LOCKED(); (void)from_left; }
void ui_show_energy(int page) { LOCKED(); (void)page; fake_view = UI_VIEW_ENERGY; }
void ui_set_energy(const ui_energy_t *e) { LOCKED(); (void)e; }
ui_car_t fake_car;
int fake_car_page = -1;
void ui_show_car(int page) { LOCKED(); fake_car_page = page; fake_view = UI_VIEW_CAR; }
void ui_set_car(const ui_car_t *c) { LOCKED(); fake_car = *c; }
void ui_format_power(int w, char *num, size_t n, const char **unit) { snprintf(num, n, "%d", w); *unit = "W"; }
void ui_set_link(ui_link_t state) { LOCKED(); (void)state; }
void ui_set_status(const char *text) { LOCKED(); snprintf(fake_status, sizeof fake_status, "%s", text); }
void ui_menu_cancel(void) { LOCKED(); fake_finger = false; if (fake_view == UI_VIEW_MENU) fake_view = s_under_menu; }
bool ui_menu_show(const ui_menu_item_t *items, int count)
{ LOCKED();
    if (!fake_finger) return false;
    if (count > UI_MENU_LIMIT - 1) count = UI_MENU_LIMIT - 1;
    memcpy(fake_menu, items, (size_t)count * sizeof *items);
    fake_menu_count = count;
    if (fake_view != UI_VIEW_MENU) s_under_menu = fake_view;
    fake_view = UI_VIEW_MENU;
    return true;
}
