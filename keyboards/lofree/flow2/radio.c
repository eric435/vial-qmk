// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// Driver for the Flow 2's radio module, which does both Bluetooth and 2.4 GHz.
//
// Packets and sequences were measured on the stock firmware (docs/WIRELESS.md).
// Command names follow emolitor/qmk_modules westberry_wireless
// (GPL-2.0), written for another module with the same protocol.
//
// Everything runs in the main loop. The UART's own buffers are interrupt driven.
#include <string.h>
#include <ch.h>
#include <hal.h>
#include "quantum.h"
#include "bluetooth.h"
#include "host_driver.h"
#include "uart.h"
#include "radio.h"

#define QUEUE_LEN 40
#define PACKET_MAX 31
#define RX_GAP_MS 50          // a packet that stops halfway is dropped after this
#define BACKLOG 8             // more than this waiting: the module has stopped answering
#define RETRIES 40            // as stock
#define CONNECT_MS 10000      // as stock: give up, wait for a key
#define PAIR_MS 60000         // as stock
#define BATTERY_MS 1000       // as stock
#define RAW_MAX 64

enum {
    TX_KEYS = 0xA1, TX_NKRO, TX_CONSUMER, TX_SYSTEM, TX_CTRL = 0xA6, TX_BATTERY_CTRL, TX_MOUSE, TX_NAME, TX_IDENTITY, TX_MAKER, TX_PRODUCT, TX_USB_ID,
    CTRL_USB = 0x11, CTRL_2G4 = 0x30, CTRL_BT1, CTRL_BT5 = 0x35, CTRL_PAIR = 0x51, CTRL_FORGET, CTRL_ASK_BATTERY, CTRL_BT_SLEEP_ON = 0x55, CTRL_2G4_SLEEP_ON = 0x57, CTRL_ASK_VERSION = 0x70,
    CTRL_AFTER_BT = 0x9E, CTRL_AFTER_2G4 = 0xFF, // purpose unknown; stock sends them
    RX_LEDS = 0x5A, RX_LINK, RX_BATTERY, RX_VERSION, RX_OTHER, RX_HOST = 0x60, RX_ACK, RX_IDENTITY = 0xAA, RX_RAW = 0xAF,
};

extern host_driver_t chibios_driver; // USB

/* ---- sending ---- */

typedef struct {
    uint8_t len;
    uint8_t data[PACKET_MAX];
} packet_t;

static packet_t queue[QUEUE_LEN];
static uint8_t  head, count;
static bool     waiting, acked;
static uint8_t  tries;
static uint32_t sent_at;
static uint32_t traffic_at; // last byte in or out
static bool     slept;      // since the module was last told which device to use
static uint16_t n_sent, n_resent, n_lost; // for radio_status()

static uint8_t last_keys[8], last_nkro[14]; // newest state, for resending
static bool    resend_keys, resend_nkro;
static bool    stale; // keys changed while not connected: the device may hold an old state

// Never waits: QMK's uart_transmit() blocks for good when the UART stops, and the
// keyboard must keep working without its radio. A cut packet is simply resent.
static void write(const uint8_t *data, uint8_t len) {
    traffic_at = timer_read32();
    chnWriteTimeout(&SD3, data, len, TIME_IMMEDIATE);
}

static uint8_t sum(const uint8_t *p, uint8_t n) {
    uint8_t s = 0;
    while (n--) s += *p++;
    return s;
}

static bool put(const uint8_t *body, uint8_t len) {
    if (count == QUEUE_LEN || len >= PACKET_MAX) return false;
    packet_t *p = &queue[(head + count) % QUEUE_LEN];
    memcpy(p->data, body, len);
    p->data[len] = sum(body, len);
    p->len       = len + 1;
    count++;
    return true;
}

static void control(uint8_t cmd) {
    put((uint8_t[]){TX_CTRL, cmd}, 2);
}

static void put_keys(void) {
    uint8_t b[9] = {TX_KEYS};
    memcpy(b + 1, last_keys, 8);
    resend_keys = !put(b, sizeof(b));
}

static void put_nkro(void) {
    uint8_t b[15] = {TX_NKRO};
    memcpy(b + 1, last_nkro, 14);
    resend_nkro = !put(b, sizeof(b));
}

/* ---- link state ---- */

