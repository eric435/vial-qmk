// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
#pragma once

/* Settings live on the SPI flash. Stock uses block 0 (it erases address 0), so
 * use block 1 and leave the stock settings alone. */
#define SPI_DRIVER SPIDQ
#define SPI_SCK_PIN B3
#define SPI_MISO_PIN B4
#define SPI_MOSI_PIN B5
#define SPI_MOSI_PAL_MODE 5
#define EXTERNAL_FLASH_SPI_SLAVE_SELECT_PIN C12
#define WEAR_LEVELING_EXTERNAL_FLASH_BLOCK_OFFSET 1

/* Column lines rise slowly through a weak pull-up; stock's 2 us was too short. */
#define MATRIX_IO_DELAY 30

/* Ways back to DFU that don't need the keymap. See flow2.c. */
#define FLOW2_HATCH_MS 2000
#define FLOW2_HANG_MS 10000
/* How long a DFU shortcut pressed on battery waits for the cable before it enters the
 * bootloader anyway: passes of the loop in bootloader_jump(), which runs with interrupts
 * off and so has no clock. A pass is 11 cycles (counted in the disassembly), so this is
 * about a minute at 72 MHz. Not timed on a keyboard. */
#define FLOW2_CABLE_WAIT_LOOPS 400000000u

/* Radio module: UART3, 115200 baud. See radio.c. */
#define UART_DRIVER SD3
#define UART_TX_PIN C10
#define UART_TX_PAL_MODE 7
#define UART_RX_PIN C11
#define UART_RX_PAL_MODE 7

/* Touch bar: its own chip on UART1 (touch.c). Its slides are encoder 0, which has
 * no pins (ENCODER_DRIVER = custom); one turn = one stock step. Each turn waits this
 * long twice (QMK's default is TAP_CODE_DELAY, 10 ms in Vial). */
#define NUM_ENCODERS 1
#define ENCODER_MAP_KEY_DELAY 5

/* Key backlight: three pins dimmed by a timer interrupt, as stock. See lights.c. */
#define BACKLIGHT_GPT_DRIVER GPTD3
#define BACKLIGHT_DEFAULT_LEVEL 3

/* lights.c decides when the lights are off. QMK would turn them off whenever USB
 * sleeps, and it always does without a cable. */
#define NO_SUSPEND_POWER_DOWN
