/*
 * link.h — Bluetooth LE link to Home Assistant through an ESPHome Bluetooth proxy.
 *
 * The knob is a BLE peripheral with one service. The proxy (homeassistant/knob_proxy.yaml)
 * connects to it with ble_client and relays both ways:
 *
 *   command characteristic (notify)  knob -> HA   "sync", "set <slot> <value>"
 *   state characteristic (write)     HA -> knob   "L ...", "D ...", "S ..." (targets.h)
 *
 * Service   a988a8ea-ea25-4f5c-a89e-c591c9246a80
 * Command   a988a8ea-ea25-4f5c-a89e-c591c9246a81
 * State     a988a8ea-ea25-4f5c-a89e-c591c9246a82
 *
 * The first central that connects is remembered (NVS) and from then on the only one
 * accepted, so a stranger cannot take the knob's one connection. link_forget() clears it.
 * Awake, the knob asks for a 30-50 ms connection interval (a turn reaches HA at once);
 * asleep, 0.5-1 s, which keeps the radio's share of the battery small.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#define LINK_LINE_MAX 160     /* a "D" line with a 24-character non-ASCII name fits */

esp_err_t link_start(const char *name);
bool      link_connected(void);                /* a central is connected and subscribed */
bool      link_send(const char *text);         /* one notification; false if not connected */
bool      link_recv(char *line, size_t n);     /* next line from HA, non-blocking */
void      link_set_awake(bool awake);          /* connection and advertising intervals */
void      link_set_name(const char *name);     /* BLE device name (advertised) */
void      link_forget(void);                   /* accept a new proxy */
bool      link_paired(void);                   /* a proxy is remembered */
void      link_address(char out[18]);          /* "AA:BB:CC:DD:EE:FF", for the proxy YAML */
