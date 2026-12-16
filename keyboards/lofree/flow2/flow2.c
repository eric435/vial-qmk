// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// Lofree Flow 2, every size. The variants (mac_100, win_100, win_84, win_68) differ only
// in their matrix, keymap and config.h: docs/VARIANTS.md.
//
// The keyboard has a battery, so unplugging it doesn't restart a broken build.
// Besides QK_BOOT in the keymap there are three ways back to the ROM bootloader:
//   1. Esc + Left Shift held for 2 s, read from the raw matrix.
//   2. The main loop stops for FLOW2_HANG_MS: a timer interrupt jumps to DFU.
//   3. A CPU fault jumps to DFU.
// DFU mode can only be seen with the cable in and the slider on wired (measured).
// So on battery, 1 and QK_BOOT wait for the cable, and 2 and 3 restart the
// keyboard instead.
#include <ch.h>
#include <hal.h>
#include "flow2.h"
#include "bootloader.h"
#include "connection.h"
#include "eeconfig.h"
#include "suspend.h"
#include "usb_main.h"
#include "radio.h"
#include "lights.h"
#include "sleep.h"
#include "blackbox.h"
#include "touch.h"
#include "settings.h"

extern matrix_row_t raw_matrix[MATRIX_ROWS];

static virtual_timer_t   hang_timer;
static volatile uint32_t last_scan;

// Replaces QMK's version, which doesn't wait for the cable. The magic number is
// read by enter_bootloader_mode_if_requested() in QMK's wb32_dfu.c.
extern uint32_t __ram0_end__;

static void dfu_now(void) {
    *(volatile uint32_t *)((uint32_t)&__ram0_end__ - 4) = 0xDEADBEEF;
    __DSB();
    NVIC_SystemReset();
}

// Set by the first pass of the main loop (pins set up, first scan done). A magic value, not a
// bool: RAM isn't cleared yet when a very early fault comes.
#define STARTED 0x600DF00Du
static volatile uint32_t main_loop_started;

void bootloader_jump(void) {
    __disable_irq();
    if (!gpio_read_pin(C15)) {
        gpio_write_pin_high(B7); // radio light: waiting for the cable
        // In a row, so that a bouncing plug doesn't count. Not for ever: if C15 never
        // reads high (another board, a broken line) this must still end in the
        // bootloader, where plugging the cable in is all that is left to do.
        for (uint32_t seen = 0, waited = 0; seen < 100000 && waited < FLOW2_CABLE_WAIT_LOOPS; seen++, waited++) {
            if (!gpio_read_pin(C15)) seen = 0;
        }
    }
    dfu_now();
}

static void rescue(why_t why) {
    blackbox_note(why);
    // Before the first scan C15 may not be set up yet: straight to DFU without
    // looking or waiting, as the lights build (967e67b) always did.
    if (main_loop_started != STARTED) dfu_now();
    // After a sleep these could be off, and a fault in here would be the end.
    RCC->APB1ENR |= RCC_APB1ENR_BMX1EN | RCC_APB1ENR_GPIOBEN | RCC_APB1ENR_GPIOCEN;
    (void)RCC->APB1ENR;
    if (gpio_read_pin(C15)) bootloader_jump();
    NVIC_SystemReset();
}

static void hang_check(virtual_timer_t *vt, void *arg) {
    (void)vt;
    (void)arg;
    if (chTimeI2MS(chVTGetSystemTimeX() - (systime_t)last_scan) > FLOW2_HANG_MS) rescue(WHY_HANG);
}

void HardFault_Handler(void) {
    rescue(WHY_FAULT);
}
void MemManage_Handler(void) __attribute__((alias("HardFault_Handler")));
void BusFault_Handler(void) __attribute__((alias("HardFault_Handler")));
void UsageFault_Handler(void) __attribute__((alias("HardFault_Handler")));

static uint8_t reset_cause;     // RCC_RSTSTAT at the start, for the status page
static bool    woke_from_sleep; // this start is the restart after a sleep wake

#define LOW_BATTERY_PCT 3          // as stock: cmp r9, #3 at 0x0800403E
#define LOW_BATTERY_IDLE_MS 10000  // as stock: movw r3, #10000 at 0x08004036

// Set at start-up if this start is the restart after a low-battery sleep that
// something other than the cable ended: the level it slept at (0xFF = no).
static uint8_t low_battery_before = 0xFF;

