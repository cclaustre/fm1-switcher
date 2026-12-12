# Installing Switcher

This guide fits a Seeed XIAO ESP32S3 Plus inside an M-VAVE FM-1 and sets up the library. It takes soldering on the FM-1's board, next to its LiPo battery. **At your own risk**: opening the FM-1 may void its warranty, and the mod has been built on one FM-1 so far.

Once it is done, [MANUAL.md](MANUAL.md) explains how to use the library.

---

## 1. What you need

**Parts**

| Part | Qty | Notes |
|---|---|---|
| Seeed XIAO ESP32S3 Plus | 1 | ESP32-S3 with 16 MB flash and 8 MB PSRAM. The firmware is built for this board's pins. Clones may differ: check that yours is a real XIAO ESP32S3 Plus (`esptool flash-id` reports an ESP32-S3 with 16 MB flash and 8 MB PSRAM) |
| Resistor 2.2 kΩ | 2 | Pull-ups for the USB key (D+ and D−) |
| Resistor 10 kΩ | 1 | VBUS divider, top |
| Resistor 15 kΩ | 1 | VBUS divider, bottom |
| Thin insulated wire or classic 28-30AWG wire| about 50 cm | Five wires from the FM-1's board to the XIAO |
| Kapton tape, a dab of glue | | To insulate the XIAO and hold each wire near its joint (small pads lift easily) |
| 2.4 GHz antenna, U.FL | 1 | Optional, only for the WiFi store (step 8). Fitted inside, on the XIAO's U.FL connector, in step 4 |

**Tools**

