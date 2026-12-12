# FM-1 Switcher store program (ESP32-S3, wifi-store branch)

The launcher's STORE pages (LFO in the library) need WiFi and HTTPS: about 330 KB of code that
the chip's main firmware (`../usbkey-s3`, about 400 KB) never uses otherwise. They live
in this separate program, so the main firmware stays as small as it is.

The store program runs only while the STORE pages are open. The main firmware starts it when the
launcher asks (STORE), and the main firmware is back as soon as the pages are left. The protocol,
the install steps and where the WiFi password is kept: `../../launcher/PROTOCOL.md`, "The store".

## What it does

- **WiFi.** It scans, joins the network chosen on the FM-1 (its password typed on the FM-1's keys)
  and saves it in the chip's NVS. The next time, it joins that network at once.
- **The catalogue.** It downloads `catalog.json` from the `catalog` branch of fm1-switcher-catalog,
  then serves the launcher what its pages show: the entries sorted (most stars, newest, by name),
  one category, a filter on the name or the maker, and each entry's card.
- **Installing.** Each install downloads the package, checks its SHA-256 against the catalogue and
  the package itself (`fwsc.c`), then saves a slot image in the first free slot: the launcher the
  chip keeps, with the package's `flash.bin` over its app area. Installs asked meanwhile wait in a
  queue (32 at most).
- **Back to the library.** HOME on the FM-1, a launcher gone from USB, or a computer on the XIAO's
  USB-C: the program restarts, and the bootloader starts the main firmware again (the store never
  confirms itself).

**The WiFi passwords are kept in plain text** in the chip's NVS: up to 8 networks, name and
password, the one joined last first, in one blob (key `wnets`, 8 × 98 bytes at most). Anyone who
can read the chip's flash can read them. Before 2026-12-11 one network was kept (`wssid`, `wpass`):
the store moves it into `wnets` at its start. At its start the store scans, then joins the
strongest saved network in range. FX twice on the WiFi page forgets the network selected. The
chip's log and the STATUS texts never name a network.

## Sizes (ESP-IDF 6.1)

| Build | Raw | Deflated |
|---|---|---|
| Main firmware, 2026-12-10 | 398,896 | 231,194 |
| Main firmware with STORE, 2026-12-11 | 402,464 | not measured |
| Main firmware + WiFi, `-Og` (first attempt, dropped) | 1,069,296 | 681,551 |
| Main firmware + WiFi, `-Os`, IPv6 off | 955,104 | 631,136 |
| Store program, its parts linked in but no pages yet (2026-12-10) | 725,328 | 498,695 |
| **Store program with its pages** (2026-12-12, `sdkconfig.defaults`) | **733,728** | **505,800** |
| Store program without WPA3 (SAE), 2026-12-10 | 704,096 | 483,310 |

The store program includes the slot store (`../usbkey-s3/main/slotstore.c`, the same file as the
main firmware's), the USB host library, the catalogue reader and the package checker.

What the size is made of (in-image bytes, measured 2026-12-10):

- **WiFi: about 270 KB, closed.** Espressif's libraries net80211, pp, wpa_supplicant and phy are
  shipped compiled. Only a few Kconfig options change them: SoftAP, enterprise, WAPI, DPP and OWE
  are already off. WPA3 (SAE) is the last one, about 21 KB.
- **TCP/IP (lwIP): about 55 KB.** IPv6 and the DHCP server are off.
- **TLS: about 155 KB.** mbedTLS 4 with TF-PSA-Crypto, set as a client only: no PSK, no DHE,
  no CCM, ChaCha, DES, Camellia or ARIA, no rare curves.
  The certificate bundle (Mozilla's common roots, CMN) takes 16.7 KB of that.
- **HTTP: a few KB.** A small GET over esp-tls in `net.c` replaces esp_http_client and its
  parser (about 23 KB). It follows redirects, because a GitHub release asset is served from
  another host, and it reads bodies sized by Content-Length, sent chunked, or ended by the close.
- **Logs at the warning level.** All the program's literal strings are merged into one section
  (the map files show it under `stdio_vfs.c`). Dropping the INFO messages and sscanf saved 14 KB.

Not done, not measured: a bundle of only the roots GitHub uses. It would save most of the 16.7 KB,
but a change of certificate authority at GitHub would then stop the store until it is updated.

## Installing it (three FM-1 packages, built in `launcher`, in this order)

1. **`updater_app\build\chip_update.fwsc`** (`make_updater.ps1`): the main firmware that knows
   store packages and STORE. It goes through the updater every chip in use knows.
2. **`store_updater_app\build\store_update.fwsc`** (`make_store_updater.ps1`): the store package.
   - **The updater.** The same app as the chip updater (`../updater_app/app.c`), with another
     image and title, under the same USB name ("FM-1 Switcher Update").
   - **A bigger app area.** Its fm1.toml sets `app_end = 0xC0000`: the app may be 765,884 B.
   - **What installing it costs.** It writes [0x4000, 0xC0000) of the FM-1, so it also overwrites
     the data the FM-1's firmware kept in [0x93000, 0xC0000). From the code, that loses nothing
     new: after an update the chip writes the launcher back whole and does not take the FM-1's
     flash as "current" (`is_updater`). Open the library before an update, as for any update.
   - **The image is a store package.** An 88-byte header (`stp_hdr_t`: magic `FM1STOR1`,
     the program's size and CRC-32, the deflated size and CRC-32, the program's app_elf_sha256 and
     version), then the program as raw deflate.
   - **Chips without `storeprog_impl.c` refuse it.** Its first block holds no app description, so
     they answer "Not a firmware for this chip".
3. **`launcher_app\build\switcher.fwsc`**: the launcher with the STORE pages (LFO).

Why the app area: fm1-base already has `app_end` (fm1-base README, "A bigger app slot";
tools/build.py `app_end()`, in the pinned commit 0a31f39). It takes a 4 KiB boundary up to
0xE0000, and app.bin may be app_end - 0x5044 B. 31 of the 586 files in the catalogue have a
flash.bin past 0x93000 (ChoralRoot 0x9F000, LOOM-8, Optimist...). The boot area, the globals
(0xFC000) and the factory sector (0xFF000) are outside it.

## What the main firmware does with it (`../usbkey-s3/main/storeprog_impl.c`)

- **Receiving (`store_receive`).** `chip_update` hands it any offer that starts with the magic.
  The chip receives the package and checks its CRC-32s. It then inflates it with the ROM's tinfl
  to check the program: its size, its CRC-32, and that its app description says `fm1_store` with
  the header's SHA.
- **Keeping it.** The package goes, as it came, into the `fwimg` partition. That partition is the
  devkit's restore image (mode D), so it is taken only when empty or already holding a store
  package. The magic is written last, and everything is read back. A package already kept, with
  the same SHA, is "Store up to date". The library then opens, as after a chip update.
- **Starting it (`do_store`, then `store_start`).** STORE from the launcher: the current firmware
  kept first, NVS `stret` set, then the program goes into the app partition the main firmware
  does not run from, unless it is already there with the same SHA. It is inflated straight into
  `esp_ota_write`, then the chip restarts on it.
  - **Refused while a chip update is on trial.** The trial would lose its way back.
  - **A chip flashed by esptool gets an otadata entry first**, confirmed at once.
- **Coming back.** The store program never confirms itself (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`).
  Whenever it restarts (pages left, a crash, the watchdog), the bootloader marks its start as failed
  and starts the main firmware again. That start sees `stret` (and is not a power-on): no console
  prompt, and the launcher on USB is served at once, without the ROM read of a new launcher. A chip
  update writes over the store's partition, and the next STORE writes it again from `fwimg`.

## On the board (2026-12-11)

All of it builds, and the portable parts pass their PC test (`store_test`). First run on an FM-1:
the store opens from the library, shows the catalogue and downloads a package. Two faults seen there,
fixed since (not yet run on the board):

- PC: the catalogues of 2026-12-10 and before list the files the chip cannot place only for 7
  packages. The builder reused the first run's results, made before it listed them (ChoralRoot 0.46
  and Melodee 1.6.1 hold one). The store downloaded those, then refused them: "Needs a computer".
  The builder now checks each package again once (`extra` is always written).
- HAVE went by the slot's name only. A firmware installed from a computer is named by its USB
  product, often not the catalogue's name. The catalogue now gives each file's identity CRC
  (`code`), the one the chip computes for a slot (checked: a dump of an FM-1 with Felucca 1.8.4
  installed from a computer has the CRC of that package's flash.bin, F2758932). The name is the
  fallback (another build). A computer's install names firmwares `X FM-1` ("LOOM-8 FM-1", "FRASIL
  FM-1", seen on the board): the name fallback leaves `FM-1` out at either end.

Since: UPDATE (S_ROW flag bit 5). A slot that holds an entry by name, none holding a catalogue
build, is updated in place by an install: the package over the slot's own image, the slot's name
and rating kept, "current" moved to its partition first when it is that slot. Not run on the board.

Since: the Library view (S_VIEW category `7E`, GLO after the last category): the entries the
slots hold, UPDATE ones first (tested on the PC). Up to 8 saved networks (above). Installed on the
board (2026-12-11): stable in use, no fault seen.

Since: the antenna guard. Scans are passive (beacons only, 240 ms per channel, ~3 s): the chip
sends nothing before a network is heard. An Espressif engineer advises against transmitting
without an antenna (esp32.com, WROOM-32U thread); the chip cannot sense the U.FL antenna, so the
store only says so when it hears no network, or only ones below −80 dBm (`NET_WEAK_DBM`). A chip
without WiFi (`esp_chip_info`: no `CHIP_FEATURE_WIFI_BGN`; every ESP32-S3 has it) gets "WiFi: this
chip has none". Installed on the board (2026-12-12): the store works as before, antenna on. The messages for no antenna not provoked.

Since (2026-12-12): S_INFO's free slots is an estimate, the empty slots but no more than the room counts
(`ss_room`: each at the largest slot's size, header block included; 900 KiB and a header block when the
library is empty). It refuses nothing: an install, an update included, is decided by ss_save from the
image compressed, after the download and before any write (`Library full`, nothing written). Only no empty
slot refuses at once. The launcher no longer stops PLAY at 0 free. Installed on the board (2026-12-12): works in use. A full library and a failed save-back not provoked there.

## Trying the network part on the devkit (no FM-1)

Build the store program with `STORE_BENCH=1` (`store_main.c`): it then runs a console bench
instead of the launcher's pages. On the N16R8 devkit, powered by its COM port only:

1. Build both: `.\build.ps1 build` in `tests\usbkey-s3` and in `tests\store-s3`. Then run
   `launcher\make_store_updater.ps1`, which also writes `store_updater_app\store_package.bin`.
2. Flash the main firmware: `.\build.ps1 -p COMx flash` in `tests\usbkey-s3`.
3. Put the package where the chip keeps it. This overwrites the devkit's `fwimg` (mode D's
   restore image):

   ```
   python -m esptool --chip esp32s3 -p COMx write_flash 0x200000 launcher\store_updater_app\store_package.bin
   ```

4. Open the monitor, then press S within 1.5 s of the MODE prompt. The chip writes the store
   program (first time) and restarts on it.
5. In the store program: N runs the network test, and Q goes back to the main firmware.

## Files

- `main/store_main.c`: the program: its start and end, the launcher's requests, the worker
  (WiFi, catalogue, installs), the slot writes.
- `main/link.c`: USB host and the launcher's USB-MIDI SysEx frames.
- `main/shop.c`: what the pages show of the catalogue (orders, category, filter, row flags).
  Portable C.
- `main/net.c`: the WiFi station (scan, connect, off) and HTTPS GET into memory.
- `main/catalog.c`: reads catalog.json (format 1, see the fm1-switcher-catalog repository) in
  place, with no allocation.
- `main/fwsc.c`: checks a .fwsc package (identity markers, UFW header, file list, CRC16, chip
  key) and makes a slot image of it. The 1 MiB image is the launcher's, with flash.bin written
  over 0x4000 to the end of the app.
- `main/bench.c`: console mode N (`STORE_BENCH=1`), the network path without the FM-1. It scans,
  asks for the SSID and password on the console, downloads the catalogue and Felucca 1.8.4, and
  prints the time, speed, SHA-256 and the internal RAM left.
- `store_test/`: PC test of catalog.c, shop.c and fwsc.c (zig cc, UBSan): the 524 entries of the
  real catalogue (orders, categories, filter, flags), Felucca and ChoralRoot packages, damaged
  packages refused.

Build: `.\build.ps1 build` (ESP-IDF 6.1 in D:\esp, like `../usbkey-s3`).