void keyboard_pre_init_kb(void) {
    main_loop_started = 0;
    uint32_t rst      = RCC->RSTSTAT;
    reset_cause       = rst;
    RCC->CLRRSTSTAT   = RCC_CLRRSTSTAT_CLR;
    woke_from_sleep   = blackbox_init(rst);
    // Back to low-battery sleep without waiting for the radio: only right after
    // such a sleep, only if the cable didn't end it, only with a level that
    // could have caused it. Anything else forgets it.
    if (woke_from_sleep && blackbox_sleep.reason == SLEEP_LOW_BATTERY && !(blackbox_last.woke_by & WAKE_CABLE) && blackbox_sleep.battery <= LOW_BATTERY_PCT) {
        low_battery_before = blackbox_sleep.battery;
        if (blackbox_sleep.low_starts < 255) blackbox_sleep.low_starts++;
    }

    last_scan = chVTGetSystemTimeX();
    chVTObjectInit(&hang_timer);
    chVTSetContinuous(&hang_timer, TIME_MS2I(500), hang_check, NULL);

    lights_init();
    // The touch bar's serial lines, until touch_init() takes them. Don't let them float.
    gpio_set_pin_input_high(A9);
    gpio_set_pin_input_high(A10);

    gpio_set_pin_input_high(B9); // slider
    gpio_set_pin_input_high(C14);
    gpio_set_pin_input(C15);      // high = USB power present
    gpio_set_pin_input_high(D2);  // low = charging

    keyboard_pre_init_user();
}

/* ---- mode slider, device keys, power ---- */

#define SLIDER_MS 50
#define PAIR_HOLD_MS 3000
#define CONFIG_MAGIC 0xF2100000u // saved value: magic | device

typedef enum { SLIDER_BETWEEN, SLIDER_WIRED, SLIDER_WIRELESS, SLIDER_OFF } slider_t;

static slider_t slider;
static uint8_t  saved_device = RADIO_BT1;
static uint8_t  held_device; // Fn+1..4 being held, waiting for PAIR_HOLD_MS
static bool     held_forced; // it is FORCE_PAIR that is held
static uint32_t held_device_since;

static slider_t read_slider(void) {
    bool b9 = gpio_read_pin(B9), c14 = gpio_read_pin(C14);
    return b9 ? (c14 ? SLIDER_WIRELESS : SLIDER_WIRED) : c14 ? SLIDER_OFF : SLIDER_BETWEEN;
}

static void set_mode(slider_t to) {
    clear_keyboard(); // let go of held keys on the old connection
    held_device = RADIO_NONE;
    slider      = to;
    connection_set_host_noeeprom(to == SLIDER_WIRELESS ? CONNECTION_HOST_BLUETOOTH : to == SLIDER_OFF ? CONNECTION_HOST_NONE : CONNECTION_HOST_USB);
    radio_select(to == SLIDER_WIRELESS ? saved_device : RADIO_NONE, false);
}

static void slider_task(void) {
    static uint32_t last;
    static slider_t previous;
    if (timer_elapsed32(last) < SLIDER_MS) return;
    last         = timer_read32();
    slider_t now = read_slider();
    if (now == previous && now != slider && now != SLIDER_BETWEEN) set_mode(now);
    previous = now;
}

static void select_device(uint8_t dev, bool pair) {
    clear_keyboard();
    if (dev != saved_device) {
        saved_device = dev;
        eeconfig_update_kb(CONFIG_MAGIC | dev);
    }
    radio_select(dev, pair);
}

static radio_charge_t charge;

static void charge_task(void) {
    static uint32_t last, full_since;
    if (timer_elapsed32(last) < 500) return;
    last = timer_read32();
    if (!gpio_read_pin(C15)) {
        charge = CHARGE_UNPLUGGED;
    } else if (!gpio_read_pin(D2)) {
        charge = CHARGE_CHARGING;
    } else {
        if (!full_since) full_since = last | 1;
        if (timer_elapsed32(full_since) >= 2000) charge = CHARGE_FULL;
        return;
    }
    full_since = 0;
}

// Esc held at start-up means DFU (route 3), and QMK also erases the settings then.
// Without the cable DFU mode can't be seen anyway, and Esc may be the key that
// woke it from sleep: never on battery (C15 is set up in keyboard_pre_init_kb(),
// which runs first). Second layer, in case C15 reads wrong: not on the restart
// after a sleep wake unless the cable woke it (blackbox_init()). With the cable in
// and no wake record, as the lights build.
bool bootmagic_should_reset(void) {
    if (!gpio_read_pin(C15)) return false;
    if (woke_from_sleep && !(blackbox_last.woke_by & WAKE_CABLE)) return false;
    return matrix_get_row(BOOTMAGIC_ROW) & (1 << BOOTMAGIC_COLUMN);
}

