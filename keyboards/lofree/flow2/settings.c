// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
#include "settings.h"
#include "eeconfig.h"
#include "lights.h"
#include "backlight.h"

// Saved in QMK's 32-bit "user" word, which nothing else in this build uses:
// sleep seconds << 16 | swapped << 15 | light seconds. 0 = never saved (sleep is
// never 0), which is what eeconfig_init_user() writes.
static uint16_t light_s = TIME_DEFAULT_S, sleep_s = TIME_DEFAULT_S;
static bool     swapped;

static uint16_t entering; // LIGHT_TIME or SLEEP_TIME while its number is typed, else 0
static uint8_t  digits;
static uint32_t typed, typed_at;

static void save(void) {
    eeconfig_update_user((uint32_t)sleep_s << 16 | (uint32_t)swapped << 15 | light_s);
}

void settings_reset(void) {
    light_s = sleep_s = TIME_DEFAULT_S;
    swapped           = false;
}

void settings_load(void) {
    uint32_t saved = eeconfig_read_user();
    if (!saved) return;
    light_s = saved & LIGHT_MAX_S;
    swapped = saved >> 15 & 1;
    sleep_s = saved >> 16;
    if (sleep_s < SLEEP_MIN_S) sleep_s = SLEEP_MIN_S;
}

uint32_t settings_light_ms(void) { return light_s * 1000u; }
uint32_t settings_sleep_ms(void) { return sleep_s * 1000u; }

// Stock's Fn + Tab (0x7E00, handler at 0x080046CA): while on, these twelve keycodes
// send F1-F12 and F1-F12 do what these do, wherever they are in the keymap. By
// keycode, as stock, so it follows a top row that Vial has remapped. Stock's
// Fn + F4 sends "WWW search" when swapped; here it is the F4 key's Cmd + Space.
// The Windows-layout boards' stock (v14) has "WWW search" on F4 itself: FLOW2_F4 in their config.h.
#ifndef FLOW2_F4
#    define FLOW2_F4 G(KC_SPC)
#endif
static const uint16_t top_row[12] = {KC_BRID, KC_BRIU, KC_MCTL, FLOW2_F4, BL_DOWN, BL_UP, KC_MPRV, KC_MPLY, KC_MNXT, KC_MUTE, KC_VOLD, KC_VOLU};

static bool swap_key(uint16_t keycode, bool pressed) {
    for (uint8_t i = 0; i < 12; i++) {
        uint16_t to;
        if (keycode == top_row[i]) {
            to = KC_F1 + i;
        } else if (keycode == KC_F1 + i) {
            to = top_row[i];
        } else {
            continue;
        }
        if (to == BL_DOWN || to == BL_UP) {
            if (pressed) (to == BL_UP ? backlight_increase : backlight_decrease)();
        } else if (pressed) {
            register_code16(to);
        } else {
            unregister_code16(to);
        }
        return false;
    }
    return true;
}

bool settings_process_record(uint16_t keycode, keyrecord_t *record) {
    bool pressed = record->event.pressed;
    if (keycode == LIGHT_TIME || keycode == SLEEP_TIME) {
        if (pressed) {
            entering = keycode;
            digits   = 0;
            typed    = 0;
            typed_at = timer_read32();
        }
        return false;
    }
    if (keycode == FN_SWAP) {
        if (pressed) {
            clear_keyboard(); // a top-row key held across the change would stay down
            swapped = !swapped;
            save();
        }
        return false;
    }
    // Not the touch bar's slides: stock handles those apart from the keymap.
    if (swapped && !IS_ENCODEREVENT(record->event) && !swap_key(keycode, pressed)) return false;
    if (!entering) return true;
    if (timer_elapsed32(typed_at) >= ENTRY_MS) {
        entering = 0;
        return true;
    }

    uint8_t digit;
    if (keycode >= KC_1 && keycode <= KC_0) {
        digit = (keycode - KC_1 + 1) % 10;
    } else if (keycode >= KC_KP_1 && keycode <= KC_KP_0) {
        digit = (keycode - KC_KP_1 + 1) % 10;
    } else if (keycode == KC_ENTER || keycode == KC_KP_ENTER) {
        if (pressed) {
            bool     light = entering == LIGHT_TIME;
            entering       = 0;
            // Out of range or no digits: nothing changes and nothing flashes.
            if (digits && typed >= (light ? 0 : SLEEP_MIN_S) && typed <= (light ? LIGHT_MAX_S : SLEEP_MAX_S)) {
                *(light ? &light_s : &sleep_s) = typed;
                save();
                lights_flash();
            }
        }
        return false; // its release comes after `entering` is 0 and passes: releasing a key that isn't down does nothing
    } else {
        if (pressed) entering = 0; // any other key gives up, and is typed as usual
        return true;
    }
    if (pressed) {
        typed_at = timer_read32();
        if (digits < 6) { // 6 digits can't overflow, and are already out of range
            digits++;
            typed = typed * 10 + digit;
        }
    }
    return false;
}
