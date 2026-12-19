/*
 * link.h — Bluetooth LE link to Home Assistant through an ESPHome Bluetooth proxy.
 *
 * The knob is a BLE peripheral with one service. The proxy (homeassistant/knob_proxy.yaml)
 * connects to it with ble_client and relays both ways:
 *
 *   command characteristic (notify)  knob -> HA   "sync", "energy", "car", "wish <0|1>",
 *                                                 "set <slot> <value>", "set <slot>,<slot>,... <value>"
 *   state characteristic (write)     HA -> knob   "L ...", "D ...", "S ..." (targets.h), one or
 *                                                 more lines per write, '\n' between them
 *
 * Few, full writes: each one costs a connection event (30-50 ms awake, up to a second
 * asleep), so Home Assistant packs lines up to LINK_WRITE_MAX bytes, sends only the lines a
 * state change altered, and sends the house's energy only when asked ("energy": on waking,
 * and every 10 s while an energy page is up; the car likewise, "car"). "set" with several slots puts devices at one
 * value with one message (one service call in Home Assistant): a room's lights, dimmed.
 *
 * Service   a988a8ea-ea25-4f5c-a89e-c591c9246a80
 * Command   a988a8ea-ea25-4f5c-a89e-c591c9246a81
 * State     a988a8ea-ea25-4f5c-a89e-c591c9246a82
 *
 * Only trusted proxies may connect (up to LINK_TRUST_MAX addresses, kept in NVS), so a
 * stranger cannot take the knob's one connection. Until the list is first set, the first
 * central that connects is added; the setup page adds and removes them (removing the last one
 * leaves the knob accepting none), link_forget() clears them all and accepts the next one.
 * Awake, the knob asks for a 30-50 ms connection interval (a turn reaches HA at once);
 * asleep, 0.5-1 s with slave latency 9 (it listens about every 5-10 s), which keeps the
 * radio's share of the battery small. While a sync comes in (from connecting, or from asking
 * for one, until the list is complete: link_hurry), 7.5-15 ms whatever the screen, so it
 * lands at once. On connecting it asks for the data length extension and the 2M PHY: a full
 * write in one short packet.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#define LINK_LINE_MAX 160     /* a "D" line with a 24-character non-ASCII name fits */
#define LINK_WRITE_MAX 240    /* Home Assistant packs lines up to this: fits the 256-byte MTU */
#define LINK_TRUST_MAX 4      /* proxies accepted (several proxies around the house) */

esp_err_t link_start(const char *name);
bool      link_connected(void);                /* a central is connected and subscribed */
bool      link_send(const char *text);         /* one notification; false if not connected */
bool      link_recv(char *line, size_t n);     /* next line from HA, non-blocking */
void      link_set_awake(bool awake);          /* connection and advertising intervals */
void      link_hurry(bool on);                 /* a sync is coming: the fastest interval meanwhile */
void      link_set_name(const char *name);     /* BLE device name (advertised) */
bool      link_lost(void);                     /* lines were dropped since the last call */
void      link_forget(void);                   /* trust no proxy: the next one is accepted */
bool      link_paired(void);                   /* a proxy is trusted, or the list was set */
bool      link_pinned(void);                   /* the list was set: no proxy is added by itself */
const char *link_trust_add(const char *addr);  /* "AA:BB:CC:DD:EE:FF"; NULL, or why not */
const char *link_trust_remove(const char *addr);   /* NULL, or why not */
int       link_trusted(char out[][18], int max);   /* the trusted addresses */
void      link_address(char out[18]);          /* "AA:BB:CC:DD:EE:FF", for the proxy YAML */
