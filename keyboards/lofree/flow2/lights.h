// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// Key backlight, lock lights, battery light and radio light. Pins and patterns
// are stock's: see "Lights" in docs/HARDWARE.md.
#pragma once

#include <stdbool.h>
#include "radio.h"

void lights_init(void);
void lights_attach(void); // connect the battery light to its timers
// awake: false turns everything off except the charging light.
// charge: what the charger reports. battery: %, or 0xFF when not known.
void lights_task(bool awake, radio_charge_t charge, uint8_t battery);
void lights_mode(int8_t direction); // off, steady, breathing
void lights_flash(void); // three flashes of the key backlight, whatever its mode: a setting was taken
