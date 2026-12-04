/*
 * knob.h — rotary knob decoder for the ESP32-S3 Knob 1.8.
 *
 * What the vendor code tells us about the hardware (bidi_switch_knob.c, "planevina"):
 *   The demo does NOT decode quadrature. It treats EC1_A and EC1_B as two independent
 *   switches: a completed low pulse on A counts +1 (KNOB_RIGHT), a completed low pulse on
 *   B counts -1 (KNOB_LEFT). For that to work, each detent must pulse only ONE line,
 *   depending on direction. A normal quadrature encoder would pulse both lines per detent
 *   and the demo would see +1 and -1 (net zero). rev_probe measures which one you have.
 *
 * This module supports both, selected by BOARD_KNOB_MODE:
 *   KNOB_MODE_BIDI: step when a debounced pulse ENDS (line back at its rest level, either
 *                   polarity; rest level learned at boot or forced). A = +1, B = -1.
 *   KNOB_MODE_QUAD: 4-state table decoder; one step per BOARD_KNOB_STEPS_PER_DETENT
 *                   valid transitions, re-synchronised whenever both lines rest HIGH.
 *
 * Sampling: an esp_timer polls both lines every 1 ms (the demo used 3 ms). Debounce is
 * a per-line counter: a level must be stable for BOARD_KNOB_DEBOUNCE_MS samples.
 * Pins are inputs with internal pull-ups, exactly as the demo configures them. The
 * classic ESP32 reads the same lines, so these pins must never become outputs.
 *
 * Output: knob_event_t items on a FreeRTOS queue. Do the work (UI, haptics) in your own
 * task; the timer callback must stay short.
 */
#pragma once
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef struct {
    int8_t   delta;        /* +1 clockwise (after BOARD_KNOB_INVERT), -1 counter-clockwise */
    uint32_t dt_ms;        /* ms since the previous step, saturates at 65535 (for acceleration) */
} knob_event_t;

esp_err_t     knob_start(void);
QueueHandle_t knob_queue(void);
int32_t       knob_count(void);         /* running total, for polling-style use */