static uint8_t      device;  // what we want
static uint8_t      active;  // what the module was last told; its state messages are about this one
static radio_link_t link;
static bool         trying;  // connecting or pairing; false and not connected = waiting for a key
static uint32_t     trying_since, trying_ms;
static enum { PAIR_NO, PAIR_ASKED, PAIR_STARTED } pairing; // STARTED: the module has confirmed it
static uint8_t      leds, version, battery = 0xFF;
static uint8_t      battery_before = 0xFF; // the report before the last one
static bool         gave_up_pairing;       // pairing ended without a connection
static bool         stopped;               // radio_stop(): told "use USB", no battery polls
static bool         idle;
static uint32_t     battery_asked;
static bool         identity_due;
static uint32_t     identity_since, identity_ms;
static uint8_t      charge, version_asks;

uint8_t radio_device(void) { return device; }
uint8_t radio_battery(void) { return battery; }

// Two reports in a row, both a real percentage: the higher one. The first report
// after a start can't decide anything on its own, and a lone glitch (0, say) can't
// either.
uint8_t radio_battery_checked(void) {
    if (battery > 100 || battery_before > 100) return 0xFF;
    return battery > battery_before ? battery : battery_before;
}

bool radio_pairing_gave_up(void) { return gave_up_pairing; }
bool radio_stopped(void) { return stopped; }

void radio_stop(void) {
    if (stopped || device == RADIO_NONE) return;
    stopped         = true;
    trying          = false;
    pairing         = PAIR_NO;
    link            = LINK_DOWN;
    gave_up_pairing = false;
    control(CTRL_USB); // as stock before a low-battery sleep (0x08002850)
}

radio_activity_t radio_activity(void) {
    if (device == RADIO_NONE) return RADIO_QUIET;
    if (link == LINK_CONNECTED) return RADIO_CONNECTED;
    return pairing ? RADIO_PAIRING : trying ? RADIO_SEARCHING : RADIO_QUIET;
}

void radio_status(uint8_t out[RADIO_STATUS_LEN]) {
    const uint8_t s[RADIO_STATUS_LEN] = {device, link, battery, charge, version, leds, count, n_sent, n_sent >> 8, n_resent, n_resent >> 8, n_lost, n_lost >> 8};
    memcpy(out, s, sizeof(s));
}

// The Bluetooth name each board's stock gives (docs/VARIANTS.md). 16 characters at most.
#ifndef FLOW2_BT_NAME
#    define FLOW2_BT_NAME "Flow2-100@Lofree"
#endif
_Static_assert(sizeof(FLOW2_BT_NAME) - 1 <= 16, "the name packet below holds 16 characters");
static const char name_bt[] = FLOW2_BT_NAME, name_bt4[] = "Flow2@Lofree BT4", name_bt5[] = "Flow2@Lofree BT5";

// The module stopped answering and packets piled up. Old key presses must not come
// out late, and the commands that follow must fit: keep only the packet on its way.
static void drop_backlog(void) {
    if (count <= BACKLOG) return;
    count = waiting ? 1 : 0;
    if (device != RADIO_NONE) {
        put_keys();
        put_nkro();
        put((uint8_t[]){TX_CONSUMER, 0, 0}, 3);
        put((uint8_t[]){TX_SYSTEM, 0}, 2);
    }
    if (charge) control(charge);
}

void radio_forced_pairing(void) {
    control(0x62);
}

void radio_select(uint8_t dev, bool pair) {
    drop_backlog();
    slept           = false;
    stopped         = false;
    gave_up_pairing = false;
    pairing      = pair ? PAIR_ASKED : PAIR_NO;
    device       = dev;
    link         = LINK_DISCONNECTED;
    leds         = 0;
    identity_due = false;
    trying       = dev != RADIO_NONE;
    trying_since = timer_read32();
    trying_ms    = pair ? PAIR_MS : CONNECT_MS;

    if (dev == RADIO_NONE) {
        control(CTRL_USB);
    } else if (dev == RADIO_2G4) {
        control(CTRL_2G4);
        if (pair) { // what the dongle shows the computer, same bytes as stock
            static const uint8_t product[] = {TX_PRODUCT, 24, 'F', 0, 'l', 0, 'o', 0, 'w', 0, '2', 0, '@', 0, 'L', 0, 'o', 0, 'f', 0, 'r', 0, 'e', 0, 'e', 0};
            put((uint8_t[]){TX_MAKER, 2, ' ', 0}, 4);
            put(product, sizeof(product));
            put((uint8_t[]){TX_USB_ID, VENDOR_ID & 0xFF, VENDOR_ID >> 8, PRODUCT_ID & 0xFF, PRODUCT_ID >> 8}, 5);
            control(CTRL_FORGET);
            control(CTRL_PAIR);
        }
        control(CTRL_AFTER_2G4);
    } else {
        control(CTRL_2G4 + dev);
        if (pair) {
            const char *name = dev == RADIO_BT4 ? name_bt4 : dev == RADIO_BT5 ? name_bt5 : name_bt;
            if (sizeof(name_bt) - 1 == 16) { // every name 16 long: the code tested on the Mac 100-key board
                uint8_t b[18] = {TX_NAME, 16};
                memcpy(b + 2, name, 16);
                control(CTRL_FORGET);
                put(b, sizeof(b));
            } else { // as stock: the length, then the name without its end (v14 84-key, 0x0800D22E)
                uint8_t len   = name == name_bt ? sizeof(name_bt) - 1 : 16;
                uint8_t b[18] = {TX_NAME, len};
                memcpy(b + 2, name, len);
                control(CTRL_FORGET);
                put(b, len + 2);
            }
            control(CTRL_PAIR);
        }
        control(CTRL_AFTER_BT);
    }
}

