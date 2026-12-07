# FM-1 flash tool and firmware library (ESP32-S3 devkit)

Bench prototype of the FM-1's internal chip. It puts the FM-1 SoC (JieLi AC791N) into its mask-ROM download mode `UBOOT1.00` without any help from its firmware, reads and writes its flash through our own flash helper (`flashhelper/`, uploaded to its RAM through the ROM), and keeps a library of firmwares that the FM-1's own launcher (`launcher/launcher_app`) browses over USB-MIDI.

The boot area (0x0–0x3FFF) and the factory sector (0xFF000 and up) are never written.

Sources for the ROM entry and its USB protocol:
- `jvitkauskas/smk37-pro-backup`, `usbkey-pico/main.py`
- `kurogedelic/FM-1-transporter`, `src/recovery.c`, `src/jieli_uboot.c`
- kagaimiq, `jl-uboot-tool` (its `wl82loader.bin` blob was used until 2026-12-06, no longer) and the jielie `isp/usb/usb-key` page

## Hardware

### Final board: Seeed XIAO ESP32S3 Plus (the default build)

ESP32-S3R8 (8 MB octal PSRAM) with 16 MB flash, read with `esptool flash-id` on 2026-12-03. Pins from Seeed's "XIAO ESP32-S3 Plus" pin map (wiki.seeedstudio.com/xiao_esp32s3_getting_started).

| FM-1 side | XIAO side |
|---|---|
| D+ | **D+** pad under the board (GPIO20, shared with its USB-C) |
| D- | **D-** pad under the board (GPIO19) |
| GND | GND |
| J5 slide switch, centre pin (switched battery) | **BAT +** pad (BAT − pad = GND) |
| VBUS (only for the computer sense) | 10 kΩ → **D3** (GPIO4) → 15 kΩ → GND |