void eeconfig_init_kb(void) {
    saved_device = RADIO_BT1;
    eeconfig_update_kb(CONFIG_MAGIC | RADIO_BT1);
    settings_reset();
    eeconfig_init_user();
}

void keyboard_post_init_kb(void) {
    uint32_t saved = eeconfig_read_kb();
    uint8_t  dev   = saved & 0xFF;
    if ((saved & ~0xFFu) == CONFIG_MAGIC && dev >= RADIO_BT1 && dev <= RADIO_2G4) saved_device = dev;
    slider_t now = read_slider();
    set_mode(now == SLIDER_BETWEEN ? SLIDER_WIRED : now);
    settings_load();
    radio_start();
    touch_init();
    keyboard_post_init_user();
}

#ifdef FLOW2_WIN_LAYER
// Mac or Windows base layer (PDF() in the keymap, saved by QMK): the radio is told, as stock.
layer_state_t default_layer_state_set_kb(layer_state_t state) {
    radio_os(state & ((layer_state_t)1 << FLOW2_WIN_LAYER));
    return default_layer_state_set_user(state);
}
#endif

bool process_record_kb(uint16_t keycode, keyrecord_t *record) {
    if (slider == SLIDER_WIRELESS && record->event.pressed) radio_key_pressed();
    if (!process_record_user(keycode, record)) return false;
    if (!touch_process_record(keycode, record->event.pressed)) return false;
    if (!settings_process_record(keycode, record)) return false;
    // The slider decides between USB and wireless; QMK's own output keys would override it.
    if (IS_CONNECTION_KEYCODE(keycode)) return false;
    if (keycode == LIGHT_NEXT || keycode == LIGHT_PREV) {
        if (record->event.pressed) lights_mode(keycode == LIGHT_NEXT ? 1 : -1);
        return false;
    }
    // FORCE_PAIR, as stock (0x08004D6A, 0x080043A0): the command at once, and held
    // 3 s the command again and then what holding Fn + 2 does.
    bool forced = keycode == FORCE_PAIR;
    if (!forced && (keycode < BT_DEV1 || keycode > DEV_2G4)) return true;

    uint8_t dev = forced ? RADIO_BT2 : keycode == DEV_2G4 ? RADIO_2G4 : RADIO_BT1 + (keycode - BT_DEV1);
    if (!record->event.pressed) {
        held_device = RADIO_NONE;
    } else if (slider == SLIDER_WIRELESS) { // as stock: ignored when wired
        held_forced = forced;
        if (forced) {
            radio_forced_pairing();
        } else if (dev != radio_device()) {
            select_device(dev, false);
        }
        held_device       = dev;
        held_device_since = timer_read32();
    }
    return false;
}

// Wired and the computer sleeps, or the cable is out: QMK's own wait loop
// (its Bluetooth option turns that one off), but it ends when the slider moves.
// In wireless mode USB is always suspended without a cable, and typing must go on.
#ifndef NO_USB_STARTUP_CHECK
#    error "QMK's own USB sleep loop would stop the keyboard when the cable is out"
#endif
#define USB_DARK_MS 3000 // as stock: lights off this long after the computer sleeps

static void usb_sleep_task(void) {
    uint32_t since = timer_read32();
    while (slider == SLIDER_WIRED && USB_DRIVER.state == USB_SUSPENDED) {
        suspend_power_down();
        if (suspend_wakeup_condition() && (USB_DRIVER.status & 2U)) usbWakeupHost(&USB_DRIVER); // 2 = remote wakeup allowed
        radio_task();
        slider_task();
        charge_task();
        lights_task(timer_elapsed32(since) < USB_DARK_MS, charge, 0xFF);
    }
}

#define AWAKE_MS 200 // as stock: at least this long between sleeps

