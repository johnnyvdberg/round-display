/*
 * netcfg.h — Wi-Fi on demand, for setting the knob up from a phone. Off the rest of the time:
 * the knob talks to Home Assistant over Bluetooth (link.h).
 *
 * Setup (first boot, or "New Wi-Fi"): the knob opens its own access point "Knob-XXXX" with a
 * random password and shows it as a Wi-Fi QR code. The phone joins, its captive-portal check
 * opens the setup page (or scan the second QR, http://192.168.4.1/), you pick your network
 * and the knob joins it.
 *
 * Configure (a network is saved): the knob joins it and shows a QR code with
 * http://<ip>/?t=<token>. The token is new each time and the API refuses requests without
 * it, so only someone who can see the screen gets in.
 *
 * The page (web/config.html): Wi-Fi, knob name, haptics, screen timeout, and the Home
 * Assistant setup (proxy YAML with this knob's address, blueprint import).
 * Wi-Fi switches off again on Done, or after 10 minutes without a request.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    NET_OFF,
    NET_STARTING,
    NET_SETUP,          /* access point up, waiting for a phone */
    NET_SETUP_JOINED,   /* a phone joined the access point */
    NET_CONNECTING,     /* joining the home network */
    NET_READY,          /* on the home network, page at url */
    NET_FAILED,         /* could not join (wrong password, out of range) */
} net_state_t;

typedef struct {
    net_state_t state;
    char ssid[33];          /* home network */
    char ap_ssid[33];       /* the knob's own access point (setup) */
    char ap_pass[16];
    char url[72];           /* page address for the QR code */
    uint32_t gen;           /* changes whenever anything above changes */
} net_info_t;

esp_err_t netcfg_start(bool setup);   /* setup = force the access point */
void      netcfg_stop(void);
void      netcfg_get(net_info_t *out);
bool      netcfg_has_wifi(void);      /* a home network is saved */
bool      netcfg_saved(char ssid[33], char pass[65]);   /* it, for the radar's own Wi-Fi */

/* The network stack has been started at least once (lwIP exists): for the console. */
bool netcfg_started(void);

/* The setup page's requests sent to itself, with where the web server's stack is: for the
 * console's `wifi selftest`. NULL if all went well, else what failed. Wi-Fi must be on. */
const char *netcfg_selftest(void);
