// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
#pragma once

/* Halt the CPU while it waits, as stock does (0x0800A694). */
#define CORTEX_ENABLE_WFI_IDLE TRUE

#include_next <chconf.h>
