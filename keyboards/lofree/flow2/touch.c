// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// Driver for the Flow 2's touch bar. See docs/TOUCHBAR.md.
//
// The bar is its own chip on UART1 (PA9 TX, PA10 RX, AF7, 9600 baud). It sends
// 3-byte frames: type, data, end ('e' or '\n'). Types, from stock's parser at
// 0x08002F80:
//   'f'  data = the finger's absolute position, 1..50. Stock answers "a\r\n".
//   0x80 a message from the chip (meaning unknown). Stock answers "a\r\n".
//   'a'  "a\r\n": the chip's answer to one of our commands.
// Our commands are 80 xx 65: 00 bar on, FF bar off, 0A before deep sleep. Stock
// resends one every 50 ms until the chip answers (0x08003040).
//
// Slides use stock's step logic (0x08004E40, transcribed below), taps the
// thresholds of Lofree's Flow2Studio (docs/TOUCHBAR.md, "Gestures"). Every
// gesture is counted in every mode; only TOUCH_MODE 3 sends it on, as one turn
// of encoder 0 (Vial's encoder map, per layer) or one press and release of
// matrix (5,7), which has no switch. Nothing here blocks or touches the matrix
// pins, the radio's UART3, or the ways into DFU. The raw-matrix hatch
// (Esc + Left Shift) reads raw_matrix, which these events never reach.
#include <string.h>
#include <ch.h>
#include <hal.h>
#include "quantum.h"
#include "touch.h"
#ifdef ENCODER_ENABLE
#    include "encoder.h"
#endif

#if TOUCH_MODE < 1 || TOUCH_MODE > 3
#    error "TOUCH_MODE must be 1, 2 or 3"
#endif
#if TOUCH_MODE >= 3 && !defined(ENCODER_ENABLE)
#    error "TOUCH_MODE 3 sends slides as encoder turns: needs ENCODER_ENABLE"
#endif

#define BAUD 9600
#define POS_MIN 1
#define POS_MAX 50
#define CONTACT_GAP_MS 49       // stock 0x08004EC0: longer than this without a report = a new contact
#define FRAME_GAP_MS 100        // a frame cut off halfway is dropped (a whole one takes 3 ms)
#define RESEND_MS 50            // stock 0x0800306A
#define CMD_TRIES 40            // then give up (2 s). Stock tries for ever.
#define SLEEP_WAIT_MS 1000      // stock 0x08003994: up to 1 s for the answer to 80 0A 65
#define SLEEP_CALLS_MS 500      // touch_ready_to_sleep() not called for this long: wake the chip (> AWAKE_MS)
#define START_QUIET_MS 500      // a contact already going at start-up is never a tap
#define TAP_MIN_MS 20           // from Flow2Studio
#define TAP_MAX_MS 650
#define TAP_MAX_RANGE 7         // positions, peak to peak
#define TAP_DELAY_MS 5          // between the tap's press and release
#define BYTES_PER_TASK 48       // the input queue holds 16
#define QUEUE_LEN 8

enum { T_ACK = 'a', T_POS = 'f', T_CHIP = 0x80, END_E = 'e', END_NL = '\n' };
enum { CMD_ON = 0x00, CMD_SLEEP = 0x0A, CMD_OFF = 0xFF };
enum { CMD_NONE = 0, CMD_WAITING, CMD_ACKED, CMD_GAVE_UP };
enum { PWR_AWAKE = 0, PWR_GOING, PWR_PARKED };
enum { EV_UP = 0, EV_DOWN, EV_TAP };

static const SerialConfig config = {BAUD, UART_WordLength_8b, UART_StopBits_One, UART_Parity_None, 0};

static bool     enabled = true; // TOUCH_TOGG
static uint8_t  power;
static uint32_t started_at, sleep_call_at;
static uint32_t sleep_since __attribute__((unused));
static event_listener_t line; // framing, overrun, parity, break

// counters for touch_status()
static uint8_t  last_type, last_data, n_dropped;
static uint16_t n_pos, n_chip, n_acks, n_errors, n_bad_pos, n_up, n_down, n_taps, n_answers, n_cmds, n_line;

