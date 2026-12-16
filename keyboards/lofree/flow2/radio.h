// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// The Flow 2's radio module (Freqchip FR8003A on UART3). See docs/WIRELESS.md.
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Device numbers as stock uses them.
enum { RADIO_NONE = 0, RADIO_BT1 = 1, RADIO_BT2, RADIO_BT3, RADIO_BT4, RADIO_BT5, RADIO_2G4 = 6 };

typedef enum { LINK_DOWN = 0, LINK_PAIRING, LINK_CONNECTED, LINK_DISCONNECTED, LINK_REJECTED, LINK_UNPAIRED } radio_link_t;
typedef enum { CHARGE_UNKNOWN = 0, CHARGE_CHARGING = 0x64, CHARGE_UNPLUGGED = 0x65, CHARGE_FULL = 0x66 } radio_charge_t;

void         radio_select(uint8_t dev, bool pair); // RADIO_NONE: wired or off
void         radio_start(void);                    // once, after the first radio_select()
void         radio_os(bool win);                   // only with FLOW2_WIN_LAYER: the base layer changed (A7 80 / A7 81)
void         radio_key_pressed(void);              // reconnects if the link was given up
void         radio_set_idle(bool idle);            // idle: stop asking for the battery level
void         radio_set_charge(radio_charge_t charge);
void         radio_release_now(void); // let go of all keys without waiting for the main loop
void         radio_task(void);
bool         radio_can_sleep(void); // nothing to send, nothing arriving, not connecting
uint8_t      radio_device(void);
uint8_t      radio_battery(void); // %, 0xFF = not known (the last report, as it came)
uint8_t      radio_battery_checked(void); // %: the higher of the last two reports; 0xFF unless both are 0-100
bool         radio_pairing_gave_up(void); // pairing timed out without a connection; cleared by radio_select()
void         radio_forced_pairing(void);  // stock's A6 62 (other Westberry boards call it "forced pairing, for factory use"); effect not known
void         radio_stop(void);            // drop the link ("use USB", as stock before a low-battery sleep)
bool         radio_stopped(void);         // since radio_stop(), until the next radio_select()

typedef enum { RADIO_QUIET = 0, RADIO_SEARCHING, RADIO_PAIRING, RADIO_CONNECTED } radio_activity_t;
radio_activity_t radio_activity(void);

// Device, link, battery % (0xFF = not known), charge, module version, lock
// lights, packets waiting; then 16-bit packets sent, resent, given up on.
#define RADIO_STATUS_LEN 13
void radio_status(uint8_t out[RADIO_STATUS_LEN]);
