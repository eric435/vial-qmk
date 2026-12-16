// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
#pragma once

#include_next <mcuconf.h>

#undef WB32_SPI_USE_QSPI
#define WB32_SPI_USE_QSPI TRUE

#undef WB32_SERIAL_USE_UART3
#define WB32_SERIAL_USE_UART3 TRUE

/* Touch bar (touch.c). Same rank as the radio's UART3, below the hang timer (8). */
#undef WB32_SERIAL_USE_UART1
#define WB32_SERIAL_USE_UART1 TRUE
#undef WB32_SERIAL_UART1_PRIORITY
#define WB32_SERIAL_UART1_PRIORITY 12

/* Key backlight. Its interrupt comes 66,000 times a second, so it ranks below all
 * others: if it ever hogs the CPU, the hang timer (8) still gets through to DFU. */
#undef WB32_GPT_USE_TIM3
#define WB32_GPT_USE_TIM3 TRUE
#undef WB32_GPT_TIM3_IRQ_PRIORITY
#define WB32_GPT_TIM3_IRQ_PRIORITY 14

/* Battery light */
#undef WB32_PWM_USE_TIM1
#define WB32_PWM_USE_TIM1 TRUE
#undef WB32_PWM_USE_TIM4
#define WB32_PWM_USE_TIM4 TRUE