// Stock tells the radio which base layer is in use: A7 80 on the Mac layers (and at
// every start), A7 81 after switching to the Windows ones (stock 100-key v14,
// 0x080046C0 and 0x080050DE; the same code is in the Mac board's stock). What the
// radio does with it isn't decoded. Only the variants with Windows layers send 81.
#ifdef FLOW2_WIN_LAYER
static bool os_win, started;
#    define OS_BYTE (os_win ? 0x81 : 0x80)

void radio_os(bool win) {
    if (win == os_win) return;
    os_win = win;
    if (started) put((uint8_t[]){TX_BATTERY_CTRL, OS_BYTE}, 2); // before the start: radio_start() sends it
}
#else
#    define OS_BYTE 0x80
#endif

void radio_start(void) {
    control(CTRL_BT_SLEEP_ON);
    control(CTRL_2G4_SLEEP_ON);
    put((uint8_t[]){TX_BATTERY_CTRL, OS_BYTE}, 2);
#ifdef FLOW2_WIN_LAYER
    started = true;
#endif
}

void radio_key_pressed(void) {
    if (device == RADIO_NONE) return;
    if (link != LINK_CONNECTED && !trying) {
        radio_select(device, false);
    } else if (link == LINK_CONNECTED && slept) {
        // As stock: name the device again after a sleep, in case the module lost
        // it meanwhile. If it did, its reply corrects our link state.
        slept = false;
        control(CTRL_2G4 + (device == RADIO_2G4 ? 0 : device));
        control(device == RADIO_2G4 ? CTRL_AFTER_2G4 : CTRL_AFTER_BT);
    }
}

void radio_set_idle(bool now_idle) { idle = now_idle; }

void radio_set_charge(radio_charge_t now) {
    if (charge == now) return;
    charge = now;
    control(now);
}

// Stock sends this once per connection. The module never answered it and works
// without it, but a longer timer in the module isn't ruled out.
static void send_identity(void) {
    uint8_t        b[17] = {TX_IDENTITY}, crc = 0;
    const uint8_t *uid = (const uint8_t *)0x1FFFF204;
    uint32_t       now = timer_read32();
    memcpy(b + 13, &now, 4);
    for (uint8_t i = 13; i < 17; i++) {
        crc ^= b[i];
        for (uint8_t k = 0; k < 8; k++) crc = crc & 0x80 ? crc << 1 ^ 0x19 : crc << 1;
    }
    for (uint8_t i = 0; i < 12; i++) b[1 + i] = uid[i] + crc + 0x19;
    put(b, sizeof(b));
}

static void link_task(void) {
    if (trying && timer_elapsed32(trying_since) >= trying_ms) {
        bool was_pairing = pairing != PAIR_NO;
        trying           = false;
        pairing          = PAIR_NO;
        if (link != LINK_CONNECTED) {
            // Give up, as stock does before it sleeps. The next key press tries again.
            link            = LINK_DOWN;
            gave_up_pairing = was_pairing;
            control(CTRL_USB);
        }
    }
    if (link == LINK_CONNECTED && identity_due && !count && timer_elapsed32(identity_since) >= identity_ms) {
        identity_due = false;
        send_identity();
    }
    if (device != RADIO_NONE && !idle && !stopped && !count && version && timer_elapsed32(battery_asked) >= BATTERY_MS) {
        battery_asked = timer_read32();
        control(CTRL_ASK_BATTERY);
    }
    if (!version && !count && version_asks < 10) {
        version_asks++;
        control(CTRL_ASK_VERSION);
    }
}

/* ---- receiving ---- */