static void put16(uint8_t *p, uint16_t v) {
    p[0] = v & 0xFF;
    p[1] = v >> 8;
}

/* ---- UART ---- */

static void uart_on(void) {
    if (SD1.state != SD_READY) sdStart(&SD1, &config);
    // After the start, so that TX is already idle (high) when the pin connects.
#if TOUCH_MODE >= 2
    palSetLineMode(A9, PAL_MODE_ALTERNATE(7) | PAL_OUTPUT_TYPE_PUSHPULL | PAL_OUTPUT_SPEED_HIGHEST);
#endif
    palSetLineMode(A10, PAL_MODE_ALTERNATE(7) | PAL_WB32_PUPDR_PULLUP);
}

#if TOUCH_MODE >= 2
static void uart_park(void) {
    if (SD1.state == SD_READY) sdStop(&SD1);
    gpio_set_pin_input_high(A9);
    gpio_set_pin_input_high(A10);
}
#endif

#if TOUCH_MODE >= 2
// Never waits: all of it goes into the output queue, or none of it (a half
// command would leave the chip out of step).
static bool write(const uint8_t *p, uint8_t n) {
    if (SD1.state != SD_READY) return false;
    osalSysLock();
    bool room = oqGetEmptyI(&SD1.oqueue) >= n;
    osalSysUnlock();
    if (room) chnWriteTimeout(&SD1, p, n, TIME_IMMEDIATE);
    return room;
}
#endif

/* ---- commands: 80 xx 65, resent every 50 ms until the chip answers ---- */

static uint8_t  cmd[3] = {0x80, 0x00, 0x65};
static uint8_t  cmd_state, cmd_tries;
static uint32_t cmd_at;

static void send_cmd(void) {
#if TOUCH_MODE >= 2
    cmd_at = timer_read32();
    cmd_tries++;
    if (write(cmd, 3)) n_cmds++;
#endif
}

static void command(uint8_t what) {
#if TOUCH_MODE >= 2
    cmd[1]    = what;
    cmd_state = CMD_WAITING;
    cmd_tries = 0;
    send_cmd();
#else
    (void)what;
#endif
}

static void cmd_task(void) {
    if (cmd_state != CMD_WAITING || timer_elapsed32(cmd_at) < RESEND_MS) return;
    if (cmd_tries >= CMD_TRIES) {
        cmd_state = CMD_GAVE_UP;
    } else {
        send_cmd();
    }
}

/* ---- events: each one is a whole press and release, so nothing can stick ---- */

static uint8_t queue[QUEUE_LEN] __attribute__((unused)), q_head __attribute__((unused)), q_count __attribute__((unused));

static void emit(uint8_t ev) {
    if (ev == EV_UP) n_up++;
    if (ev == EV_DOWN) n_down++;
    if (ev == EV_TAP) n_taps++;
#if TOUCH_MODE >= 3
    if (!enabled || power != PWR_AWAKE) return;
    if (q_count == QUEUE_LEN) {
        n_dropped++;
        return;
    }
    queue[(q_head + q_count++) % QUEUE_LEN] = ev;
#endif
}

#ifdef ENCODER_ENABLE
// QMK's encoder code calls these (ENCODER_DRIVER = custom) from encoder_task().
// One event per main loop: each encoder turn waits ENCODER_MAP_KEY_DELAY twice.
void encoder_driver_init(void) {}

void encoder_driver_task(void) {
    if (!q_count) return;
    uint8_t ev = queue[q_head];
    q_head     = (q_head + 1) % QUEUE_LEN;
    q_count--;
    if (ev == EV_TAP) {
        action_exec(MAKE_KEYEVENT(TOUCH_TAP_ROW, TOUCH_TAP_COL, true));
        wait_ms(TAP_DELAY_MS);
        action_exec(MAKE_KEYEVENT(TOUCH_TAP_ROW, TOUCH_TAP_COL, false));
    } else if (!encoder_queue_event(TOUCH_ENCODER, ev == EV_UP)) { // up = clockwise
        n_dropped++;
    }
}
#endif