- A fine-tip soldering iron, flux, a multimeter.
- A computer with a USB-C cable, [Python](https://www.python.org/) and [esptool](https://docs.espressif.com/projects/esptool/) 5 or later (`pip install esptool`).
- [M-Flasher](https://jvitkauskas.github.io/m-apps/flasher/), in a browser that has Web MIDI (Chrome or Edge).

**Files** (from the release page)

- The chip firmware: `bootloader.bin`, `partition-table.bin`, `ota_data_initial.bin`, `fm1_usbkey.bin`.
- The launcher: `switcher.fwsc`.
- Optional, the WiFi store: `store_update.fwsc`.

To build them yourself, see [BUILD.md](BUILD.md).

---

## 2. Back up your FM-1

Before anything, save the FM-1's whole flash with M-Flasher, from a computer. Installing the launcher (step 6) replaces the firmware on the FM-1, and this backup is the way back, with your settings and sounds.

Keep the backup private: it holds your unit's settings and its firmware.

---

## 3. Flash the XIAO, before wiring it

Do this with the XIAO alone on your desk, **not yet wired** to anything.

1. Hold the XIAO's **B** (BOOT) button and plug its USB-C into the computer. Release the button.
2. Find its serial port (Windows: Device Manager, "Ports"; for example `COM5`).
3. In the folder with the four chip files, run (one line):

   ```
   esptool --chip esp32s3 -p COM5 write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB 0x0 bootloader.bin 0x8000 partition-table.bin 0x100000 ota_data_initial.bin 0x10000 fm1_usbkey.bin
   ```

4. Unplug the XIAO.

That is the only time its USB-C is used. Later chip updates go through the FM-1 (`chip_update.fwsc`, see the manual).

---

## 4. Wire it

![Wiring](../hardware/wiring.png)

**Before soldering: unplug the FM-1's LiPo and every USB cable.** Discharge yourself on a grounded metal part.

| FM-1 board | XIAO ESP32S3 Plus |
|---|---|
| **R89** = D+, the end on the USB-C side (about 0.5 Ω to the connector's D+) | **D+** pad, underside |
| **R88** = D−, the end on the USB-C side | **D−** pad, underside |
| **R32** = VBUS, the end that beeps with the connector's VBUS | **10 kΩ** → **D3** (GPIO4) → **15 kΩ** → GND |
| GND: the point next to J5's lower row (photo 3; check that it beeps with GND), or the USB-C shell | **GND** pin |
| **J5** slide switch, **centre pin** of either row (its two rows of three pins are the same; photo 3 uses the lower row). The battery after the power switch: 0 V when the FM-1 is off | **BAT+** pad, underside |

And on the XIAO itself:

- **D0** (GPIO1) → 2.2 kΩ → D+.
- **D1** (GPIO2) → 2.2 kΩ → D−.
- Leave **5V / VUSB**, **3V3** and **BAT−** unconnected.

Rules that protect the FM-1 and its battery:

- **R32 (VBUS) goes to the XIAO only through the 10 kΩ / 15 kΩ divider.** Never to BAT+, never straight to a XIAO pin.
- **Never plug the XIAO's own USB-C while it is wired.** Its charger would feed the FM-1's battery.
- The XIAO is powered from J5's centre pin, so it runs only while the FM-1 is switched on.

Place the XIAO flat where it fits without pressing on anything, insulated with Kapton on both faces. Fix each wire near its joint with glue or Kapton.

**The antenna (optional, only for the WiFi store).** If you want the store (step 8), fit the antenna now, before you close the case: clip it on the XIAO's U.FL connector and lay it flat where it presses on nothing. On the prototype, it lies flat against the FM-1's board and passes under the battery's wire, not glued. Without the store, leave the connector free: the library works the same, and the chip never turns its radio on.

**Photos of the prototype**

D+ and D− are on the component side, next to the USB-C. Their wires go through the board's slots to the battery side, where the XIAO sits.

![Component side: the D+ and D− points](../hardware/photos/photo1_dplus_dminus.jpg)

![Component side, wired](../hardware/photos/photo2_dplus_dminus_wired.jpg)

VBUS, BAT+ and GND are on the battery side.

![Battery side: VBUS, BAT+ and GND](../hardware/photos/photo3_vbus_bat_gnd.jpg)

![Battery side, wired](../hardware/photos/photo4_vbus_bat_gnd_wired.jpg)

The XIAO lies underside up on Kapton, between the USB-C and the battery connector.

![Overview](../hardware/photos/photo5_overview.jpg)

![The XIAO, underside](../hardware/photos/photo6_xiao.jpg)

**Checks before closing** (multimeter, battery still unplugged):

- No short between BAT+ and GND, nor between D+, D− and GND.
- D+ on the XIAO beeps with the USB-C connector's D+, and D− with its D−.
- No solder bridge on any joint, on the FM-1 or on the XIAO.

---

## 5. Close and test the FM-1

1. Plug the LiPo back in and close the case.
2. Switch the FM-1 on, with no computer connected. It starts its firmware as before: the chip stays out of the way.
3. Plug it into a computer: the computer sees the FM-1 as before. Unplug it.

---

## 6. Install the launcher

1. From a computer, install `switcher.fwsc` on the FM-1 as you install any firmware (M-Flasher or the Firmware Hub).
2. Unplug the computer. The chip sees the launcher, keeps a copy, and the library opens: the screen shows **LIBRARY**, then the list.

The library is empty, and it says `No current firmware`: the launcher took the place of the firmware that was installed. That is expected.

---

## 7. Fill the library

For each firmware you want in it:

1. From a computer, install the firmware on the FM-1, as usual.
2. Unplug the computer. Switch the FM-1 off and on.
3. About 3 s after switch-on, open the library: press the lowest and the highest keys in turn, low-high three times, within 3 s.
4. Select an empty slot and press **SAVE**. The status line says `Stored in n (X KB)`.

To keep the firmware you had before the mod, with its settings: restore your backup with M-Flasher (step 2), then do steps 2 to 4.

Some firmwares do not send their keys over USB: open the library with three quick power-ons instead (on, off within 3 s, twice, then on). See the manual.

---

## 8. Optional: the WiFi store

The store installs firmwares from a catalogue over WiFi, from the FM-1 itself. It is a separate program for the chip; without it, the chip never turns its radio on.

1. The antenna must be on the XIAO's U.FL connector (fitted in step 4). Without an antenna, stop here: the library works the same, and the chip never turns its radio on. The manual's "The antenna is optional" covers both setups.
2. From a computer, install `store_update.fwsc` on the FM-1, then unplug the computer and switch the FM-1 off and on, as for a chip update (below). The FM-1 shows **STORE UPDATE** while the chip takes the program.
3. In the library, press **LFO**. The manual explains how to join your WiFi and install firmwares.

---

## Updates

- **Launcher**: install a new `switcher.fwsc` from a computer, then unplug it. The chip keeps the new one.
- **Chip firmware**: install `chip_update.fwsc` from a computer, then unplug it and switch the FM-1 off and on. The FM-1 shows the update; the screen then says `Chip up to date` and the library opens. If the new chip firmware fails to start, the chip goes back to its previous one by itself.

## Going back to stock

The chip never writes the FM-1's boot area (0x0–0x3FFF) or its factory sector (0xFF000 and up), so M-Flasher can always restore a backup or install the stock firmware, mod or no mod.

## When something goes wrong

The manual's troubleshooting table, and the chip's log (**FX** in the library), cover the usual cases. The chip firmware's own notes, with every detail, are in [`tests/usbkey-s3/README.md`](../tests/usbkey-s3/README.md).
