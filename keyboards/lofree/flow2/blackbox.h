// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// Notes that survive a restart (not a power cut): why the firmware last restarted
// itself, how far the last sleep got, and counters since power-on. Read them over
// USB with 02 F3 00 (the run before the last restart) or 02 F3 01 (this run); see
// tools/radio_status.html and docs/SLEEP.md ("Black box").
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Why a run ended. WHY_WAKE is not a failure: deep sleep restarts on every wake.
// WHY_CLOCK and WHY_COUNTER were for the in-place resume, which is gone; kept so
// the numbers stay the same.
typedef enum { WHY_NOTHING, WHY_HANG, WHY_FAULT, WHY_CLOCK, WHY_COUNTER, WHY_WAKE } why_t;

// Furthest step of a sleep reached in a run, in order.
typedef enum {
    AT_AWAKE,        // never tried to sleep
    AT_GET_READY,    // columns low, wake lines being armed
    AT_ARMED,        // wake lines armed, about to switch interrupts off
    AT_NOT_NOW,      // something was active: gave up before touching the clock
    AT_SLOW_CLOCK,   // interrupts off, on the 8 MHz internal clock, PLL off
    AT_ASLEEP,       // power mode set; the next step is the sleep instruction
    AT_WOKEN,        // past the sleep instruction and the regulator restore
} at_t;

typedef struct {
    uint8_t  why;         // why_t: how this run ended (0 = it didn't restart itself)
    uint8_t  at;          // at_t
    uint8_t  reset_cause; // RCC_RSTSTAT at the start of this run
    uint8_t  restarts;    // hang/fault/clock restarts since power-on, not wakes (stops at 255)
    uint16_t sleeps;      // since power-on
    uint16_t spurious;    // wakes with no key, slider or cable line pending, since power-on
    uint32_t woke_by;     // EXTI lines pending at the last wake (bit n = line n)
    uint32_t pc, lr;      // hang or fault: what the main thread was doing
    uint32_t detail;      // hang: active IRQs 0-31; fault: CFSR; wake: pending IRQs 0-31
    uint32_t detail2;     // hang: active IRQs 32-63; fault: BFAR; wake: pending IRQs 32-63
} blackbox_t;
_Static_assert(sizeof(blackbox_t) <= 29, "must fit in one raw HID reply");

// Power registers around the last sleep, and what the start after it saw. Answers
// "what are the real reset flags after a wake" and "does a reset clear PWR". Read
// with 02 F3 02. Zero after a power cut, except the boot fields.
typedef struct {
    uint32_t rststat_boot;  // RCC_RSTSTAT, all bits, at the start of this run
    uint32_t cr0_before;    // PWR->CR0 before step 7 (restored after the wake)
    uint32_t cr0_sleep;     // read back after step 7
    uint32_t cr0_after;     // read back after the restore, just before the restart
    uint32_t cr0_boot;      // at the start of this run
    uint16_t cfgr_before, cfgr_sleep, cfgr_after, cfgr_boot; // the same for PWR->CFGR
} blackbox_pwr_t;
_Static_assert(sizeof(blackbox_pwr_t) <= 29, "must fit in one raw HID reply");

// The last sleep, and the low-battery test switch. Read with 02 F3 03. Kept until
// the power is cut (zero then), and not copied per run: the start after a
// low-battery wake reads it to go back to sleep without a fresh battery report.
typedef struct {
    uint8_t  reason;       // sleep_reason_t of the last deep_sleep() call (0 = none since power-on)
    uint8_t  battery;      // level it used then, % (0xFF = not known)
    uint8_t  test_battery; // 02 F4: 0 = off; TEST_ARMED | %: set with the cable in; | TEST_ACTIVE once unplugged
    uint8_t  low_starts;   // starts that went back to low-battery sleep from memory, since power-on (stops at 255)
    uint16_t low_sleeps;   // low-battery sleeps since power-on
    uint16_t pairing_sleeps; // pairing-timeout sleeps since power-on
} blackbox_sleep_t;
_Static_assert(sizeof(blackbox_sleep_t) <= 29, "must fit in one raw HID reply");
#define TEST_ARMED 0x80u
#define TEST_ACTIVE 0x40u
#define TEST_LEVEL 0x3Fu

extern blackbox_sleep_t blackbox_sleep;
extern blackbox_pwr_t blackbox_pwr;
extern blackbox_t blackbox;      // this run
extern blackbox_t blackbox_last; // the run before the last restart; zero after a power cut

// Each step goes to RAM at once and in order, so that a hang shows where it was.
static inline void blackbox_at(at_t at) { *(volatile uint8_t *)&blackbox.at = at; }

// Call first thing at start-up. Returns true if this start is the restart that
// deep sleep does on waking (a software reset, not power-on, with a wake record).
bool           blackbox_init(uint32_t reset_cause);
_Noreturn void blackbox_restart(why_t why);
void           blackbox_note(why_t why);