/* ---- gestures ---- */

static struct {
    bool     active, no_tap;
    uint8_t  min, max;
    uint32_t start, last;
} contact;

// Stock's step state (0x20002461 last position, 0x20002460.. direction and count).
static uint8_t last_pos;
static int8_t  dir, cnt;

// The tap slot holds a key on the layer that would get it: then a slide waits until
// the finger has moved more than TAP_MAX_RANGE, so a wobbly tap stays a tap.
static bool tap_assigned(void) {
    keypos_t k  = MAKE_KEYPOS(TOUCH_TAP_ROW, TOUCH_TAP_COL);
    uint16_t kc = keymap_key_to_keycode(layer_switch_get_layer(k), k);
    return kc != KC_NO && kc != KC_TRNS;
}

static void step(bool up) {
    if (contact.max - contact.min <= TAP_MAX_RANGE && tap_assigned()) return;
    contact.no_tap = true;
    emit(up ? EV_UP : EV_DOWN);
}

// Stock's position callback, 0x08004E40-0x08004F0A, without its wireless wake check.
// A rising position steps "down" (stock: volume down). A one-position move counts
// towards the direction but neither steps nor moves the reference position.
static void slide(uint8_t p) {
    if (p == last_pos) return;
    if (p > last_pos) {
        if (dir > 0) {
            if (--cnt < -3) dir = -4; // four reports against the old direction: turn round
        } else {
            if (dir > -100) dir--; // stock lets it run; 50 positions can't get near the wrap
            cnt = 0;
        }
        if (p - last_pos == 1) return;
        if (dir < -3) step(false);
    } else {
        if (dir < 0) {
            if (++cnt > 3) dir = 4;
        } else {
            if (dir < 100) dir++;
            cnt = 0;
        }
        if (last_pos - p == 1) return;
        if (dir > 3) step(true);
    }
    last_pos = p;
}

static void end_contact(void) {
    contact.active = false;
    uint32_t held  = contact.last - contact.start;
    if (contact.no_tap || contact.max - contact.min > TAP_MAX_RANGE) return;
    if (held < TAP_MIN_MS || held > TAP_MAX_MS) return;
    emit(EV_TAP);
}

static void position(uint8_t p, uint32_t now) {
#if TOUCH_MODE >= 3
    extern void last_encoder_activity_trigger(void); // quantum/keyboard.c; no header has it
    if (enabled) last_encoder_activity_trigger(); // a touch keeps the keyboard awake
#endif
    if (contact.active && now - contact.last > CONTACT_GAP_MS) end_contact();
    if (!contact.active) {
        contact.active = true;
        contact.start  = now;
        contact.no_tap = now - started_at < START_QUIET_MS;
        contact.min = contact.max = p;
        last_pos = dir = cnt = 0; // stock: a new contact starts from position 0
    }
    contact.last = now;
    if (p < contact.min) contact.min = p;
    if (p > contact.max) contact.max = p;
    slide(p);
}

/* ---- receiving ---- */

static uint8_t  rx_state, rx_type, rx_data;
static uint32_t rx_at;

static void answer(void) {
#if TOUCH_MODE >= 2
    static const uint8_t ok[3] = {'a', '\r', '\n'};
    if (write(ok, 3)) n_answers++;
#endif
}

static void frame(uint8_t type, uint8_t data, uint8_t end, uint32_t now) {
    last_type = type;
    last_data = data;
    if (type == T_ACK) {
        if (data == '\r' && end == END_NL) {
            n_acks++;
            if (cmd_state == CMD_WAITING) cmd_state = CMD_ACKED;
        } else {
            n_errors++;
        }
        return;
    }
    answer(); // stock answers every 'f' and 0x80 frame
    if (type == T_CHIP) {
        n_chip++;
    } else if (data < POS_MIN || data > POS_MAX) {
        n_bad_pos++;
        contact.no_tap = true;
    } else {
        n_pos++;
        position(data, now);
    }
}

static void begin(uint8_t b) {
    if (b == T_POS || b == T_ACK || b == T_CHIP) {
        rx_type  = b;
        rx_state = 1;
    } else {
        n_errors++;
    }
}

