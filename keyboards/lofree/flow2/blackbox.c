// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
#include "blackbox.h"
#include <hal.h>

#define MAGIC 0xF2B0B0C8u // changed with the layout of blackbox_t

// The start-up code doesn't clear .ram0.*, so a restart leaves these alone. A power
// cut doesn't: then the magic number is (almost certainly) wrong and all is zero.
__attribute__((section(".ram0.blackbox"))) static uint32_t magic;
__attribute__((section(".ram0.blackbox"))) blackbox_t      blackbox;
__attribute__((section(".ram0.blackbox"))) blackbox_pwr_t  blackbox_pwr;
__attribute__((section(".ram0.blackbox"))) blackbox_sleep_t blackbox_sleep;
blackbox_t blackbox_last;

bool blackbox_init(uint32_t reset_cause) {
    bool kept = magic == MAGIC;
    if (!kept) {
        blackbox_pwr   = (blackbox_pwr_t){0};
        blackbox_sleep = (blackbox_sleep_t){0};
    }
    // The test switch only outlives the restart after a sleep wake: never a
    // power-on start, a hang or fault restart, or the start after DFU or a new
    // image. And it only ever holds a well-formed value.
    bool    woke = kept && blackbox.why == WHY_WAKE && (reset_cause & RCC_RSTSTAT_SFTRSTF) && !(reset_cause & RCC_RSTSTAT_PORRSTF);
    uint8_t t    = blackbox_sleep.test_battery;
    if (!woke || !(t & TEST_ARMED) || (t & TEST_LEVEL) > 20) blackbox_sleep.test_battery = 0;
    blackbox_pwr.rststat_boot = reset_cause;
    blackbox_pwr.cr0_boot     = PWR->CR0;
    blackbox_pwr.cfgr_boot    = PWR->CFGR;
    blackbox_last = kept ? blackbox : (blackbox_t){0};
    blackbox      = (blackbox_t){0};
    if (kept) { // counters since power-on
        blackbox.sleeps   = blackbox_last.sleeps;
        blackbox.spurious = blackbox_last.spurious;
        blackbox.woke_by  = blackbox_last.woke_by;
        bool trouble      = blackbox_last.why != WHY_NOTHING && blackbox_last.why != WHY_WAKE;
        blackbox.restarts = blackbox_last.restarts + (trouble && blackbox_last.restarts < 255);
    }
    blackbox.reset_cause = reset_cause;
    magic                = MAGIC;
    // One use only: the record above has just been cleared, so a later start can't
    // mistake it for a wake. A power-on start never counts, whatever RAM holds.
    return kept && blackbox_last.why == WHY_WAKE && (reset_cause & RCC_RSTSTAT_SFTRSTF) && !(reset_cause & RCC_RSTSTAT_PORRSTF);
}

void blackbox_note(why_t why) {
    blackbox.why = why;
    // The interrupted thread's registers, if its stack pointer makes sense.
    uint32_t sp = __get_PSP();
    if (sp >= 0x20000000 && sp < 0x20007000 - 32 && !(sp & 3)) {
        blackbox.lr = ((uint32_t *)sp)[5];
        blackbox.pc = ((uint32_t *)sp)[6];
    }
    blackbox.detail  = why == WHY_FAULT ? SCB->CFSR : NVIC->IABR[0];
    blackbox.detail2 = why == WHY_FAULT ? SCB->BFAR : NVIC->IABR[1];
    __DSB();
}

void blackbox_restart(why_t why) {
    blackbox_note(why);
    NVIC_SystemReset();
}
