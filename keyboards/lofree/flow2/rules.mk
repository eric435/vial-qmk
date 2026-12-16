# SPDX-License-Identifier: GPL-2.0-or-later
UART_DRIVER_REQUIRED = yes
SRC += radio.c lights.c sleep.c blackbox.c touch.c settings.c

# Touch bar slides as encoder 0, fed by touch.c instead of pins.
ENCODER_ENABLE = yes
ENCODER_DRIVER = custom

# Touch bar stage (touch.h): 1 receive and count only, 2 also answer the chip and
# send it commands, 3 also send slides and taps to the keymap (the default: the
# stage tested on the keyboard). Set it in the environment, e.g. TOUCH_MODE=1.
TOUCH_MODE ?= 3
ifeq ($(filter $(strip $(TOUCH_MODE)),1 2 3),)
    $(error TOUCH_MODE must be 1, 2 or 3)
endif
OPT_DEFS += -DTOUCH_MODE=$(strip $(TOUCH_MODE))