// 02 F4 nn (over USB only, cable in): pretend the battery is at nn % once the
// cable is out. Kept in the black box, so it outlives the restarts after a
// sleep but not a power cut (and not a power-on start). Off at the next cable-in
// after it took effect.
static void test_battery_task(void) {
    // The cable in at any time ends the remembered low level too: the battery may
    // have charged, and a wake that the radio line won ahead of the cable line
    // doesn't show WAKE_CABLE.
    if (gpio_read_pin(C15)) low_battery_before = 0xFF;
    uint8_t t = blackbox_sleep.test_battery;
    if (!(t & TEST_ARMED)) return;
    if (!gpio_read_pin(C15)) {
        blackbox_sleep.test_battery = t | TEST_ACTIVE;
    } else if (t & TEST_ACTIVE) {
        blackbox_sleep.test_battery = 0;
    }
}

// Battery level for the low-battery sleep and the battery light: %, 0xFF = not known.
// No report yet after a start = not known, so nothing at start-up can look low,
// except the remembered level of a low-battery sleep just before this start. A
// checked report from the radio (two in a row) always wins over that memory.
static uint8_t battery_level(void) {
    uint8_t t = blackbox_sleep.test_battery;
    if ((t & TEST_ACTIVE) && !gpio_read_pin(C15)) return t & TEST_LEVEL;
    uint8_t checked = radio_battery_checked();
    return checked != 0xFF ? checked : low_battery_before;
}

// Only on battery in wireless mode: with a cable in, the keyboard never sleeps, so
// plugging it in always brings it back. USB is left alone, as in the lights build
// (stock doesn't stop it either); while asleep its interrupt can't wake the chip.
// Every wake restarts the chip. Three reasons, as stock (docs/SLEEP.md):
//   idle:        60 s without a key. Then the 60 s start again after the restart.
//   low battery: <= 3 % and 10 s without a key; the radio is told "use USB" first,
//                and keys can't wake it. A restart that wasn't the cable goes back
//                after 10 s, with the level remembered; nothing faster.
//   pairing:     pairing gave up after 60 s without a connection. Wakes as idle.
static void sleep_task(bool idle) {
    static uint32_t awake_since;
    // charge: wait until the lights and the radio know that the cable is out.
    if (slider != SLIDER_WIRELESS || gpio_read_pin(C15) || charge != CHARGE_UNPLUGGED || timer_elapsed32(awake_since) < AWAKE_MS) return;
    uint8_t        level  = battery_level();
    sleep_reason_t reason = SLEEP_NONE;
    if (level <= LOW_BATTERY_PCT && last_input_activity_elapsed() >= LOW_BATTERY_IDLE_MS) {
        reason = SLEEP_LOW_BATTERY;
        radio_stop(); // once; it waits below until the radio has taken it
    } else if (radio_pairing_gave_up()) {
        reason = SLEEP_PAIRING;
    } else if (idle) {
        reason = SLEEP_IDLE;
    }
    if (!reason || !radio_can_sleep()) return;
    // A held key keeps it awake when keys are wake lines (deep_sleep() would give
    // up anyway; this saves switching the lights off and on). Not for low battery:
    // as stock, a key stuck down in a bag mustn't drain it.
    if (reason != SLEEP_LOW_BATTERY) {
        for (uint8_t r = 0; r < MATRIX_ROWS; r++) {
            if (raw_matrix[r]) return;
        }
    }
    // Last gate. TOUCH_MODE 1: returns true at once and sends nothing.
    if (!touch_ready_to_sleep()) return;
    lights_task(false, charge, level); // backlight and radio light off now: low battery and pairing come before the idle minute
    deep_sleep(reason, level);         // returns only if it didn't sleep
    awake_since = timer_read32();
}

void housekeeping_task_kb(void) {
    main_loop_started = STARTED;
    test_battery_task();
    slider_task();
    usb_sleep_task();
    charge_task();
    if (slider != SLIDER_OFF) radio_set_charge(charge); // off: leave the radio alone
    if (held_device && timer_elapsed32(held_device_since) >= PAIR_HOLD_MS) {
        if (held_forced) radio_forced_pairing();
        select_device(held_device, true);
        held_device = RADIO_NONE;
    }
    // With the cable in, or with the slider on off, the keys are still scanned and
    // the CPU halts between scans.
    // Two times, both 60 s unless the owner typed others (settings.c): `idle` asks for
    // sleep, `dark` only switches the lights off, and never keeps them on past `idle`.
    uint32_t quiet = slider == SLIDER_WIRELESS ? last_input_activity_elapsed() : 0;
    bool     idle  = slider == SLIDER_WIRELESS && quiet >= settings_sleep_ms();
    bool     dark  = idle || (settings_light_ms() && quiet >= settings_light_ms());
    radio_set_idle(idle);
    touch_task();
    lights_task(slider != SLIDER_OFF && !dark, charge, slider == SLIDER_WIRELESS ? battery_level() : 0xFF);
    sleep_task(idle);
    if (slider == SLIDER_OFF) {
        wait_ms(10);
    } else if (idle) {
        wait_ms(5);
    }
    housekeeping_task_user();
}

