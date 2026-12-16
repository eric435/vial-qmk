// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// Deep sleep on battery in wireless mode. See docs/SLEEP.md.
#pragma once

#include <stdint.h>

// Why it sleeps. Stock (state machine at 0x08002904) has three reasons; numbers here
// are ours (0 = has not slept), kept in the black box.
typedef enum {
    SLEEP_NONE = 0,
    SLEEP_IDLE,        // 60 s without a key (stock reason 0)
    SLEEP_LOW_BATTERY, // battery <= 3 % and 10 s without a key (stock reason 2, 0x0800404A)
    SLEEP_PAIRING,     // pairing gave up after 60 s without a connection (stock 0x0800347E: reason 0)
} sleep_reason_t;

// Stops the CPU and its clocks until a wake line fires, then restarts the chip
// (it never returns after sleeping). Returns if it didn't sleep: something was
// active, or it was called from the wrong place.
// Wake lines: SLEEP_IDLE and SLEEP_PAIRING arm keys, radio, slider and cable.
// SLEEP_LOW_BATTERY arms only what stock arms for it: radio, slider, cable (no keys;
// the columns aren't driven).
// battery: the level it sleeps at, kept in the black box (0xFF = not known).
void deep_sleep(sleep_reason_t reason, uint8_t battery);

// EXTI lines (bit n = line n)
#define WAKE_ROWS 0x201Fu   // A0-A4, C13
#define WAKE_SLIDER 0x4200u // B9, C14
#define WAKE_RADIO 0x0800u  // C11
#define WAKE_CABLE 0x8000u  // C15
#define WAKE_LINES (WAKE_ROWS | WAKE_SLIDER | WAKE_RADIO | WAKE_CABLE)
#define WAKE_LINES_LOW_BATTERY (WAKE_SLIDER | WAKE_RADIO | WAKE_CABLE)
#define WAKE_DIDNT_SLEEP 0x80000000u // something went active just before the sleep instruction
