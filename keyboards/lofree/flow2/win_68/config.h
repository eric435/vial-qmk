// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
#pragma once

/* A board with Lofree's Windows layout: layers 2 and 3 are the Windows base and Fn
 * layers, and the radio is told which base layer is in use (radio.c). */
#define FLOW2_WIN_LAYER 2

/* F4 on these boards' stock is "WWW search" (the Mac board: Cmd + Space). For FN_SWAP, settings.c. */
#define FLOW2_F4 KC_WSCH

/* The Bluetooth name this board's stock gives when pairing (radio.c). */
#define FLOW2_BT_NAME "Flow2-68@Lofree"