#ifdef VIA_ENABLE
#    include "via.h"
// Radio status over the cable (slider on wired: on wireless the keyboard is not on USB). Ask with
// 02 F2 (VIA "get keyboard value"); the reply is
// 02 F2, slider, radio_status(), 32-bit uptime in ms, reset cause,
// times slept since power-on, and the interrupt lines that ended the last sleep.
void raw_hid_receive_kb(uint8_t *data, uint8_t length) {
    if (data[0] == id_get_keyboard_value && data[1] == 0xF2) {
        data[2] = slider;
        radio_status(data + 3);
        uint32_t now = timer_read32();
        memcpy(data + 3 + RADIO_STATUS_LEN, &now, 4);
        data[7 + RADIO_STATUS_LEN]  = reset_cause;
        data[8 + RADIO_STATUS_LEN]  = blackbox.sleeps;
        data[9 + RADIO_STATUS_LEN]  = blackbox.sleeps >> 8;
        data[10 + RADIO_STATUS_LEN] = blackbox.woke_by;
        data[11 + RADIO_STATUS_LEN] = blackbox.woke_by >> 8;
    } else if (data[0] == id_get_keyboard_value && data[1] == 0xF3) {
        // 02 F3 00: the black box of the run before the last restart (all 0 after
        // a power cut). 02 F3 01: this run so far. Layout: blackbox_t from byte 2.
        // 02 F3 02: blackbox_pwr_t from byte 2. 02 F3 03: blackbox_sleep_t from
        // byte 2. The last byte repeats which one.
        uint8_t          which = data[2] <= 3 ? data[2] : 0;
        blackbox_t       copy  = which == 1 ? blackbox : blackbox_last;
        blackbox_pwr_t   pwr   = blackbox_pwr;
        blackbox_sleep_t slp   = blackbox_sleep;
        memset(data + 2, 0, length - 2);
        if (which == 3) {
            memcpy(data + 2, &slp, sizeof(slp));
        } else if (which == 2) {
            memcpy(data + 2, &pwr, sizeof(pwr));
        } else {
            memcpy(data + 2, &copy, sizeof(copy));
        }
        data[length - 1] = which;
    } else if (data[0] == id_get_keyboard_value && data[1] == 0xF5) {
        // 02 F5: touch bar counters, touch_status() from byte 2 (layout in touch.c).
        memset(data + 2, 0, length - 2);
        touch_status(data + 2);
    } else if (data[0] == id_get_keyboard_value && data[1] == 0xF4) {
        // Low-battery test: 02 F4 nn (nn = 0-20 %) arms it, 02 F4 FF turns it off.
        // Only with the cable in (raw HID only comes over USB anyway); takes effect
        // once the cable is out. Reply: 02 F4, the switch as stored.
        if (data[2] == 0xFF) {
            blackbox_sleep.test_battery = 0;
        } else if (data[2] <= 20 && gpio_read_pin(C15)) {
            blackbox_sleep.test_battery = TEST_ARMED | data[2];
        }
        data[2] = blackbox_sleep.test_battery;
    } else {
        data[0] = id_unhandled;
    }
}
#endif

bool shutdown_kb(bool jump_to_bootloader) {
    if (!shutdown_user(jump_to_bootloader)) return false;
    radio_release_now();
    return true;
}

// Runs after every scan, also while the computer sleeps.
void matrix_scan_kb(void) {
    static uint32_t held_since;
    static bool     held;

    last_scan = chVTGetSystemTimeX();

    // Esc is (0,0) and Left Shift is column 0 of the row above the bottom one on every
    // variant: row 4 of 6, or row 3 of the 68-key's 5.
    if ((raw_matrix[0] & 1) && (raw_matrix[MATRIX_ROWS - 2] & 1)) { // Esc, Left Shift
        if (!held) {
            held       = true;
            held_since = timer_read32();
        } else if (timer_elapsed32(held_since) >= FLOW2_HATCH_MS) {
            radio_release_now();
            bootloader_jump();
        }
    } else {
        held = false;
    }

    matrix_scan_user();
}