// Stock's parser (0x08002F80) with two changes: a frame cut off for FRAME_GAP_MS
// is dropped, and a wrong end byte is looked at again as the start of a frame.
static void rx_byte(uint8_t b, uint32_t now) {
    if (rx_state && now - rx_at > FRAME_GAP_MS) {
        n_errors++;
        rx_state = 0;
    }
    rx_at = now;
    switch (rx_state) {
        case 0:
            begin(b);
            break;
        case 1:
            rx_data  = b;
            rx_state = 2;
            break;
        default:
            rx_state = 0;
            if (b == END_E || b == END_NL) {
                frame(rx_type, rx_data, b, now);
            } else {
                n_errors++;
                begin(b);
            }
    }
}

/* ---- the rest of the keyboard ---- */

void touch_init(void) {
    static bool once;
    if (once) return;
    once       = true;
    started_at = timer_read32();
    chEvtRegisterMaskWithFlags(chnGetEventSource(&SD1), &line, EVENT_MASK(7), SD_FRAMING_ERROR | SD_OVERRUN_ERROR | SD_PARITY_ERROR | SD_BREAK_DETECTED);
    uart_on();
    command(CMD_ON); // stock 0x08005254: 80 00 65 (80 FF 65 if the bar was off)
}

void touch_task(void) {
    if (power != PWR_AWAKE && timer_elapsed32(sleep_call_at) > SLEEP_CALLS_MS) touch_wake();
    if (power == PWR_PARKED) return;
    uint32_t now = timer_read32();
    for (uint8_t i = 0; i < BYTES_PER_TASK; i++) {
        msg_t c = sdGetTimeout(&SD1, TIME_IMMEDIATE);
        if (c < 0) break;
        rx_byte((uint8_t)c, now);
    }
    if (chEvtGetAndClearFlags(&line)) n_line++;
    if (contact.active && timer_elapsed32(contact.last) > CONTACT_GAP_MS) end_contact();
    cmd_task();
}

bool touch_process_record(uint16_t keycode, bool pressed) {
    if (keycode != TOUCH_TOGG) return true;
    if (pressed) {
        enabled = !enabled;
        if (power == PWR_AWAKE) command(enabled ? CMD_ON : CMD_OFF); // stock 0x080042F8, 0x080043B4
    }
    return false;
}

bool touch_ready_to_sleep(void) {
    sleep_call_at = timer_read32();
#if TOUCH_MODE < 2
    return true; // sends nothing; deep sleep switches every interrupt but the wake lines off
#else
    if (power == PWR_PARKED) return true;
    if (power == PWR_AWAKE) {
        power       = PWR_GOING;
        sleep_since = sleep_call_at;
        command(CMD_SLEEP); // stock 0x08003990
        return false;
    }
    if (cmd_state == CMD_WAITING && timer_elapsed32(sleep_since) < SLEEP_WAIT_MS) return false;
    power          = PWR_PARKED;
    rx_state       = 0;
    contact.active = false;
    q_count        = 0;
    uart_park(); // stock: PA9 and PA10 to inputs with pull-up
    return true;
#endif
}

void touch_wake(void) {
    if (power == PWR_AWAKE) return;
    if (power == PWR_PARKED) uart_on();
    power = PWR_AWAKE;
    command(enabled ? CMD_ON : CMD_OFF);
}

void touch_status(uint8_t *o) {
    o[0] = TOUCH_MODE;
    o[1] = enabled;
    o[2] = last_type;
    o[3] = last_data;
    put16(o + 4, n_pos);
    put16(o + 6, n_chip);
    put16(o + 8, n_acks);
    put16(o + 10, n_errors);
    put16(o + 12, n_bad_pos);
    put16(o + 14, n_up);
    put16(o + 16, n_down);
    put16(o + 18, n_taps);
    put16(o + 20, n_answers);
    put16(o + 22, n_cmds);
    o[24] = cmd_state;
    o[25] = cmd[1];
    put16(o + 26, n_line);
    o[28] = power;
    o[29] = n_dropped;
}
