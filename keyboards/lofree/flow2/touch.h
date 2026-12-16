// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// The Flow 2's touch bar: its own chip on UART1 (PA9 TX, PA10 RX, 9600 baud).
// See docs/TOUCHBAR.md.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "flow2.h"

// TOUCH_MODE (rules.mk passes it; default 3, the stage tested on the keyboard):
//   1  receive and count only. Sends nothing, makes no key or encoder events.
//   2  also answers the chip ("a\r\n") and sends its on/off/sleep commands.
//   3  also turns slides into encoder 0 turns and taps into matrix (5,7).
// TOUCH_RX_ONLY forces 1.
#if defined(TOUCH_RX_ONLY)
#    undef TOUCH_MODE
#    define TOUCH_MODE 1
#elif !defined(TOUCH_MODE)
#    define TOUCH_MODE 1
#endif

// The tap is this matrix position, which has no switch. Vial draws it as the
// encoder's push switch.
#define TOUCH_TAP_ROW (MATRIX_ROWS - 1) // bottom row, column 7: no switch there on any variant
#define TOUCH_TAP_COL 7
#define TOUCH_ENCODER 0

// Vial custom keycode 6 (after LIGHT_NEXT): touch bar on/off. Not saved: on at every start.
#define TOUCH_TOGG (LIGHT_NEXT + 1)

void touch_init(void); // keyboard_post_init_kb()
void touch_task(void); // housekeeping_task_kb(), every loop
bool touch_process_record(uint16_t keycode, bool pressed); // false: it was TOUCH_TOGG, handled

// Before deep sleep. Call it on every pass of the sleep check once everything else
// is ready; it sends the chip's sleep command (80 0A 65) on the first call and
// returns true once the chip has answered, or after 1 s (as stock), with the UART
// stopped and PA9/PA10 parked as inputs with pull-up. TOUCH_MODE 1 returns true at
// once. If the calls stop for more than 500 ms (a key came, or a stage 2 sleep
// ended), touch_task() calls touch_wake() by itself.
bool touch_ready_to_sleep(void);
// UART back on, and 80 00 65 (or 80 FF 65 if the bar is off). Stage 1 sleep
// restarts the chip on waking, so there touch_init() at start-up is the wake.
void touch_wake(void);

// Diagnostics for raw HID 02 F5 (02 F4 is the sleep code's test battery): fills out[0..TOUCH_STATUS_LEN-1].
#define TOUCH_STATUS_LEN 30
void touch_status(uint8_t *out);
