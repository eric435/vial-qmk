# Lofree Flow 2

*A low-profile wireless keyboard with a touch bar. An unofficial community port, not affiliated with Lofree.*

* Keyboard Maintainer: [eric435](https://github.com/eric435)
* Hardware Supported: Lofree Flow 2 with the WB32FQ95 MCU, in the variants below
* Hardware Availability: [lofree.co](https://www.lofree.co)

| Variant | Board | Stock USB ID | Status |
|---|---|---|---|
| `mac_100` | 100 keys, Mac layout (OE926) | `388d:0027` | Tested on one keyboard |
| `win_100` | 100 keys, Windows layout | `388d:0003` | Builds; never run on a keyboard |
| `win_84` | 84 keys, Windows layout | `388d:0002` | Builds; never run on a keyboard |
| `win_68` | 68 keys, Windows layout | `388d:0001` | Builds; never run on a keyboard |

**Testers are welcome**, for every Flow 2: follow the [testing guide](https://github.com/eric435/lofree-flow2-vial/blob/main/docs/TESTING.md). Its first stage only reads the keyboard. Report results and problems in the [lofree-flow2-vial issues](https://github.com/eric435/lofree-flow2-vial/issues/new/choose); this fork doesn't take issues.

Make example for this keyboard (after setting up your build environment):

    make lofree/flow2/mac_100:vial

See the [build environment setup](https://docs.qmk.fm/#/getting_started_build_tools) and the [make instructions](https://docs.qmk.fm/#/getting_started_make_guide) for more information. Brand new to QMK? Start with our [Complete Newbs Guide](https://docs.qmk.fm/#/newbs).

## Before you flash

**Don't use `make ...:flash` or `qmk flash`.** The keyboard has no reset button, and the bootloader can only be reached through the running firmware. An image for the wrong variant can leave it with no way back short of a debug probe. `:flash` neither backs up the stock firmware nor checks the board.

Use `flow2.py` from the [lofree-flow2-vial](https://github.com/eric435/lofree-flow2-vial) repository instead, and follow its [flashing guide](https://github.com/eric435/lofree-flow2-vial/blob/main/docs/FLASHING.md). It backs up the stock firmware, refuses an image for another board, and reads back every write before it restarts the keyboard. It needs images padded to whole 256-byte pages, which that repository's `build.sh` makes and a plain `make` does not. The tested `mac_100` image is in its [releases](https://github.com/eric435/lofree-flow2-vial/releases).

If a write is interrupted, leave the cable in and the slider alone, and write again.

## Bootloader

Put the slider on **wired** with the cable in. Then enter the bootloader in one of 3 ways:

* **Keycode in layout**: press Fn + Left Shift + Esc (`QK_BOOT`)
* **Fixed shortcut**: hold Esc + Left Shift for 2 seconds. It works with any keymap
* **Bootmagic reset**: unplug the cable, wait 10 seconds, then hold Esc while plugging it in. This also erases the saved settings

Leave the bootloader without flashing: `wb32-dfu-updater_cli --reset`

## Notes

* This folder is a copy. The source is developed in [lofree-flow2-vial](https://github.com/eric435/lofree-flow2-vial), so make changes there first.
* Vial works over the cable only.
* Vial resets the saved keymap after every new build. Save the layout in Vial before flashing.
* The `docs/*.md` and `tools/` files that comments in the source mention are in the [lofree-flow2-vial](https://github.com/eric435/lofree-flow2-vial) repository.