static void set_link(uint8_t msg) {
    if (device == RADIO_NONE || active != device) return; // about the previous device
    switch (msg) {
        case 0x31:
            link = LINK_PAIRING;
            if (pairing) pairing = PAIR_STARTED;
            break;
        case 0x32:
            if (!trying) break; // already connected, or we gave up and "use USB" is on its way
            link = LINK_CONNECTED;
            // Before the module confirms pairing this can still be the old connection,
            // which "forget" is about to end. Keep the pairing window open.
            if (pairing != PAIR_ASKED) {
                trying  = false;
                pairing = PAIR_NO;
            }
            if (stale) resend_keys = resend_nkro = true;
            stale          = false;
            identity_due   = true;
            identity_since = timer_read32();
            identity_ms    = 1000 + (identity_since * 2654435761u >> 8) % 20000;
            break;
        case 0x33:
            if (link == LINK_CONNECTED && !pairing) {
                radio_select(device, false); // lost it: look for it again, as stock does
            } else {
                link = LINK_DISCONNECTED;
            }
            break;
        case 0x36:
            link = LINK_REJECTED;
            break;
        case 0x37:
            link = LINK_UNPAIRED;
            break;
    }
}

static uint8_t  rx[RAW_MAX + 4];
static uint8_t  rx_len;
static uint32_t rx_at;

// Length of the packet that starts at rx[0]. 0 = can't start a packet, 0xFF = not known yet.
static uint8_t rx_need(void) {
    switch (rx[0]) {
        case RX_LEDS ... RX_OTHER:
        case RX_HOST:
        case RX_ACK:
            return 3;
        case RX_IDENTITY:
            return 18;
        case RX_RAW:
            if (rx_len >= 2 && rx[1] != 0x60) return 0;
            if (rx_len < 3) return 0xFF;
            return rx[2] <= RAW_MAX ? rx[2] + 4 : 0;
    }
    return 0;
}

static void received(uint8_t n) {
    write((const uint8_t[]){RX_ACK, 0x0D, 0x0A}, 3);
    switch (rx[0]) {
        case RX_LEDS:
            leds = rx[1];
            break;
        case RX_LINK:
            set_link(rx[1]);
            break;
        case RX_BATTERY:
            battery_before = battery;
            battery        = rx[1];
            break;
        case RX_VERSION:
            version = rx[1];
            break;
        // RX_HOST (computer asleep/awake), RX_IDENTITY and RX_RAW (VIA through the
        // dongle) are acknowledged and not used.
    }
}

static void rx_byte(uint8_t byte) {
    rx[rx_len++] = byte;
    while (rx_len) {
        uint8_t need = rx_need();
        if (need == 0xFF || need > rx_len) return; // wait for more
        uint8_t used = 1;                          // not a packet: look for one from the next byte on
        if (need) {
            if (rx[0] == RX_ACK) {
                if (rx[1] == 0x0D && rx[2] == 0x0A) {
                    used = 3;
                    if (waiting) acked = true;
                }
            } else if (sum(rx, need - 1) == rx[need - 1]) {
                used = need;
                received(need);
            }
        }
        rx_len -= used;
        memmove(rx, rx + used, rx_len);
    }
}

/* ---- main loop ---- */

static void transmit(void) {
    n_sent++;
    packet_t *p = &queue[head];
    if (p->data[0] == TX_CTRL) {
        uint8_t c = p->data[1];
        if (c == CTRL_USB) active = RADIO_NONE;
        if (c == CTRL_2G4) active = RADIO_2G4;
        if (c >= CTRL_BT1 && c <= CTRL_BT5) active = c - CTRL_2G4;
    }
    write(p->data, p->len);
    waiting = true;
    acked   = false;
    sent_at = timer_read32();
}

static void tx_task(void) {
    if (waiting) {
        const packet_t *p    = &queue[head];
        bool            hid  = p->data[0] == TX_MOUSE || p->data[0] < TX_CTRL;
        uint8_t         most = p->data[0] == TX_CTRL && p->data[1] == CTRL_ASK_BATTERY ? 1 : RETRIES;
        if (!acked) {
            if (timer_elapsed32(sent_at) <= (hid ? 5 : 10)) return;
            if (++tries <= most) {
                n_resent++;
                transmit();
                return;
            }
            n_lost++;
            // Given up. A lost release would leave a key stuck on the computer.
            if (link == LINK_CONNECTED && p->data[0] == TX_KEYS) resend_keys = true;
            if (link == LINK_CONNECTED && p->data[0] == TX_NKRO) resend_nkro = true;
        }
        waiting = false;
        tries   = 0;
        head    = (head + 1) % QUEUE_LEN;
        count--;
    }
    if (count < QUEUE_LEN / 2) {
        if (resend_keys) put_keys();
        if (resend_nkro) put_nkro();
    }
    if (count) transmit();
}

