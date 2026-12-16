// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
#include "lights.h"
#include <hal.h>
#include "quantum.h"
#include "backlight.h"
#include "backlight_driver_common.h"

#define RADIO_LIGHT B7
#define CONNECTED_MS 3000

// Battery light: A8 = low (TIM1), B6 = charging or full (TIM4). Both are 256 Hz with
// 255 steps, as stock. Stock never lights both, and we don't know if the board allows it.
static const PWMConfig pwm = {
    .frequency = 65536,
    .period    = 256,
    .channels  = {{PWM_OUTPUT_ACTIVE_HIGH, NULL}, {PWM_OUTPUT_DISABLED, NULL}, {PWM_OUTPUT_DISABLED, NULL}, {PWM_OUTPUT_DISABLED, NULL}},
};

static bool lit, refresh = true; // QMK starts the backlight before the first lights_task()

static void battery_light(uint8_t low, uint8_t charging) {
    static uint8_t now_low, now_charging;
    if (low) charging = 0;
    if (low == now_low && charging == now_charging) return;
    // Both off first, so that they are never on together.
    pwmEnableChannel(&PWMD1, 0, 0);
    pwmEnableChannel(&PWMD4, 0, 0);
    if (low) pwmEnableChannel(&PWMD1, 0, low);
    if (charging) pwmEnableChannel(&PWMD4, 0, charging);
    now_low      = low;
    now_charging = charging;
}

void lights_init(void) {
    gpio_set_pin_output(RADIO_LIGHT);
    gpio_write_pin_low(RADIO_LIGHT);
    pwmStart(&PWMD1, &pwm);
    pwmStart(&PWMD4, &pwm);
    pwmEnableChannel(&PWMD1, 0, 0);
    pwmEnableChannel(&PWMD4, 0, 0);
    lights_attach();
}

void lights_attach(void) {
    palSetLineMode(A8, PAL_MODE_ALTERNATE(1));
    palSetLineMode(B6, PAL_MODE_ALTERNATE(2));
}

// Replaces QMK's version, which switches the backlight on when USB wakes up,
// whatever the slider says.
void suspend_wakeup_init_quantum(void) {
    refresh = true;
    suspend_wakeup_init_kb();
}

// 0 up to `top` and back in `period` ms.
static uint8_t triangle(uint32_t now, uint16_t period, uint8_t top) {
    uint32_t t = now % period * 2;
    if (t > period) t = period * 2 - t;
    return t * top / period;
}

static void battery_task(uint32_t now, bool awake, radio_charge_t charge, uint8_t battery) {
    uint8_t low = 0, charging = 0;
    if (charge == CHARGE_CHARGING) {
        charging = triangle(now, 2550, 254);
    } else if (charge == CHARGE_FULL) {
        charging = 255;
    } else if (awake && charge == CHARGE_UNPLUGGED && battery <= 5) {
        low = now / 250 % 2 ? 0 : 150;
    } else if (awake && charge == CHARGE_UNPLUGGED && battery <= 20) {
        low = triangle(now, 3700, 149);
    }
    battery_light(low, charging);
}

static void radio_light_task(uint32_t now, bool awake) {
    static radio_activity_t last;
    static uint32_t         since;
    radio_activity_t        is = radio_activity();
    if (is != last) {
        last  = is;
        since = now;
    }
    uint32_t t  = now - since;
    bool     on = false;
    if (is == RADIO_SEARCHING) on = t / 250 % 2 == 0;
    if (is == RADIO_PAIRING) on = t / 500 % 2 == 0;
    if (is == RADIO_CONNECTED) on = t < CONNECTED_MS;
    gpio_write_pin(RADIO_LIGHT, awake && on);
}

#define FLASH_MS 150 // on, off, on, off, on, off

static bool     flashing;
static uint8_t  flash_step;
static uint32_t flash_at;

void lights_flash(void) {
    flashing   = true;
    flash_step = 0xFF;
    flash_at   = timer_read32();
}

void lights_task(bool awake, radio_charge_t charge, uint8_t battery) {
    uint32_t now = timer_read32();
    if (flashing) {
        uint32_t step = (now - flash_at) / FLASH_MS;
        if (step < 6) {
            if (step != flash_step) {
                flash_step = step;
                breathing_disable(); // or the dimming interrupt sets its own brightness
                backlight_set(step % 2 ? 0 : BACKLIGHT_LEVELS);
            }
            battery_task(now, awake, charge, battery);
            radio_light_task(now, awake);
            return;
        }
        flashing = false;
        refresh  = true; // back to the saved level; breathing starts again just below
    }
    // QMK doesn't start a saved breathing mode after a restart, and stopping it
    // leaves the light at whatever brightness it had.
    if (is_backlight_breathing() != is_breathing()) {
        if (is_backlight_breathing()) breathing_enable();
        else breathing_disable();
    }
    static bool was_breathing;
    if (was_breathing != is_breathing()) refresh = true;
    was_breathing = is_breathing();

    if (awake != lit || refresh) {
        lit     = awake;
        refresh = false;
        // Sets the light only. The saved level stays as it is.
        backlight_set(awake && is_backlight_enabled() ? get_backlight_level() : 0);
        if (awake) {
            led_wakeup();
        } else {
            led_suspend();
        }
    }
    // backlight_set(0) can lose a race with the dimming interrupt and leave the pins high.
    if (!lit || !is_backlight_enabled() || !get_backlight_level()) backlight_pins_off();
    battery_task(now, awake, charge, battery);
    radio_light_task(now, awake);
}

void lights_mode(int8_t direction) {
    uint8_t mode = !is_backlight_enabled() ? 0 : is_backlight_breathing() ? 2 : 1;
    mode         = (mode + 3 + direction) % 3;
    if (mode == 0) {
        backlight_disable();
        return;
    }
    if (!get_backlight_level()) backlight_level(BACKLIGHT_DEFAULT_LEVEL);
    backlight_enable();
    if (mode == 2) {
        backlight_enable_breathing();
    } else {
        backlight_disable_breathing();
    }
}