- Pull-ups: **D0** (GPIO1) → 2.2 kΩ → D+, **D1** (GPIO2) → 2.2 kΩ → D-.
- Console (bench only): **D6** = TX (GPIO43), **D7** = RX (GPIO44), 921600 baud, through a USB-UART adapter: TX, RX and GND only, never its 3.3 V.
- Leave **VUSB** unconnected, and never plug the XIAO's own USB-C while it is wired to the FM-1: its charger would feed the FM-1's battery.
- Flashing over its USB-C (unwired): hold **B** while plugging it in, then `.\build.ps1 -p COMx flash`; unplug and plug it again to start the firmware (esptool's reset does not).

### Bench devkit (`-DBOARD_DEVKIT=1`)

- ESP32-S3 devkit with 16 MB flash and 8 MB octal PSRAM (N16R8).
- A USB-C 2.0 cable to sacrifice, plugged into the FM-1: no soldering on the FM-1.
- 2 resistors of 2.2 kΩ (anything from 1.5 to 4.7 kΩ works).

| FM-1 side (USB-C cable) | ESP32-S3 side |
|---|---|
| D+ (often green) | GPIO20 |
| D- (often white) | GPIO19 |
| GND (black, plus the shield) | GND |
| VBUS (red) | **not connected, insulated** |

Switchable pull-ups: GPIO17 → 2.2 kΩ → D+, GPIO18 → 2.2 kΩ → D-.

- D+ and D- must stay on GPIO20 / GPIO19: the ESP32-S3's USB host PHY is there.
- Do not plug anything into the devkit's native USB port.
- Power and console: the devkit's "COM" / "UART" port (921600 baud). The FM-1 runs on its battery; only GND is shared.

## Build and flash (ESP-IDF 6.1, in `D:\esp` or `ESP_ROOT`)

```
.\build.ps1 build
.\build.ps1 -p COM8 flash
```

`partitions.csv`: two app slots `ota_0` (0x10000) and `ota_1` (0x110000), 960 KiB each, with `otadata` (0x100000); `fwimg` (0x200000, image for the restore mode), `current` (0x300000), `launcher` (0x400000), `slots` (0x500000, 11 MiB).

### Slot store (`main/slotstore.c`, since 2026-12-03)

- Up to 32 slots in the 11 MiB `slots` partition, cut into 4 KiB blocks (2816). A slot takes only the blocks it needs.
- Each image is stored deflated (the ESP32-S3 ROM's miniz, raw deflate), checked by inflating it again before it counts. If deflate does not help, the non-blank sectors are stored as they are ("sparse").
- The FM-1 ciphers its code in flash (JieLi SFC, as felucca-bsp `tools/fm1pkg.py` writes it: from 0x4000 on, each 32-byte block XORed with a CRC-16 keystream seeded with the chip key 0x980F and the block's address), and ciphered bytes do not compress. Before deflate, the store undoes the cipher in every sector whose byte entropy then drops, and lists those sectors in the slot's header (format "deflate-sfc"); a load ciphers them again. Since 2026-12-03 (second build of the day); slots stored before are stored again once at the next start (NVS `pack`).
- Measured on the PC with miniz built as the ROM's (`TDEFL_LESS_MEMORY 1`), whole 1 MiB dumps: Felucca 556 → 404 KiB, stock 015 596 → 420 KiB (without the cipher handling → with it). A deeper match search (`TDEFL_MAX_PROBES_MASK`) gains nothing on these. An earlier figure here (`chip_update.bin` 462 KB → 292 KiB) was measured on the plain app, not on a flash image, and was misleading.
- Each slot has a header block (name, maker, CRCs of the code, of the raw image and of the stored data, block list) with its own CRC. NVS `h0`…`h31` points at each header: writing that one value is the commit. New blocks are written and read back before it; the old ones are freed after it. A power cut at any point keeps either the old image or the new one (the PC test cuts the power at every flash operation: 1968 cut points, all pass).
- Older layout (11 raw 1 MiB slots, NVS keys `u`/`c`/`k`/`q`/`v`/`n`/`m`): the first boot of this firmware moves each old slot into the store while there is room (log: "moved to the compressed store"). A slot that does not fit yet stays readable where it was ("stays in the older layout") and its 1 MiB stays reserved. This first boot can take a while.
- Order: the launcher's SEQ (list view) moves a slot one place at a time; each step is a SWAP of two directory entries. A swap journal (NVS `swp`, one u64) is written first, so a power cut leaves the two slots swapped or not, and the next start finishes it.
- Ratings (since 2026-12-06): 0 to 3 stars, in byte 55 of the slot's header (the name field's last byte, always 0 before and never part of the name), so a rating moves with its firmware and an older chip firmware reads the header as before (it ignores the byte, and drops it if it rewrites the header). RATE rewrites the header only (one block, as RENAME). SORT puts the slots in rating order with at most 31 SWAPs, each one journaled as above; a slot of the older layout (no header) cannot be rated or sorted.
- The PC test: `tests\slotstore_test\run_test.ps1 -Zig <python.exe of a venv with the ziglang package> -Miniz <folder with miniz.c v1.14>`. For the ROM's compression ratio, use a copy of miniz.c with `#define TDEFL_LESS_MEMORY 1`. `-Apps` takes 1 MiB dumps (whole images) or app `.bin` files.

### Names

- A slot keeps the USB product and manufacturer strings its firmware gave. The launcher's EDIT renames a slot (RENAME).
- At a gesture, before the flash is read, the screen shows the name of the slot last loaded when the running firmware gives the same USB identity (product, maker, bcdDevice) as it did after that load (NVS `lastid`); else its USB name.
- The current firmware takes the name of a slot with the same code (the one last loaded first). Else its USB name, with " 2" … " 9" added when a slot holding other code has that name already (felucca-bsp firmwares all call themselves "Felucca" unless their author changed it). Else `FW-xxxx` (its fingerprint).

### Save-back

The chip remembers the slot it last loaded (NVS `last`). When the library opens again from a firmware with the same code and the FM-1's flash differs from what that slot holds (sounds, sequences, settings), the chip writes it back into that slot while the launcher boots (the flash was read for "current" just before). The launcher then says "Slot n updated". A computer seen on the FM-1's USB-C (VBUS on D3) makes the chip forget `last`: a firmware installed from a computer never goes over a slot by itself. Clearing that slot forgets it too.

### Timing and the log (2026-12-03)

- The ROM's first answer: the library waits 300 ms after the ROM enumerates (NVS `cbw`) instead of FM-1-transporter's 1500 ms. If the ROM then stays silent, `cbw` goes to 1500 ms for every later session (the FM-1 restarts on its firmware: nothing was written yet). Nothing sets it back to 300 ms yet (an NVS erase does, with everything else).
- Writes through the ROM: only the sectors that differ, each read back as it is written. The second read of the whole flash (1.6 s) that followed is gone.
- The chip's own partitions (`current`, `launcher`): only the 4 KiB sectors that differ are erased and written, each read back. Before, the whole MiB of `current` was erased and written at every library opening.
- The log: the chip keeps its last 6 starts (NVS `boots`: reason, quick power-on count, mode, ms from power to the first step, to the first key packet and to the ROM's ACK) and its last 56 timed event lines over several starts, each start opening with a "=" line (NVS `dlog`; it holds the notes a firmware sent in the gesture window, so a firmware whose notes do not make the gesture shows why). The launcher's FX shows them (LOG / LOGLINE in `PROTOCOL.md`). It is the only way to see why a gesture or the three quick power-ons failed without a console.
- The gesture (2026-12-06): the lowest and highest keys (two notes 26 semitones apart) pressed in turn, low high low high low high, within 3 s (`GESTURE_PRESSES`, `GESTURE_SEQ_MS`), with no other note-on between them; note-offs do not count. It must start within the 10 s window, and a run under way may finish after it. Before: the press alone (2026-12-03; AMB-1 plays two such notes by itself), then the two held together 2 s (2026-12-04): AMB-1 still held its own pair 2 s ("Pair 38+64 held 2.0s"), so it went back to the library a few seconds after every start. The log now says "Low-high a+b: n of 6", the longest run in the window. Tested on the PC only (10 cases, `seq_test.c`, not kept); not yet on the FM-1.
- The library shows its list first (2026-12-06): the copy of the current firmware into the chip (`persist_current`, up to 1 MiB written) and its save-back now run after the first LIST, with STATUS 1 "Keeping current..." then STATUS 0 "Ready" or "Slot n updated". Before, they ran before the launcher was served, which showed "Waiting for the chip..." through them. The current firmware's details are cleared before its image is written, so a power cut halfway leaves "no current firmware" instead of a mixed image under the old details. The launcher draws the slots only once the whole list is in (it showed slot 1, then jumped to the current one).
- "Current" kept as a slot (2026-12-06, later build): when a slot holds exactly the image the library opened from (the whole 1 MiB's CRC-32 equals the slot's raw CRC, same code), after save-back if one was due, the chip records that slot (NVS `curslot`, `cursum`) and writes nothing to the `current` partition. That is the usual case: a firmware loaded from a slot, whose save-back just made the slot equal to it. Only a firmware in no slot (installed from a computer, never SAVEd) is still copied to the partition. STATUS 1 "Keeping current..." shows only when something is written. Measured on nothing yet: the FX log says "Current = slot n" or "Current kept: n sectors, x s".
  - The image is read from the slot only when needed (HOME, SAVE, a resumed HOME): HOME then shows "Reading..." and decompresses first, like a LOAD. The chip's start no longer reads 1 MiB from the partition in that case.
  - SWAP: the record follows the slot (found by its CRC, at the next start too if a swap was cut short). ERASE of that slot: another slot with the same image takes over, else the image is read and copied to the partition before the slot goes.
  - Power cut: the details are cleared first, as for the partition; a cut halfway leaves "no current firmware", never another firmware's image. A save-back cut halfway keeps the slot's old image (the store's commit), and the old record still points at it only if it is unchanged.
  - A chip firmware older than this one ignores `curslot` and reads the partition, which then holds an older image: do not go back to an older chip firmware.

A chip flashed with the older table (one `factory` slot) needs one more flash over its USB (`.\build.ps1 -p COMx flash`, which writes the bootloader and the table too) before it can take an update through the FM-1.

## Modes

At boot the devkit prints `MODE?` and waits 1.5 s for a character on its console. `tools/fm1_dump.py --mode X` sends it.

| Mode | What it does |
|---|---|
| `B` library (default) | At the FM-1's power-on: keeps the running firmware as "current", writes the launcher, then serves it (LOAD / SAVE / ERASE / RENAME / SWAP / RATE / SORT / LOG). LOAD makes the launcher jump to its ROM (soft key) and writes the chosen slot |
| `K` library through the ROM key | Sends the USB key, then as mode B. Until 2026-12-03 three quick power-ons sent it at the third one, at once: the ROM never took it (log "ROM key: no ACK in 5 s"; most likely the chip, powered with the FM-1, starts too late, not verified). Now the third quick power-on opens the library like a gesture, by the soft key, 1.5 s after the firmware is up on USB (it needs a firmware with USB-MIDI that takes the soft key). Armed by a restart (a firmware that ignored the soft key, or the BOOT button), it waits 30 s for the FM-1 to be switched off and on. At a power-on it stops after 5 s, and an armed key is used at that power-on only (until 2026-12-03 it stayed armed when the FM-1 went off before the ROM's ACK, and every later power-on sent the key for 30 s, so the gesture seemed dead) |
| `L` capture the launcher | The FM-1 runs `switcher.fwsc` (`launcher.fwsc` before 2026-12-06) (installed from a PC): its raw image is kept for mode B. Mode B also does it by itself when the launcher starts |
| `D` dump / restore | Reads the whole flash and sends it to the PC; with `--write`, first rewrites the sectors that differ from the `fwimg` image |
| `T` key timing test | Measures how late after the FM-1's power-on its ROM still takes the key (7 power-cycles) |

```
python tools\fm1_dump.py COM8 out.bin --mode D [--write] [--compare ref.bin]
python tools\fm1_dump.py COM8 log.bin --mode B --timeout 1800
python tools\fm1_dump.py COM8 log.bin --mode L
esptool --chip esp32s3 -p COM8 write_flash 0x200000 image.bin     (the fwimg image)
```

Procedure: start the tool (it resets the devkit), then switch the FM-1 off, wait 5 s, and switch it on.

## Flash write speed with JieLi's loader (2026-12-06, history: the loader is gone since, see the flash helper)

Bench logs (2026-12-01) put a load at about 1.6 s of full read and 50 ms per written sector (143 sectors: 7.2 s). Most of it is USB commands (three transfers each), ten per sector: erase, 8 x 512-byte writes, read-back. Now:

- READ_FLASH asks for 32 KiB at a time (the loader reports a 32 KiB USB buffer), not 4 KiB.
- WRITE_FLASH carries a whole 4 KiB sector; nothing is written where the image is blank (all FF).
- A 64 KiB block whose 16 sectors all change is erased at once (ERASE_BLOCK `FB00`, listed in jl-uboot-tool's protocol notes, never used on the FM-1 before), then read back 32 KiB at a time.
- LOAD skips the full read: the FM-1 holds the launcher this chip has just written, so the sectors where it differs from the image are written straight away, and only the others are read to be sure they match (`flash_sync`). A wrong guess costs time, never a wrong sector.

Every sector written is still read back and compared. Each of the three faster ways is dropped for good at its first failure (NVS `fast`, log line "Slow mode: ..."), and the sector is done again the usual way. The LOG (FX) shows the times: "Slot n read", "Flash read", "Written H: n, x s", "Erase / program / read".

Measured on the FM-1 (2026-12-06): all three were accepted, but a LOAD only went from about 11.2 s to 10.2 s (the skipped full read). Reads stay at about 640 KiB/s even 32 KiB at a time, and a sector takes about 40 ms to program even in one command: the limit is the loader's flash access (1-bit SPI, `LOADER_ARG` 0x0001) and the flash itself, not USB. The erase shows 0.0 s: the loader seems to return at once and wait for it at the next command ("n blocks, 1st programs x s" in the LOG measures that wait).

- The slot is now inflated (about 0.33 s) on the second core while the launcher goes to its ROM. An unreadable slot is found only once in the ROM: nothing is written, the FM-1 restarts on the launcher, which shows the error.
- Not done: writing only the launcher's own code at the library's opening. Its package pads `app.bin` to the whole slot, and the app area's CRC16s cover that padding and `cfg_tool.bin` after it (fm1-base `tools/fm1pkg_make.py`), so the whole area must be written.
- The launcher's padding (2026-12-07): felucca-bsp's packer (`tools/fm1pkg.py`) pads app.bin with FF to its fixed slot (0x8DFBC) and SFC-ciphers the whole app area, so the launcher (~120 KB of code) fills all of [0x4000, 0x93000): each entry rewrote those 143 sectors ("Launcher written 166"). The FM-1's SPL (M-VAVE's `uboot.boot`, the same in every dump: container at 0xA0, 0x3830 bytes, CRC-32 DE82F90A as stored, SHA-256 of its payload FCAF033C...7E4D) was disassembled with the pi32v2 `llvm-objdump` (raw payload wrapped by `llvm-mc` `.incbin`): its CRC16 is the hardware one (registers 0x13500, routine 0x1C02048), called over 8, 30 (the flash header and each 32-byte directory entry, `app_dir_head` then `app_dir_head2`) and 78 bytes (the update record), and over a variable length only for a file it loads into RAM (the update loader). Nothing over app.bin's data or app_area_head's at boot. So `lan_pad_scan` (library_impl.c) marks the launcher's padding: with that SPL only, the key that deciphers app_area_head (980F tried first), app.bin's entry, its last non-FF byte once deciphered, then the sectors from one past it to app.bin's end, each all FF deciphered (on the PC with the 08:54 launcher: 112 sectors, 0x22000-0x91FFF). A launcher write leaves those as they are (`flash_sync` skip): the previous firmware's bytes stay there, never run nor read; every other sector, the data above the app area included, is written as before. `lan_match` (the padding aside, byte for byte over 0x4000-0x90000) replaces the code-CRC test where the FM-1 may hold the launcher. LOG: "Launcher pad: n sectors" at each start, "Padding left: n sectors" after a launcher write, or "Pad: other SPL, launcher whole" (and the like) when it does not apply. Guard: NVS `padtry` is set before such a write and cleared once the launcher shows up on USB; still set at the next entry (that launcher never came), the padding is written whole from then on (NVS `padoff`, "Pad: launcher never came, off"). Not yet tried on the FM-1 (2026-12-07 11:21 build): the first boot of a launcher so written is the one risky step.
- Not done: dual or quad SPI through `LOADER_ARG` (bits 12-15). How the loader then programs and erases is unknown; a session that fails halfway leaves an FM-1 that does not boot, which this chip cannot bring back (the ROM key fails when the chip is powered with the FM-1).

## The copy screen (`splash/`)

While the ROM writes the FM-1's flash (LIBRARY, LOADING), the FM-1's screen shows a still image drawn by `splash/splash.c`, uploaded to the FM-1's RAM through the ROM before the flash helper (see the file's header).

- Since 2026-12-06 (not yet seen on the FM-1): Switcher's mark, its picked bar in the firmware's colour, then the title, the firmware's name and `DO NOT POWER OFF` in amber, smoothed. Before: 5x7 capitals on an accent band.
- The art is `splash/splash_art.inc`, made by `brand/brand.py` (the mark as 4-bit alpha masks; Barlow Semi Condensed Bold 30 and SemiBold 18, SIL OFL 1.1, from `launcher/fm1-base/assets/fonts`). Not Bahnschrift: a Windows font, not ours to ship as a glyph set.
- Size: 13,568 bytes uploaded (1,724 before: about 45 ms more: the 24,064-byte loader went up in 87 ms, 3.7 ms per KiB), with .bss up to 0x01C0640C, inside 0x01C02000–0x01C07E00 (where JieLi's loader went; the helper goes there after it).
- Build: `splash\build_splash.ps1` (pi32v2-llvm), then the chip (`.\build.ps1 build`, it embeds `splash.bin`).
- Preview on the PC: `zig cc -O1 -o splash_preview.exe splash\splash_preview.c`, then `splash_preview LOADING "Felucca 2" F58A out.ppm` (the same drawing code, the panel's pixels saved).

## Updates without opening the FM-1

- **The launcher**: install a new `switcher.fwsc` on the FM-1 from a computer. When it starts, the chip reads it through the ROM and keeps it if its code differs from the stored one. A chip with no launcher yet keeps the first one it sees.
- **The chip itself**: build the chip (`.\build.ps1 build`), then the updater in `launcher` (`.\make_updater.ps1`, it embeds `build\fm1_usbkey.bin`). Install `updater_app\build\chip_update.fwsc` on the FM-1 from a computer, unplug the computer, switch the FM-1 off and on. The chip reads the image over USB-MIDI, checks its CRC-32 and app description, writes it to its spare app slot and restarts. The new firmware runs on trial and confirms itself once it reaches the FM-1 over USB; a restart before that goes back to the previous one. Then the updater shows "Chip up to date" and the chip opens the library.
- The updater refuses an image of another ESP-IDF project. It does not know the board: a build with the wrong pins cannot reach the FM-1, so it is never confirmed and the bootloader goes back to the previous firmware at the next restart.
- Size: the updater's app slot holds 581,564 bytes (fm1-base `APP_SLOT`); the updater without the image takes 77,532, so a chip image up to about 504,000 bytes fits (398,704 on 2026-12-03, with the slot store and the log). The build refuses a bigger one.

## The flash helper (`flashhelper/`)

All the flash work goes through our own helper (MPL-2.0, 1,728 bytes): the same scheme as the copy screen (uploaded to RAM through the ROM's WRITE_MEMORY, called through JUMP once per command, data through a 4 KiB buffer with READ_MEMORY / WRITE_MEMORY), with felucca-bsp's SPI NOR access (`bsp/chip/fm1_flash.h`, MPL-2.0). It replaced JieLi's `wl82loader.bin` (from jl-uboot-tool, most likely JieLi's own code: a licence risk to publish). Since 2026-12-06 the firmware holds no JieLi code: `wl82loader.bin` is no longer embedded nor uploaded, and its code paths are gone (loader commands, chip key read, the fallback, the NVS `fast` modes, mode H). What stays JieLi's is in the FM-1: its ROM, whose USB download protocol (UBOOT1.00) the chip speaks. `loader/wl82loader.bin` is still on this disk, unused: keep it out of anything published.

- Build: `flashhelper\build_flashhelper.ps1` (pi32v2-llvm), then the chip (`.\build.ps1 build`, it embeds `flashhelper.bin`).
- Reads (2026-12-07): a full 1 MiB read took about 6.3 s (per 4 KiB: call 1.3 ms, helper READ 8.8 ms, 8 x 512-byte READ_MEMORY 14.3 ms), against 1.6 s with wl82loader. A launcher write (library entry, 190 sectors) took 12.6 s: send 2.7 s (8 x 512-byte WRITE_MEMORY per sector), PROGRAM calls 9.3 s, a status poll 13 us. The chip now tries, at each ROM session (`big_probe`), the helper's 4 KiB in one READ_MEMORY (used only if it returns the same bytes as the 8 x 512-byte reads just made) and in one WRITE_MEMORY (a pattern, read back 512 bytes at a time). NVS `mrbig` / `mwbig`: 1 works, 2 not (for good), 3 while the first try runs (a ROM that hung on it is not asked again). A try that fails ends the session before anything is written (the ROM may be in a bad state); the next one uses 512 bytes. The LOG shows "MR 4K: …" / "MW 4K: …", "Flash read: x s (MR n)", "Call … MR a/b ms" (b: one 4 KiB READ_MEMORY) and "MW 4K x ms, MW n".
- The clock (2026-12-07, FH_CLOCK, read only): in the ROM's mode CLK_SYS_CON 0x80, MUX 0x1C1, HSB 0, PLL1 off, PLL0 480 MHz (0x0940022B 0x3F5030EE), TIMER4 stopped, the CPU near 24 MHz: every helper and ROM time is CPU-bound. FH_FAST (bit 31 of the command, READ / PROGRAM / ERASE64 / SPIN): only from exactly that state, the helper moves the system clock to PLL0 x 2/3 = 320 MHz (source 2, HSB /2, LSB /3: m-bootloader's setup, felucca-bsp fm1_clock.h), SPI0_BAUD 3 as on the ROM's clock (SPI0's clock does not follow the system clock: with BAUD 7 a poll took 5.32 us, 3 MHz = 24 / 8; first fast run 2026-12-07: fast clock on, launcher 166 sectors 10.5 s, fast RD 15.3 ms against 12.7, so BAUD 7 was undone), and puts the ROM's clock back before it returns; no PLL is touched. Every call reports the clock it leaves, checked by the chip. Tried at each session like the 4 KiB transfers (`big_probe`, NVS `fclk6`, one key per helper set-up: `fclk` was BAUD 7): a fast READ of 4 KiB must equal the slow one. Every probe is marked "trying" in NVS before it runs, and the fast clock stays marked for the whole session (back to "on" in `rom_end`): a power cut while the FM-1 is frozen turns it off for good at the next session; a fast call that fails or misbehaves turns it off at once. (2026-12-07, BAUD 3: the fast READ gave other bytes than the slow one, "Fast clock: differs, off": the fast clock stays off on that FM-1. At BAUD 7 it read right but no faster. A fast READ that only differs no longer ends the session: it goes on on the ROM's clock. Any other probe failure ends it before any write, and the helper's RESET then boots the FM-1's firmware: the ROM was seen to stay on the copy screen otherwise.) LOG: "Fast clock: …", "Fast clock off: <why>", "Fast RD x poll y us" or "Fast clock off".
- Commands: INFO (flash ID, status), READ (4 KiB), PROGRAM (erase + program + read-back of one sector, only inside 0x4000–0xFEFFF; CRC-32 of the buffer, computed while the flash erases or programs, the read-back compared with it byte for byte; blank chunks filled, blank pages skipped; no erase after ERASE64), ERASE64 (a 64 KiB block inside that area), RESET (the FM-1 restarts: PWR_CON bit 4), NOP, SPIN (status reads only, timed by the chip).
- Every ROM session uploads it and asks INFO; only a known flash ID (0x856014, 0xB36014) is taken. A helper that does not start: "FAILED: no flash access", nothing written; the FX log says `Helper upload|start failed` and `ID … r… x` (INFO's flash ID, the last result word, the USB step that got no answer: W mailbox write, J JUMP, R mailbox read, - answered). A RESET that does not restart the FM-1 within 1.5 s: `No restart: power-cycle`.
- What it does not do: read the chip key (wl82loader's READ_KEY). The boot-area check (`flash_sync`, `write_phase`) guards the writes.
- The ROM leaves the flash pins unset (found 2026-12-06: SFC off, SPI0_BAUD 0, PORTD all inputs, so the flash read as FF). The helper sets them as the AC79 SDK's SPI0 port A (`spi.h`): PD0 CS#, PD1 DI, PD2 WP#, PD3 HOLD#, PD4 CLK, PD5 DO; CS#/WP#/HOLD# high, CLK and DO outputs, DI input with pull-up, SPI0_BAUD 3 if the ROM left less, IOMAP_CON0 bit 5 (SPI0's port: 0 = PORTD) and IOMAP_CON1 bit 1 cleared; all restored on leaving.
- History on the FM-1 (2026-12-06): reads IDENTICAL to wl82loader's (the whole 1 MiB, 2.0 s against 1.6 s); then LOADs written by the helper alone, but slower (every sector erased alone, read back twice). With ERASE64, the CRC-32 instead of a second read-back over USB, and blank chunks skipped: a LOAD of 141 sectors in 11.1 s (6 blocks, erase 0.1 s, program 11.0 s), about 78 ms a sector against about 40 ms with wl82loader. Not yet known where those 78 ms go: the FX log now says it after each write (`Send x run y s`: data to the helper's buffer / PROGRAM calls; `Polls k pg se be`: status polls in thousands for page programs, sector erases, block erases; `Call RD MR ms`: one helper call, a 4 KiB READ, its READ_MEMORY; `Poll x us`: one status poll). The helper's CRC is now computed 4 bits at a time (checked on the PC against the bit-wise one).
- If the helper hangs, the FM-1 stays on the LIBRARY or LOADING screen: switch it off and on. A load cut halfway is finished at the next opening (NVS `pend`).
## Idle sleep (final chip) — NOT TESTED YET

The final chip is powered with the FM-1 (J5 switch), so it starts at every power-on and has nothing to do once the gesture window has closed. It then goes into deep sleep with no wake-up source: CPU, crystal, PLL, flash and PSRAM supply stop, and only the next power-on (or RST) starts it again.

- When: the window closed with no gesture, a firmware without USB-MIDI, a gesture with no launcher stored, or no device at all for 30 s. Never during a library session, a chip update or while a computer is on the USB-C (the chip must see the computer leave).
- Before it sleeps: it waits for the power-on count to be cleared (3 s), lets go of the USB pads (both controllers, no pull-up or pull-down) and isolates every pin wired to the bus.
- Off when the mode was typed on the console (`fm1_dump.py --mode X`: a bench session stays awake for the next power-on), and everywhere with `-DIDLE_SLEEP=0`. The devkit powered on its own and started without `fm1_dump.py` does sleep: press RST.
- Lost: a firmware that restarts itself without a power-off (a reset menu, the stock firmware's DOWNLOAD MODE) is no longer seen. Switch the FM-1 off and on.
- To check on the final board: the current drawn while asleep (board regulator and LEDs included), no load on D+/D- (the FM-1 still talks to a computer), and the FM-1 still plays normally once the chip sleeps.

## Robustness

- An "ACK" counts only when the lines were high just before (an FM-1 powering up looks like one); the ROM's D+ pull-up must follow within 20 ms.
- A failed USB transfer flushes and clears its endpoint; a lost CSW is asked again three times, then Bulk-Only reset recovery runs; each sector has four tries.
- A load in progress is recorded in NVS (`pend`): if it stops halfway, the next mode-B entry finishes it.
- A power-on is `ESP_RST_POWERON` or `ESP_RST_BROWNOUT` (the chip is powered only with the FM-1, through J5, so both mean the FM-1 was just switched on).
- SysEx frames to the FM-1 go out in as many 64-byte USB transfers as they need. Before 2026-12-03 only the first 48 bytes were sent: a slot with a long name and maker (felucca-bsp's defaults "Felucca" / "Hügelton Instruments", 49 bytes) never reached the launcher, which showed it as "..." and "Empty slot" on PLAY, although the chip still held it. The launcher now asks before a SAVE onto such a slot.
- A computer on the FM-1's USB-C (VBUS on D3): the chip leaves the lines. Its own boot shows its USB-Serial-JTAG on the bus for about 2 s, and the computer enumerates the chip instead of the FM-1 (seen as COM14 with the XIAO). Once released, the chip pulls D+ low for 50 ms so the computer sees a disconnect and then the FM-1 alone (confirmed on the XIAO board on 2026-12-03). Firmwares without this fix: unplug the cable and plug it back within 1 s, once the FM-1 is on.