void radio_task(void) {
    if (rx_len && timer_elapsed32(rx_at) > RX_GAP_MS) rx_len = 0;
    while (uart_available()) {
        rx_at = traffic_at = timer_read32();
        rx_byte(uart_read());
    }
    link_task();
    tx_task();
}

bool radio_can_sleep(void) { return !count && !trying && !rx_len && !uart_available() && timer_elapsed32(traffic_at) >= 200; }

// For the way into DFU, where the main loop won't run again: without this the
// computer keeps the held keys down. Never blocks on the UART.
void radio_release_now(void) {
    static const uint8_t keys[10] = {TX_KEYS, [9] = TX_KEYS}, nkro[16] = {TX_NKRO, [15] = TX_NKRO}, usb[3] = {TX_CTRL, CTRL_USB, TX_CTRL + CTRL_USB};
    if (device == RADIO_NONE) return;
    for (uint8_t i = 0; i < 3; i++) {
        write(keys, sizeof(keys));
        write(nkro, sizeof(nkro));
        wait_ms(10);
    }
    write(usb, sizeof(usb));
    wait_ms(10);
}

/* ---- QMK's Bluetooth interface (used for 2.4 GHz too) ---- */

void bluetooth_init(void) {
    uart_init(115200);
    control(CTRL_ASK_VERSION);
}

void bluetooth_task(void) { radio_task(); }
bool bluetooth_is_connected(void) { return link == LINK_CONNECTED; }
bool bluetooth_can_send_nkro(void) { return true; }
uint8_t bluetooth_keyboard_leds(void) { return link == LINK_CONNECTED ? leds : 0; }

void bluetooth_send_keyboard(report_keyboard_t *report) {
    last_keys[0] = report->mods;
    last_keys[1] = 0;
    memcpy(last_keys + 2, report->keys, 6);
    if (link != LINK_CONNECTED) stale = true;
    put_keys();
}

// As stock: the first six keys go in the normal report, the rest in the bitmap.
void bluetooth_send_nkro(report_nkro_t *report) {
    uint8_t keys[8], extra[14] = {0}, down[NKRO_REPORT_BITS];
    memcpy(keys, last_keys, 8);
    memcpy(down, report->bits, sizeof(down));
    keys[0] = report->mods;
    for (uint8_t i = 2; i < 8; i++) {
        uint8_t k = keys[i];
        if (k / 8 < NKRO_REPORT_BITS && down[k / 8] & 1 << k % 8) {
            down[k / 8] &= ~(1 << k % 8);
        } else {
            keys[i] = 0;
        }
    }
    for (uint16_t k = 1; k < NKRO_REPORT_BITS * 8; k++) {
        if (!(down[k / 8] & 1 << k % 8)) continue;
        uint8_t i = 2;
        while (i < 8 && keys[i]) i++;
        if (i < 8) {
            keys[i] = k;
        } else if (k / 8 < sizeof(extra)) {
            extra[k / 8] |= 1 << k % 8;
        }
    }
    if (link != LINK_CONNECTED) stale = true;
    if (memcmp(keys, last_keys, 8)) {
        memcpy(last_keys, keys, 8);
        put_keys();
    }
    if (memcmp(extra, last_nkro, 14)) {
        memcpy(last_nkro, extra, 14);
        put_nkro();
    }
}

void bluetooth_send_mouse(report_mouse_t *report) {
    put((uint8_t[]){TX_MOUSE, report->buttons, report->x, report->y, report->h, report->v}, 6);
}

void bluetooth_send_consumer(uint16_t usage) {
    put((uint8_t[]){TX_CONSUMER, usage & 0xFF, usage >> 8}, 3);
}

void bluetooth_send_system(uint16_t usage) { // 0x81 power, 0x82 sleep, 0x83 wake
    put((uint8_t[]){TX_SYSTEM, usage >= 0x81 && usage <= 0x83 ? 1 << (usage - 0x81) : 0}, 2);
}

// Raw HID (Vial, the status page) always goes over the cable, never through the radio.
#ifdef RAW_ENABLE // the default keymaps have no raw HID, and the driver no such field
void bluetooth_send_raw_hid(uint8_t *data, uint8_t length) { chibios_driver.send_raw_hid(data, length); }
#endif
