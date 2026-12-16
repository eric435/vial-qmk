// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// Settings the owner changes from the keyboard itself: the backlight and sleep
// timers (typed as a number of seconds) and stock's Fn + Tab swap.
#pragma once

#include "touch.h"

// Vial custom keycodes 7 and up (after TOUCH_TOGG), named in vial.json.
enum flow2_setting_keycodes {
    FN_SWAP = TOUCH_TOGG + 1, // stock's Fn + Tab: top row sends F keys, Fn + top row the media keys
    LIGHT_TIME,               // then digits and Enter: seconds without a key until the backlight goes off (0 = stays on)
    SLEEP_TIME,               // then digits and Enter: seconds without a key until deep sleep
    FORCE_PAIR,               // stock's Fn + Left Shift + 2 (0x7E11): radio command 62; held 3 s, also pairs Bluetooth 2
};

#define TIME_DEFAULT_S 60  // both, as stock
#define SLEEP_MIN_S 30     // every wake restarts the chip: shorter would make it hard to type the next setting
#define LIGHT_MAX_S 0x7FFF // 15 bits saved
#define SLEEP_MAX_S 0xFFFF // 16 bits saved
#define ENTRY_MS 10000     // typing a number is given up after this long without a digit

void     settings_load(void);  // keyboard_post_init_kb()
void     settings_reset(void); // eeconfig_init_kb(): the saved word is 0 again
// false: the key was a setting key, or a digit or Enter of a number being typed.
// Every other key passes, whatever the state (QK_BOOT must).
bool     settings_process_record(uint16_t keycode, keyrecord_t *record);
uint32_t settings_light_ms(void); // 0 = the backlight stays on until sleep
uint32_t settings_sleep_ms(void);
